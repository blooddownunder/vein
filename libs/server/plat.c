// See plat.h.
#define _GNU_SOURCE
#include "plat.h"
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <bcrypt.h>
#include <mstcpip.h>
#include <timeapi.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

uint64_t now_us(void) {
    static LARGE_INTEGER hz;
    LARGE_INTEGER t;
    if (!hz.QuadPart) QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&t);
    uint64_t f = (uint64_t)hz.QuadPart, c = (uint64_t)t.QuadPart;
    return c / f * 1000000 + c % f * 1000000 / f;
}

void plat_wait(pthread_cond_t *c, pthread_mutex_t *m, uint64_t until) {
    if (until == UINT64_MAX) {
        SleepConditionVariableSRW(c, m, INFINITE, 0);
        return;
    }
    uint64_t now = now_us(), ms = until > now ? (until - now + 999) / 1000 : 0;
    SleepConditionVariableSRW(c, m, ms < 1000000 ? (DWORD)ms : 1000000, 0);
}

void plat_nap(uint32_t us) {
    static _Thread_local HANDLE timer;
    if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due = {.QuadPart = -(LONGLONG)us * 10};
    if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
    else Sleep((us + 999) / 1000);
}

void plat_exact(void) {
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
}

void plat_random(void *to, size_t n) {
    if (BCryptGenRandom(NULL, to, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) abort();
}

int plat_cpus(void) { return (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS); }

#else
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#else
#include <pthread/qos.h>
#endif

uint64_t now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

void plat_wait(pthread_cond_t *c, pthread_mutex_t *m, uint64_t until) {
    if (until == UINT64_MAX) {
        pthread_cond_wait(c, m);
        return;
    }
#ifdef __linux__
    struct timespec t = {(time_t)(until / 1000000), (long)(until % 1000000) * 1000};
    pthread_cond_clockwait(c, m, CLOCK_MONOTONIC, &t);
#else
    uint64_t now = now_us(), us = until > now ? until - now : 0;
    struct timespec t = {(time_t)(us / 1000000), (long)(us % 1000000) * 1000};
    pthread_cond_timedwait_relative_np(c, m, &t);
#endif
}

void plat_nap(uint32_t us) {
    struct timespec t = {us / 1000000, (long)(us % 1000000) * 1000};
    nanosleep(&t, NULL);
}

void plat_exact(void) {
#ifdef __linux__
    prctl(PR_SET_TIMERSLACK, 1);
#else
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
}

void plat_random(void *to, size_t n) {
#ifdef __linux__
    FILE *u = fopen("/dev/urandom", "r");
    if (!u || fread(to, n, 1, u) != 1) abort();
    fclose(u);
#else
    arc4random_buf(to, n);
#endif
}

int plat_cpus(void) { return (int)sysconf(_SC_NPROCESSORS_ONLN); }
#endif

#ifdef _WIN32
#define sockopt(s, l, n, v) setsockopt(s, l, n, (const char *)&(v), sizeof(v))
#define NONE INVALID_SOCKET
#define drop closesocket
#else
#define sockopt(s, l, n, v) setsockopt(s, l, n, &(v), sizeof(v))
#define NONE (-1)
#define drop close
#endif

bool plat_udp(Sock *out, const char *host, int port, char *why, size_t why_len) {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    timeBeginPeriod(1);
#endif
    struct sockaddr_in6 a = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port)};
    struct sockaddr_in b = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    bool v4 = host && inet_pton(AF_INET, host, &b.sin_addr) == 1;
    if (host && !v4 && inet_pton(AF_INET6, host, &a.sin6_addr) != 1) {
        snprintf(why, why_len, "bad address %s", host);
        return false;
    }
    Sock s = v4 ? NONE : socket(AF_INET6, SOCK_DGRAM, 0);
    if (s == NONE && (v4 || !host)) {
        // Only the default all-address listener can fall back from IPv6.
        v4 = true;
        s = socket(AF_INET, SOCK_DGRAM, 0);
    }
    if (s == NONE) {
        snprintf(why, why_len, "cannot open a socket");
        return false;
    }
    int off = 0, tos = 0xb8;
    if (!v4) {
        sockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, off);
#ifdef IPV6_TCLASS
        sockopt(s, IPPROTO_IPV6, IPV6_TCLASS, tos);
#endif
    }
    sockopt(s, IPPROTO_IP, IP_TOS, tos);
#ifdef __linux__
    fcntl(s, F_SETFD, FD_CLOEXEC);
    int big = 8 << 20;
    if (sockopt(s, SOL_SOCKET, SO_SNDBUFFORCE, big)) sockopt(s, SOL_SOCKET, SO_SNDBUF, big);
    if (sockopt(s, SOL_SOCKET, SO_RCVBUFFORCE, big)) sockopt(s, SOL_SOCKET, SO_RCVBUF, big);
#else
    // macOS refuses a size over its limit instead of using the limit.
    for (int big = 8 << 20; big >= 1 << 18 && sockopt(s, SOL_SOCKET, SO_SNDBUF, big); big /= 2) {}
    for (int big = 8 << 20; big >= 1 << 18 && sockopt(s, SOL_SOCKET, SO_RCVBUF, big); big /= 2) {}
#endif
#ifdef _WIN32
    // Without this, one client that went away makes the next receive fail.
    BOOL no = FALSE;
    DWORD got;
    WSAIoctl(s, SIO_UDP_CONNRESET, &no, sizeof no, NULL, 0, &got, NULL, NULL);
#endif
    if (v4 ? bind(s, (struct sockaddr *)&b, sizeof b) : bind(s, (struct sockaddr *)&a, sizeof a)) {
#ifdef _WIN32
        int e = WSAGetLastError();
        if (e == WSAEADDRINUSE) snprintf(why, why_len, "another program uses UDP %d", port);
        else snprintf(why, why_len, "cannot listen on UDP %d: error %d", port, e);
#else
        if (errno == EADDRINUSE) snprintf(why, why_len, "another program uses UDP %d", port);
        else snprintf(why, why_len, "cannot listen on UDP %d: %s", port, strerror(errno));
#endif
        drop(s);
        return false;
    }
    *out = s;
    return true;
}

void plat_send(Sock s, const struct sockaddr_storage *to, socklen_t to_len, const Datagram *d, uint32_t n) {
#ifdef __linux__
    struct mmsghdr m[64];
    struct iovec v[64];
    while (n) {
        uint32_t k = n < 64 ? n : 64;
        for (uint32_t i = 0; i < k; i++) {
            v[i] = (struct iovec){d[i].data, d[i].len};
            m[i] = (struct mmsghdr){.msg_hdr = {.msg_name = (void *)to, .msg_namelen = to_len, .msg_iov = &v[i], .msg_iovlen = 1}};
        }
        for (uint32_t done = 0; done < k;) {
            int r = sendmmsg(s, m + done, k - done, 0);
            if (r > 0) done += (uint32_t)r;
            else if (errno != EINTR) break;
        }
        d += k, n -= k;
    }
#else
    for (uint32_t i = 0; i < n; i++) {
#ifdef _WIN32
        sendto(s, d[i].data, (int)d[i].len, 0, (const struct sockaddr *)to, to_len);
#else
        while (sendto(s, d[i].data, d[i].len, 0, (const struct sockaddr *)to, to_len) < 0 && errno == EINTR) {}
#endif
    }
#endif
}

int plat_recv(Sock s, void *buf, size_t len, struct sockaddr_storage *from, socklen_t *from_len) {
#ifdef _WIN32
    return recvfrom(s, buf, (int)len, 0, (struct sockaddr *)from, from_len);
#else
    return (int)recvfrom(s, buf, len, 0, (struct sockaddr *)from, from_len);
#endif
}
