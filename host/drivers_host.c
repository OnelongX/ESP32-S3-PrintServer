// Invariants every registered printer driver must satisfy, plus the guarantee
// that the bench-reference encoders (*-ref / *-jbig1) are never auto-selected.
// Run after any change to printers.c or to a driver struct.
#include "printer_driver.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void fail(const printer_driver_t *d, const char *what)
{
    printf("FAIL %s: %s\n", d && d->id ? d->id : "(null driver)", what);
    failures++;
}

static bool is_reference_encoder(const printer_driver_t *d)
{
    return d->id && (strstr(d->id, "-ref") || strstr(d->id, "-jbig1"));
}

static void device_id_of(const printer_driver_t *d, char *out, size_t n)
{
    snprintf(out, n, "MFG:%s;MDL:%s;CMD:;", d->usb_mfg ? d->usb_mfg : "", d->usb_mdl ? d->usb_mdl : "");
}

int main(void)
{
    int n = 0;
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        n++;
        if (!d->id || !*d->id)
            fail(d, "no id");
        if (!d->make_model || !*d->make_model)
            fail(d, "no make_model");
        if (d->nresolutions < 1 || d->nresolutions > PRINTER_MAX_RESOLUTIONS)
            fail(d, "nresolutions out of range");
        for (int k = 1; k < d->nresolutions && k < PRINTER_MAX_RESOLUTIONS; k++)
            if (d->resolutions[k] <= d->resolutions[k - 1])
                fail(d, "resolutions not strictly ascending");
        if (d->npapers < 1 || !d->papers)
            fail(d, "no papers");
        else if (!d->papers[0].name || !d->papers[0].pwg)
            fail(d, "default paper has no name/pwg");
        if (!d->job_begin || !d->page_begin || !d->page_line || !d->page_end || !d->job_end)
            fail(d, "missing job callback");
        if (d->duplex != DUPLEX_NONE && d->duplex != DUPLEX_NORMAL && d->duplex != DUPLEX_ROTATED)
            fail(d, "duplex out of range");
        if (d->margin_left < 0 || d->margin_right < 0 || d->margin_top < 0 || d->margin_bottom < 0)
            fail(d, "negative margin");
        if (d->id && printer_driver_find(d->id) != d)
            fail(d, "printer_driver_find does not return this driver");
        for (int j = 0; j < i; j++)
            if (printer_drivers[j]->id && d->id && !strcmp(printer_drivers[j]->id, d->id))
                fail(d, "duplicate id");
        if (d->nresolutions > 0 && d->npapers > 0 && !printer_driver_has_dpi(d, d->resolutions[d->nresolutions - 1]))
            fail(d, "default dpi not in resolutions");

        char device_id[256], urf[160];
        device_id_of(d, device_id, sizeof(device_id));
        printer_driver_urf(d, printer_driver_duplex(d, device_id), urf, sizeof(urf));
        if (!strstr(urf, "V1.4") || !strstr(urf, "RS"))
            fail(d, "URF string");
    }

    // A bench-reference encoder reproduces a bench emulator, not the vendor
    // format: no automatic path may return one, not even for its own VID:PID
    // or its own IEEE-1284 identity.
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        if (!is_reference_encoder(d))
            continue;
        char device_id[256];
        device_id_of(d, device_id, sizeof(device_id));
        if (printer_driver_match_usb(d->usb_vid, d->usb_pid, device_id, d->usb_mdl) == d)
            fail(d, "auto-selected by VID:PID + device-id");
        if (printer_driver_match_usb(0, 0, device_id, NULL) == d)
            fail(d, "auto-selected by device-id alone");
        if (printer_driver_match_usb(d->usb_vid, d->usb_pid, NULL, d->usb_mdl) == d)
            fail(d, "auto-selected by VID:PID + product string");
    }

    // The match kind of an exact VID:PID hit is reported as such.
    for (int i = 0; printer_drivers[i]; i++) {
        const printer_driver_t *d = printer_drivers[i];
        if (!d->usb_vid || !d->usb_pid || is_reference_encoder(d))
            continue;
        if (strcmp(printer_driver_match_kind(d, d->usb_vid, d->usb_pid, NULL, NULL), "usb-id"))
            fail(d, "match_kind is not usb-id for its own VID:PID");
        break;
    }

    printf("%d drivers, %d failures\n", n, failures);
    return failures ? 1 : 0;
}
