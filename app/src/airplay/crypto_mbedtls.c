/* UxPlay's crypto.h on Mbed TLS (AES, SHA-512, MD5) and Monocypher (X25519, Ed25519), in place of its OpenSSL
 * crypto.c: the console has no OpenSSL, and Mbed TLS 3.6 has no Ed25519. Behaviour follows crypto.c call for call;
 * dev/airplay_test checks both against each other with the same inputs. */
#include "crypto.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <mbedtls/aes.h>
#include <mbedtls/base64.h>
#include <mbedtls/gcm.h>
#include <mbedtls/md5.h>
#include <mbedtls/sha512.h>

#include "monocypher.h"
#include "monocypher-ed25519.h"
#include "utils.h"

#define SALT_PK "UxPlay-Persistent-Not-Secure-Public-Key"

int get_random_bytes(unsigned char *buf, int num)
{
    for (int done = 0; done < num;) {
        const int chunk = num - done > 256 ? 256 : num - done;   /* getentropy's limit */
        if (getentropy(buf + done, (size_t)chunk) != 0)
            return 0;
        done += chunk;
    }
    return 1;   /* RAND_bytes' success */
}

/* ---- AES ---- */

typedef enum { MODE_CTR, MODE_CBC } aes_mode_t;

struct aes_ctx_s {
    mbedtls_aes_context aes;
    aes_mode_t mode;
    aes_direction_t direction;
    uint8_t key[AES_128_BLOCK_SIZE];
    uint8_t iv[AES_128_BLOCK_SIZE];       /* as given, for a reset */
    uint8_t counter[AES_128_BLOCK_SIZE];  /* CTR: the running counter; CBC: the running IV */
    uint8_t stream_block[AES_128_BLOCK_SIZE];
    size_t nc_off;
    uint8_t block_offset;
};

static void aes_start(aes_ctx_t *ctx)
{
    mbedtls_aes_free(&ctx->aes);
    mbedtls_aes_init(&ctx->aes);
    /* CTR always encrypts the counter; CBC decryption needs the decryption key schedule. */
    if (ctx->mode == MODE_CBC && ctx->direction == AES_DECRYPT)
        mbedtls_aes_setkey_dec(&ctx->aes, ctx->key, 128);
    else
        mbedtls_aes_setkey_enc(&ctx->aes, ctx->key, 128);
    memcpy(ctx->counter, ctx->iv, AES_128_BLOCK_SIZE);
    memset(ctx->stream_block, 0, sizeof ctx->stream_block);
    ctx->nc_off = 0;
}

static aes_ctx_t *aes_new(const uint8_t *key, const uint8_t *iv, aes_mode_t mode, aes_direction_t direction)
{
    aes_ctx_t *ctx = calloc(1, sizeof *ctx);
    assert(ctx);
    mbedtls_aes_init(&ctx->aes);
    ctx->mode = mode;
    ctx->direction = direction;
    memcpy(ctx->key, key, AES_128_BLOCK_SIZE);
    memcpy(ctx->iv, iv, AES_128_BLOCK_SIZE);
    aes_start(ctx);
    return ctx;
}

static void aes_free_ctx(aes_ctx_t *ctx)
{
    if (ctx) {
        mbedtls_aes_free(&ctx->aes);
        free(ctx);
    }
}

aes_ctx_t *aes_ctr_init(const uint8_t *key, const uint8_t *iv)
{
    return aes_new(key, iv, MODE_CTR, AES_ENCRYPT);
}

void aes_ctr_reset(aes_ctx_t *ctx)
{
    aes_start(ctx);
    ctx->block_offset = 0;
}

static void ctr_crypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len)
{
    if (len > 0)
        mbedtls_aes_crypt_ctr(&ctx->aes, (size_t)len, &ctx->nc_off, ctx->counter, ctx->stream_block, in, out);
}

void aes_ctr_encrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len)
{
    ctr_crypt(ctx, in, out, len);
    ctx->block_offset = (uint8_t)((ctx->block_offset + len) % AES_128_BLOCK_SIZE);
}

void aes_ctr_decrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len)
{
    ctr_crypt(ctx, in, out, len);   /* crypto.c doesn't move block_offset here either */
}

void aes_ctr_start_fresh_block(aes_ctx_t *ctx)
{
    if (ctx->block_offset == 0)
        return;
    uint8_t waste[AES_128_BLOCK_SIZE] = { 0 };
    aes_ctr_encrypt(ctx, waste, waste, AES_128_BLOCK_SIZE - ctx->block_offset);
}

void aes_ctr_destroy(aes_ctx_t *ctx)
{
    aes_free_ctx(ctx);
}

aes_ctx_t *aes_cbc_init(const uint8_t *key, const uint8_t *iv, aes_direction_t direction)
{
    return aes_new(key, iv, MODE_CBC, direction);
}

void aes_cbc_reset(aes_ctx_t *ctx)
{
    aes_start(ctx);
}

/* Whole blocks only: OpenSSL without padding fails on a part block, and UxPlay never passes one. */
static void cbc_crypt(aes_ctx_t *ctx, int mode, const uint8_t *in, uint8_t *out, int len)
{
    const size_t whole = (size_t)(len > 0 ? len : 0) / AES_128_BLOCK_SIZE * AES_128_BLOCK_SIZE;
    if (whole)
        mbedtls_aes_crypt_cbc(&ctx->aes, mode, whole, ctx->counter, in, out);
}

void aes_cbc_encrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len)
{
    assert(ctx->direction == AES_ENCRYPT);
    cbc_crypt(ctx, MBEDTLS_AES_ENCRYPT, in, out, len);
}

void aes_cbc_decrypt(aes_ctx_t *ctx, const uint8_t *in, uint8_t *out, int len)
{
    assert(ctx->direction == AES_DECRYPT);
    cbc_crypt(ctx, MBEDTLS_AES_DECRYPT, in, out, len);
}

void aes_cbc_destroy(aes_ctx_t *ctx)
{
    aes_free_ctx(ctx);
}

/* ---- X25519 ---- */

struct x25519_key_s {
    bool has_secret;
    uint8_t secret[X25519_KEY_SIZE];
    uint8_t pub[X25519_KEY_SIZE];
};

x25519_key_t *x25519_key_generate(void)
{
    x25519_key_t *key = calloc(1, sizeof *key);
    assert(key);
    get_random_bytes(key->secret, X25519_KEY_SIZE);
    crypto_x25519_public_key(key->pub, key->secret);
    key->has_secret = true;
    return key;
}

x25519_key_t *x25519_key_from_raw(const unsigned char data[X25519_KEY_SIZE])
{
    x25519_key_t *key = calloc(1, sizeof *key);
    assert(key);
    memcpy(key->pub, data, X25519_KEY_SIZE);
    return key;
}

void x25519_key_get_raw(unsigned char data[X25519_KEY_SIZE], const x25519_key_t *key)
{
    assert(key);
    memcpy(data, key->pub, X25519_KEY_SIZE);
}

void x25519_key_destroy(x25519_key_t *key)
{
    if (key) {
        crypto_wipe(key, sizeof *key);
        free(key);
    }
}

void x25519_derive_secret(unsigned char secret[X25519_KEY_SIZE], const x25519_key_t *ours, const x25519_key_t *theirs)
{
    assert(ours && ours->has_secret && theirs);
    crypto_x25519(secret, ours->secret, theirs->pub);
}

/* ---- AES-128-GCM, 16-byte IV and tag ---- */

int gcm_encrypt(const unsigned char *plaintext, int plaintext_len, unsigned char *ciphertext, unsigned char *key,
                unsigned char *iv, unsigned char *tag)
{
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int ret = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 128);
    if (!ret)
        ret = mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, (size_t)plaintext_len, iv, 16, NULL, 0, plaintext,
                                        ciphertext, 16, tag);
    mbedtls_gcm_free(&gcm);
    if (ret) {
        fprintf(stderr, "Crypto error at %s: -0x%04x\n", __func__, (unsigned)-ret);
        abort();
    }
    return plaintext_len;
}

int gcm_decrypt(unsigned char *ciphertext, int ciphertext_len, unsigned char *plaintext, unsigned char *key,
                unsigned char *iv, unsigned char *tag)
{
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    int ret = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 128);
    if (!ret)
        ret = mbedtls_gcm_auth_decrypt(&gcm, (size_t)ciphertext_len, iv, 16, NULL, 0, tag, 16, ciphertext, plaintext);
    mbedtls_gcm_free(&gcm);
    return ret ? -1 : ciphertext_len;
}

/* ---- Ed25519 ---- */

struct ed25519_key_s {
    bool has_secret;
    uint8_t secret[64];   /* Monocypher's: the seed, then the public key */
    uint8_t pub[ED25519_KEY_SIZE];
    int refs;
};

static ed25519_key_t *ed25519_from_seed(const uint8_t seed[32])
{
    ed25519_key_t *key = calloc(1, sizeof *key);
    assert(key);
    uint8_t copy[32];
    memcpy(copy, seed, 32);   /* crypto_ed25519_key_pair wipes the seed it's given */
    crypto_ed25519_key_pair(key->secret, key->pub, copy);
    key->has_secret = true;
    key->refs = 1;
    return key;
}

/* With a keyfile, the key is its 32-byte seed (UxPlay writes PEM; a file it can't read gets a new key, as there).
 * Without, the seed comes from the device ID, as crypto.c makes it. */
ed25519_key_t *ed25519_key_generate(const char *device_id, const char *keyfile, int *result)
{
    uint8_t seed[32];
    *result = 0;
    if (!keyfile || !keyfile[0]) {
        uint8_t hash[64];
        mbedtls_sha512_context sha;
        mbedtls_sha512_init(&sha);
        mbedtls_sha512_starts(&sha, 0);
        mbedtls_sha512_update(&sha, (const uint8_t *)SALT_PK, strlen(SALT_PK));
        mbedtls_sha512_update(&sha, (const uint8_t *)device_id, strlen(device_id));
        mbedtls_sha512_finish(&sha, hash);
        mbedtls_sha512_free(&sha);
        return ed25519_from_seed(hash);
    }
    FILE *file = fopen(keyfile, "rb");
    if (file) {
        const size_t got = fread(seed, 1, sizeof seed, file);
        fclose(file);
        if (got == sizeof seed)
            return ed25519_from_seed(seed);
    }
    get_random_bytes(seed, sizeof seed);
    file = fopen(keyfile, "wb");
    if (file) {
        *result = fwrite(seed, 1, sizeof seed, file) == sizeof seed;
        fclose(file);
    }
    ed25519_key_t *key = ed25519_from_seed(seed);
    crypto_wipe(seed, sizeof seed);
    return key;
}

ed25519_key_t *ed25519_key_from_raw(const unsigned char data[ED25519_KEY_SIZE])
{
    ed25519_key_t *key = calloc(1, sizeof *key);
    assert(key);
    memcpy(key->pub, data, ED25519_KEY_SIZE);
    key->refs = 1;
    return key;
}

void ed25519_key_get_raw(unsigned char data[ED25519_KEY_SIZE], const ed25519_key_t *key)
{
    assert(key);
    memcpy(data, key->pub, ED25519_KEY_SIZE);
}

/* crypto.c shares the key (EVP_PKEY_up_ref); a copy is as good and needs no lock. */
ed25519_key_t *ed25519_key_copy(const ed25519_key_t *key)
{
    assert(key);
    ed25519_key_t *copy = malloc(sizeof *copy);
    assert(copy);
    *copy = *key;
    copy->refs = 1;
    return copy;
}

void ed25519_key_destroy(ed25519_key_t *key)
{
    if (key) {
        crypto_wipe(key, sizeof *key);
        free(key);
    }
}

void ed25519_sign(unsigned char *signature, size_t signature_len, const unsigned char *data, size_t data_len,
                  const ed25519_key_t *key)
{
    assert(key && key->has_secret && signature_len >= 64);
    crypto_ed25519_sign(signature, key->secret, data, data_len);
}

/* 1 if the signature is good, 0 if not (EVP_DigestVerify's values). */
int ed25519_verify(const unsigned char *signature, size_t signature_len, const unsigned char *data, size_t data_len,
                   const ed25519_key_t *key)
{
    assert(key);
    if (signature_len != 64)
        return 0;
    return crypto_ed25519_check(signature, key->pub, data, data_len) == 0;
}

/* ---- SHA-512 ---- */

struct sha_ctx_s {
    mbedtls_sha512_context sha;
};

sha_ctx_t *sha_init(void)
{
    sha_ctx_t *ctx = calloc(1, sizeof *ctx);
    assert(ctx);
    mbedtls_sha512_init(&ctx->sha);
    mbedtls_sha512_starts(&ctx->sha, 0);
    return ctx;
}

void sha_update(sha_ctx_t *ctx, const uint8_t *in, int len)
{
    mbedtls_sha512_update(&ctx->sha, in, (size_t)len);
}

void sha_final(sha_ctx_t *ctx, uint8_t *out, unsigned int *len)
{
    mbedtls_sha512_finish(&ctx->sha, out);
    if (len)
        *len = 64;
}

void sha_reset(sha_ctx_t *ctx)
{
    mbedtls_sha512_free(&ctx->sha);
    mbedtls_sha512_init(&ctx->sha);
    mbedtls_sha512_starts(&ctx->sha, 0);
}

void sha_destroy(sha_ctx_t *ctx)
{
    if (ctx) {
        mbedtls_sha512_free(&ctx->sha);
        free(ctx);
    }
}

/* ---- MD5 ---- */

struct md5_ctx_s {
    mbedtls_md5_context md5;
};

md5_ctx_t *md5_init(void)
{
    md5_ctx_t *ctx = calloc(1, sizeof *ctx);
    assert(ctx);
    mbedtls_md5_init(&ctx->md5);
    mbedtls_md5_starts(&ctx->md5);
    return ctx;
}

void md5_update(md5_ctx_t *ctx, const uint8_t *in, int len)
{
    mbedtls_md5_update(&ctx->md5, in, (size_t)len);
}

void md5_final(md5_ctx_t *ctx, uint8_t *out, unsigned int *len)
{
    mbedtls_md5_finish(&ctx->md5, out);
    if (len)
        *len = 16;
}

void md5_reset(md5_ctx_t *ctx)
{
    mbedtls_md5_free(&ctx->md5);
    mbedtls_md5_init(&ctx->md5);
    mbedtls_md5_starts(&ctx->md5);
}

void md5_destroy(md5_ctx_t *ctx)
{
    if (ctx) {
        mbedtls_md5_free(&ctx->md5);
        free(ctx);
    }
}

char *get_md5(char *string)
{
    unsigned char hash[16];
    mbedtls_md5((const unsigned char *)string, strlen(string), hash);
    return utils_hex_to_string(hash, sizeof hash);   /* the caller frees it */
}

void pk_to_base64(const unsigned char *pk, int pk_len, char *pk_base64, int len)
{
    memset(pk_base64, 0, (size_t)len);
    const int len64 = 4 * (pk_len / 3) + (pk_len % 3 ? 4 : 0);
    assert(len > len64);
    size_t written = 0;
    mbedtls_base64_encode((unsigned char *)pk_base64, (size_t)len, &written, pk, (size_t)pk_len);
}
