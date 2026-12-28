#pragma once
// IDF 6 moved SHA-256 to PSA Crypto. Keep the HP driver source portable.
#include "psa/crypto.h"

static inline int hp_sha256(const unsigned char *p, size_t n, unsigned char out[32], int is224) {
    size_t len = 0;
    if (is224 || psa_crypto_init() != PSA_SUCCESS) return -1;
    return psa_hash_compute(PSA_ALG_SHA_256, p, n, out, 32, &len) == PSA_SUCCESS && len == 32 ? 0 : -1;
}

#define mbedtls_sha256 hp_sha256
