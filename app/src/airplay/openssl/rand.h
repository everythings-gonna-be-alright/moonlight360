/* RAND_bytes for UxPlay's FairPlay code (crypto.h beside this). */
#pragma once
int get_random_bytes(unsigned char *buf, int num);   /* crypto_mbedtls.c */
static inline int RAND_bytes(unsigned char *buf, int num)
{
    return get_random_bytes(buf, num);
}
