// Clean-room MIT streaming ITU-T T.82 (JBIG1) QM-coder encoder.
// Shared by HP ZjStream (hp_zjstream.c) and HP XQX (hp_xqx.c).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*jbig1_emit_fn)(void *ctx, const uint8_t *data, size_t len);

typedef struct {
    int width, height, row_bytes, lines;
    uint32_t l0;
    bool failed, ltp_old, prev_zero;
    bool no_tp; // set after init: no typical prediction (OPTIONS 0x40), ORDER 0
    uint32_t qm_c, qm_a, qm_sc;
    int qm_ct, qm_buf;
    uint8_t st[1024]; // bit 7: MPS, bits 6..0: Table 24 state [0..112]
    uint8_t *prev_row;
    uint8_t bid_buf[4096];
    size_t bid_used;
    jbig1_emit_fn emit;
    void *emit_ctx;
} jbig1_enc_t;

int jbig1_enc_init(jbig1_enc_t *e, int width, int height, uint32_t l0, jbig1_emit_fn emit, void *ctx);
void jbig1_enc_bih(const jbig1_enc_t *e, uint8_t bih[20]);
// Encodes one packed 1-bpp MSB-first row (row_bits NULL = white row).
int jbig1_enc_row(jbig1_enc_t *e, const uint8_t *row_bits);
int jbig1_enc_finish(jbig1_enc_t *e, bool pad_word);
void jbig1_enc_free(jbig1_enc_t *e);

#ifdef __cplusplus
}
#endif
