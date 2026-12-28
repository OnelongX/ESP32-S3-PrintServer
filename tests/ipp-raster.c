#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
#include "../main/drivers/hp1020/raster.c"

static int read_fragment(void *ctx, uint8_t *data, int length)
{
    if (length > 73)
        length = 73;
    size_t count = fread(data, 1, length, ctx);
    return ferror(ctx) ? -1 : (int)count;
}

static bool emit_page(U *data, size_t length)
{
    bool ok = fwrite(data, 1, length, stdout) == length;
    free(data);
    return ok;
}

static bool reference(bool high)
{
    Page *p = calloc(1, sizeof(*p));
    if (!p)
        return false;
    p->width = high ? HD_WIDTH : 4960;
    p->height = high ? HD_HEIGHT : 7016;
    p->stride = high ? HD_STRIDE : 624;
    p->bpp = high ? 2 : 1;
    p->buf = malloc(CAP);
    p->s.file = p;
    p->s.byte_out = output;
    bool ok = p->buf != NULL;
    for (int y = 0; ok && y < p->height; y++) {
        ok = fread(p->lines[y & 1], 1, p->width / 8, stdin) == (size_t)p->width / 8;
        if (ok)
            line(p);
    }
    int length = ok ? finish(p) : 0;
    ok = length > 0 && fwrite(p->buf, 1, length, stdout) == (size_t)length;
    free(p->buf);
    free(p);
    return ok;
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 || _setmode(_fileno(stdout), _O_BINARY) < 0)
        return 2;
#endif
    const char *mode = argc > 1 ? argv[1] : "";
    if (strcmp(mode, "dots-hd") == 0 || strcmp(mode, "dots-sd") == 0)
        return reference(strcmp(mode, "dots-hd") == 0) ? 0 : 1;
    return raster(stdin, read_fragment, emit_page, NULL, strcmp(mode, "hd") == 0) > 0 ? 0 : 1;
}
