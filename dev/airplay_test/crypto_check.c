/* Checks app/src/airplay/crypto_mbedtls.c against published answers (RFC 8032, RFC 7748, NIST SP 800-38A) and
 * answers from Python's cryptography package (GCM with a 16-byte IV, CTR fed in uneven pieces). Then prints a digest
 * of what UxPlay's FairPlay code makes of fixed inputs: it must be the same on a little-endian machine and a
 * big-endian one (the console's PowerPC), as playfair was written for little-endian.
 *   build/airplay_test/crypto_check            prints "crypto: all N checks pass" and "fairplay digest: ..." */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crypto.h"
#include "fairplay.h"
#include "logger.h"

static int failures, checks;

static void unhex(const char *hex, unsigned char *out)
{
    for (size_t i = 0; hex[2 * i]; i++)
        sscanf(hex + 2 * i, "%2hhx", &out[i]);
}

static void expect(const char *what, const unsigned char *got, const char *hex)
{
    unsigned char want[256];
    const size_t n = strlen(hex) / 2;
    unhex(hex, want);
    checks++;
    if (memcmp(got, want, n) != 0) {
        failures++;
        printf("FAIL %s\n  got  ", what);
        for (size_t i = 0; i < n; i++)
            printf("%02x", got[i]);
        printf("\n  want %s\n", hex);
    }
}

static void check_ed25519(void)
{
    /* RFC 8032, 7.1, TEST 2: a one-byte message. */
    unsigned char seed[32], msg[1] = { 0x72 }, sig[64], pub[32];
    unhex("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb", seed);
    FILE *f = fopen("/tmp/airplay_test_key", "wb");
    fwrite(seed, 1, 32, f);
    fclose(f);
    int result;
    ed25519_key_t *key = ed25519_key_generate("", "/tmp/airplay_test_key", &result);
    ed25519_key_get_raw(pub, key);
    expect("ed25519 public key from a key file", pub,
           "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
    ed25519_sign(sig, sizeof sig, msg, sizeof msg, key);
    expect("ed25519 signature", sig,
           "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
           "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");
    ed25519_key_t *public_only = ed25519_key_from_raw(pub);
    unsigned char ok = (unsigned char)ed25519_verify(sig, 64, msg, 1, public_only);
    expect("ed25519 verify, good", &ok, "01");
    sig[5] ^= 1;
    ok = (unsigned char)ed25519_verify(sig, 64, msg, 1, public_only);
    expect("ed25519 verify, bad", &ok, "00");
    ed25519_key_destroy(public_only);
    ed25519_key_destroy(key);
    remove("/tmp/airplay_test_key");

    /* Without a key file: from the device ID, as UxPlay's crypto.c derives it (SHA-512 of salt + ID; the seed is
     * the first 32 bytes). Its public key must stay the same across runs and machines. */
    key = ed25519_key_generate("aa:bb:cc:dd:ee:ff", "", &result);
    ed25519_key_get_raw(pub, key);
    printf("device-id key: ");
    for (int i = 0; i < 8; i++)
        printf("%02x", pub[i]);
    printf("...\n");
    ed25519_key_destroy(key);
}

static void check_x25519(void)
{
    /* RFC 7748, 6.1: Alice's public key and Bob's secret give the shared secret. Bob's key is made the way
     * pairing.c makes its own, so this goes through x25519_key_generate with its secret swapped in (the struct
     * starts with has_secret, then the secret: crypto_mbedtls.c). */
    unsigned char alice_pub[32], secret[32], bob_secret[32];
    unhex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", alice_pub);
    unhex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", bob_secret);
    x25519_key_t *bob = x25519_key_generate();
    memcpy((unsigned char *)bob + 1, bob_secret, 32);
    x25519_key_t *alice = x25519_key_from_raw(alice_pub);
    x25519_derive_secret(secret, bob, alice);
    expect("x25519 shared secret", secret, "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
    x25519_key_destroy(alice);
    x25519_key_destroy(bob);
}

static void check_aes(void)
{
    unsigned char key[16], iv[16], pt[64], out[64];
    /* NIST SP 800-38A F.2.1 (CBC) and F.5.1 (CTR), AES-128, first block. */
    unhex("2b7e151628aed2a6abf7158809cf4f3c", key);
    unhex("000102030405060708090a0b0c0d0e0f", iv);
    unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51", pt);
    aes_ctx_t *cbc = aes_cbc_init(key, iv, AES_ENCRYPT);
    aes_cbc_encrypt(cbc, pt, out, 16);
    aes_cbc_encrypt(cbc, pt + 16, out + 16, 16);   /* the IV carries on from the call before */
    expect("aes-cbc encrypt, two calls", out, "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2");
    aes_cbc_reset(cbc);
    aes_cbc_encrypt(cbc, pt, out, 16);
    expect("aes-cbc after reset", out, "7649abac8119b246cee98e9b12e9197d");
    aes_cbc_destroy(cbc);
    unsigned char ct[32];
    unhex("7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2", ct);
    cbc = aes_cbc_init(key, iv, AES_DECRYPT);
    aes_cbc_decrypt(cbc, ct, out, 32);
    expect("aes-cbc decrypt", out, "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51");
    aes_cbc_destroy(cbc);

    unhex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", iv);
    aes_ctx_t *ctr = aes_ctr_init(key, iv);
    aes_ctr_encrypt(ctr, pt, out, 16);
    expect("aes-ctr", out, "874d6191b620e3261bef6864990db6ce");
    /* 50 bytes of 0..49 in pieces of 7, 13 and 30: the keystream carries across calls. */
    aes_ctr_reset(ctr);
    unsigned char in[50];
    for (int i = 0; i < 50; i++)
        in[i] = (unsigned char)i;
    aes_ctr_encrypt(ctr, in, out, 7);
    aes_ctr_encrypt(ctr, in + 7, out + 7, 13);
    aes_ctr_decrypt(ctr, in + 20, out + 20, 30);
    expect("aes-ctr in pieces", out,
           "ec8ddd709c657ab7fadb1c7ee693afeb263a6e2f7366477400b96dcce04d6db14a0de15b5cac1168969de2303b97426bd8ad");
    /* start_fresh_block: after 7 bytes, skips to the next block, so the next byte uses block 2's keystream. */
    aes_ctr_reset(ctr);
    aes_ctr_encrypt(ctr, in, out, 7);
    aes_ctr_start_fresh_block(ctr);
    aes_ctr_encrypt(ctr, in + 16, out, 4);
    expect("aes-ctr fresh block", out, "263a6e2f");
    aes_ctr_destroy(ctr);
}

static void check_gcm(void)
{
    unsigned char key[16], iv[16], pt[40], ct[40], tag[16], back[40];
    for (int i = 0; i < 16; i++) {
        key[i] = (unsigned char)i;
        iv[i] = (unsigned char)(16 + i);
    }
    for (int i = 0; i < 40; i++)
        pt[i] = (unsigned char)i;
    gcm_encrypt(pt, 40, ct, key, iv, tag);
    expect("gcm ciphertext", ct, "c59ff5b579b7228fde11c989ad2221d8e5ec328c7913b1efb19f9d8d5f5e6dff03054924c53c5269");
    expect("gcm tag", tag, "82a1b47c62d7c986f90787e63a72285a");
    unsigned char ok = gcm_decrypt(ct, 40, back, key, iv, tag) == 40 && memcmp(back, pt, 40) == 0;
    expect("gcm decrypt", &ok, "01");
    tag[0] ^= 1;
    ok = gcm_decrypt(ct, 40, back, key, iv, tag) < 0;
    expect("gcm rejects a bad tag", &ok, "01");
}

static void check_hashes(void)
{
    unsigned char out[64];
    sha_ctx_t *sha = sha_init();
    sha_update(sha, (const uint8_t *)"abc", 3);
    sha_final(sha, out, NULL);
    sha_destroy(sha);
    expect("sha-512 abc", out,
           "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
           "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    char *md5 = get_md5("abc");
    checks++;
    if (strcmp(md5, "900150983cd24fb0d6963f7d28e17f72") && strcmp(md5, "900150983CD24FB0D6963F7D28E17F72")) {
        failures++;
        printf("FAIL md5 abc: %s\n", md5);
    }
    free(md5);
    char b64[64];
    pk_to_base64((const unsigned char *)"\x00\x01\x02\xfd\xfe\xff\x10", 7, b64, sizeof b64);
    checks++;
    if (strcmp(b64, "AAEC/f7/EA==")) {
        failures++;
        printf("FAIL base64: %s\n", b64);
    }
}

/* FNV-1a over everything FairPlay outputs. */
static unsigned long long digest = 1469598103934665603ULL;
static void mix(const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        digest = (digest ^ p[i]) * 1099511628211ULL;
}

static void fairplay_digest(void)
{
    logger_t *logger = logger_init();
    for (int mode = 0; mode < 4; mode++) {
        fairplay_t *fp = fairplay_init(logger);
        unsigned char setup[16] = { 'F', 'P', 'L', 'Y', 3, 1, 1, 0, 0, 0, 0, 4, 2, 0, (unsigned char)mode, 0 };
        unsigned char res[142] = { 0 }, hs[164], hres[32] = { 0 }, in[72], out[16] = { 0 };
        int r = fairplay_setup(fp, setup, res);
        mix((unsigned char *)&r, 1);
        mix(res, sizeof res);
        for (int i = 0; i < 164; i++)
            hs[i] = (unsigned char)(i * 7 + mode);
        memcpy(hs, "FPLY", 4);
        hs[4] = 3;
        hs[12] = (unsigned char)mode;
        r = fairplay_handshake(fp, hs, hres);
        mix((unsigned char *)&r, 1);
        mix(hres, sizeof hres);
        for (int i = 0; i < 72; i++)
            in[i] = (unsigned char)(i * 13 + 5 + mode);
        r = fairplay_decrypt(fp, in, out);
        mix((unsigned char *)&r, 1);
        mix(out, sizeof out);
        printf("fairplay mode %d: key ", mode);
        for (int i = 0; i < 16; i++)
            printf("%02x", out[i]);
        printf("\n");
        fairplay_destroy(fp);
    }
    printf("fairplay digest: %016llx\n", digest);
}

int main(void)
{
    check_ed25519();
    check_x25519();
    check_aes();
    check_gcm();
    check_hashes();
    printf(failures ? "crypto: %d of %d checks FAIL\n" : "crypto: all %d checks pass\n",
           failures ? failures : checks, checks);
    fairplay_digest();
    return failures != 0;
}
