#include "seal.h"
#include <fcntl.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool key_load(const char *path, uint8_t key[VEIN_KEY]) {
    char hex[VEIN_KEY * 2 + 1] = {0};
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) == 0 && (st.st_mode & 0007)) {
        fprintf(stderr, "vein: %s is open to other users; run chmod 600\n", path);
        close(fd);
        return false;
    }
    ssize_t n = read(fd, hex, VEIN_KEY * 2);
    close(fd);
    if (n != VEIN_KEY * 2) return false;
    for (int i = 0; i < VEIN_KEY; i++) {
        unsigned v;
        char two[3] = {hex[i * 2], hex[i * 2 + 1], 0};
        if (strspn(two, "0123456789abcdefABCDEF") != 2 || sscanf(two, "%x", &v) != 1) return false;
        key[i] = (uint8_t)v;
    }
    return true;
}

bool key_create(const char *path) {
    uint8_t key[VEIN_KEY];
    if (RAND_bytes(key, sizeof key) != 1) return false;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    char hex[VEIN_KEY * 2 + 2];
    for (int i = 0; i < VEIN_KEY; i++) snprintf(hex + i * 2, 3, "%02x", key[i]);
    hex[VEIN_KEY * 2] = '\n';
    bool ok = write(fd, hex, VEIN_KEY * 2 + 1) == VEIN_KEY * 2 + 1;
    return close(fd) == 0 && ok;
}

Eph *eph_new(uint8_t pub[32]) {
    EVP_PKEY *k = EVP_PKEY_Q_keygen(NULL, NULL, "X25519");
    size_t n = 32;
    if (!k || EVP_PKEY_get_raw_public_key(k, pub, &n) != 1) abort();
    return (Eph *)k;
}

void eph_free(Eph *e) { EVP_PKEY_free((EVP_PKEY *)e); }

bool keys_derive(SessionKeys *out, Eph *mine, const uint8_t peer[32], const uint8_t psk[VEIN_KEY],
                 const uint8_t client_pub[32], const uint8_t server_pub[32]) {
    uint8_t ikm[64], salt[64];
    size_t n = 32;
    EVP_PKEY *p = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, peer, 32);
    EVP_PKEY_CTX *c = p ? EVP_PKEY_CTX_new((EVP_PKEY *)mine, NULL) : NULL;
    bool ok = c && EVP_PKEY_derive_init(c) == 1 && EVP_PKEY_derive_set_peer(c, p) == 1 && EVP_PKEY_derive(c, ikm, &n) == 1;
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(p);
    if (!ok) return false;
    memcpy(ikm + 32, psk, 32);
    memcpy(salt, client_pub, 32);
    memcpy(salt + 32, server_pub, 32);
    EVP_KDF *kdf = EVP_KDF_fetch(NULL, "HKDF", NULL);
    EVP_KDF_CTX *k = EVP_KDF_CTX_new(kdf);
    OSSL_PARAM ps[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, "SHA256", 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, ikm, sizeof ikm),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, salt, sizeof salt),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, "vein 1 keys", 11),
        OSSL_PARAM_construct_end(),
    };
    ok = EVP_KDF_derive(k, (uint8_t *)out, sizeof *out, ps) == 1;
    EVP_KDF_CTX_free(k);
    EVP_KDF_free(kdf);
    OPENSSL_cleanse(ikm, sizeof ikm);
    return ok;
}

static void mac(const uint8_t psk[VEIN_KEY], const char *label, const void *a, size_t an, const void *b, size_t bn, uint8_t out[32]) {
    uint8_t m[256];
    size_t n = strlen(label);
    memcpy(m, label, n);
    memcpy(m + n, a, an);
    n += an;
    if (bn) memcpy(m + n, b, bn);
    n += bn;
    unsigned outn = 32;
    HMAC(EVP_sha256(), psk, VEIN_KEY, m, n, out, &outn);
}

void hello_mac(const WireHello *h, const uint8_t psk[VEIN_KEY], uint8_t out[32]) {
    mac(psk, "vein hello", h, offsetof(WireHello, mac), NULL, 0, out);
}

void welcome_mac(const WireWelcome *w, const uint8_t client_pub[32], const uint8_t psk[VEIN_KEY], uint8_t out[32]) {
    mac(psk, "vein welcome", w, offsetof(WireWelcome, mac), client_pub, 32, out);
}

bool mac_equal(const uint8_t a[32], const uint8_t b[32]) { return CRYPTO_memcmp(a, b, 32) == 0; }

void sealer_init(Sealer *s, const uint8_t key[VEIN_KEY], bool encrypt) {
    if (!s->ctx) s->ctx = EVP_CIPHER_CTX_new();
    if (EVP_CipherInit_ex(s->ctx, EVP_aes_256_gcm(), NULL, key, NULL, encrypt) != 1) abort();
}

void sealer_free(Sealer *s) {
    EVP_CIPHER_CTX_free(s->ctx);
    s->ctx = NULL;
}

// Each direction has its own key, so the packet number alone is a unique nonce.
static void nonce(uint8_t iv[12], uint64_t number) {
    memset(iv, 0, 4);
    memcpy(iv + 4, &number, 8);
}

size_t seal(Sealer *s, const WireHead *head, const void *body, size_t len, uint8_t *out) {
    uint8_t iv[12];
    int n;
    nonce(iv, head->number);
    memcpy(out, head, sizeof *head);
    uint8_t *c = out + sizeof *head;
    if (EVP_EncryptInit_ex(s->ctx, NULL, NULL, NULL, iv) != 1 || EVP_EncryptUpdate(s->ctx, NULL, &n, out, sizeof *head) != 1 ||
        EVP_EncryptUpdate(s->ctx, c, &n, body, (int)len) != 1 || EVP_EncryptFinal_ex(s->ctx, c + n, &n) != 1 ||
        EVP_CIPHER_CTX_ctrl(s->ctx, EVP_CTRL_GCM_GET_TAG, VEIN_TAG, c + len) != 1)
        abort();
    return sizeof *head + len + VEIN_TAG;
}

int unseal(Sealer *s, uint8_t *packet, size_t len, uint8_t **body) {
    if (len < sizeof(WireHead) + VEIN_TAG) return -1;
    size_t n = len - sizeof(WireHead) - VEIN_TAG;
    WireHead head;
    memcpy(&head, packet, sizeof head);
    uint8_t iv[12], *c = packet + sizeof head;
    int k;
    nonce(iv, head.number);
    if (EVP_DecryptInit_ex(s->ctx, NULL, NULL, NULL, iv) != 1 || EVP_DecryptUpdate(s->ctx, NULL, &k, packet, sizeof head) != 1 ||
        EVP_DecryptUpdate(s->ctx, c, &k, c, (int)n) != 1 || EVP_CIPHER_CTX_ctrl(s->ctx, EVP_CTRL_GCM_SET_TAG, VEIN_TAG, c + n) != 1 ||
        EVP_DecryptFinal_ex(s->ctx, c + k, &k) != 1)
        return -1;
    *body = c;
    return (int)n;
}
