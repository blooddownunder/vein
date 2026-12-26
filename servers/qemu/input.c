#include "input.h"
#include <linux/input.h>
#include <linux/virtio_input.h>
#include <string.h>
#include <sys/eventfd.h>

static void bit(struct virtio_input_config *c, unsigned n) {
    c->u.bitmap[n / 8] |= (uint8_t)(1u << (n % 8));
    if (c->size < n / 8 + 1) c->size = (uint8_t)(n / 8 + 1);
}

static bool key_ok(int kind, unsigned code) {
    return kind == DEV_KEYBOARD ? code >= 1 && code <= 248 : code >= BTN_LEFT && code <= BTN_EXTRA;
}

static bool event_ok(int kind, const WireEvent *e) {
    switch (e->type) {
    case EV_SYN: return e->code == SYN_REPORT;
    case EV_KEY: return key_ok(kind, e->code) && (e->value == 0 || e->value == 1);
    case EV_ABS: return kind == DEV_TABLET && e->code <= ABS_Y && e->value >= 0 && e->value <= 32767;
    case EV_REL:
        return kind == DEV_TABLET && (e->code == REL_WHEEL || e->code == REL_HWHEEL || e->code == REL_WHEEL_HI_RES || e->code == REL_HWHEEL_HI_RES);
    }
    return false;
}

static void get_config(VuDev *vu, uint8_t *buf, uint32_t offset, uint32_t size) {
    InputDev *d = (InputDev *)vu;
    struct virtio_input_config c = {.select = d->select, .subsel = d->subsel};
    const char *name = d->kind == DEV_KEYBOARD ? "Vein Keyboard" : "Vein Tablet";
    switch (d->select) {
    case VIRTIO_INPUT_CFG_ID_NAME:
        c.size = (uint8_t)strlen(name);
        memcpy(c.u.string, name, c.size);
        break;
    case VIRTIO_INPUT_CFG_ID_DEVIDS:
        c.size = sizeof c.u.ids;
        c.u.ids = (struct virtio_input_devids){BUS_VIRTUAL, 0x7665, (uint16_t)(d->kind + 1), 1};
        break;
    case VIRTIO_INPUT_CFG_EV_BITS:
        if (d->subsel == EV_KEY) {
            for (unsigned k = 0; k < KEY_MAX; k++)
                if (key_ok(d->kind, k)) bit(&c, k);
        } else if (d->subsel == EV_REP && d->kind == DEV_KEYBOARD) {
            c.size = 1;
        } else if (d->subsel == EV_LED && d->kind == DEV_KEYBOARD) {
            bit(&c, LED_NUML), bit(&c, LED_CAPSL), bit(&c, LED_SCROLLL);
        } else if (d->subsel == EV_ABS && d->kind == DEV_TABLET) {
            bit(&c, ABS_X), bit(&c, ABS_Y);
        } else if (d->subsel == EV_REL && d->kind == DEV_TABLET) {
            bit(&c, REL_WHEEL), bit(&c, REL_HWHEEL), bit(&c, REL_WHEEL_HI_RES), bit(&c, REL_HWHEEL_HI_RES);
        }
        break;
    case VIRTIO_INPUT_CFG_ABS_INFO:
        if (d->kind == DEV_TABLET && d->subsel <= ABS_Y) {
            c.size = sizeof c.u.abs;
            c.u.abs.max = 32767;
        }
        break;
    }
    if (offset < sizeof c) memcpy(buf, (uint8_t *)&c + offset, size < sizeof c - offset ? size : sizeof c - offset);
}

static void set_config(VuDev *vu, const uint8_t *buf, uint32_t offset, uint32_t size) {
    InputDev *d = (InputDev *)vu;
    for (uint32_t i = 0; i < size; i++) {
        if (offset + i == 0) d->select = buf[i];
        if (offset + i == 1) d->subsel = buf[i];
    }
}

void input_init(InputDev *d, int sock, int kind) {
    memset(d, 0, sizeof *d);
    vu_init(&d->vu, sock);
    d->vu.get_config = get_config;
    d->vu.set_config = set_config;
    d->kind = kind;
}

static void flush(InputDev *d) {
    static __thread VuElem e;
    bool any = false;
    while (d->wait_head != d->wait_tail && vu_pop(&d->vu, 0, &e)) {
        const WireEvent *w = &d->wait[d->wait_head % 1024];
        struct virtio_input_event v = {w->type, w->code, (uint32_t)w->value};
        vu_push(&d->vu, 0, e.head, (uint32_t)iov_put(e.in, e.in_n, &v, sizeof v));
        d->wait_head++;
        any = true;
    }
    if (any) vu_notify(&d->vu, 0);
}

static void add(InputDev *d, const WireEvent *e) {
    if (d->wait_tail - d->wait_head == 1024) d->wait_head++;
    d->wait[d->wait_tail++ % 1024] = *e;
    if (e->type == EV_KEY) {
        if (e->value) d->held[e->code / 8] |= (uint8_t)(1 << (e->code % 8));
        else d->held[e->code / 8] &= (uint8_t)~(1 << (e->code % 8));
    }
}

void input_event(InputDev *d, const WireEvent *e) {
    if (!event_ok(d->kind, e)) return;
    pthread_mutex_lock(&d->vu.lock);
    add(d, e);
    if (e->type == EV_SYN) flush(d);
    pthread_mutex_unlock(&d->vu.lock);
}

void input_release_all(InputDev *d) {
    pthread_mutex_lock(&d->vu.lock);
    for (unsigned k = 0; k < sizeof d->held * 8; k++)
        if (d->held[k / 8] & (1 << (k % 8))) add(d, &(WireEvent){(uint16_t)d->kind, EV_KEY, (uint16_t)k, 0, 0});
    add(d, &(WireEvent){(uint16_t)d->kind, EV_SYN, SYN_REPORT, 0, 0});
    flush(d);
    pthread_mutex_unlock(&d->vu.lock);
}

void input_kick(InputDev *d, int queue) {
    static __thread VuElem e;
    pthread_mutex_lock(&d->vu.lock);
    if (queue == 0) flush(d);
    if (queue == 1) {
        // LED state from the guest. The client keeps its own.
        while (vu_pop(&d->vu, 1, &e)) vu_push(&d->vu, 1, e.head, 0);
        vu_notify(&d->vu, 1);
    }
    pthread_mutex_unlock(&d->vu.lock);
}
