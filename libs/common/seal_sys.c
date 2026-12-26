// seal.h on the system's own encryption. The scheme is that of seal.c, which uses OpenSSL.
#include "crypt.h"
#include "seal.h"
#include <stdlib.h>
#include <string.h>

struct Eph { uint8_t secret[32]; };

Eph *eph_new(uint8_t pub[32]) {
    Eph *e = malloc(sizeof *e);
    if (!e) abort();
    vc_keypair(e->secret, pub);
    return e;
}

void eph_free(Eph *e) {
    volatile uint8_t *p = e ? e->secret : NULL;
    for (int i = 0; p && i < 32; i++) p[i] = 0;
    free(e);
}

bool keys_derive(SessionKeys *out, Eph *mine, const uint8_t peer[32], const uint8_t psk[VEIN_KEY],
                 const uint8_t client_pub[32], const uint8_t server_pub[32]) {
    return vc_derive(mine->secret, peer, psk, client_pub, server_pub, (uint8_t *)out);
}

static void mac(const uint8_t psk[VEIN_KEY], const char *label, const void *a, size_t an, const void *b, size_t bn, uint8_t out[32]) {
    uint8_t m[256];
    size_t n = strlen(label);
    memcpy(m, label, n);
    memcpy(m + n, a, an);
    n += an;
    if (bn) memcpy(m + n, b, bn);
    vc_hmac(psk, m, n + bn, out);
}

void hello_mac(const WireHello *h, const uint8_t psk[VEIN_KEY], uint8_t out[32]) {
    mac(psk, "vein hello", h, offsetof(WireHello, mac), NULL, 0, out);
}

void welcome_mac(const WireWelcome *w, const uint8_t client_pub[32], const uint8_t psk[VEIN_KEY], uint8_t out[32]) {
    mac(psk, "vein welcome", w, offsetof(WireWelcome, mac), client_pub, 32, out);
}

bool mac_equal(const uint8_t a[32], const uint8_t b[32]) { return vc_equal(a, b, 32); }

void sealer_init(Sealer *s, const uint8_t key[VEIN_KEY], bool encrypt) {
    (void)encrypt;
    sealer_free(s);
    s->ctx = vc_key_new(key);
}

void sealer_free(Sealer *s) {
    if (s->ctx) vc_key_free(s->ctx);
    s->ctx = NULL;
}

// Each direction has its own key, so the packet number alone is a unique nonce.
static void nonce(uint8_t iv[12], uint64_t number) {
    memset(iv, 0, 4);
    memcpy(iv + 4, &number, 8);
}

size_t seal(Sealer *s, const WireHead *head, const void *body, size_t len, uint8_t *out) {
    uint8_t iv[12], *c = out + sizeof *head;
    nonce(iv, head->number);
    memcpy(out, head, sizeof *head);
    if (len) memmove(c, body, len);
    if (!vc_seal(s->ctx, iv, out, sizeof *head, c, len, c + len)) abort();
    return sizeof *head + len + VEIN_TAG;
}

int unseal(Sealer *s, uint8_t *packet, size_t len, uint8_t **body) {
    if (len < sizeof(WireHead) + VEIN_TAG) return -1;
    size_t n = len - sizeof(WireHead) - VEIN_TAG;
    WireHead head;
    memcpy(&head, packet, sizeof head);
    uint8_t iv[12], *c = packet + sizeof head;
    nonce(iv, head.number);
    if (!vc_open(s->ctx, iv, packet, sizeof head, c, n, c + n)) return -1;
    *body = c;
    return (int)n;
}
