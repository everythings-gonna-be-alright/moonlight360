/* HMAC for UxPlay's FairPlay code (evp.h beside this): OpenSSL's one-shot form, on Mbed TLS. */
#pragma once
#include "evp.h"

static inline unsigned char *HMAC(const EVP_MD *type, const void *key, int key_length, const unsigned char *data,
                                  size_t n, unsigned char *out, unsigned int *out_length)
{
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(*type);
    if (!info || mbedtls_md_hmac(info, (const unsigned char *)key, (size_t)key_length, data, n, out) != 0)
        return NULL;
    if (out_length)
        *out_length = mbedtls_md_get_size(info);
    return out;
}
