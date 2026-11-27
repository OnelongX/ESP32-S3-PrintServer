// ESPSIGN1: magic[8], ESP app version[32], image size (uint32 LE),
// ESP image's appended SHA-256[32], raw P-256 signature[64] over SHA256(first 76 bytes).
#include "ota_signature.h"
#include <string.h>
#include "psa/crypto.h"

static const uint8_t pub[] = {
#ifdef PRINTSERVER_QEMU_SELFTEST
    // Known test key; never selected by a real-hardware build.
    0x04,0x6b,0x17,0xd1,0xf2,0xe1,0x2c,0x42,0x47,0xf8,0xbc,0xe6,0xe5,0x63,0xa4,0x40,0xf2,0x77,0x03,0x7d,0x81,0x2d,0xeb,0x33,0xa0,0xf4,0xa1,0x39,0x45,0xd8,0x98,0xc2,0x96,0x4f,0xe3,0x42,0xe2,0xfe,0x1a,0x7f,0x9b,0x8e,0xe7,0xeb,0x4a,0x7c,0x0f,0x9e,0x16,0x2b,0xce,0x33,0x57,0x6b,0x31,0x5e,0xce,0xcb,0xb6,0x40,0x68,0x37,0xbf,0x51,0xf5
#else
#include "ota_public_key.inc"
#endif
};
_Static_assert(sizeof(pub)==65, "P-256 uncompressed public key required");

// Three bounded numeric release components. Suffixes describe the build,
// never order releases. No replay of a different same-number build.
static bool version(const uint8_t *s, unsigned *v)
{
    if (!memchr(s, 0, 32)) return false;
    for (unsigned i=0;i<3;i++) {
        if (*s<'0' || *s>'9') return false;
        unsigned n=0;
        do { n=n*10+*s++-'0'; if(n>65535) return false; } while (*s>='0' && *s<='9');
        v[i]=n;
        if(i<2 && *s++!='.') return false;
    }
    return !*s || *s=='-';
}

bool ota_signed_header(const uint8_t h[OTA_SIGNED_PREFIX], uint32_t size, const char current[32])
{
    if(memcmp(h,"ESPSIGN1",8)) return false;
    uint32_t stated=(uint32_t)h[40] | (uint32_t)h[41]<<8 | (uint32_t)h[42]<<16 | (uint32_t)h[43]<<24;
    unsigned a[3], b[3];
    if(stated!=size || !version(h+8,a) || !version((const uint8_t*)current,b)) return false;
    unsigned i=0; while(i<3 && a[i]==b[i]) ++i;
    if(i==3 || a[i]<b[i]) return false;
    if(psa_crypto_init()!=PSA_SUCCESS) return false;
    psa_key_attributes_t attr=PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr,PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr,256);
    psa_set_key_usage_flags(&attr,PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr,PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_key_id_t key=0;
    psa_status_t rc=psa_import_key(&attr,pub,sizeof(pub),&key);
    psa_reset_key_attributes(&attr);
    if(rc!=PSA_SUCCESS) return false;
    uint8_t hash[32]; size_t n=0;
    rc=psa_hash_compute(PSA_ALG_SHA_256,h,76,hash,sizeof(hash),&n);
    if(rc==PSA_SUCCESS && n==32) rc=psa_verify_hash(key,PSA_ALG_ECDSA(PSA_ALG_SHA_256),hash,32,h+76,64);
    else rc=PSA_ERROR_INVALID_ARGUMENT;
    psa_destroy_key(key);
    return rc==PSA_SUCCESS;
}
