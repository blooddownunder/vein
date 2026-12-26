// What Linux, macOS and Windows do differently: threads, naps, random bytes, and sending many packets at once.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <process.h>
#include <stdlib.h>
typedef SOCKET Sock;
typedef SRWLOCK pthread_mutex_t;
typedef CONDITION_VARIABLE pthread_cond_t;
typedef HANDLE pthread_t;
static inline void pthread_mutex_init(pthread_mutex_t *m, void *a) { (void)a; InitializeSRWLock(m); }
static inline void pthread_mutex_lock(pthread_mutex_t *m) { AcquireSRWLockExclusive(m); }
static inline void pthread_mutex_unlock(pthread_mutex_t *m) { ReleaseSRWLockExclusive(m); }
static inline void pthread_cond_init(pthread_cond_t *c, void *a) { (void)a; InitializeConditionVariable(c); }
static inline void pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { SleepConditionVariableSRW(c, m, INFINITE, 0); }
static inline void pthread_cond_signal(pthread_cond_t *c) { WakeConditionVariable(c); }
static inline void pthread_cond_broadcast(pthread_cond_t *c) { WakeAllConditionVariable(c); }
typedef struct { void *(*run)(void *); void *arg; } PlatStart;
static unsigned __stdcall plat_start(void *p) {
    PlatStart s = *(PlatStart *)p;
    free(p);
    s.run(s.arg);
    return 0;
}
static inline int pthread_create(pthread_t *t, void *a, void *(*run)(void *), void *arg) {
    (void)a;
    PlatStart *s = malloc(sizeof *s);
    if (!s) return -1;
    *s = (PlatStart){run, arg};
    *t = (HANDLE)_beginthreadex(NULL, 0, plat_start, s, 0, NULL);
    return *t ? 0 : -1;
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
typedef int Sock;
#endif

uint64_t now_us(void);
// Waits for a signal, but not past `until` on the clock of now_us().
void plat_wait(pthread_cond_t *c, pthread_mutex_t *m, uint64_t until);
// Sleeps for a moment much shorter than the system's usual tick.
void plat_nap(uint32_t us);
// Asks for exact wake-ups on the calling thread.
void plat_exact(void);
void plat_random(void *to, size_t n);
int plat_cpus(void);

typedef struct { void *data; size_t len; } Datagram;
// Opens a UDP socket that takes IPv6 and IPv4, or only `host`. Returns false with a reason in `why`.
bool plat_udp(Sock *s, const char *host, int port, char *why, size_t why_len);
void plat_send(Sock s, const struct sockaddr_storage *to, socklen_t to_len, const Datagram *d, uint32_t n);
// Waits for one packet. Returns its size, or less than 0.
int plat_recv(Sock s, void *buf, size_t len, struct sockaddr_storage *from, socklen_t *from_len);
