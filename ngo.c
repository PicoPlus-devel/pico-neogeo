/*
 * The game's optimized copy on the card: see ngo.h.
 */
#include "ngo.h"

#include <stddef.h>
#include <string.h>

#include "miniz.h"
#include "neogeo/ng.h"

const char *const ngo_source[NGO_REGIONS] = {"prom", "m1rom", "srom", "crom0", "vroma0", "vromb0"};

static uint32_t aligned(uint32_t n)
{
    return (n + NGO_ALIGN - 1) & ~(NGO_ALIGN - 1);
}

static uint32_t header_crc(const ngo_header_t *h)
{
    return (uint32_t)mz_crc32(MZ_CRC32_INIT, (const unsigned char *)h, offsetof(ngo_header_t, header_crc));
}

void ngo_layout(ngo_header_t *h, const char *set, const uint32_t *size, const uint32_t *stamp)
{
    memset(h, 0, sizeof(*h));
    h->magic = NGO_MAGIC;
    h->layout = NGO_LAYOUT;
    strncpy(h->set, set, sizeof(h->set) - 1);
    uint32_t at = NGO_HEADER;
    for (int r = 0; r < NGO_REGIONS; r++)
    {
        h->ofs[r] = size[r] ? at : 0;
        h->size[r] = size[r];
        h->src_stamp[r] = stamp ? stamp[r] : 0;
        at += aligned(size[r]);
    }
    h->total = at;
}

int ngo_check(const ngo_header_t *h)
{
    if (h->magic != NGO_MAGIC || h->layout != NGO_LAYOUT || h->header_crc != header_crc(h) ||
        memchr(h->set, 0, sizeof(h->set)) == NULL)
        return 0;
    uint32_t at = NGO_HEADER;
    for (int r = 0; r < NGO_REGIONS; r++)
    {
        if (h->size[r] && h->ofs[r] != at)
            return 0;
        at += aligned(h->size[r]);
    }
    return at == h->total;
}

int ngo_same_source(const ngo_header_t *h, const uint32_t *size, const uint32_t *stamp)
{
    for (int r = 0; r < NGO_REGIONS; r++)
        if (h->size[r] != size[r] || (stamp && h->src_stamp[r] != stamp[r]))
            return 0;
    return 1;
}

const char *ngo_make(const ngo_io_t *io, ngo_header_t *h)
{
    uint8_t *const buf = io->buf;
    const uint32_t bs = io->buf_size;
    if (bs < NGO_HEADER || bs % NGO_ALIGN)
        return "no buffer";
    /* a file made before is no longer whole from here on */
    memset(buf, 0, NGO_HEADER);
    if (!io->write(io->ctx, 0, buf, NGO_HEADER))
        return "write";
    mz_ulong crc = MZ_CRC32_INIT;
    uint32_t done = NGO_HEADER;
    for (int r = 0; r < NGO_REGIONS; r++)
    {
        const uint32_t size = h->size[r], padded = aligned(size);
        for (uint32_t at = 0; at < padded; at += bs)
        {
            const uint32_t n = padded - at < bs ? padded - at : bs;
            const uint32_t have = at >= size ? 0 : (size - at < n ? size - at : n);
            if (have && !io->read(io->ctx, r, at, buf, have))
                return "read";
            memset(buf + have, 0, n - have);
            /* both have their whole units here: a piece starts on a 4 KB
             * boundary, and the sizes are multiples of 128 (C) and 32 (S) */
            if (r == NGO_C)
                ng_c_pack(buf, have & ~127u);
            else if (r == NGO_S)
                ng_s_pack(buf, have & ~31u);
            crc = mz_crc32(crc, buf, n);
            if (!io->write(io->ctx, h->ofs[r] + at, buf, n))
                return "write";
            done += n;
            if (io->progress)
                io->progress(io->ctx, done, h->total);
        }
    }
    h->data_crc = (uint32_t)crc;
    h->header_crc = header_crc(h);
    memset(buf, 0, NGO_HEADER);
    memcpy(buf, h, sizeof(*h));
    if (!io->write(io->ctx, 0, buf, NGO_HEADER))
        return "write";
    return NULL;
}
