/* UxPlay's SRP (srp.c, on OpenSSL's bignums) serves only pair-setup-pin, which a sender asks for when the receiver
 * wants a PIN. Moonlight 360 never does, so these stand in: each logs and gives nothing back, and the pairing fails. */
#include <stdio.h>
#include <stdlib.h>

#include "srp.h"

static void unsupported(const char *what)
{
    printf("[W] airplay: %s: PIN pairing (SRP) isn't built in\n", what);
}

void srp_create_salted_verification_key(SRP_HashAlgorithm alg, SRP_NGType ng_type, const char *username,
                                        const unsigned char *password, int len_password, const unsigned char **bytes_s,
                                        int *len_s, const unsigned char **bytes_v, int *len_v, const char *n_hex,
                                        const char *g_hex)
{
    unsupported(__func__);
    /* Zeroed buffers of the sizes asked, so the caller's copies stay in bounds. */
    *len_s = 16;
    *len_v = 384;
    *bytes_s = calloc(1, (size_t)*len_s);
    *bytes_v = calloc(1, (size_t)*len_v);
}

void srp_create_server_ephemeral_key(SRP_HashAlgorithm alg, SRP_NGType ng_type, const unsigned char *bytes_v,
                                     int len_v, const unsigned char *bytes_b, int len_b, const unsigned char **bytes_B,
                                     int *len_B, const char *n_hex, const char *g_hex, int rfc5054_compat)
{
    unsupported(__func__);
    *len_B = 384;
    *bytes_B = calloc(1, (size_t)*len_B);
}

struct SRPVerifier *srp_verifier_new(SRP_HashAlgorithm alg, SRP_NGType ng_type, const char *username,
                                     const unsigned char *bytes_s, int len_s, const unsigned char *bytes_v, int len_v,
                                     const unsigned char *bytes_A, int len_A, const unsigned char *bytes_b, int len_b,
                                     const unsigned char **bytes_B, int *len_B, const char *n_hex, const char *g_hex,
                                     int rfc5054_compat)
{
    unsupported(__func__);
    *bytes_B = NULL;
    *len_B = 0;
    return NULL;
}

void srp_verifier_delete(struct SRPVerifier *ver)
{
}

int srp_verifier_is_authenticated(struct SRPVerifier *ver)
{
    return 0;
}

const unsigned char *srp_verifier_get_session_key(struct SRPVerifier *ver, int *key_length)
{
    if (key_length)
        *key_length = 0;
    return NULL;
}

void srp_verifier_verify_session(struct SRPVerifier *ver, const unsigned char *user_M, const unsigned char **bytes_HAMK)
{
    *bytes_HAMK = NULL;
}
