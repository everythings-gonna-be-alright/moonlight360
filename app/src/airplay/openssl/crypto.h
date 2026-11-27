/* The few OpenSSL calls UxPlay's FairPlay code makes, on Mbed TLS (crypto_mbedtls.c's note). Not OpenSSL. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline void OPENSSL_cleanse(void *p, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--)
        *b++ = 0;
}

static inline int CRYPTO_memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++)
        d |= (uint8_t)(x[i] ^ y[i]);
    return d;
}
