// crypt.h on OpenSSL, for the test client on Linux.
#include "crypt.h"
#include "seal.h"
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <stdlib.h>
#include <string.h>

void vc_keypair(uint8_t *secret, uint8_t *pub) {
    EVP_PKEY *k = EVP_PKEY_Q_keygen(NULL, NULL, "X25519");
    size_t n = 32, m = 32;
    if (!k || EVP_PKEY_get_raw_private_key(k, secret, &n) != 1 || EVP_PKEY_get_raw_public_key(k, pub, &m) != 1) abort();
    EVP_PKEY_free(k);
}
bool vc_derive(const uint8_t *secret, const uint8_t *peer, const uint8_t *psk, const uint8_t *client_pub, const uint8_t *server_pub, uint8_t *out64) {
    EVP_PKEY *k = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, secret, 32);
    bool ok = keys_derive((SessionKeys *)out64, (Eph *)k, peer, psk, client_pub, server_pub);
    EVP_PKEY_free(k);
    return ok;
}
void vc_hmac(const uint8_t *key, const uint8_t *msg, size_t len, uint8_t *out32) {
    unsigned n = 32;
    HMAC(EVP_sha256(), key, 32, msg, len, out32, &n);
}
bool vc_equal(const uint8_t *a, const uint8_t *b, size_t len) { return !CRYPTO_memcmp(a, b, len); }
void *vc_key_new(const uint8_t *key32) {
    uint8_t *k = malloc(32);
    if (!k) abort();
    return memcpy(k, key32, 32);
}
void vc_key_free(void *key) { free(key); }
static bool gcm(const uint8_t *key, const uint8_t *iv, const uint8_t *aad, size_t an, uint8_t *d, size_t len, uint8_t *tag, bool enc) {
    static __thread EVP_CIPHER_CTX *c;
    int n;
    if (!c) c = EVP_CIPHER_CTX_new();
    return EVP_CipherInit_ex(c, EVP_aes_256_gcm(), NULL, key, iv, enc) == 1 && EVP_CipherUpdate(c, NULL, &n, aad, (int)an) == 1 &&
           EVP_CipherUpdate(c, d, &n, d, (int)len) == 1 && (enc || EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, 16, tag) == 1) &&
           EVP_CipherFinal_ex(c, d + n, &n) == 1 && (!enc || EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, 16, tag) == 1);
}
bool vc_seal(const void *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len, uint8_t *tag) { return gcm(key, nonce, aad, aad_len, data, len, tag, true); }
bool vc_open(const void *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len, const uint8_t *tag) { return gcm(key, nonce, aad, aad_len, data, len, (uint8_t *)tag, false); }
