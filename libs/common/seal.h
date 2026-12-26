// Key agreement and packet sealing: X25519 plus a pre-shared key, then AES-256-GCM.
#pragma once
#include "wire.h"

typedef struct {
    uint8_t c2s[VEIN_KEY];
    uint8_t s2c[VEIN_KEY];
} SessionKeys;

typedef struct {
    void *ctx;
} Sealer;

bool key_load(const char *path, uint8_t key[VEIN_KEY]);
bool key_create(const char *path);

typedef struct Eph Eph; // a key pair for one handshake
Eph *eph_new(uint8_t pub[32]);
void eph_free(Eph *e);
bool keys_derive(SessionKeys *out, Eph *mine, const uint8_t peer[32], const uint8_t psk[VEIN_KEY],
                 const uint8_t client_pub[32], const uint8_t server_pub[32]);

void hello_mac(const WireHello *h, const uint8_t psk[VEIN_KEY], uint8_t mac[32]);
void welcome_mac(const WireWelcome *w, const uint8_t client_pub[32], const uint8_t psk[VEIN_KEY], uint8_t mac[32]);
bool mac_equal(const uint8_t a[32], const uint8_t b[32]);

void sealer_init(Sealer *s, const uint8_t key[VEIN_KEY], bool encrypt);
void sealer_free(Sealer *s);
// Writes head, ciphertext and tag to `out`, which holds sizeof(WireHead) + len + VEIN_TAG bytes.
size_t seal(Sealer *s, const WireHead *head, const void *body, size_t len, uint8_t *out);
// Decrypts in place. Returns the body length, or -1 when the packet is not authentic.
int unseal(Sealer *s, uint8_t *packet, size_t len, uint8_t **body);
