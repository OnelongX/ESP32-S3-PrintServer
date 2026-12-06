#include <stdio.h>
#include <stdlib.h>

#include "printer_fw_policy.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s failed\n", __LINE__, #x); return EXIT_FAILURE; } } while (0)

int main(void)
{
    size_t count;
    const printer_fw_model_t *models = printer_fw_models(&count);
    CHECK(count == 10);
    for (size_t i = 0; i < count; ++i) {
        char hex[5];
        uint16_t pid = 0;
        snprintf(hex, sizeof(hex), "%04X", (unsigned)models[i].pid);
        CHECK(printer_fw_parse_pid(hex, &pid));
        CHECK(pid == models[i].pid && models[i].model[0]);
        CHECK(printer_fw_binding_matches(PFW_HP_VID, pid, PFW_HP_VID, pid));
        CHECK(!printer_fw_binding_matches(PFW_HP_VID, 0, PFW_HP_VID, pid));
        CHECK(!printer_fw_binding_matches(PFW_HP_VID, pid, 0x04a9, pid));
        for (size_t j = 0; j < count; ++j) {
            if (i != j) CHECK(!printer_fw_binding_matches(PFW_HP_VID, pid, PFW_HP_VID, models[j].pid));
        }
    }
    const char *invalid[] = {NULL, "", "0", "0000", "2b1", "02b17", "0x2b17", " 2b17", "2b17 ",
                             "2b17junk", "-2b17", "zzzz", "ffff", "2b_7"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        uint16_t out = 0xbeef;
        CHECK(!printer_fw_parse_pid(invalid[i], &out));
        CHECK(out == 0xbeef);
    }
    CHECK(!printer_fw_parse_pid("2b17", NULL));
    CHECK(!printer_fw_has_version(NULL));
    CHECK(!printer_fw_has_version("MFG:HP;MDL:LaserJet 1020;"));
    CHECK(!printer_fw_has_version("MFG:HP;X-FWVER:1;DES:FWVER:v99;"));
    CHECK(!printer_fw_has_version("MFG:HP;FwVeR:  ;CMD:ZJS;"));
    CHECK(!printer_fw_has_version("FWVER:"));
    CHECK(printer_fw_has_version("FWVER:1"));
    CHECK(printer_fw_has_version("MFG:HP; fwver: 20221030;"));
    CHECK(printer_fw_has_version("FWVER:;FWVER:v2;"));
    puts("HP firmware model binding and version policy: pass");
    return EXIT_SUCCESS;
}
