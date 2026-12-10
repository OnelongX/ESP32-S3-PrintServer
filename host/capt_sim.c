// Host-side CAPT virtual-printer simulator.
//
// Reuses the public-callback transport in capt_host.c, but runs exactly one
// job and writes the generated CAPT byte stream. The stream can then be
// inspected or passed to an independent Hi-SCoA decoder. This is still a
// synthetic transport, not a physical USB device.
#define main capt_host_main
#include "capt_host.c"
#undef main

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: capt_sim <variant 0..3> <paper 0=A4 1=Letter> "
                        "<pages 1..2> <output.capt>\n");
        return 2;
    }
    unsigned variant = (unsigned)strtoul(argv[1], NULL, 10);
    int paper = (int)strtol(argv[2], NULL, 10);
    unsigned pages = (unsigned)strtoul(argv[3], NULL, 10);
    if (variant > 3 || (paper != 0 && paper != 1) || pages < 1 || pages > 2) {
        fprintf(stderr, "capt_sim: variant 0..3, paper 0/1, pages 1..2\n");
        return 2;
    }
    sim_capture = fopen(argv[4], "wb");
    if (!sim_capture) {
        fprintf(stderr, "capt_sim: cannot open %s\n", argv[4]);
        return 2;
    }
    reset_transport(6);
    uint64_t hash = healthy(variant, paper, 6, pages, 1, false);
    int close_rc = fclose(sim_capture);
    sim_capture = NULL;
    printf("{\"variant\":%u,\"paper\":\"%s\",\"pages\":%u,\"bytes\":%zu,"
           "\"fnv1a\":\"%016llx\",\"checks\":%u,\"failures\":%u}\n",
           variant, paper ? "letter" : "a4", pages, t.bytes,
           (unsigned long long)hash, checks, failures);
    return (failures || close_rc) ? 1 : 0;
}
