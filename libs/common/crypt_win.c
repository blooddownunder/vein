// crypt.h on Windows' CNG.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <stdlib.h>
#include <string.h>
#include "crypt.h"

// Some MinGW header sets omit these Windows 10 CNG identifiers.
#ifndef BCRYPT_ECDH_ALGORITHM
#define BCRYPT_ECDH_ALGORITHM L"ECDH"
#endif
#ifndef BCRYPT_ECC_CURVE_NAME
#define BCRYPT_ECC_CURVE_NAME L"ECCCurveName"
#endif
#ifndef BCRYPT_ECC_CURVE_25519
#define BCRYPT_ECC_CURVE_25519 L"curve25519"
#endif

static BCRYPT_ALG_HANDLE x25519, aes, hmac;
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;

static void need(NTSTATUS s) {
    if (s < 0) abort();
}

static BOOL CALLBACK setup(PINIT_ONCE o, PVOID a, PVOID *c) {
    (void)o, (void)a, (void)c;
    need(BCryptOpenAlgorithmProvider(&x25519, BCRYPT_ECDH_ALGORITHM, NULL, 0));
    need(BCryptSetProperty(x25519, BCRYPT_ECC_CURVE_NAME, (PUCHAR)BCRYPT_ECC_CURVE_25519, sizeof BCRYPT_ECC_CURVE_25519, 0));
    need(BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, NULL, 0));
    need(BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof BCRYPT_CHAIN_MODE_GCM, 0));
    need(BCryptOpenAlgorithmProvider(&hmac, BCRYPT_SHA256_ALGORITHM, NULL, BCRYPT_ALG_HANDLE_HMAC_FLAG));
    return TRUE;
}

static void ready(void) { InitOnceExecuteOnce(&once, setup, NULL, NULL); }

// A key as CNG stores it. A public key stops before `d`.
typedef struct {
    BCRYPT_ECCKEY_BLOB head;
    uint8_t x[32], y[32], d[32];
} Blob;

void vc_keypair(uint8_t *secret, uint8_t *pub) {
    ready();
    BCRYPT_KEY_HANDLE k;
    Blob b;
    ULONG n;
    need(BCryptGenerateKeyPair(x25519, &k, 255, 0));
    need(BCryptFinalizeKeyPair(k, 0));
    need(BCryptExportKey(k, NULL, BCRYPT_ECCPRIVATE_BLOB, (PUCHAR)&b, sizeof b, &n, 0));
    BCryptDestroyKey(k);
    if (b.head.cbKey != 32) abort();
    memcpy(pub, b.x, 32);
    // CNG wants the public half too when it takes a key back, but any value works.
    memcpy(secret, b.d, 32);
    SecureZeroMemory(&b, sizeof b);
}

void vc_hmac(const uint8_t *key, const uint8_t *msg, size_t len, uint8_t *out32) {
    ready();
    need(BCryptHash(hmac, (PUCHAR)key, 32, (PUCHAR)msg, (ULONG)len, out32, 32));
}

bool vc_derive(const uint8_t *secret, const uint8_t *peer, const uint8_t *psk, const uint8_t *client_pub, const uint8_t *server_pub, uint8_t *out64) {
    ready();
    Blob mine = {{BCRYPT_ECDH_PRIVATE_GENERIC_MAGIC, 32}, {0}, {0}, {0}}, theirs = {{BCRYPT_ECDH_PUBLIC_GENERIC_MAGIC, 32}, {0}, {0}, {0}};
    memcpy(mine.d, secret, 32);
    memcpy(theirs.x, peer, 32);
    BCRYPT_KEY_HANDLE a = NULL, b = NULL;
    BCRYPT_SECRET_HANDLE s = NULL;
    uint8_t raw[32], ikm[64], salt[64], prk[32], any = 0;
    ULONG n = 0;
    bool ok = BCryptImportKeyPair(x25519, NULL, BCRYPT_ECCPRIVATE_BLOB, &a, (PUCHAR)&mine, sizeof mine, BCRYPT_NO_KEY_VALIDATION) >= 0 &&
              BCryptImportKeyPair(x25519, NULL, BCRYPT_ECCPUBLIC_BLOB, &b, (PUCHAR)&theirs, offsetof(Blob, d), 0) >= 0 &&
              BCryptSecretAgreement(a, b, &s, 0) >= 0 && BCryptDeriveKey(s, BCRYPT_KDF_RAW_SECRET, NULL, raw, 32, &n, 0) >= 0 && n == 32;
    if (s) BCryptDestroySecret(s);
    if (b) BCryptDestroyKey(b);
    if (a) BCryptDestroyKey(a);
    SecureZeroMemory(&mine, sizeof mine);
    // CNG gives the number with its last byte first.
    for (int i = 0; i < 32; i++) ikm[i] = raw[31 - i], any |= raw[i];
    if (!ok || !any) return false;
    // HKDF-SHA256.
    memcpy(ikm + 32, psk, 32);
    memcpy(salt, client_pub, 32);
    memcpy(salt + 32, server_pub, 32);
    need(BCryptHash(hmac, salt, 64, ikm, 64, prk, 32));
    uint8_t m[32 + 11 + 1];
    memcpy(m, "vein 1 keys", 11), m[11] = 1;
    vc_hmac(prk, m, 12, out64);
    memcpy(m, out64, 32), memcpy(m + 32, "vein 1 keys", 11), m[43] = 2;
    vc_hmac(prk, m, 44, out64 + 32);
    SecureZeroMemory(ikm, sizeof ikm), SecureZeroMemory(raw, sizeof raw), SecureZeroMemory(prk, sizeof prk);
    return true;
}

bool vc_equal(const uint8_t *a, const uint8_t *b, size_t len) {
    uint8_t d = 0;
    for (size_t i = 0; i < len; i++) d |= a[i] ^ b[i];
    return !d;
}

void *vc_key_new(const uint8_t *key32) {
    ready();
    BCRYPT_KEY_HANDLE k;
    need(BCryptGenerateSymmetricKey(aes, &k, NULL, 0, (PUCHAR)key32, 32, 0));
    return k;
}

void vc_key_free(void *key) { BCryptDestroyKey(key); }

static BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info(const uint8_t *nonce, const uint8_t *aad, size_t aad_len, const uint8_t *tag) {
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO i;
    BCRYPT_INIT_AUTH_MODE_INFO(i);
    i.pbNonce = (PUCHAR)nonce, i.cbNonce = 12;
    i.pbAuthData = (PUCHAR)aad, i.cbAuthData = (ULONG)aad_len;
    i.pbTag = (PUCHAR)tag, i.cbTag = 16;
    return i;
}

bool vc_seal(const void *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len, uint8_t *tag) {
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO i = info(nonce, aad, aad_len, tag);
    ULONG n;
    return BCryptEncrypt((BCRYPT_KEY_HANDLE)key, data, (ULONG)len, &i, NULL, 0, data, (ULONG)len, &n, 0) >= 0;
}

bool vc_open(const void *key, const uint8_t *nonce, const uint8_t *aad, size_t aad_len, uint8_t *data, size_t len, const uint8_t *tag) {
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO i = info(nonce, aad, aad_len, tag);
    ULONG n;
    return BCryptDecrypt((BCRYPT_KEY_HANDLE)key, data, (ULONG)len, &i, NULL, 0, data, (ULONG)len, &n, 0) >= 0;
}
