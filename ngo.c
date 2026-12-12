/*
 * The game's optimized copy on the card: see ngo.h.
 */
#include "ngo.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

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

/* ------------------------------------------------------------------------- */
/* .neo files                                                                 */
/* ------------------------------------------------------------------------- */
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int neo_parse(const uint8_t *hdr, uint32_t file_size, neo_info_t *info)
{
    /* the file's order P, S, M, V1, V2, C, in NGO's */
    static const uint8_t order[6] = {NGO_P, NGO_S, NGO_M1, NGO_VA, NGO_VB, NGO_C};
    if (memcmp(hdr, "NEO\1", 4) != 0)
        return 0;
    memset(info, 0, sizeof(*info));
    uint64_t at = NEO_HEADER;
    for (int i = 0; i < 6; i++)
    {
        const uint32_t n = le32(hdr + 4 + 4 * i);
        info->ofs[order[i]] = n ? (uint32_t)at : 0;
        info->size[order[i]] = n;
        at += n;
    }
    info->year = le32(hdr + 28);
    info->ngh = le32(hdr + 40);
    memcpy(info->name, hdr + 44, 33);
    memcpy(info->maker, hdr + 77, 17);
    return at <= file_size && info->size[NGO_P] && info->size[NGO_M1] && info->size[NGO_S] &&
           info->size[NGO_C] && info->size[NGO_C] % 128 == 0;
}

void neo_c_order(uint8_t *buf, uint32_t n)
{
    for (uint32_t i = 0; i + 4 <= n; i += 4)
    {
        const uint8_t t = buf[i + 1];
        buf[i + 1] = buf[i + 2];
        buf[i + 2] = t;
    }
}

void neo_set_name(const char *file, char *set, uint32_t n)
{
    size_t len = strlen(file);
    if (len > 4 && file[len - 4] == '.')
        len -= 4; /* ".neo" */
    const char *b = file, *e = file + len;
    if (len && e[-1] == ')')
    {
        const char *o = e - 1;
        while (o > file && o[-1] != '(')
            o--;
        if (o > file)
        {
            b = o;
            e = e - 1;
        }
    }
    if ((uint32_t)(e - b) >= n)
        e = b; /* too long: empty */
    memcpy(set, b, (size_t)(e - b));
    set[e - b] = 0;
}

/* the value of attribute key in the tag text t..end, "" when it has none */
static void romset_attr(const char *t, const char *end, const char *key, char *out, size_t n)
{
    const size_t kl = strlen(key);
    out[0] = 0;
    for (const char *p = t; p + kl + 2 <= end; p++)
        if ((p == t || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == '\r') && !strncmp(p, key, kl) &&
            p[kl] == '=' && p[kl + 1] == '"')
        {
            const char *v = p + kl + 2, *q = v;
            while (q < end && *q != '"')
                q++;
            const size_t l = (size_t)(q - v) < n - 1 ? (size_t)(q - v) : n - 1;
            memcpy(out, v, l);
            out[l] = 0;
            if (*key != 'v') /* not vromb_offset: the first is it; vromb_offset: the last */
                return;
        }
}

int ngo_romset(const char *xml, const char *set, ngo_romset_t *rs)
{
    memset(rs, 0, sizeof(*rs));
    for (const char *t = xml;;)
    {
        /* the next tag, past comments */
        const char *r = strstr(t, "<romset"), *c = strstr(t, "<!--");
        if (!r)
            return 0;
        if (c && c < r)
        {
            const char *e = strstr(c + 4, "-->");
            if (!e)
                return 0;
            t = e + 3;
            continue;
        }
        t = r + 7;
        if (*t != ' ' && *t != '\t' && *t != '\n' && *t != '\r')
            continue; /* <romsets> */
        const char *end = strchr(t, '>');
        if (!end)
            return 0;
        char names[256];
        romset_attr(t, end, "name", names, sizeof(names));
        int hit = !set;
        for (char *n = names; *n && !hit;)
        {
            char *comma = strchr(n, ',');
            const size_t l = comma ? (size_t)(comma - n) : strlen(n);
            hit = strlen(set) == l && !strncasecmp(n, set, l);
            n = comma ? comma + 1 : n + l;
        }
        if (!hit)
            continue;
        char *comma = strchr(names, ',');
        if (comma)
            *comma = 0;
        snprintf(rs->name, sizeof(rs->name), "%.23s", names);
        romset_attr(t, end, "altname", rs->title, sizeof(rs->title));
        romset_attr(t, end, "publisher", rs->maker, sizeof(rs->maker));
        romset_attr(t, end, "year", rs->year, sizeof(rs->year));
        char off[24];
        romset_attr(t, end, "vromb_offset", off, sizeof(off));
        rs->vromb_offset = (uint32_t)strtoul(off, NULL, 0);
        return 1;
    }
    return 0;
}

uint32_t ngo_vb_split(uint32_t *size, uint32_t table_kb, const ngo_romset_t *own, const ngo_romset_t *list)
{
    uint32_t split = table_kb * 1024u;
    if (!split && own)
        split = own->vromb_offset;
    if (!split && list)
        split = list->vromb_offset;
    if (size[NGO_VB] || !split || split >= size[NGO_VA] || split % 4096u)
        return 0;
    size[NGO_VB] = size[NGO_VA] - split;
    size[NGO_VA] = split;
    return split;
}
