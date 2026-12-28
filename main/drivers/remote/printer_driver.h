// Subset of OnePrint components/airprint/include/printer_driver.h for remote raster jobs.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>



#ifdef __cplusplus
extern "C" {
#endif

#define PRINTER_MAX_RESOLUTIONS 4

// Where the printer data goes. Set up by the caller of job_begin/test_page.
typedef struct {
    // the printer's bytes, in order; < 0 aborts the job
    int (*write)(void *ctx, const uint8_t *data, size_t len);
    // optional: flush, then wait for the printer's reply to `what` (e.g.
    // Canon's "StartJob"); < 0 = the printer is gone. Drivers carry on
    // without a reply. NULL means only flush, with no back-channel handshake.
    int (*sync)(void *ctx, const char *what);
    // optional: flush OUT, then read up to `cap` raw back-channel bytes within
    // `timeout_ms`. Returns >0 bytes read, 0 on timeout, <0 on error/unsupported.
    // NULL when unidirectional or dry-run.
    int (*read)(void *ctx, uint8_t *buf, size_t cap, uint32_t timeout_ms);
    // optional: cancellation or input failure before a deferred write.
    bool (*stopped)(void *ctx);
    // optional: called every 64 lines of a test page (yield, log progress)
    void (*progress)(void *ctx, int line, int lines);
    void *ctx;
    // Optional manual paper-registration correction (1/100 mm); positive
    // moves a built-in raster right. Zero/ignored for RAW pass-through.
    int x_shift_hmm;
    // optional: why the job is failing, as a short keyword for diagnostics,
    // with the driver's command code and the printer's status word.
    void (*note)(void *ctx, const char *what, int cmd, int status);
    // 0 = one-sided, 1 = two-sided long edge, 2 = short edge; only for drivers with .duplex
    int sides;
} printer_io_t;

typedef struct {
    const char *name;           // "A4"
    const char *pwg;            // IPP media name, "iso_a4_210x297mm"
    int width, height;          // 1/100 mm
} printer_paper_t;

typedef struct printer_driver {
    const char *id;             // CONFIG_PRINTER_DRIVER value, e.g. "canon-mg2500"
    const char *make_model;     // IPP / mDNS / eSCL, "Canon MG2500 series"
    const char *usb_mfg;        // IEEE 1284 MFG and MDL: the mDNS record, and how
    const char *usb_mdl;        // printer_driver_match recognises the device
    uint16_t usb_vid, usb_pid;  // the device's USB ids, 0 = unknown (matched by usb_mdl)
    bool color;                 // colour printing (else gray only)
    bool scanner;               // the device has a Canon pixma scanner (components/scanner)
    bool usb_ipp;               // USB transport is vendor-interface IPP-over-HTTP, not usblp
    // How the client has to turn back sides for printer_io_t.sides; 0 = no two-sided printing.
    enum { DUPLEX_NONE, DUPLEX_NORMAL, DUPLEX_ROTATED } duplex;
    int resolutions[PRINTER_MAX_RESOLUTIONS];   // dpi, ascending; the last is the default
    int nresolutions;
    const printer_paper_t *papers;              // the first is the default
    int npapers;
    int margin_left, margin_right, margin_top, margin_bottom;   // unprintable borders, 1/100 mm
    const void *model;          // the driver's own data (e.g. the Canon stream variant)

    // --- a job: pages of raster lines at one dpi on one paper.
    // Starts the job (writes its header); NULL if out of memory.
    void *(*job_begin)(const struct printer_driver *d, const printer_io_t *io, int dpi, int paper);
    // A page whose source raster is src_w x src_h pixels at the job's dpi,
    // paper corner at (0, 0); bytes_pp 1 = gray, 3 = RGB. 0 = ok.
    int (*page_begin)(void *job, int src_w, int src_h, int bytes_pp);
    // Source line y (in order); px NULL = a white line. 0 = ok.
    int (*page_line)(void *job, int y, const uint8_t *px);
    int (*page_end)(void *job);
    // Finishes the job, also after an error or a cancel (ejects a partly
    // printed page), and frees it. Returns 0, or < 0 if the printer link
    // failed (the platform then resets the printer).
    int (*job_end)(void *job);
    // optional: a line about the job for the log (render time, ...)
    void (*job_stats)(void *job, char *buf, size_t n);

    // --- optional: the button's test page (label: a line printed on it)
    int (*test_page)(const struct printer_driver *d, const printer_io_t *io, int dpi, const char *label);

    bool landscape_raster;
} printer_driver_t;
extern const printer_driver_t brother_7470d_driver;
static inline bool printer_driver_has_dpi(const printer_driver_t *d,int dpi){
    for(int i=0;i<d->nresolutions;i++)if(d->resolutions[i]==dpi)return true;
    return false;
}
#ifdef __cplusplus
}
#endif
