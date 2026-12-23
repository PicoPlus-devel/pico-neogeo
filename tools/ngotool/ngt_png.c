/*
 * PNG pictures for ngoTool: see ngt_png.h.
 */
#include "ngt_png.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"

static uint8_t *fail(char *err, size_t errlen, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return NULL;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int paeth(int a, int b, int c)
{
    const int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

/* One (sub-)image's rows unfiltered in place: rows of 1 + stride bytes. 0: done */
static int unfilter(uint8_t *d, int rows, size_t stride, int bpp)
{
    uint8_t *prev = NULL;
    for (int y = 0; y < rows; y++)
    {
        uint8_t *row = d + (size_t)y * (stride + 1);
        const int f = row[0];
        uint8_t *p = row + 1;
        if (f > 4)
            return -1;
        for (size_t i = 0; i < stride; i++)
        {
            const int a = i >= (size_t)bpp ? p[i - bpp] : 0, b = prev ? prev[i] : 0,
                      c = prev && i >= (size_t)bpp ? prev[i - bpp] : 0;
            const int add = f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : f == 4 ? paeth(a, b, c) : 0;
            p[i] = (uint8_t)(p[i] + add);
        }
        prev = p;
    }
    return 0;
}

/* sample x of a row of samples of depth bits */
static unsigned sample(const uint8_t *p, int x, int depth)
{
    if (depth == 8)
        return p[x];
    if (depth == 16)
        return (unsigned)p[2 * x] << 8 | p[2 * x + 1];
    const int per = 8 / depth, shift = 8 - depth * (x % per + 1);
    return (p[x / per] >> shift) & ((1u << depth) - 1);
}

uint8_t *ngt_png_decode(const uint8_t *data, size_t len, int *w, int *h, char *err, size_t errlen)
{
    static const uint8_t sig[8] = {137, 'P', 'N', 'G', 13, 10, 26, 10};
    if (len < 8 + 25 || memcmp(data, sig, 8) != 0)
        return fail(err, errlen, "%s", "not a PNG file");
    uint32_t width = 0, height = 0;
    int depth = 0, type = -1, interlace = 0, npal = 0, have_hdr = 0, end = 0;
    uint8_t pal[256][4];
    unsigned key[3] = {0, 0, 0};
    int has_key = 0;
    uint8_t *idat = NULL;
    size_t nidat = 0;
    memset(pal, 255, sizeof(pal));
    for (size_t at = 8; at + 12 <= len && !end;)
    {
        const uint32_t n = be32(data + at);
        const uint8_t *t = data + at + 4, *c = data + at + 8;
        if (n > len - at - 12)
        {
            free(idat);
            return fail(err, errlen, "%s", "a PNG file cut short");
        }
        if (!memcmp(t, "IHDR", 4) && n >= 13)
        {
            width = be32(c);
            height = be32(c + 4);
            depth = c[8];
            type = c[9];
            interlace = c[12];
            have_hdr = c[10] == 0 && c[11] == 0;
        }
        else if (!memcmp(t, "PLTE", 4))
        {
            npal = (int)(n / 3 > 256 ? 256 : n / 3);
            for (int i = 0; i < npal; i++)
                pal[i][0] = c[3 * i], pal[i][1] = c[3 * i + 1], pal[i][2] = c[3 * i + 2];
        }
        else if (!memcmp(t, "tRNS", 4))
        {
            if (type == 3)
                for (uint32_t i = 0; i < n && i < 256; i++)
                    pal[i][3] = c[i];
            else if (type == 0 && n >= 2)
                key[0] = (unsigned)c[0] << 8 | c[1], has_key = 1;
            else if (type == 2 && n >= 6)
            {
                for (int k = 0; k < 3; k++)
                    key[k] = (unsigned)c[2 * k] << 8 | c[2 * k + 1];
                has_key = 1;
            }
        }
        else if (!memcmp(t, "IDAT", 4))
        {
            uint8_t *more = (uint8_t *)realloc(idat, nidat + n + 1);
            if (!more)
            {
                free(idat);
                return fail(err, errlen, "%s", "out of memory");
            }
            idat = more;
            memcpy(idat + nidat, c, n);
            nidat += n;
        }
        else if (!memcmp(t, "IEND", 4))
            end = 1;
        at += 12 + (size_t)n;
    }
    const int channels = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : type == 6 ? 4 : 0;
    const int depth_ok = type == 0   ? depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16
                         : type == 3 ? depth == 1 || depth == 2 || depth == 4 || depth == 8
                                     : depth == 8 || depth == 16;
    if (!have_hdr || !channels || !depth_ok || interlace > 1 || !width || !height || width > NGT_PNG_MAX ||
        height > NGT_PNG_MAX || !idat || (type == 3 && !npal))
    {
        free(idat);
        return fail(err, errlen, "%s", "a PNG file it does not take");
    }
    size_t raw_len = 0;
    uint8_t *raw = (uint8_t *)tinfl_decompress_mem_to_heap(idat, nidat, &raw_len, TINFL_FLAG_PARSE_ZLIB_HEADER);
    free(idat);
    if (!raw)
        return fail(err, errlen, "%s", "a PNG file whose pixels cannot be unpacked");
    const int bits = channels * depth, bpp = bits < 8 ? 1 : bits / 8;
    uint8_t *rgb = (uint8_t *)malloc((size_t)width * height * 3);
    if (!rgb)
    {
        mz_free(raw);
        return fail(err, errlen, "%s", "out of memory");
    }
    /* the passes: Adam7's seven, or the whole picture */
    static const int ax0[7] = {0, 4, 0, 2, 0, 1, 0}, ay0[7] = {0, 0, 4, 0, 2, 0, 1}, adx[7] = {8, 8, 4, 4, 2, 2, 1},
                     ady[7] = {8, 8, 8, 4, 4, 2, 2};
    size_t at = 0;
    for (int pass = 0; pass < (interlace ? 7 : 1); pass++)
    {
        const int x0 = interlace ? ax0[pass] : 0, y0 = interlace ? ay0[pass] : 0, dx = interlace ? adx[pass] : 1,
                  dy = interlace ? ady[pass] : 1;
        if ((uint32_t)x0 >= width || (uint32_t)y0 >= height)
            continue; /* a pass without pixels */
        const int pw = (int)((width - x0 + dx - 1) / dx), ph = (int)((height - y0 + dy - 1) / dy);
        const size_t stride = ((size_t)pw * bits + 7) / 8;
        if (raw_len - at < (size_t)ph * (stride + 1) || unfilter(raw + at, ph, stride, bpp) != 0)
        {
            mz_free(raw);
            free(rgb);
            return fail(err, errlen, "%s", "a PNG file whose pixels are broken");
        }
        for (int y = 0; y < ph; y++)
        {
            const uint8_t *p = raw + at + (size_t)y * (stride + 1) + 1;
            for (int x = 0; x < pw; x++)
            {
                unsigned r, g, b, a = 255;
                if (type == 3)
                {
                    const unsigned i = sample(p, x, depth);
                    r = pal[i][0], g = pal[i][1], b = pal[i][2], a = pal[i][3];
                }
                else if (type == 0 || type == 4)
                {
                    const unsigned v = sample(p, x * channels, depth);
                    const unsigned v8 = depth == 16 ? v >> 8 : depth == 8 ? v : v * 255 / ((1u << depth) - 1);
                    r = g = b = v8;
                    if (type == 4)
                        a = depth == 16 ? sample(p, x * 2 + 1, 16) >> 8 : sample(p, x * 2 + 1, 8);
                    else if (has_key && v == key[0])
                        a = 0;
                }
                else
                {
                    unsigned v[3];
                    for (int k = 0; k < 3; k++)
                        v[k] = sample(p, x * channels + k, depth);
                    r = depth == 16 ? v[0] >> 8 : v[0];
                    g = depth == 16 ? v[1] >> 8 : v[1];
                    b = depth == 16 ? v[2] >> 8 : v[2];
                    if (type == 6)
                        a = depth == 16 ? sample(p, x * 4 + 3, 16) >> 8 : sample(p, x * 4 + 3, 8);
                    else if (has_key && v[0] == key[0] && v[1] == key[1] && v[2] == key[2])
                        a = 0;
                }
                if (a != 255) /* laid over black */
                    r = (r * a + 127) / 255, g = (g * a + 127) / 255, b = (b * a + 127) / 255;
                uint8_t *o = rgb + ((size_t)(y0 + y * dy) * width + (size_t)(x0 + x * dx)) * 3;
                o[0] = (uint8_t)r, o[1] = (uint8_t)g, o[2] = (uint8_t)b;
            }
        }
        at += (size_t)ph * (stride + 1);
    }
    mz_free(raw);
    *w = (int)width;
    *h = (int)height;
    return rgb;
}

/* the overlap of source i (i * nd .. (i + 1) * nd) with destination j (j * ns .. (j + 1) * ns) */
static int64_t overlap(int i, int j, int ns, int nd)
{
    const int64_t lo = (int64_t)i * nd > (int64_t)j * ns ? (int64_t)i * nd : (int64_t)j * ns;
    const int64_t hi = (int64_t)(i + 1) * nd < (int64_t)(j + 1) * ns ? (int64_t)(i + 1) * nd : (int64_t)(j + 1) * ns;
    return hi > lo ? hi - lo : 0;
}

void ngt_png_scale(const uint8_t *rgb, int w, int sx, int sy, int sw, int sh, uint16_t *dst, int dw, int dh,
                   int dstride)
{
    /* each source row across: the weighted sums of the columns each destination column takes */
    int64_t *rows = (int64_t *)calloc((size_t)sh * dw * 3, sizeof(int64_t));
    if (!rows)
    {
        for (int k = 0; k < dh; k++)
            memset(dst + (size_t)k * dstride, 0, (size_t)dw * sizeof(uint16_t));
        return;
    }
    for (int y = 0; y < sh; y++)
        for (int j = 0; j < dw; j++)
        {
            const int i0 = (int)((int64_t)j * sw / dw), i1 = (int)(((int64_t)(j + 1) * sw + dw - 1) / dw);
            int64_t *acc = rows + ((size_t)y * dw + j) * 3;
            for (int i = i0; i < i1 && i < sw; i++)
            {
                const int64_t f = overlap(i, j, sw, dw);
                const uint8_t *p = rgb + ((size_t)(sy + y) * w + sx + i) * 3;
                acc[0] += p[0] * f, acc[1] += p[1] * f, acc[2] += p[2] * f;
            }
        }
    /* then down: each destination pixel's weighted sum of all, out of sw * sh * 255 */
    const int64_t total = (int64_t)sw * sh;
    for (int k = 0; k < dh; k++)
    {
        const int y0 = (int)((int64_t)k * sh / dh), y1 = (int)(((int64_t)(k + 1) * sh + dh - 1) / dh);
        for (int j = 0; j < dw; j++)
        {
            int64_t acc[3] = {0, 0, 0};
            for (int y = y0; y < y1 && y < sh; y++)
            {
                const int64_t f = overlap(y, k, sh, dh);
                const int64_t *r = rows + ((size_t)y * dw + j) * 3;
                acc[0] += r[0] * f, acc[1] += r[1] * f, acc[2] += r[2] * f;
            }
            unsigned v[3];
            for (int c = 0; c < 3; c++) /* to 5 bits, rounded */
                v[c] = (unsigned)((acc[c] * 31 * 2 + 255 * total) / (2 * 255 * total));
            dst[(size_t)k * dstride + j] = (uint16_t)(v[0] << 10 | v[1] << 5 | v[2]);
        }
    }
    free(rows);
}

void ngt_png_screen(const uint8_t *rgb, int w, int h, uint16_t *dst, int dw, int dh)
{
    /* the columns shown: 304 of 320 (8 a side), as much of a wider or narrower one; a 304:224 one whole */
    const int x0 = (int64_t)w * 224 == (int64_t)h * 304 ? 0 : (w + 20) / 40;
    ngt_png_scale(rgb, w, x0, 0, w - 2 * x0, h, dst, dw, dh, dw);
}

void ngt_png_fit(const uint8_t *rgb, int w, int h, uint16_t *dst, int dw, int dh)
{
    int tw = dw, th = dh;
    if ((int64_t)w * dh >= (int64_t)h * dw) /* wider than dw:dh: as wide, less high */
        th = (int)(((int64_t)h * dw * 2 + w) / (2 * (int64_t)w));
    else
        tw = (int)(((int64_t)w * dh * 2 + h) / (2 * (int64_t)h));
    th = th < 1 ? 1 : th > dh ? dh : th;
    tw = tw < 1 ? 1 : tw > dw ? dw : tw;
    memset(dst, 0, (size_t)dw * dh * sizeof(uint16_t));
    ngt_png_scale(rgb, w, 0, 0, w, h, dst + (size_t)((dh - th) / 2) * dw + (dw - tw) / 2, tw, th, dw);
}
