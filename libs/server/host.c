#define _GNU_SOURCE
#include "host.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include "qrcodegen/qrcodegen.h"

// Two modules to a character, dark on light whatever the terminal colours.
int show_qr(void) {
    static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
    char text[1500];
    size_t len = fread(text, 1, sizeof text - 1, stdin);
    while (len && text[len - 1] == '\n') len--;
    text[len] = 0;
    if (!len || !qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_LOW, 1, 40, qrcodegen_Mask_AUTO, true)) return 1;
    int n = qrcodegen_getSize(qr);
    for (int y = -4; y < n + 4; y += 2) {
        fputs("\033[38;5;16;48;5;231m", stdout);
        for (int x = -4; x < n + 4; x++) {
            bool a = qrcodegen_getModule(qr, x, y), b = qrcodegen_getModule(qr, x, y + 1);
            fputs(a ? b ? "█" : "▀" : b ? "▄" : " ", stdout);
        }
        puts("\033[0m");
    }
    return 0;
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const char *directory, *address, *mode, *state = "ready", *publisher = "off";
static const char *service;
static pid_t publishing;
static bool started;
static HostPermission permission = HOST_READY;
static int port;

// Only the running process knows which settings are in use during an upgrade.
// The manager compares this PID to systemd's MainPID before displaying them.
static void record(void) {
    if (!directory) return;
    int fd = open(directory, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return;
    unlinkat(fd, "status.tmp", 0);
    int out = openat(fd, "status.tmp", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (out >= 0) {
        int n = dprintf(out, "%d %s %d %s %s %s %s\n", getpid(), VEIN_RELEASE, port, mode, state, address, publisher);
        if (!close(out) && n > 0) renameat(fd, "status.tmp", fd, "status");
    }
    close(fd);
}

static void *monitor(void *arg) {
    pid_t child = (pid_t)(intptr_t)arg;
    // Keep the PID reserved until the shutdown path can no longer signal it.
    siginfo_t info;
    while (waitid(P_PID, (id_t)child, &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {}
    pthread_mutex_lock(&lock);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
    if (publishing == child) {
        publishing = 0;
        publisher = "unavailable";
        record();
    }
    pthread_mutex_unlock(&lock);
    return NULL;
}

// A host with several interfaces may advertise a different address from
// the one the display actually listens on. Publish only an explicit binding.
typedef struct { char port[8], binding[8 + INET6_ADDRSTRLEN]; } Announcement;

static Announcement announcement(int udp, const char *listen) {
    Announcement a = {0};
    snprintf(a.port, sizeof a.port, "%d", udp);
    struct in_addr v4;
    struct in6_addr v6;
    if (listen && ((inet_pton(AF_INET, listen, &v4) == 1 && v4.s_addr != INADDR_ANY) ||
                   (inet_pton(AF_INET6, listen, &v6) == 1 && !IN6_IS_ADDR_UNSPECIFIED(&v6))))
        snprintf(a.binding, sizeof a.binding, "address=%s", listen);
    return a;
}

static int exec_publish(const char *name, const Announcement *a) {
    execl("/usr/bin/avahi-publish-service", "avahi-publish-service", "--", name,
          "_vein._udp", a->port, "version=" VEIN_RELEASE, *a->binding ? a->binding : NULL, (char *)NULL);
    return 1;
}

int host_publish(const char *name, int udp, const char *listen) {
    Announcement a = announcement(udp, listen);
    return exec_publish(name, &a);
}

// Optional DNS-SD, without opening another control socket. Stop the publisher
// along with the service even when it runs outside a systemd cgroup.
static const char *publish(const char *name) {
    if (!name || !*name) return "off";
    Announcement a = announcement(port, address);
    if (access("/usr/bin/avahi-publish-service", X_OK)) {
        fputs("Discovery unavailable. Install avahi-utils and start avahi-daemon.\n", stderr);
        return "unavailable";
    }
    pid_t parent = getpid(), child = fork();
    if (child < 0) { perror("Vein discovery"); return "unavailable"; }
    if (!child) {
        if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() != parent) _exit(1);
        close_range(3, ~0U, 0);
        _exit(exec_publish(name, &a));
    }
    pthread_t t;
    if (pthread_create(&t, NULL, monitor, (void *)(intptr_t)child)) {
        kill(child, SIGTERM);
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
        return "unavailable";
    }
    pthread_detach(t);
    publishing = child;
    return "running";
}

// A granted screen and an open socket are separate things. In particular
// desktop audio is captured outside the screen portal and must stop too.
void host_state(const char *value, HostPermission next) {
    pthread_mutex_lock(&lock);
    state = value;
    bool changed = permission != next;
    permission = next;
    if (started) {
        if (changed) {
            if (next == HOST_RESTORING) server_suspend();
            else server_allow(next == HOST_READY);
            if (publishing) kill(publishing, SIGTERM);
            publishing = 0;
            publisher = next == HOST_READY ? publish(service) : "off";
        }
        record();
    }
    pthread_mutex_unlock(&lock);
}

void host_start(const ServerConfig *config, const char *display_mode, const char *discovery, bool external_publisher) {
    pthread_mutex_lock(&lock);
    directory = config->devices;
    port = config->port;
    address = config->host ? config->host : "*";
    mode = display_mode;
    service = discovery;
    started = true;
    if (config->paused) server_allow(permission == HOST_READY);
    if (permission == HOST_READY && discovery && *discovery)
        publisher = external_publisher ? "systemd" : publish(discovery);
    record();
    pthread_mutex_unlock(&lock);
}
