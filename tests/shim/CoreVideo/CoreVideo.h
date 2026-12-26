// Just enough to build the apps' client code on Linux, without video.
#pragma once
#include <pthread.h>
typedef void *CVPixelBufferRef;
#define CVPixelBufferRetain(p) (p)
#define CVPixelBufferRelease(p) ((void)(p))
#define CFRetain(p) (p)
#define CFRelease(p) ((void)(p))
#define QOS_CLASS_USER_INTERACTIVE 0
#define pthread_set_qos_class_self_np(a, b) ((void)0)
#define pthread_setname_np(n) ((void)0)
#include <stdint.h>
#include <string.h>
#include <time.h>
#define CLOCK_UPTIME_RAW CLOCK_MONOTONIC
static inline uint64_t clock_gettime_nsec_np(clockid_t c) { struct timespec t; clock_gettime(c, &t); return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec; }
#define SO_NOSIGPIPE SO_KEEPALIVE
#define memset_s(p, n, v, m) memset(p, v, m)
