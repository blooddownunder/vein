#include "snd.h"
#include <linux/virtio_snd.h>
#include <string.h>
#include <time.h>

enum { Q_CONTROL, Q_EVENT, Q_TX, Q_RX };
#define CHUNK (AUDIO_FRAMES * 4) // bytes
#define CHUNK_US 5000
#define HEAD sizeof(struct virtio_snd_pcm_xfer)

static void get_config(VuDev *vu, uint8_t *buf, uint32_t offset, uint32_t size) {
    (void)vu;
    struct virtio_snd_config c = {.jacks = 0, .streams = 1, .chmaps = 1};
    if (offset < sizeof c) memcpy(buf, (uint8_t *)&c + offset, size < sizeof c - offset ? size : sizeof c - offset);
}

static void stopping(VuDev *vu, int queue) {
    SndDev *d = (SndDev *)vu;
    if (queue == Q_TX) d->running = d->have = false;
}

void snd_init(SndDev *d, int sock, void (*sink)(const int16_t *, uint32_t)) {
    memset(d, 0, sizeof *d);
    vu_init(&d->vu, sock);
    d->vu.get_config = get_config;
    d->vu.stopping = stopping;
    d->sink = sink;
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&d->go, &a);
}

void snd_gone(SndDev *d) {
    pthread_mutex_lock(&d->vu.lock);
    d->running = d->have = false;
    pthread_mutex_unlock(&d->vu.lock);
}

// Gives the current buffer back to the guest as played.
static void done(SndDev *d) {
    struct virtio_snd_pcm_status s = {.status = VIRTIO_SND_S_OK};
    vu_push(&d->vu, Q_TX, d->cur.head, (uint32_t)iov_put(d->cur.in, d->cur.in_n, &s, sizeof s));
    d->have = false;
}

static bool take(SndDev *d) {
    if (d->have) return true;
    if (!vu_pop(&d->vu, Q_TX, &d->cur)) return false;
    size_t n = 0;
    for (uint32_t i = 0; i < d->cur.out_n; i++) n += d->cur.out[i].iov_len;
    d->have = true;
    d->at = HEAD, d->size = n > HEAD ? n : HEAD;
    return true;
}

static uint32_t control(SndDev *d, const VuElem *e, void *more, size_t *more_n) {
    union {
        struct virtio_snd_hdr hdr;
        struct virtio_snd_query_info query;
        struct virtio_snd_pcm_set_params params;
    } r = {0};
    size_t n = iov_get(e->out, e->out_n, 0, &r, sizeof r);
    if (n < sizeof r.hdr) return VIRTIO_SND_S_BAD_MSG;
    switch (r.hdr.code) {
    case VIRTIO_SND_R_PCM_INFO: {
        if (n < sizeof r.query || r.query.start_id || r.query.count != 1) return VIRTIO_SND_S_BAD_MSG;
        struct virtio_snd_pcm_info i = {.formats = 1ull << VIRTIO_SND_PCM_FMT_S16, .rates = 1ull << VIRTIO_SND_PCM_RATE_48000,
                                        .direction = VIRTIO_SND_D_OUTPUT, .channels_min = 2, .channels_max = 2};
        memcpy(more, &i, *more_n = sizeof i);
        return VIRTIO_SND_S_OK;
    }
    case VIRTIO_SND_R_CHMAP_INFO: {
        if (n < sizeof r.query || r.query.start_id || r.query.count != 1) return VIRTIO_SND_S_BAD_MSG;
        struct virtio_snd_chmap_info i = {.direction = VIRTIO_SND_D_OUTPUT, .channels = 2, .positions = {VIRTIO_SND_CHMAP_FL, VIRTIO_SND_CHMAP_FR}};
        memcpy(more, &i, *more_n = sizeof i);
        return VIRTIO_SND_S_OK;
    }
    case VIRTIO_SND_R_PCM_SET_PARAMS:
        if (n < sizeof r.params || r.params.hdr.stream_id) return VIRTIO_SND_S_BAD_MSG;
        return r.params.channels == 2 && r.params.format == VIRTIO_SND_PCM_FMT_S16 && r.params.rate == VIRTIO_SND_PCM_RATE_48000 ? VIRTIO_SND_S_OK : VIRTIO_SND_S_NOT_SUPP;
    case VIRTIO_SND_R_PCM_PREPARE: return VIRTIO_SND_S_OK;
    case VIRTIO_SND_R_PCM_START:
        d->running = true;
        pthread_cond_signal(&d->go);
        return VIRTIO_SND_S_OK;
    case VIRTIO_SND_R_PCM_STOP: d->running = false; return VIRTIO_SND_S_OK;
    case VIRTIO_SND_R_PCM_RELEASE:
        // The guest waits for its buffers.
        d->running = false;
        while (take(d)) done(d);
        vu_notify(&d->vu, Q_TX);
        return VIRTIO_SND_S_OK;
    }
    return VIRTIO_SND_S_NOT_SUPP;
}

void snd_kick(SndDev *d, int queue) {
    static VuElem e;
    pthread_mutex_lock(&d->vu.lock);
    if (queue == Q_CONTROL) {
        while (vu_pop(&d->vu, Q_CONTROL, &e)) {
            uint8_t out[128] = {0};
            size_t more = 0;
            struct virtio_snd_hdr h = {control(d, &e, out + sizeof h, &more)};
            memcpy(out, &h, sizeof h);
            vu_push(&d->vu, Q_CONTROL, e.head, (uint32_t)iov_put(e.in, e.in_n, out, sizeof h + more));
        }
        vu_notify(&d->vu, Q_CONTROL);
    } else if (queue == Q_TX) {
        pthread_cond_signal(&d->go);
    }
    pthread_mutex_unlock(&d->vu.lock);
}

// Plays at the pace of the host's clock. That pace is the guest's sound clock.
void *snd_run(void *dev) {
    SndDev *d = dev;
    int16_t pcm[AUDIO_FRAMES * 2];
    uint64_t due = 0;
    bool playing = false;
    pthread_mutex_lock(&d->vu.lock);
    for (;;) {
        if (!d->running || !take(d)) {
            if (playing) {
                playing = false;
                pthread_mutex_unlock(&d->vu.lock);
                d->sink(NULL, AUDIO_END);
                pthread_mutex_lock(&d->vu.lock);
                continue;
            }
            pthread_cond_wait(&d->go, &d->vu.lock);
            continue;
        }
        uint64_t now = now_us();
        if (!playing || now > due + 100000) due = now, playing = true;
        if (now < due) {
            struct timespec ts = {(time_t)(due / 1000000), (long)(due % 1000000) * 1000};
            pthread_mutex_unlock(&d->vu.lock);
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
            pthread_mutex_lock(&d->vu.lock);
            continue;
        }
        // Read as late as possible: a guest may fill a buffer after it hands it over.
        size_t have = 0;
        while (have < CHUNK && take(d)) {
            size_t n = d->size - d->at < CHUNK - have ? d->size - d->at : CHUNK - have;
            n = iov_get(d->cur.out, d->cur.out_n, d->at, (uint8_t *)pcm + have, n);
            have += n, d->at += n;
            if (!n || d->at >= d->size) done(d);
        }
        memset((uint8_t *)pcm + have, 0, CHUNK - have);
        vu_notify(&d->vu, Q_TX);
        due += CHUNK_US;
        pthread_mutex_unlock(&d->vu.lock);
        d->sink(pcm, 0);
        pthread_mutex_lock(&d->vu.lock);
    }
    return NULL;
}
