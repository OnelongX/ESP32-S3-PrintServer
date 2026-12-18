#pragma once

// Static CAPT protocol-failure stages reported through the existing USB
// diagnostic ring (kind=transfer). No payload, status text or raw log data
// is included; a/b carry the CAPT opcode and a bounded error/detail value.
enum capt_diag_stage {
    CAPT_DIAG_SEND = 0,
    CAPT_DIAG_READ,
    CAPT_DIAG_TIMEOUT,
    CAPT_DIAG_OPCODE,
    CAPT_DIAG_LENGTH,
    CAPT_DIAG_SHORT,
    CAPT_DIAG_JOBID,
    CAPT_DIAG_REJECT,
    CAPT_DIAG_WAIT_READY,
    CAPT_DIAG_WAIT_BUFFER,
    CAPT_DIAG_WAIT_RECEIVED,
    CAPT_DIAG_WAIT_OUT,
    CAPT_DIAG_WAIT_COMPLETE,
    CAPT_DIAG_NO_PAPER,
    CAPT_DIAG_STATE,
    CAPT_DIAG_COUNT
};

// Implemented in src/usb_diag.c for ESP firmware. Host fixtures compile the
// driver without this symbol and use a no-op macro.
void usb_diag_capt_event(int stage, int a, int b);
