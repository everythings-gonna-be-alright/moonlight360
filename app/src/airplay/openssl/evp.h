/* The digests (MD5, SHA-1) and AES-128-ECB decryption UxPlay's FairPlay code asks of OpenSSL's EVP, on Mbed TLS
 * (crypto.h beside this). Only what fairplay_v2.c calls, with OpenSSL's return values: 1 for success. */
#pragma once
#include <stdlib.h>
#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#include "crypto.h"

typedef mbedtls_md_type_t EVP_MD;
static const EVP_MD evp_md5_type = MBEDTLS_MD_MD5, evp_sha1_type = MBEDTLS_MD_SHA1;
static inline const EVP_MD *EVP_md5(void) { return &evp_md5_type; }
static inline const EVP_MD *EVP_sha1(void) { return &evp_sha1_type; }

typedef struct { mbedtls_md_context_t md; int started; } EVP_MD_CTX;

static inline EVP_MD_CTX *EVP_MD_CTX_new(void)
{
    EVP_MD_CTX *c = (EVP_MD_CTX *)calloc(1, sizeof *c);
    if (c)
        mbedtls_md_init(&c->md);
    return c;
}

static inline void EVP_MD_CTX_free(EVP_MD_CTX *c)
{
    if (c) {
        mbedtls_md_free(&c->md);
        free(c);
    }
}

static inline int EVP_DigestInit_ex(EVP_MD_CTX *c, const EVP_MD *type, void *engine)
{
    (void)engine;
    mbedtls_md_free(&c->md);
    mbedtls_md_init(&c->md);
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(*type);
    c->started = info && mbedtls_md_setup(&c->md, info, 0) == 0 && mbedtls_md_starts(&c->md) == 0;
    return c->started;
}

static inline int EVP_DigestUpdate(EVP_MD_CTX *c, const void *data, size_t n)
{
    return c->started && mbedtls_md_update(&c->md, (const unsigned char *)data, n) == 0;
}

static inline int EVP_DigestFinal_ex(EVP_MD_CTX *c, unsigned char *out, unsigned int *length)
{
    if (!c->started || mbedtls_md_finish(&c->md, out) != 0)
        return 0;
    if (length)
        *length = mbedtls_md_get_size(mbedtls_md_info_from_ctx(&c->md));
    return 1;
}

/* AES-128-ECB, decryption, whole blocks, no padding. */
typedef int EVP_CIPHER;
static const EVP_CIPHER evp_aes_128_ecb_type = 1;
static inline const EVP_CIPHER *EVP_aes_128_ecb(void) { return &evp_aes_128_ecb_type; }

typedef struct { mbedtls_aes_context aes; } EVP_CIPHER_CTX;

static inline EVP_CIPHER_CTX *EVP_CIPHER_CTX_new(void)
{
    EVP_CIPHER_CTX *c = (EVP_CIPHER_CTX *)calloc(1, sizeof *c);
    if (c)
        mbedtls_aes_init(&c->aes);
    return c;
}

static inline void EVP_CIPHER_CTX_free(EVP_CIPHER_CTX *c)
{
    if (c) {
        mbedtls_aes_free(&c->aes);
        free(c);
    }
}

static inline int EVP_DecryptInit_ex(EVP_CIPHER_CTX *c, const EVP_CIPHER *type, void *engine,
                                     const unsigned char *key, const unsigned char *iv)
{
    (void)type; (void)engine; (void)iv;
    return mbedtls_aes_setkey_dec(&c->aes, key, 128) == 0;
}

static inline int EVP_CIPHER_CTX_set_padding(EVP_CIPHER_CTX *c, int pad)
{
    (void)c;
    return pad == 0;
}

static inline int EVP_DecryptUpdate(EVP_CIPHER_CTX *c, unsigned char *out, int *written, const unsigned char *in,
                                    int n)
{
    if (n % 16)
        return 0;
    for (int i = 0; i < n; i += 16)
        if (mbedtls_aes_crypt_ecb(&c->aes, MBEDTLS_AES_DECRYPT, in + i, out + i) != 0)
            return 0;
    *written = n;
    return 1;
}

static inline int EVP_DecryptFinal_ex(EVP_CIPHER_CTX *c, unsigned char *out, int *written)
{
    (void)c; (void)out;
    *written = 0;
    return 1;
}
