#pragma once
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "psa/crypto.h"
#include "esp_image_format.h"
#define OTA_SIGNED_PREFIX 140
#define OTA_SIGNED_HEADER 76
static const uint8_t ota_public_key[] = {
#include "ota_public_key.inc"
};
_Static_assert(sizeof(ota_public_key)==65, "P-256 uncompressed public key required");
static bool ota_verify_raw_signature(const uint8_t *message, size_t len, const uint8_t signature[64])
{
    if(psa_crypto_init()!=PSA_SUCCESS) return false;
    psa_key_attributes_t attr=PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr,PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr,256);
    psa_set_key_usage_flags(&attr,PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr,PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_key_id_t key=0;
    psa_status_t rc=psa_import_key(&attr,ota_public_key,sizeof(ota_public_key),&key);
    psa_reset_key_attributes(&attr);
    if(rc!=PSA_SUCCESS) return false;
    uint8_t hash[32]; size_t n=0;
    rc=psa_hash_compute(PSA_ALG_SHA_256,message,len,hash,sizeof(hash),&n);
    if(rc==PSA_SUCCESS && n==32) rc=psa_verify_hash(key,PSA_ALG_ECDSA(PSA_ALG_SHA_256),hash,32,signature,64);
    else rc=PSA_ERROR_INVALID_ARGUMENT;
    psa_destroy_key(key);
    return rc==PSA_SUCCESS;
}


static bool authorized(const uint8_t *h, uint32_t size) {
    uint32_t stated;
    memcpy(&stated, h + 40, 4);  // ESP32-S3 is little-endian.
    return size >= 1024 && stated == size && !memcmp(h,"ESPSIGN1",8)
        && ota_verify_raw_signature(h, OTA_SIGNED_HEADER, h + OTA_SIGNED_HEADER);
}

static bool image_target_ex(const uint8_t *data, const uint8_t *header,
                            bool allow_same, char *out, size_t cap) {
    esp_image_header_t hdr;
    esp_app_desc_t desc;
    memcpy(&hdr, data, sizeof hdr);
    memcpy(&desc, data + sizeof hdr + sizeof(esp_image_segment_header_t), sizeof desc);
    const esp_app_desc_t *current = esp_app_get_description();
    if (hdr.magic != ESP_IMAGE_HEADER_MAGIC || hdr.chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID ||
        !hdr.hash_appended || desc.magic_word != ESP_APP_DESC_MAGIC_WORD ||
        strncmp(desc.project_name, current->project_name, sizeof desc.project_name) ||
        memcmp(desc.version, header+8, sizeof desc.version) ||
        !memchr(desc.version, 0, sizeof desc.version)) return false;
    unsigned a,b,c,x,y,z;
    char extra;
    if (sscanf(desc.version,"%u.%u.%u%c",&a,&b,&c,&extra) != 3 ||
        sscanf(current->version,"%u.%u.%u",&x,&y,&z) != 3) return false;
    if (out) {
        size_t n = strlen(desc.version);
        if (n >= cap) return false;
        memcpy(out, desc.version, n+1);
    }
    return a>x || (a==x && (b>y || (b==y && (c>z || (allow_same && c==z)))));
}

// ESPSIGN1 authenticates the ESP image digest, excluding the 32-byte digest
// trailer. The trailer may straddle two reads.
static bool ota_chunk(psa_hash_operation_t *ctx, const uint8_t *buf, size_t n,
                      size_t remaining, const uint8_t *header) {
    if (n > remaining) return false;
    size_t payload = remaining > 32 ? remaining-32 : 0;
    if (payload > n) payload = n;
    if (payload && psa_hash_update(ctx, buf, payload) != PSA_SUCCESS) return false;
    if (payload == n) return true;
    size_t offset = 32 - (remaining - payload);
    return !memcmp(buf + payload, header + 44 + offset, n - payload);
}

static bool ota_digest_ok(psa_hash_operation_t *ctx, const uint8_t *header) {
    uint8_t digest[32];
    size_t written = 0;
    return psa_hash_finish(ctx,digest,sizeof digest,&written)==PSA_SUCCESS &&
           written==32 && !memcmp(digest,header+44,32);
}

static bool ota_slot_ok(const esp_partition_t *slot, size_t size, const uint8_t *header) {
    esp_image_metadata_t meta;
    const esp_partition_pos_t uploaded = {.offset=slot->address, .size=(uint32_t)size};
    return esp_image_get_metadata(&uploaded, &meta)==ESP_OK &&
           meta.image_len==size && !memcmp(meta.image_digest,header+44,32);
}
