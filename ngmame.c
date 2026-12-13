/*
 * MAME's files as the optimized copy's regions: see ngmame.h.
 */
#include "ngmame.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "miniz.h"
#include "neogeo/ng_mame.h"

#define MAX_WHERE 4
#define MAX_STEPS 96   /* a set's; the table's most is 20 */
#define MAX_FILES 64
#define NAME_LEN 64
#define IN_SIZE 8192   /* an inflated file's input, read at once */
#define SCRATCH 16384  /* a byte-wide file's piece, before it is spread out */
#define XML_MAX 65536u /* a zip's neogeo.xml */
#define POOL 4096      /* the names of a neogeo.xml's or the files' names' steps */

typedef struct
{
    char name[NAME_LEN];
    uint32_t crc, size, comp, lho, stamp;
    uint8_t method; /* 0 stored, 8 deflated; a folder's: 0 */
} entry_t;          /* a zip's file, or a folder's */

typedef struct
{
    char path[160];
    int zip;        /* 1: a zip, 0: a folder */
    uint32_t stamp; /* the zip's */
    entry_t *e;
    int n, cap;
} where_t;

typedef struct
{
    const char *name; /* the table's or the xml's ("": none) */
    uint32_t crc;     /* expected; 0: not known (a zip's own then) */
    uint32_t size;    /* the whole file */
    int where, entry; /* where it is, -1: not found */
    uint32_t data;    /* a zip's: where its data starts, 0: not read yet */
    uint32_t crc_now, crc_pos;
    int stream;       /* -1: none */
} file_t;

typedef struct
{
    uint8_t region, load, stride;
    int file;                    /* -1: FILL */
    uint32_t ofs, size, fpos, value;
} step_t;

typedef struct
{
    int file; /* -1: free */
    int h;
    uint32_t pos; /* the file's next byte */
    uint32_t lru;
    /* inflating: the window, its bytes not yet taken, the input */
    tinfl_decompressor *inf;
    uint8_t *dict, *in;
    uint32_t dict_ofs, avail_ofs, avail_n, in_ofs, in_n, src, src_end;
} stream_t;

struct ngm
{
    ngm_fs_t fs;
    where_t where[MAX_WHERE];
    int nwhere;
    file_t file[MAX_FILES];
    int nfiles;
    step_t step[MAX_STEPS];
    int nsteps;
    int kind;
    uint32_t size[NGO_REGIONS], stamp[NGO_REGIONS];
    stream_t st[NGM_STREAMS];
    uint32_t tick;
    uint8_t *scratch;
    uint8_t *pbuf;   /* the program's first pbuf_n bytes, patched (KOF98, MSLUGX) */
    uint8_t block[0x200]; /* kof98_program()'s (not on the board's small stack) */
    uint32_t pbuf_n;
    char pool[POOL]; /* names of steps not from the table */
    uint32_t pool_n;
    char name[24], title[80], year[8], maker[48];
    char err[128];
    uint32_t restarts, inflated;
};

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int fail(ngm_t *m, const char *what, const char *name)
{
    if (!m->err[0])
        snprintf(m->err, sizeof(m->err), "%s%s%s", name ? name : "", name ? ": " : "", what);
    return 0;
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

/* ------------------------------------------------------------------------- */
/* Where the files are: a zip's directory, a folder's list                    */
/* ------------------------------------------------------------------------- */
static entry_t *add_entry(ngm_t *m, where_t *w)
{
    if (w->n == w->cap)
    {
        const int cap = w->cap ? w->cap * 2 : 32;
        entry_t *e = (entry_t *)m->fs.alloc((uint32_t)cap * sizeof(entry_t));
        if (!e)
            return NULL;
        if (w->e)
        {
            memcpy(e, w->e, (size_t)w->n * sizeof(entry_t));
            m->fs.free(w->e);
        }
        w->e = e;
        w->cap = cap;
    }
    entry_t *e = &w->e[w->n++];
    memset(e, 0, sizeof(*e));
    return e;
}

static int zip_dir(ngm_t *m, where_t *w)
{
    uint32_t size = 0;
    const int h = m->fs.open(m->fs.ctx, w->path, &size, &w->stamp);
    if (h < 0)
        return 0;
    int ok = 0;
    uint8_t *buf = NULL;
    /* the end of the central directory, and a comment of up to 1 KB */
    const uint32_t tail = size < 22 + 1024 ? size : 22 + 1024;
    uint8_t eocd[22];
    if (size >= 22 && (buf = (uint8_t *)m->fs.alloc(tail)) && m->fs.read(m->fs.ctx, h, size - tail, buf, tail))
        for (int i = (int)tail - 22; i >= 0 && !ok; i--)
            if (le32(buf + i) == 0x06054b50 && (uint32_t)i + 22 + le16(buf + i + 20) == tail)
            {
                memcpy(eocd, buf + i, 22);
                ok = 1;
            }
    if (buf)
        m->fs.free(buf);
    buf = NULL;
    const uint32_t cd_size = ok ? le32(eocd + 12) : 0, cd_ofs = ok ? le32(eocd + 16) : 0;
    if (ok && (cd_size > 1024u * 1024u || cd_ofs + cd_size > size))
        ok = 0;
    if (ok && !((buf = (uint8_t *)m->fs.alloc(cd_size ? cd_size : 1)) && m->fs.read(m->fs.ctx, h, cd_ofs, buf, cd_size)))
        ok = 0;
    for (uint32_t p = 0; ok && p + 46 <= cd_size && le32(buf + p) == 0x02014b50;)
    {
        const uint8_t *c = buf + p;
        const uint16_t name_len = le16(c + 28);
        p += 46u + name_len + le16(c + 30) + le16(c + 32);
        if (p > cd_size)
            break;
        if (name_len == 0 || c[46 + name_len - 1] == '/') /* a folder */
            continue;
        entry_t *e = add_entry(m, w);
        if (!e)
        {
            ok = 0;
            break;
        }
        const int n = name_len < NAME_LEN - 1 ? name_len : NAME_LEN - 1;
        memcpy(e->name, c + 46, (size_t)n);
        e->name[n] = 0;
        e->method = (uint8_t)le16(c + 10);
        e->crc = le32(c + 16);
        e->comp = le32(c + 20);
        e->size = le32(c + 24);
        e->lho = le32(c + 42);
        e->stamp = w->stamp;
    }
    if (buf)
        m->fs.free(buf);
    m->fs.close(m->fs.ctx, h);
    return ok;
}

typedef struct
{
    ngm_t *m;
    where_t *w;
    int full;
} list_arg_t;

static void list_each(void *arg, const char *name, uint32_t size, uint32_t stamp)
{
    list_arg_t *a = (list_arg_t *)arg;
    if (a->full || strlen(name) >= NAME_LEN)
        return;
    entry_t *e = add_entry(a->m, a->w);
    if (!e)
    {
        a->full = 1;
        return;
    }
    strcpy(e->name, name);
    e->size = size;
    e->stamp = stamp;
}

static int folder_list(ngm_t *m, where_t *w)
{
    list_arg_t a = {m, w, 0};
    return m->fs.list(m->fs.ctx, w->path, list_each, &a) && !a.full;
}

/* the file's place: in a zip by its CRC and size (or its name when the CRC
 * is not known), in a folder by its name, else by its name without the
 * extension and its size when only one file has those */
static int find_file(ngm_t *m, file_t *f)
{
    const char *fname = base_name(f->name);
    for (int i = 0; i < m->nwhere; i++)
    {
        where_t *w = &m->where[i];
        for (int j = 0; j < w->n; j++)
        {
            const entry_t *e = &w->e[j];
            const int by_crc = w->zip && f->crc;
            if (by_crc ? e->crc == f->crc && e->size == f->size
                       : fname[0] && !strcasecmp(base_name(e->name), fname) && (!f->size || e->size == f->size))
            {
                f->where = i;
                f->entry = j;
                return 1;
            }
        }
    }
    const char *dot = strrchr(fname, '.');
    const size_t stem = dot ? (size_t)(dot - fname) : strlen(fname);
    for (int i = 0; i < m->nwhere && stem; i++)
    {
        where_t *w = &m->where[i];
        int hit = -1, hits = 0;
        for (int j = 0; j < w->n && !w->zip; j++)
        {
            const char *en = w->e[j].name, *ed = strrchr(en, '.');
            const size_t es = ed ? (size_t)(ed - en) : strlen(en);
            if (es == stem && !strncasecmp(en, fname, stem) && w->e[j].size == f->size)
            {
                hit = j;
                hits++;
            }
        }
        if (hits == 1)
        {
            f->where = i;
            f->entry = hit;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Reading a file: as it lies, or inflated, its CRC on the way               */
/* ------------------------------------------------------------------------- */
static void stream_drop(ngm_t *m, stream_t *s)
{
    if (s->file < 0)
        return;
    m->fs.close(m->fs.ctx, s->h);
    if (s->inf)
        m->fs.free(s->inf);
    if (s->dict)
        m->fs.free(s->dict);
    if (s->in)
        m->fs.free(s->in);
    m->file[s->file].stream = -1;
    memset(s, 0, sizeof(*s));
    s->file = -1;
}

static void inflate_start(ngm_t *m, stream_t *s, const file_t *f)
{
    const entry_t *e = &m->where[f->where].e[f->entry];
    tinfl_init(s->inf);
    s->pos = 0;
    s->dict_ofs = s->avail_ofs = s->avail_n = s->in_ofs = s->in_n = 0;
    s->src = f->data;
    s->src_end = f->data + e->comp;
}

static stream_t *stream_get(ngm_t *m, int fi)
{
    file_t *f = &m->file[fi];
    if (f->stream >= 0)
    {
        m->st[f->stream].lru = ++m->tick;
        return &m->st[f->stream];
    }
    int k = 0;
    for (int i = 0; i < NGM_STREAMS; i++)
        if (m->st[i].file < 0 || (m->st[k].file >= 0 && m->st[i].lru < m->st[k].lru))
            k = i;
    stream_t *s = &m->st[k];
    stream_drop(m, s);
    const where_t *w = &m->where[f->where];
    const entry_t *e = &w->e[f->entry];
    char path[sizeof(w->path) + NAME_LEN + 1];
    if (w->zip)
        snprintf(path, sizeof(path), "%s", w->path);
    else
        snprintf(path, sizeof(path), "%s/%s", w->path, e->name);
    uint32_t size = 0, stamp = 0;
    s->h = m->fs.open(m->fs.ctx, path, &size, &stamp);
    if (s->h < 0)
    {
        fail(m, "cannot be opened", e->name);
        return NULL;
    }
    s->file = fi;
    f->stream = k;
    s->lru = ++m->tick;
    if (w->zip && !f->data)
    {
        uint8_t lh[30];
        if (!m->fs.read(m->fs.ctx, s->h, e->lho, lh, 30) || le32(lh) != 0x04034b50)
        {
            stream_drop(m, s);
            fail(m, "broken zip", e->name);
            return NULL;
        }
        f->data = e->lho + 30u + le16(lh + 26) + le16(lh + 28);
    }
    if (w->zip && e->method == 8)
    {
        s->inf = (tinfl_decompressor *)m->fs.alloc(sizeof(tinfl_decompressor));
        s->dict = (uint8_t *)m->fs.alloc(TINFL_LZ_DICT_SIZE);
        s->in = (uint8_t *)m->fs.alloc(IN_SIZE);
        if (!s->inf || !s->dict || !s->in)
        {
            stream_drop(m, s);
            fail(m, "out of memory", e->name);
            return NULL;
        }
        inflate_start(m, s, f);
        if (f->crc_pos)
            m->restarts++; /* read before: inflated again from its start */
    }
    else if (w->zip && (e->method != 0 || e->comp != e->size))
    {
        stream_drop(m, s);
        fail(m, "packed in a way not read here", e->name);
        return NULL;
    }
    return s;
}

/* the file's bytes from pos on, in order: its CRC, checked at its end */
static int crc_feed(ngm_t *m, file_t *f, uint32_t pos, const uint8_t *p, uint32_t n)
{
    if (f->crc_pos >= pos && f->crc_pos < pos + n)
    {
        const uint32_t k = pos + n - f->crc_pos;
        f->crc_now = (uint32_t)mz_crc32(f->crc_now, p + (f->crc_pos - pos), k);
        f->crc_pos += k;
        if (f->crc_pos == f->size && f->crc && f->crc_now != f->crc)
        {
            char what[48];
            snprintf(what, sizeof(what), "wrong CRC %08x, not %08x", (unsigned)f->crc_now, (unsigned)f->crc);
            return fail(m, what, m->where[f->where].e[f->entry].name);
        }
    }
    return 1;
}

/* the window's next bytes; 0: failed */
static int inflate_more(ngm_t *m, stream_t *s, file_t *f)
{
    for (;;)
    {
        if (!s->in_n && s->src < s->src_end)
        {
            const uint32_t k = s->src_end - s->src < IN_SIZE ? s->src_end - s->src : IN_SIZE;
            if (!m->fs.read(m->fs.ctx, s->h, s->src, s->in, k))
                return fail(m, "cannot be read", m->where[f->where].e[f->entry].name);
            s->src += k;
            s->in_ofs = 0;
            s->in_n = k;
        }
        size_t in_bytes = s->in_n, out_bytes = TINFL_LZ_DICT_SIZE - s->dict_ofs;
        const tinfl_status st =
            tinfl_decompress(s->inf, s->in + s->in_ofs, &in_bytes, s->dict, s->dict + s->dict_ofs, &out_bytes,
                             s->src < s->src_end ? TINFL_FLAG_HAS_MORE_INPUT : 0);
        s->in_ofs += (uint32_t)in_bytes;
        s->in_n -= (uint32_t)in_bytes;
        if (out_bytes)
        {
            s->avail_ofs = s->dict_ofs;
            s->avail_n = (uint32_t)out_bytes;
            s->dict_ofs = (s->dict_ofs + (uint32_t)out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
            m->inflated += (uint32_t)out_bytes;
            return crc_feed(m, f, s->pos, s->dict + s->avail_ofs, s->avail_n);
        }
        if (st < 0)
            return fail(m, "broken (inflate)", m->where[f->where].e[f->entry].name);
        if (st == TINFL_STATUS_DONE || (!in_bytes && s->in_n) || (!s->in_n && s->src >= s->src_end))
            return fail(m, "shorter than it says", m->where[f->where].e[f->entry].name);
    }
}

/* the file's bytes [pos, pos + n) into dst; dst NULL: read past them */
static int file_read(ngm_t *m, int fi, uint32_t pos, uint8_t *dst, uint32_t n)
{
    file_t *f = &m->file[fi];
    if (pos > f->size || n > f->size - pos)
        return fail(m, "read beyond its end", f->name);
    stream_t *s = stream_get(m, fi);
    if (!s)
        return 0;
    if (!s->inf)
    {
        /* as it lies: the bytes before pos first while its CRC is not whole
         * up to there, so that it stays whole */
        const uint32_t base = m->where[f->where].zip ? f->data : 0;
        const uint32_t end = pos + n;
        uint32_t at = f->crc_pos < pos ? f->crc_pos : pos;
        while (at < end)
        {
            const int want = dst && at >= pos;
            const int need = at == f->crc_pos && f->crc_pos < f->size;
            if (!want && !need)
            {
                /* neither asked for nor for the CRC: on to where either begins */
                uint32_t to = end;
                if (f->crc_pos > at && f->crc_pos < to)
                    to = f->crc_pos;
                if (dst && pos > at && pos < to)
                    to = pos;
                at = to;
                continue;
            }
            uint32_t k = end - at;
            if (at < pos && k > pos - at)
                k = pos - at;
            if (!want && k > SCRATCH)
                k = SCRATCH;
            uint8_t *to = want ? dst + (at - pos) : m->scratch;
            if (!m->fs.read(m->fs.ctx, s->h, base + at, to, k))
                return fail(m, "cannot be read", f->name);
            if (!crc_feed(m, f, at, to, k))
                return 0;
            at += k;
        }
        s->pos = end;
    }
    else
    {
        if (pos < s->pos)
        {
            /* back: inflated again from its start */
            inflate_start(m, s, f);
            m->restarts++;
        }
        while (n)
        {
            if (!s->avail_n)
            {
                if (!inflate_more(m, s, f))
                    return 0;
                continue;
            }
            uint32_t k = s->avail_n;
            if (pos > s->pos)
            {
                if (k > pos - s->pos)
                    k = pos - s->pos;
            }
            else
            {
                if (k > n)
                    k = n;
                if (dst)
                {
                    memcpy(dst, s->dict + s->avail_ofs, k);
                    dst += k;
                }
                pos += k;
                n -= k;
            }
            s->pos += k;
            s->avail_ofs += k;
            s->avail_n -= k;
        }
    }
    if (s->pos == f->size && f->crc_pos == f->size)
        stream_drop(m, s); /* done with it */
    return 1;
}

/* ------------------------------------------------------------------------- */
/* The regions                                                                */
/* ------------------------------------------------------------------------- */
/* region r's bytes [at, at + n) as the steps load them */
static int region_src(ngm_t *m, int r, uint32_t at, uint8_t *buf, uint32_t n)
{
    memset(buf, 0, n);
    for (int i = 0; i < m->nsteps; i++)
    {
        const step_t *s = &m->step[i];
        if (s->region != r || s->load == NG_ML_IGNORE || at + n <= s->ofs)
            continue;
        if (s->load == NG_ML_FILL)
        {
            const uint32_t a = at > s->ofs ? at : s->ofs, b = at + n < s->ofs + s->size ? at + n : s->ofs + s->size;
            if (a < b)
                memset(buf + (a - at), (int)(s->value & 0xff), b - a);
            continue;
        }
        const uint32_t st = s->stride;
        uint32_t k0 = at > s->ofs ? (at - s->ofs + st - 1) / st : 0;
        uint32_t k1 = (at + n - 1 - s->ofs) / st + 1;
        if (k1 > s->size)
            k1 = s->size;
        if (k0 >= k1)
            continue;
        if (st == 1)
        {
            if (!file_read(m, s->file, s->fpos + k0, buf + (s->ofs + k0 - at), k1 - k0))
                return 0;
            continue;
        }
        while (k0 < k1)
        {
            const uint32_t k = k1 - k0 < SCRATCH ? k1 - k0 : SCRATCH;
            if (!file_read(m, s->file, s->fpos + k0, m->scratch, k))
                return 0;
            uint8_t *d = buf + (s->ofs + k0 * st - at);
            for (uint32_t j = 0; j < k; j++, d += st)
                *d = m->scratch[j];
            k0 += k;
        }
    }
    return 1;
}

/* every file read to its end, so that all their CRCs are checked */
static int finish(ngm_t *m)
{
    for (int i = 0; i < m->nfiles; i++)
    {
        file_t *f = &m->file[i];
        if (f->crc_pos < f->size && !file_read(m, i, f->crc_pos, NULL, f->size - f->crc_pos))
            return 0;
    }
    return 1;
}

int ngm_read(void *ctx, int r, uint32_t ofs, void *out, uint32_t n)
{
    ngm_t *m = (ngm_t *)ctx;
    uint8_t *buf = (uint8_t *)out;
    if (m->err[0] || r < 0 || r >= NGO_REGIONS || ofs > m->size[r] || n > m->size[r] - ofs)
        return fail(m, "read outside the regions", NULL);
    const uint32_t end = ofs + n;
    uint8_t *const start = buf;
    while (ofs < end)
    {
        uint32_t k = end - ofs;
        if (r == NGO_P && ofs < m->pbuf_n)
        {
            if (k > m->pbuf_n - ofs)
                k = m->pbuf_n - ofs;
            memcpy(buf, m->pbuf + ofs, k);
        }
        else if (r == NGO_P && m->kind == NG_MAME_KOF98 && ofs < 0x500000)
        {
            /* MAME's memmove: 0x100000-0x4fffff from 0x200000 on */
            if (k > 0x500000 - ofs)
                k = 0x500000 - ofs;
            if (!region_src(m, r, ofs + 0x100000, buf, k))
                return 0;
        }
        else if (!region_src(m, r, ofs, buf, k))
            return 0;
        buf += k;
        ofs += k;
    }
    /* the graphics: MAME's byte order (C1, C2, C1, C2) is the .neo's; the
     * copy is made from Darksoft's (ngo.h); the pieces start at multiples of 4 */
    if (r == NGO_C)
        neo_c_order(start, n);
    /* the copy's last bytes: all CRCs whole before its header is written */
    int last = NGO_REGIONS - 1;
    while (last > 0 && !m->size[last])
        last--;
    if (r == last && end == m->size[r] && !finish(m))
        return 0;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* The program's patches                                                      */
/* ------------------------------------------------------------------------- */
static uint16_t word(const uint8_t *p, uint32_t i) /* the 68000's word i: the files store it byte-swapped */
{
    return (uint16_t)(p[2 * i] | p[2 * i + 1] << 8);
}

static void put_word(uint8_t *p, uint32_t i, uint16_t v)
{
    p[2 * i] = (uint8_t)v;
    p[2 * i + 1] = (uint8_t)(v >> 8);
}

/* MAME's kof98_prot_device::decrypt_68k (BSD-3-Clause) on the first 2 MB,
 * block by block (each 512 bytes from themselves and the same 512 a MB on),
 * then Darksoft's patch for the protection's check */
static int kof98_program(ngm_t *m, uint8_t *b)
{
    static const uint32_t sec[] = {0x000000, 0x100000, 0x000004, 0x100004, 0x10000a, 0x00000a, 0x10000e, 0x00000e};
    static const uint32_t pos[] = {0x000, 0x004, 0x00a, 0x00e};
    uint8_t *const tmp = m->block;
    for (uint32_t i = 0x800; i < 0x100000; i += 0x200)
    {
        memcpy(tmp, b + i, sizeof(m->block));
#define DST(x) ((x) >= 0x100000 ? b + (x) : tmp + ((x) - i))
        for (uint32_t j = 0; j < 0x100; j += 0x10)
        {
            for (uint32_t k = 0; k < 16; k += 2)
            {
                memcpy(b + i + j + k, DST(i + j + sec[k / 2] + 0x100), 2);
                memcpy(b + i + j + k + 0x100, DST(i + j + sec[k / 2]), 2);
            }
            if (i >= 0x080000 && i < 0x0c0000)
                for (int k = 0; k < 4; k++)
                {
                    memcpy(b + i + j + pos[k], DST(i + j + pos[k]), 2);
                    memcpy(b + i + j + pos[k] + 0x100, DST(i + j + pos[k] + 0x100), 2);
                }
            else if (i >= 0x0c0000)
                for (int k = 0; k < 4; k++)
                {
                    memcpy(b + i + j + pos[k], DST(i + j + pos[k] + 0x100), 2);
                    memcpy(b + i + j + pos[k] + 0x100, DST(i + j + pos[k]), 2);
                }
        }
        memcpy(b + i + 0x000, DST(i + 0x000000), 2);
        memcpy(b + i + 0x002, DST(i + 0x100000), 2);
        memcpy(b + i + 0x100, DST(i + 0x000100), 2);
        memcpy(b + i + 0x102, DST(i + 0x100100), 2);
#undef DST
    }
    if (word(b, 0xf6366 / 2) != 0x6000)
        return fail(m, "not the program Darksoft's patch is for", "kof98");
    put_word(b, 0xf6366 / 2, 0x1c00);
    return 1;
}

/* older MAME's patch (mslugx_install_protection): the protection's checks
 * out; Darksoft's besides: its chip's address (lea $2fffe0) moved to
 * 0xe00000 */
static void mslugx_program(uint8_t *b)
{
    for (uint32_t i = 0; i < 0x100000 / 2 - 4; i++)
        if (word(b, i) == 0x0243 && word(b, i + 1) == 0x0001 && word(b, i + 2) == 0x6600)
        {
            put_word(b, i + 2, 0x4e71);
            put_word(b, i + 3, 0x4e71);
        }
    static const uint16_t nop[] = {0x3bdc, 0x3bde, 0x3be0, 0x3c0c, 0x3c0e, 0x3c10, 0x3c36, 0x3c38};
    for (int i = 0; i < 8; i++)
        put_word(b, nop[i] / 2, 0x4e71);
    for (uint32_t i = 0; i < 0x100000 / 2 - 1; i++)
        if (word(b, i) == 0x002f && word(b, i + 1) == 0xffe0)
        {
            put_word(b, i, 0x00e0);
            put_word(b, i + 1, 0x0000);
        }
}

int ngm_patch_needed(int kind)
{
    return kind == NG_MAME_KOF98 || kind == NG_MAME_MSLUGX;
}

void ngm_patch_program(int kind, uint8_t *p)
{
    if (kind == NG_MAME_KOF98 && word(p, 0xf6366 / 2) == 0x6000)
        put_word(p, 0xf6366 / 2, 0x1c00);
    else if (kind == NG_MAME_MSLUGX)
        mslugx_program(p);
}

static int patch_program(ngm_t *m)
{
    if (m->kind != NG_MAME_KOF98 && m->kind != NG_MAME_MSLUGX)
        return 1;
    const uint32_t need = m->kind == NG_MAME_KOF98 ? 0x600000 : 0x100000;
    if (m->size[NGO_P] < need)
        return fail(m, "program too small for its patch", NULL);
    const uint32_t src = m->kind == NG_MAME_KOF98 ? 0x200000 : 0x100000;
    if (!(m->pbuf = (uint8_t *)m->fs.alloc(src)))
        return fail(m, "out of memory (program)", NULL);
    if (!region_src(m, NGO_P, 0, m->pbuf, src))
        return 0;
    if (m->kind == NG_MAME_KOF98)
    {
        if (!kof98_program(m, m->pbuf))
            return 0;
    }
    else
        mslugx_program(m->pbuf);
    m->pbuf_n = 0x100000;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* The steps: from the table, a neogeo.xml, or the files' names              */
/* ------------------------------------------------------------------------- */
static const char *pool_add(ngm_t *m, const char *s, size_t n)
{
    if (m->pool_n + n + 1 > POOL)
        return "";
    char *p = m->pool + m->pool_n;
    memcpy(p, s, n);
    p[n] = 0;
    m->pool_n += (uint32_t)n + 1;
    return p;
}

/* a step: a file's first piece (FILE, BYTE16, BYTE32), more of the last
 * one (CONTINUE, IGNORE), or a FILL */
static int add_step(ngm_t *m, int region, int load, uint32_t ofs, uint32_t size, uint32_t crc, const char *name)
{
    if (m->nsteps == MAX_STEPS)
        return fail(m, "too many files", NULL);
    step_t *s = &m->step[m->nsteps];
    memset(s, 0, sizeof(*s));
    s->region = (uint8_t)region;
    s->load = (uint8_t)load;
    s->ofs = ofs;
    s->size = size;
    s->file = -1;
    s->stride = 1;
    if (load == NG_ML_FILL)
        s->value = crc;
    else if (load == NG_ML_CONTINUE || load == NG_ML_IGNORE)
    {
        int last = -1;
        for (int i = m->nsteps - 1; i >= 0 && last < 0; i--)
            if (m->step[i].file >= 0)
                last = i;
        if (last < 0)
            return fail(m, "a piece without its file", NULL);
        file_t *f = &m->file[m->step[last].file];
        s->file = m->step[last].file;
        s->stride = m->step[last].stride;
        s->fpos = f->size;
        f->size += size;
    }
    else
    {
        if (m->nfiles == MAX_FILES)
            return fail(m, "too many files", NULL);
        file_t *f = &m->file[m->nfiles];
        memset(f, 0, sizeof(*f));
        f->name = name ? name : "";
        f->crc = crc;
        f->size = size;
        f->where = f->entry = f->stream = -1;
        s->file = m->nfiles++;
        s->stride = load == NG_ML_BYTE16 ? 2 : load == NG_ML_BYTE32 ? 4 : 1;
    }
    m->nsteps++;
    return 1;
}

static int table_steps(ngm_t *m, int first, int count)
{
    if (first < 0 || count <= 0 || first + count > NG_MAME_STEP_COUNT)
        return fail(m, "no such set in the table", NULL);
    for (int i = first; i < first + count; i++)
    {
        const ng_mame_step_t *t = &ng_mame_steps[i];
        if (!add_step(m, t->region, t->load, t->offset, t->size, t->crc, t->name == 0xffff ? NULL : ng_mame_names + t->name))
            return 0;
    }
    return 1;
}

/* attribute key of the tag at t (up to its '>') into out; 0: none */
static int attr(const char *t, const char *key, char *out, size_t len)
{
    const char *end = strchr(t, '>');
    const size_t kl = strlen(key);
    for (const char *p = t + 1; end && p < end; p++)
        if ((p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == '\r') && !strncmp(p, key, kl) &&
            p[kl] == '=' && p[kl + 1] == '"')
        {
            const char *v = p + kl + 2, *q = strchr(v, '"');
            if (!q || q > end)
                return 0;
            const size_t n = (size_t)(q - v) < len - 1 ? (size_t)(q - v) : len - 1;
            memcpy(out, v, n);
            out[n] = 0;
            return 1;
        }
    return 0;
}

/* <tag>text</tag> within [p, end) into out, the basic entities decoded */
static void element(const char *p, const char *end, const char *tag, char *out, size_t len)
{
    char open[24], close[24];
    snprintf(open, sizeof(open), "<%s>", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    out[0] = 0;
    const char *a = strstr(p, open), *b;
    if (!a || a > end || !(b = strstr(a, close)) || b > end)
        return;
    a += strlen(open);
    size_t n = 0;
    static const char *const ent[][2] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
    while (a < b && n + 1 < len)
    {
        int hit = 0;
        for (int i = 0; i < 5 && !hit; i++)
            if (!strncmp(a, ent[i][0], strlen(ent[i][0])))
            {
                out[n++] = ent[i][1][0];
                a += strlen(ent[i][0]);
                hit = 1;
            }
        if (!hit)
            out[n++] = *a++;
    }
    out[n] = 0;
}

static uint32_t num(const char *s)
{
    return (uint32_t)strtoul(s, NULL, 0);
}

/* the first <software> of a neogeo.xml (MAME's software list's form) */
static int xml_steps(ngm_t *m, const char *x)
{
    const char *sw = strstr(x, "<software");
    const char *sw_end = sw ? strstr(sw, "</software>") : NULL;
    if (!sw || !sw_end)
        return fail(m, "no <software> in it", "neogeo.xml");
    attr(sw, "name", m->name, sizeof(m->name));
    element(sw, sw_end, "description", m->title, sizeof(m->title));
    element(sw, sw_end, "year", m->year, sizeof(m->year));
    element(sw, sw_end, "publisher", m->maker, sizeof(m->maker));
    for (const char *p = strstr(sw, "<dataarea"); p && p < sw_end; p = strstr(p + 1, "<dataarea"))
    {
        const char *end = strstr(p, "</dataarea>");
        char area[32];
        if (!end || !attr(p, "name", area, sizeof(area)))
            return fail(m, "a broken <dataarea>", "neogeo.xml");
        int reg;
        if (!strcmp(area, "maincpu"))
            reg = NG_MR_P;
        else if (!strcmp(area, "audiocpu"))
            reg = NG_MR_M1;
        else if (!strcmp(area, "fixed"))
            reg = NG_MR_S;
        else if (!strcmp(area, "sprites"))
            reg = NG_MR_C;
        else if (!strcmp(area, "ymsnd:adpcma"))
            reg = NG_MR_VA;
        else if (!strcmp(area, "ymsnd:adpcmb"))
            reg = NG_MR_VB;
        else if (!strcmp(area, "mcu"))
            continue;
        else
            return fail(m, "an encrypted set (not read yet)", "neogeo.xml");
        int last_byte16 = 0; /* the last file: the program's byte-wide */
        for (const char *q = strstr(p, "<rom"); q && q < end; q = strstr(q + 1, "<rom"))
        {
            char name[NAME_LEN] = "", size[16] = "", ofs[16] = "0", crc[16] = "0", flag[24] = "", value[8] = "0",
                 status[16] = "";
            attr(q, "name", name, sizeof(name));
            attr(q, "size", size, sizeof(size));
            attr(q, "offset", ofs, sizeof(ofs));
            attr(q, "crc", crc, sizeof(crc));
            attr(q, "loadflag", flag, sizeof(flag));
            attr(q, "value", value, sizeof(value));
            attr(q, "status", status, sizeof(status));
            const uint32_t sz = num(size), o = num(ofs);
            int ok;
            if (!strcmp(flag, "fill") || !strcmp(status, "nodump"))
                ok = add_step(m, reg, NG_ML_FILL, o, sz, num(value), NULL);
            else if (!strcmp(flag, "ignore"))
                ok = add_step(m, reg, NG_ML_IGNORE, 0, sz, 0, NULL);
            else if (!strcmp(flag, "continue"))
                ok = add_step(m, reg, NG_ML_CONTINUE, last_byte16 ? o ^ 1 : o, sz, 0, NULL);
            else
            {
                int load = -1;
                if (reg == NG_MR_P && !strcmp(flag, "load16_word_swap"))
                    load = NG_ML_FILE;
                else if ((reg == NG_MR_P || reg == NG_MR_C) && !strcmp(flag, "load16_byte"))
                    load = NG_ML_BYTE16;
                else if (reg == NG_MR_C && !strcmp(flag, "load32_byte"))
                    load = NG_ML_BYTE32;
                else if (!flag[0] && reg != NG_MR_P && reg != NG_MR_C)
                    load = NG_ML_FILE;
                if (load < 0)
                    return fail(m, "a file loaded in a way not handled", name);
                last_byte16 = reg == NG_MR_P && load == NG_ML_BYTE16;
                ok = add_step(m, reg, load, last_byte16 ? o ^ 1 : o, sz, (uint32_t)strtoul(crc, NULL, 16),
                              pool_add(m, name, strlen(name)));
            }
            if (!ok)
                return 0;
        }
    }
    return 1;
}

/* a set without a table entry or a neogeo.xml: the usual names of its
 * files, in its own zip or folder: *.p1, *.p2 (or .sp2) one after the
 * other, *.s1, *.m1, *.v1... one after the other, *.c1 and *.c2 (and so
 * on) in pairs, byte by byte. A file in a zip's subfolder is another
 * version's (a merged zip's clone, such as neopong's neoponga/) and is left
 * out. */
static const char *own_ext(const char *name)
{
    return strchr(name, '/') ? NULL : strrchr(name, '.');
}

static int name_steps(ngm_t *m)
{
    const where_t *w = &m->where[0];
    static const char *const pk[] = {"p1", "p2", "sp2"};
    uint32_t at = 0;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < w->n; j++)
        {
            const char *d = own_ext(w->e[j].name);
            if (d && !strcasecmp(d + 1, pk[i]))
            {
                const char *n = base_name(w->e[j].name);
                if (!add_step(m, NG_MR_P, NG_ML_FILE, at, w->e[j].size, 0, pool_add(m, n, strlen(n))))
                    return 0;
                at += w->e[j].size;
            }
        }
    static const struct
    {
        char ext;
        int region;
    } one[] = {{'s', NG_MR_S}, {'m', NG_MR_M1}, {'v', NG_MR_VA}};
    for (int k = 0; k < 3; k++)
    {
        at = 0;
        for (int i = 1; i <= 9; i++)
            for (int j = 0; j < w->n; j++)
            {
                const char *d = own_ext(w->e[j].name);
                char ext[4] = {one[k].ext, (char)('0' + i), 0, 0};
                if (d && !strcasecmp(d + 1, ext))
                {
                    const char *n = base_name(w->e[j].name);
                    if (!add_step(m, one[k].region, NG_ML_FILE, at, w->e[j].size, 0, pool_add(m, n, strlen(n))))
                        return 0;
                    at += w->e[j].size;
                }
            }
    }
    at = 0;
    for (int i = 1; i <= 15; i += 2)
    {
        int a = -1, b = -1;
        for (int j = 0; j < w->n; j++)
        {
            const char *d = own_ext(w->e[j].name);
            char ea[16], eb[16];
            snprintf(ea, sizeof(ea), "c%d", i);
            snprintf(eb, sizeof(eb), "c%d", i + 1);
            if (d && !strcasecmp(d + 1, ea))
                a = j;
            if (d && !strcasecmp(d + 1, eb))
                b = j;
        }
        if (a < 0 || b < 0 || w->e[a].size != w->e[b].size)
            break;
        const char *na = base_name(w->e[a].name), *nb = base_name(w->e[b].name);
        if (!add_step(m, NG_MR_C, NG_ML_BYTE16, at, w->e[a].size, 0, pool_add(m, na, strlen(na))) ||
            !add_step(m, NG_MR_C, NG_ML_BYTE16, at + 1, w->e[b].size, 0, pool_add(m, nb, strlen(nb))))
            return 0;
        at += 2 * w->e[a].size;
    }
    return 1;
}

/* a zip's neogeo.xml, whole, NUL-terminated; NULL: none */
static char *zip_xml(ngm_t *m)
{
    const where_t *w = &m->where[0];
    const entry_t *e = NULL;
    for (int j = 0; j < w->n && !e; j++)
    {
        const char *n = base_name(w->e[j].name);
        const size_t l = strlen(n);
        if (l > 4 && !strcasecmp(n + l - 4, ".xml") && w->e[j].size < XML_MAX && (w->e[j].method == 0 || w->e[j].method == 8))
            e = &w->e[j];
    }
    if (!w->zip || !e)
        return NULL;
    uint32_t size = 0, stamp = 0;
    const int h = m->fs.open(m->fs.ctx, w->path, &size, &stamp);
    if (h < 0)
        return NULL;
    char *x = (char *)m->fs.alloc(e->size + 1);
    uint8_t *in = (uint8_t *)m->fs.alloc(e->comp ? e->comp : 1);
    tinfl_decompressor *inf = (tinfl_decompressor *)m->fs.alloc(sizeof(tinfl_decompressor));
    uint8_t lh[30];
    int ok = x && in && inf && m->fs.read(m->fs.ctx, h, e->lho, lh, 30) && le32(lh) == 0x04034b50 &&
             m->fs.read(m->fs.ctx, h, e->lho + 30u + le16(lh + 26) + le16(lh + 28), in, e->comp);
    if (ok && e->method == 0)
        ok = e->comp == e->size && (memcpy(x, in, e->size), 1);
    else if (ok)
    {
        tinfl_init(inf);
        size_t in_n = e->comp, out_n = e->size;
        ok = tinfl_decompress(inf, in, &in_n, (uint8_t *)x, (uint8_t *)x, &out_n,
                              TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) == TINFL_STATUS_DONE &&
             out_n == e->size;
    }
    ok = ok && (uint32_t)mz_crc32(MZ_CRC32_INIT, (const uint8_t *)x, e->size) == e->crc;
    if (inf)
        m->fs.free(inf);
    if (in)
        m->fs.free(in);
    m->fs.close(m->fs.ctx, h);
    if (!ok)
    {
        if (x)
            m->fs.free(x);
        return NULL;
    }
    x[e->size] = 0;
    return x;
}

/* ------------------------------------------------------------------------- */
ngm_t *ngm_open(const ngm_fs_t *fs, int first, int count, int kind, const char *const *where, int nwhere, int probe,
                char *err, uint32_t errlen)
{
    ngm_t *m = (ngm_t *)fs->alloc(sizeof(ngm_t));
    if (!m)
    {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    memset(m, 0, sizeof(*m));
    m->fs = *fs;
    m->kind = kind;
    for (int i = 0; i < NGM_STREAMS; i++)
        m->st[i].file = -1;
    int ok = 1;
    if (kind == NG_MAME_LATER)
        ok = fail(m, "an encrypted set: use its Darksoft, MiSTer or NeoSD version", NULL);
    for (int i = 0; ok && i < nwhere && m->nwhere < MAX_WHERE; i++)
    {
        where_t *w = &m->where[m->nwhere];
        snprintf(w->path, sizeof(w->path), "%s", where[i]);
        const size_t l = strlen(w->path);
        w->zip = l > 4 && !strcasecmp(w->path + l - 4, ".zip");
        if (w->zip ? zip_dir(m, w) : folder_list(m, w))
            m->nwhere++;
        else
        {
            if (w->e)
                m->fs.free(w->e);
            memset(w, 0, sizeof(*w));
            if (i == 0)
                ok = fail(m, "cannot be read", where[0]);
        }
    }
    if (ok && !(m->scratch = (uint8_t *)m->fs.alloc(SCRATCH)))
        ok = fail(m, "out of memory", NULL);
    /* the steps */
    if (ok && count > 0)
        ok = table_steps(m, first, count);
    else if (ok)
    {
        char *x = zip_xml(m);
        if (x)
        {
            ok = xml_steps(m, x);
            m->fs.free(x);
        }
        else
            ok = name_steps(m);
    }
    /* the files */
    if (ok)
    {
        char missing[96] = "";
        int nmiss = 0;
        for (int i = 0; i < m->nfiles; i++)
        {
            file_t *f = &m->file[i];
            if (!find_file(m, f))
            {
                if (nmiss++ < 3)
                    snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s%s", nmiss > 1 ? ", " : "",
                             f->name[0] ? f->name : "?");
                continue;
            }
            const where_t *w = &m->where[f->where];
            if (!f->crc && w->zip)
                f->crc = w->e[f->entry].crc;
            if (!f->size)
                f->size = w->e[f->entry].size;
        }
        if (nmiss)
        {
            char what[128];
            snprintf(what, sizeof(what), "%d file%s missing: %s%s", nmiss, nmiss > 1 ? "s" : "", missing,
                     nmiss > 3 ? ", ..." : "");
            ok = fail(m, what, NULL);
        }
    }
    /* the regions: as far as their steps load */
    for (int i = 0; ok && i < m->nsteps; i++)
    {
        const step_t *s = &m->step[i];
        if (s->load == NG_ML_IGNORE || !s->size)
            continue;
        const uint32_t end = s->ofs + (s->size - 1) * s->stride + 1;
        if (end > m->size[s->region])
            m->size[s->region] = end;
        if (s->file >= 0)
        {
            const where_t *w = &m->where[m->file[s->file].where];
            const uint32_t st = w->zip ? w->stamp : w->e[m->file[s->file].entry].stamp;
            if (st > m->stamp[s->region])
                m->stamp[s->region] = st;
        }
    }
    if (ok && (!m->size[NGO_P] || !m->size[NGO_M1] || !m->size[NGO_S] || !m->size[NGO_C] || !m->size[NGO_VA]))
        ok = fail(m, "not a whole cartridge (program, Z80, fix layer, graphics and samples)", NULL);
    if (ok && !probe)
        ok = patch_program(m);
    if (!ok)
    {
        snprintf(err, errlen, "%s", m->err);
        ngm_close(m);
        return NULL;
    }
    return m;
}

/* whether the zip w has a file of crc and size; its index, else -1 */
static int zip_has(const where_t *w, uint32_t crc, uint32_t size)
{
    for (int e = 0; e < w->n; e++)
        if (w->e[e].crc == crc && w->e[e].size == size)
            return e;
    return -1;
}

int ngm_holds(const ngm_t *m, int first, int count)
{
    if (m->nwhere < 1 || !m->where[0].zip || first < 0 || first + count > NG_MAME_STEP_COUNT)
        return 0;
    const where_t *w = &m->where[0];
    int files = 0, other = 0;
    for (int i = first; i < first + count; i++)
    {
        const ng_mame_step_t *t = &ng_mame_steps[i];
        if (t->load == NG_ML_FILL || t->load == NG_ML_CONTINUE || t->load == NG_ML_IGNORE)
            continue;
        /* the file: this piece and the ones that continue it */
        uint32_t size = t->size;
        for (int j = i + 1; j < first + count; j++)
        {
            const int load = ng_mame_steps[j].load;
            if (load == NG_ML_CONTINUE || load == NG_ML_IGNORE)
                size += ng_mame_steps[j].size;
            else if (load != NG_ML_FILL)
                break;
        }
        const int e = zip_has(w, t->crc, size);
        if (e < 0)
            return 0;
        files++;
        int own = 0;
        for (int f = 0; f < m->nfiles && !own; f++)
            own = m->file[f].where == 0 && m->file[f].entry == e;
        other |= !own;
    }
    return files && other;
}

void ngm_sizes(const ngm_t *m, uint32_t *size, uint32_t *stamp)
{
    for (int r = 0; r < NGO_REGIONS; r++)
    {
        size[r] = m->size[r];
        if (stamp)
            stamp[r] = m->size[r] ? m->stamp[r] : 0;
    }
}

const char *ngm_name(const ngm_t *m)
{
    return m->name;
}

const char *ngm_title(const ngm_t *m)
{
    return m->title;
}

const char *ngm_year(const ngm_t *m)
{
    return m->year;
}

const char *ngm_maker(const ngm_t *m)
{
    return m->maker;
}

const char *ngm_error(const ngm_t *m)
{
    return m->err;
}

void ngm_counts(const ngm_t *m, uint32_t *restarts, uint32_t *inflated)
{
    *restarts = m->restarts;
    *inflated = m->inflated;
}

void ngm_close(ngm_t *m)
{
    if (!m)
        return;
    for (int i = 0; i < NGM_STREAMS; i++)
        stream_drop(m, &m->st[i]);
    for (int i = 0; i < m->nwhere; i++)
        if (m->where[i].e)
            m->fs.free(m->where[i].e);
    if (m->scratch)
        m->fs.free(m->scratch);
    if (m->pbuf)
        m->fs.free(m->pbuf);
    m->fs.free(m);
}
