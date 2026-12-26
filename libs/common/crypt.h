// The encryption that comes with the system: CryptoKit in libs/client/Crypto.swift, CNG in crypt_win.c.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void vc_keypair(uint8_t *secret, uint8_t *pub);
bool vc_derive(const uint8_t *secret, const uint8_t *peer, const uint8_t *psk, const uint8_t *client_pub, const uint8_t *server_pub, uint8_t *out64);
void vc_hmac(const uint8_t *key, const uint8_t *msg, size_t len, uint8_t *out32);
bool vc_equal(const uint8_t *a, const uint8_t *b, size_t len);
void *vc_key_new(const uint8_t *key32);
void vc_key_free(void *key);
// These work in place, with a 16-byte tag.
bool vc_seal(const void *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len, uint8_t *tag);
bool vc_open(const void *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len, const uint8_t *tag);
