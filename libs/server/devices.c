#include "devices.h"
#include "plat.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// Use an atomic replacement and a lock that survives that replacement. The file
// lives in the server's private directory, never beside a world-readable config.
#ifdef _WIN32
typedef struct { HANDLE lock; wchar_t path[MAX_PATH], temp[MAX_PATH]; } Store;
static bool store_open(Store *s, const char *dir, FILE **in) {
    wchar_t base[MAX_PATH], lock[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, dir, -1, base, MAX_PATH - 20)) return false;
    swprintf(lock, MAX_PATH, L"%ls\\devices.lock", base);
    swprintf(s->path, MAX_PATH, L"%ls\\devices.db", base);
    swprintf(s->temp, MAX_PATH, L"%ls\\devices.tmp", base);
    for (int i = 0; i < 20; i++) {
        s->lock = CreateFileW(lock, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (s->lock != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_SHARING_VIOLATION) return false;
        Sleep(5);
    }
    if (s->lock == INVALID_HANDLE_VALUE) return false;
    *in = _wfopen(s->path, L"rb");
    if (*in || errno == ENOENT) return true;
    CloseHandle(s->lock);
    return false;
}
static FILE *temporary(Store *s) { return _wfopen(s->temp, L"wb"); }
static void store_close(Store *s) { CloseHandle(s->lock); }
static bool commit(Store *s, FILE *f) {
    bool ok = !ferror(f) && !fflush(f) && !_commit(_fileno(f));
    return !fclose(f) && ok && MoveFileExW(s->temp, s->path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
#else
typedef struct { int dir; uid_t owner; gid_t group; } Store;
static void store_close(Store *s) { close(s->dir); }
static bool store_open(Store *s, const char *dir, FILE **in) {
    struct stat st;
    s->dir = open(dir, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (s->dir < 0) return false;
    // A live VM detach removes the directory under this lock. A reader
    // already holding its descriptor must not see a fresh legacy store.
    if (flock(s->dir, LOCK_EX) || fstat(s->dir, &st) || !st.st_nlink ||
        (st.st_mode & 0077) || (geteuid() && st.st_uid != geteuid())) goto fail;
    s->owner = st.st_uid;
    s->group = st.st_gid;
    int fd = openat(s->dir, "devices.db", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0 && errno == ENOENT) { *in = NULL; return true; }
    if (fd < 0) goto fail;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && !(st.st_mode & 0077) && st.st_uid == s->owner &&
        st.st_size <= 16384 && (*in = fdopen(fd, "r"))) return true;
    close(fd);
fail:
    store_close(s);
    return false;
}
static FILE *temporary(Store *s) {
    unlinkat(s->dir, "devices.tmp", 0);
    int fd = openat(s->dir, "devices.tmp", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return NULL;
    // Root managing a running DynamicUser service must preserve its ownership.
    if (!geteuid() && fchown(fd, s->owner, s->group)) { close(fd); return NULL; }
    FILE *f = fdopen(fd, "w");
    if (!f) close(fd);
    return f;
}
static bool commit(Store *s, FILE *f) {
    bool ok = !ferror(f) && !fflush(f) && !fsync(fileno(f));
    if (fclose(f) || !ok || renameat(s->dir, "devices.tmp", s->dir, "devices.db")) return false;
    return fsync(s->dir) == 0;
}
#endif

void devices_hex(char hex[65], const uint8_t key[VEIN_KEY]) {
    for (int i = 0; i < VEIN_KEY; i++) snprintf(hex + i * 2, 3, "%02x", key[i]);
}

static bool valid_name(const char *s) {
    if (!s || !*s || strlen(s) >= DEVICE_NAME) return false;
    for (; *s; s++) if ((unsigned char)*s < 32 || *s == 127) return false;
    return true;
}

static Device *find(Devices *a, uint64_t id) {
    for (size_t i = 0; i < a->count; i++) if (a->items[i].id == id) return &a->items[i];
    return NULL;
}

static bool read_store(FILE *f, Devices *a) {
    char line[320];
    if (!fgets(line, sizeof line, f)) return false;
    a->legacy_disabled = !strcmp(line, "vein-devices 1 managed\n");
    if (!a->legacy_disabled && strcmp(line, "vein-devices 1 legacy\n")) return false;
    while (fgets(line, sizeof line, f)) {
        Device d = {0};
        char hex[65], role;
        int at = 0;
        if (sscanf(line, "%" SCNx64 " %" SCNu64 " %" SCNu64 " %c %64[0-9a-f]%n",
                   &d.id, &d.expires, &d.last_used, &role, hex, &at) != 5 ||
            !d.id || find(a, d.id) || (role != 'C' && role != 'V') || strlen(hex) != 64 || line[at++] != '\t') return false;
        char *name = line + at, *end = strchr(name, '\n');
        if (!end) return false;
        *end = 0;
        if (!valid_name(name)) return false;
        if (d.expires && d.expires <= (uint64_t)time(NULL)) continue;
        if (a->count == DEVICE_LIMIT) return false;
        d.control = role == 'C';
        strcpy(d.name, name);
        for (int i = 0; i < VEIN_KEY; i++) {
            unsigned x;
            if (sscanf(hex + i * 2, "%2x", &x) != 1) return false;
            d.key[i] = (uint8_t)x;
        }
        a->items[a->count++] = d;
    }
    return !ferror(f);
}

static bool load(Store *s, const char *dir, Devices *a) {
    *a = (Devices){0};
    if (!dir || !*dir) return false;
    FILE *f;
    if (!store_open(s, dir, &f)) return false;
    if (!f) return true;
    bool ok = read_store(f, a);
    fclose(f);
    if (!ok) store_close(s);
    return ok;
}

static bool save(Store *s, const Devices *a) {
    FILE *f = temporary(s);
    if (!f) { store_close(s); return false; }
    fprintf(f, "vein-devices 1 %s\n", a->legacy_disabled ? "managed" : "legacy");
    for (size_t i = 0; i < a->count; i++) {
        const Device *d = &a->items[i];
        char hex[65];
        devices_hex(hex, d->key);
        fprintf(f, "%016" PRIx64 " %" PRIu64 " %" PRIu64 " %c %s\t%s\n",
                d->id, d->expires, d->last_used, d->control ? 'C' : 'V', hex, d->name);
    }
    bool ok = commit(s, f);
    store_close(s);
    return ok;
}

bool devices_read(const char *dir, Devices *out) {
    Store s;
    if (!load(&s, dir, out)) return false;
    store_close(&s);
    return true;
}

bool devices_invite(const char *dir, const char *name, bool control, Device *out) {
    Store s;
    Devices a;
    if (!valid_name(name) || !name[strspn(name, " ")] || !load(&s, dir, &a)) return false;
    if (a.count >= DEVICE_LIMIT) { store_close(&s); return false; }
    Device d = {.expires = (uint64_t)time(NULL) + INVITE_SECONDS, .control = control};
    strcpy(d.name, name);
    do plat_random(&d.id, sizeof d.id); while (!d.id || find(&a, d.id));
    plat_random(d.key, sizeof d.key);
    a.items[a.count++] = d;
    if (!save(&s, &a)) return false;
    *out = d;
    return true;
}

bool devices_revoke(const char *dir, uint64_t id) {
    Store s;
    Devices a;
    if (!load(&s, dir, &a)) return false;
    if (!id) a.legacy_disabled = true;
    else {
        Device *d = find(&a, id);
        if (!d) { store_close(&s); return false; }
        *d = a.items[--a.count];
    }
    return save(&s, &a);
}

bool devices_current(const Devices *a, const Device *d) {
    if (!d->id) return !a->legacy_disabled;
    for (size_t i = 0; i < a->count; i++) {
        const Device *p = &a->items[i];
        if (p->id == d->id) return d->control == p->control && d->expires == p->expires &&
            !memcmp(p->key, d->key, VEIN_KEY) && (!p->expires || p->expires > (uint64_t)time(NULL));
    }
    return false;
}

bool devices_accept(const char *dir, Device *d, const uint8_t *claim) {
    Store s;
    Devices a;
    if (!dir) return !d->id && !claim;
    if (!load(&s, dir, &a)) return false;
    if (!devices_current(&a, d) || (!!claim != !!d->expires)) { store_close(&s); return false; }
    if (!d->id) { store_close(&s); return true; }
    Device *p = find(&a, d->id);
    if (claim) {
        if (!memcmp(claim, (uint8_t[VEIN_KEY]){0}, VEIN_KEY)) {
            store_close(&s);
            return false;
        }
        for (size_t i = 0; i < a.count; i++) if (!memcmp(claim, a.items[i].key, VEIN_KEY)) {
            store_close(&s);
            return false;
        }
        memcpy(p->key, claim, VEIN_KEY);
        p->expires = 0;
    }
    p->last_used = (uint64_t)time(NULL);
    *d = *p;
    return save(&s, &a);
}

int devices_command(const char *dir, const char *cmd, const char *arg, bool control) {
    if (!strcmp(cmd, "invite")) {
        Device d;
        if (!devices_invite(dir, arg, control, &d)) {
            fprintf(stderr, "Could not issue invitation. Check the private directory, label (1–63 bytes) and 32-device limit.\n");
            return 1;
        }
        char hex[65];
        devices_hex(hex, d.key);
        puts(hex);
        return 0;
    }
    if (!strcmp(cmd, "devices")) {
        Devices a;
        if (!devices_read(dir, &a)) return 1;
        puts("ID                ACCESS   LAST USED          DEVICE");
        if (!a.legacy_disabled) puts("legacy            control  —                  Shared key");
        for (size_t i = 0; i < a.count; i++) {
            Device *d = &a.items[i];
            time_t at = (time_t)d->last_used;
            char when[32] = "pending (5 min)";
            if (at) strftime(when, sizeof when, "%Y-%m-%d %H:%M", localtime(&at));
            printf("%016" PRIx64 "  %-7s  %-17s  %s\n", d->id, d->control ? "control" : "view", when, d->name);
        }
        return 0;
    }
    if (!strcmp(cmd, "revoke") && arg) {
        uint64_t id = 0;
        if (strcmp(arg, "legacy") && (strlen(arg) != 16 || strspn(arg, "0123456789abcdef") != 16 ||
                                     !(id = strtoull(arg, NULL, 16)))) return 2;
        if (!devices_revoke(dir, id)) { fputs("No such device, or device list unavailable.\n", stderr); return 1; }
        puts("Access revoked.");
        return 0;
    }
    return 2;
}
