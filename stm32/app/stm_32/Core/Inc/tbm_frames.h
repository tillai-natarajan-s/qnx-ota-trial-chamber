/* Portable telematics frame builder (no HAL), shared by firmware and host test. */
#ifndef TBM_FRAMES_H
#define TBM_FRAMES_H
#include <stddef.h>
#include <stdint.h>
#include "../../../../../src/common/proto.h"

typedef void (*tbm_tx_fn)(const uint8_t *wire, size_t len, void *ctx);

typedef struct {
    uint32_t t0, next_hb, next_cs, next_us, next_rc, req_id;
    uint8_t  seq_hb, seq_cs, seq_us, seq_rc;
    uint8_t  upd_state, upd_sent;
    tbm_tx_fn tx;
    void *ctx;
} tbm_t;

void tbm_init(tbm_t *t, uint32_t now_ms, tbm_tx_fn tx, void *ctx);
void tbm_poll(tbm_t *t, uint32_t now_ms);
#endif
