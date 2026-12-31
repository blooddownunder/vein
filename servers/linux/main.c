// vein-server: shares this Linux desktop. It runs as the user who is signed in.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "plat.h"
#include "seal.h"
#include "desk.h"
#include "devices.h"
#include "host.h"

static const char USAGE[] =
    "usage: vein-server [options]\n"
    "       vein-server install [options] | uninstall | key | devices | invite NAME [--view-only] | revoke ID\n"
    "\n"
    "  install          start with your desktop, with the options given here\n"
    "  uninstall        take that back; the key stays\n"
    "  key              print the legacy shared key (use vein-setup pair for a new device)\n"
    "  --discoverable NAME  advertise this desktop using DNS-SD (avahi-utils)\n"
    "\n"
    "  --port N         UDP port (4900)\n"
    "  --listen ADDR    listen on one address only\n"
    "  --output NAME    share this screen, such as DP-1, instead of the first\n"
    "  --threads N      extra encoder threads\n"
    "  --lossy MODE     auto, off or on (auto)\n"
    "  --video WHAT     auto, off, or a render node such as /dev/dri/renderD128 (auto)\n"
    "  --key-file FILE  use this key\n"
    "  --stats          print rates every second\n"
    "  --version        show the installed version\n";

static const Desk *desk;
// A terminal cannot be excluded from Wayland screen capture. Hold a shared
// lock on the Vein config directory whenever anyone can see this desktop.
// The device database uses a different lock, on its pairing subdirectory.
static int audience = -1;

static bool private_screen(void) {
    if (audience < 0 || flock(audience, LOCK_EX | LOCK_NB)) {
        fputs("Disconnect all viewers before showing a pairing code or shared key.\n", stderr);
        return false;
    }
    // Never wait for a terminal or pipe to drain with the lock held.
    return flock(audience, LOCK_UN) == 0;
}

void portal_status(const char *state) {
    bool ready = !strcmp(state, "ready") || !strcmp(state, "limited-input");
    host_state(state, ready ? HOST_READY : !strcmp(state, "restoring") ? HOST_RESTORING : HOST_OFF);
}

static void connected(bool on, const char *who) {
    (void)who;
    static bool active;
    if (active == on) return;
    if (audience >= 0 && flock(audience, on ? LOCK_SH : LOCK_UN)) {
        perror("vein-server: desktop sharing lock");
        exit(1);
    }
    active = on;
    desk->connected(on);
    sound_on(on);
}

static uint64_t taken(uint64_t now) {
    (void)now;
    desk->taken();
    return UINT64_MAX;
}

static void make_folders(char *path) {
    for (char *s = path + 1; (s = strchr(s, '/')); s++) {
        *s = 0;
        mkdir(path, 0700);
        *s = '/';
    }
}

// Makes ~/.config/NAME and what is above it.
bool config_path(char *out, size_t n, const char *name) {
    const char *c = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    struct passwd *p = getpwuid(getuid());
    if (!h && p) h = p->pw_dir;
    int len;
    if (c && *c == '/') len = snprintf(out, n, "%s/%s", c, name);
    else if (h) len = snprintf(out, n, "%s/.config/%s", h, name);
    else return false;
    if (len < 0 || (size_t)len >= n) return false;
    make_folders(out);
    return true;
}

static bool key_get(const char *path, uint8_t key[VEIN_KEY]) {
    if (access(path, F_OK) && errno == ENOENT && !key_create(path)) return false;
    return key_load(path, key);
}

// One word of a command line in a systemd unit.
static void unit_word(FILE *f, const char *s) {
    fputs(" \"", f);
    for (; *s; s++) {
        if (*s == '%' || *s == '$') fputc(*s, f);
        if (*s == '"' || *s == '\\') fputc('\\', f);
        fputc(*s, f);
    }
    fputc('"', f);
}

// Tells the desktop our name, for its permission window. It wants a program that exists.
static void name_us(bool on, const char *exe) {
    char path[512];
    const char *d = getenv("XDG_DATA_HOME"), *h = getenv("HOME");
    if (d && *d == '/') snprintf(path, sizeof path, "%s/applications", d);
    else if (h) snprintf(path, sizeof path, "%s/.local/share/applications", h);
    else return;
    size_t n = strlen(path);
    if (n + sizeof "/" APP_ID ".desktop" > sizeof path) return;
    if (on) make_folders(path), mkdir(path, 0700);
    strcpy(path + n, "/" APP_ID ".desktop");
    if (!on) return (void)unlink(path);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs("[Desktop Entry]\nType=Application\nName=Vein\nComment=Shares this desktop with your Vein apps\nNoDisplay=true\nExec=\"", f);
    for (; *exe; exe++) {
        // Escaped once for the quotes, and once more for the file.
        if (strchr("\"`$\\", *exe)) fputs("\\\\", f);
        if (*exe == '\\') fputc('\\', f);
        if (*exe == '%') fputc('%', f);
        fputc(*exe, f);
    }
    fputs("\"\n", f);
    fclose(f);
}

// `words` are the options, without the command.
static int install(bool on, char **words) {
    char path[512], exe[400];
    if (!config_path(path, sizeof path, "systemd/user/vein-server.service")) return 1;
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n < 0 || n == sizeof exe - 1) return 1;
    exe[n] = 0;
    if (strpbrk(exe, "\r\n")) return 1;
    for (char **a = words; *a; a++) if (strpbrk(*a, "\r\n")) return 1;
    name_us(on, exe);
    if (!on) {
        if (system("systemctl --user disable --now vein-server.service")) return 1;
        unlink(path);
        return system("systemctl --user daemon-reload") != 0;
    }
    FILE *f = fopen(path, "w");
    if (!f) return perror("vein-server"), 1;
    fprintf(f, "[Unit]\nDescription=Vein remote desktop\nPartOf=graphical-session.target\nAfter=graphical-session.target\n\n"
               "[Service]\nExecStart=");
    unit_word(f, exe);
    for (; *words; words++) unit_word(f, *words);
    fputs("\nRestart=always\nRestartSec=2\n\n[Install]\nWantedBy=graphical-session.target\n", f);
    if (fclose(f)) return 1;
    if (system("systemctl --user daemon-reload && systemctl --user enable vein-server.service && systemctl --user restart vein-server.service")) return 1;
    puts("Vein starts with your desktop. Allow screen sharing if asked, then run `vein-setup pair`.");
    return 0;
}

int main(int argc, char **argv) {
    enum { O_PORT = 1, O_LISTEN, O_OUTPUT, O_THREADS, O_LOSSY, O_VIDEO, O_KEY, O_STATS, O_HELP, O_VERSION, O_VIEW, O_QR, O_DISCOVER };
    static const struct option opts[] = {{"port", 1, 0, O_PORT}, {"listen", 1, 0, O_LISTEN}, {"output", 1, 0, O_OUTPUT}, {"threads", 1, 0, O_THREADS}, {"lossy", 1, 0, O_LOSSY},
                                         {"video", 1, 0, O_VIDEO}, {"key-file", 1, 0, O_KEY}, {"stats", 0, 0, O_STATS}, {"help", 0, 0, O_HELP},
                                         {"version", 0, 0, O_VERSION}, {"qr", 0, 0, O_QR}, {"view-only", 0, 0, O_VIEW}, {"discoverable", 1, 0, O_DISCOVER}, {0}};
    ServerConfig c = {.port = VEIN_PORT, .hz = 60, .workers = -1, .lossy = -1, .taken = taken, .connected = connected};
    const char *output = NULL, *file = NULL, *discovery = NULL;
    bool control = true;
    char path[512], dir[512], why[256] = "";
    int o;
    while ((o = getopt_long(argc, argv, "", opts, NULL)) != -1) switch (o) {
        case O_PORT: c.port = atoi(optarg); break;
        case O_LISTEN: c.host = optarg; break;
        case O_OUTPUT: output = optarg; break;
        case O_THREADS: c.workers = atoi(optarg); break;
        case O_LOSSY: c.lossy = !strcmp(optarg, "on") ? 1 : !strcmp(optarg, "off") ? 0 : -1; break;
        case O_VIDEO: c.video_off = !strcmp(optarg, "off"), c.video_node = *optarg == '/' ? optarg : NULL; break;
        case O_KEY: file = optarg; break;
        case O_STATS: c.stats = true; break;
        case O_HELP: return fputs(USAGE, stdout), 0;
        case O_VERSION: puts(VEIN_RELEASE); return 0;
        case O_QR: return show_qr();
        case O_VIEW: control = false; break;
        case O_DISCOVER: discovery = optarg; break;
        default: return fputs(USAGE, stderr), 2;
        }
    const char *cmd = optind < argc ? argv[optind] : NULL;
    if (!cmd || !strcmp(cmd, "invite") || !strcmp(cmd, "key")) {
        if (!config_path(path, sizeof path, "vein/")) return 1;
        audience = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (audience < 0) return perror("vein-server: desktop sharing lock"), 1;
        if (cmd && !private_screen()) return 1;
    }
    if (!file) {
        if (!config_path(dir, sizeof dir, "vein/pairing")) return 1;
        if (mkdir(dir, 0700) && errno != EEXIST) return perror("vein-server"), 1;
        c.devices = dir;
        if (cmd && (!strcmp(cmd, "invite") || !strcmp(cmd, "devices") || !strcmp(cmd, "revoke"))) {
            if (optind + (!strcmp(cmd, "devices") ? 1 : 2) != argc) return fputs(USAGE, stderr), 2;
            return devices_command(dir, cmd, argv[optind+1], control);
        }
    }
    bool in = cmd && !strcmp(cmd, "install"), out = cmd && !strcmp(cmd, "uninstall");
    if ((cmd && !in && !out && strcmp(cmd, "key")) || optind + 1 < argc || c.port < 1 || c.port > 65535) return fputs(USAGE, stderr), 2;
    if (in || out) {
        // getopt moved the command behind the options.
        argv[optind] = NULL;
        char full[4096];
        for (char **a = argv + 1; file && *a; a++) {
            // The service starts in another folder.
            char *eq = strchr(*a, '=');
            if (*a != file && !(eq && eq + 1 == file)) continue;
            char *abs = realpath(file, NULL);
            if (!abs) return fprintf(stderr, "vein-server: cannot find %s\n", file), 1;
            snprintf(full, sizeof full, "%s%s", eq ? "--key-file=" : "", abs);
            free(abs);
            *a = full;
        }
        return install(in, argv + 1);
    }
    if (!file && config_path(path, sizeof path, "vein/key")) file = path;
    if (!file || !key_get(file, c.psk)) return fprintf(stderr, "vein-server: cannot read or make the key %s\n", file ? file : ""), 1;
    if (cmd) {
        Devices a;
        if (c.devices && (!devices_read(c.devices, &a) || a.legacy_disabled))
            return fprintf(stderr, "Shared key disabled or unavailable. Use vein-setup pair.\n"), 1;
        for (int i = 0; i < VEIN_KEY; i++) printf("%02x", c.psk[i]);
        puts("");
        return 0;
    }
    signal(SIGPIPE, SIG_IGN);
    char other[256] = "";
    desk = &desk_wayland;
    if (!desk->start(output, why, sizeof why)) {
        desk = &desk_portal;
        c.paused = true;
        portal_status("waiting-permission");
        if (!desk->start(output, other, sizeof other)) return fprintf(stderr, "vein-server: this desktop cannot be shared: %s, and %s\n", why, other), 1;
    }
    c.input = desk->input, c.input_release = desk->release, c.clip = desk->clip;
    sound_start();
    if (!server_start(&c, why, sizeof why)) return fprintf(stderr, "vein-server: %s\n", why), 1;
    host_start(&c, desk->name, discovery, false);
    for (;;) pause();
}
