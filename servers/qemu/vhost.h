// Minimal vhost-user back end: split virtqueues over shared guest memory.
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/uio.h>

#define VU_QUEUES 4 // the most a device has
#define VU_REGIONS 32
#define VU_IOV 1024

typedef struct {
    uint64_t gpa, size, qva, offset;
    uint8_t *map;
    size_t map_len;
    int fd;
} VuRegion;

typedef struct {
    uint32_t num;
    uint16_t last_avail, used, signalled;
    void *desc, *avail, *used_ring;
    int kick, call;
    bool enabled;
} VuQueue;

typedef struct {
    uint16_t head;
    uint32_t out_n, in_n;
    struct iovec out[VU_IOV], in[VU_IOV];
} VuElem;

typedef struct VuDev VuDev;
struct VuDev {
    int sock, aux;
    uint64_t device_features;
    bool event_idx;
    bool fresh; // the first queue started from nothing: the guest reset the device. The owner clears it
    VuRegion regions[VU_REGIONS];
    int region_n;
    VuQueue q[VU_QUEUES];
    pthread_mutex_t lock;
    void (*get_config)(VuDev *d, uint8_t *buf, uint32_t offset, uint32_t size);
    void (*set_config)(VuDev *d, const uint8_t *buf, uint32_t offset, uint32_t size);
    void (*stopping)(VuDev *d, int queue);
};

void vu_init(VuDev *d, int sock);
// Handles one request. Returns false when the front end is gone.
bool vu_serve(VuDev *d);

// Queue calls need d->lock.
bool vu_ready(VuDev *d, int q);
bool vu_pop(VuDev *d, int q, VuElem *e);
void vu_push(VuDev *d, int q, uint16_t head, uint32_t written);
void vu_notify(VuDev *d, int q);

// Translates a guest range that lies in one region. Returns NULL when it does not.
void *vu_guest(VuDev *d, uint64_t gpa, uint64_t len);
VuRegion *vu_region(VuDev *d, uint64_t gpa, uint64_t len);

size_t iov_get(const struct iovec *v, uint32_t n, size_t off, void *buf, size_t len);
size_t iov_put(const struct iovec *v, uint32_t n, const void *buf, size_t len);
