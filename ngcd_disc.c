/*
 * The Neo Geo CD's disc (ngcd_disc.h): the .cue sheet parsed, the tracks
 * placed on the disc, and their sectors read for the core's drive.
 */
#include "ngcd_disc.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#define MAX_TRACKS 99
#define PATH_MAX_ 512
#define RAW 2352u
#define DATA 2048u

typedef struct
{
    uint8_t audio, raw; /* raw: 2352-byte sectors, else 2048 */
    uint8_t file;       /* its file (files[]) */
    uint8_t number;
    uint32_t index01;   /* INDEX 01 in its file, sectors */
    uint32_t pregap;    /* a PREGAP directive (not in the file) */
    uint32_t start, end; /* on the disc: LBA from INDEX 01, to the next part */
    uint64_t offset;     /* its start in the file, bytes */
} track_t;

typedef struct
{
    uint32_t name; /* in names[] */
    uint32_t wav;  /* a WAVE file's PCM data */
    uint64_t size;
} file_t;

typedef struct
{
    const ngcd_io_t *io;
    int ntracks, nfiles;
    uint32_t leadout;
    track_t track[MAX_TRACKS];
    file_t file[MAX_TRACKS];
    char *names; /* the files' names, as long as the cue sheet at most */
    uint32_t names_used, names_cap;
    char dir[PATH_MAX_];
    char path[PATH_MAX_ + 256];
    /* one open file per reader: the data's (core 0) and the audio's */
    void *data_f, *audio_f;
    int data_file, audio_file;
    int hint;
    uint32_t data_sectors;
} disc_t;

static disc_t *disc;

/* --- The cue sheet ----------------------------------------------------------------- */

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

/* "mm:ss:ff" -> sectors; -1: not one */
static int32_t parse_msf(const char *p)
{
    unsigned v[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++)
    {
        if (*p < '0' || *p > '9')
            return -1;
        while (*p >= '0' && *p <= '9')
            v[i] = v[i] * 10 + (unsigned)(*p++ - '0');
        if (i < 2 && *p++ != ':')
            return -1;
    }
    return (int32_t)((v[0] * 60 + v[1]) * 75 + v[2]);
}

static unsigned parse_uint(const char **pp)
{
    const char *p = skip_ws(*pp);
    unsigned v = 0;
    while (*p >= '0' && *p <= '9')
        v = v * 10 + (unsigned)(*p++ - '0');
    *pp = p;
    return v;
}

/* FILE "name" TYPE, or FILE name TYPE: the name into the pool */
static int add_file(const char *p)
{
    p = skip_ws(p);
    const char *end;
    if (*p == '"')
    {
        p++;
        end = strchr(p, '"');
    }
    else
    {
        end = p;
        while (*end && *end != ' ' && *end != '\t' && *end != '\r' && *end != '\n')
            end++;
    }
    if (!end || end == p || disc->nfiles >= MAX_TRACKS)
        return -1;
    const size_t n = (size_t)(end - p);
    if (disc->names_used + n + 1 > disc->names_cap)
        return -1;
    file_t *f = &disc->file[disc->nfiles];
    memset(f, 0, sizeof(*f));
    f->name = disc->names_used;
    memcpy(&disc->names[disc->names_used], p, n);
    disc->names[disc->names_used + n] = 0;
    disc->names_used += (uint32_t)n + 1u;
    return disc->nfiles++;
}

static void *open_file(int fi)
{
    snprintf(disc->path, sizeof(disc->path), "%s%s", disc->dir, &disc->names[disc->file[fi].name]);
    return disc->io->open(disc->path);
}

/* the file's size, and where a WAVE file's samples start */
static int probe_file(int fi)
{
    file_t *f = &disc->file[fi];
    void *h = open_file(fi);
    if (!h)
        return -1;
    f->size = disc->io->size(h);
    f->wav = 0;
    uint8_t hdr[12];
    if (f->size >= 12 && disc->io->read_at(h, 0, hdr, 12) == 12 && !memcmp(hdr, "RIFF", 4) &&
        !memcmp(hdr + 8, "WAVE", 4))
    {
        uint64_t pos = 12;
        for (int i = 0; i < 32 && pos + 8 <= f->size; i++)
        {
            uint8_t ck[8];
            if (disc->io->read_at(h, pos, ck, 8) != 8)
                break;
            const uint32_t len = ck[4] | ck[5] << 8 | ck[6] << 16 | (uint32_t)ck[7] << 24;
            if (!memcmp(ck, "data", 4))
            {
                f->wav = (uint32_t)pos + 8;
                break;
            }
            pos += 8u + len + (len & 1u);
        }
    }
    disc->io->close(h);
    return 0;
}

static int parse_cue(const char *text)
{
    int file = -1, cur = -1;
    for (const char *line = text; *line;)
    {
        const char *next = strchr(line, '\n');
        const char *p = skip_ws(line);
        if (!strncasecmp(p, "FILE", 4))
        {
            file = add_file(p + 4);
            if (file < 0)
            {
                printf("disc: a FILE line it cannot take\n");
                return -1;
            }
        }
        else if (!strncasecmp(p, "TRACK", 5))
        {
            const char *q = p + 5;
            const unsigned no = parse_uint(&q);
            q = skip_ws(q);
            if (file < 0 || disc->ntracks >= MAX_TRACKS)
            {
                printf("disc: a TRACK before FILE, or more than %d tracks\n", MAX_TRACKS);
                return -1;
            }
            cur = disc->ntracks++;
            track_t *t = &disc->track[cur];
            memset(t, 0, sizeof(*t));
            t->number = (uint8_t)no;
            t->file = (uint8_t)file;
            if (!strncasecmp(q, "AUDIO", 5))
                t->audio = t->raw = 1;
            else
                t->raw = strncasecmp(q, "MODE1/2048", 10) != 0; /* MODE1/2352, MODE2/2352 */
        }
        else if (!strncasecmp(p, "INDEX", 5) && cur >= 0)
        {
            const char *q = p + 5;
            const unsigned idx = parse_uint(&q);
            const int32_t at = parse_msf(skip_ws(q));
            if (idx == 1 && at >= 0)
                disc->track[cur].index01 = (uint32_t)at;
        }
        else if (!strncasecmp(p, "PREGAP", 6) && cur >= 0)
        {
            const int32_t at = parse_msf(skip_ws(p + 6));
            if (at >= 0)
                disc->track[cur].pregap = (uint32_t)at;
        }
        line = next ? next + 1 : line + strlen(line);
    }
    if (!disc->ntracks)
    {
        printf("disc: no tracks\n");
        return -1;
    }
    for (int i = 0; i < disc->nfiles; i++)
        if (probe_file(i) != 0)
        {
            printf("disc: cannot open %s%s\n", disc->dir, &disc->names[disc->file[i].name]);
            return -1;
        }
    /* the places: a new file starts where the track before ended, plus a
     * PREGAP directive, plus its INDEX 01 (the pregap kept in the file, a
     * gap on the disc); tracks of one file follow their INDEX 01 times */
    uint32_t running = 0;
    for (int i = 0; i < disc->ntracks; i++)
    {
        track_t *t = &disc->track[i];
        const file_t *f = &disc->file[t->file];
        const uint32_t sec = t->raw ? RAW : DATA;
        const int same_prev = i > 0 && disc->track[i - 1].file == t->file;
        const int same_next = i + 1 < disc->ntracks && disc->track[i + 1].file == t->file;
        t->start = running + t->pregap + (same_prev ? 0 : t->index01);
        t->offset = (uint64_t)f->wav + (uint64_t)t->index01 * sec;
        uint32_t len = 0;
        if (same_next)
            len = disc->track[i + 1].index01 > t->index01 ? disc->track[i + 1].index01 - t->index01 : 0;
        else if (f->size > t->offset)
            len = (uint32_t)((f->size - t->offset) / sec);
        t->end = t->start + len;
        running = t->end;
    }
    disc->leadout = running;
    return 0;
}

/* --- The sectors ----------------------------------------------------------------------- */

/* the track lba is in (-1: a gap between tracks) */
static int find_track(uint32_t lba)
{
    const int h = disc->hint;
    if (h >= 0 && h < disc->ntracks && lba >= disc->track[h].start && lba < disc->track[h].end)
        return h;
    for (int i = 0; i < disc->ntracks; i++)
        if (lba >= disc->track[i].start && lba < disc->track[i].end)
        {
            disc->hint = i;
            return i;
        }
    return -1;
}

/* through a reader's own open file, reopened only when the file changes */
static int read_sector(void **fh, int *open_file_i, int ti, uint64_t off, void *dst, uint32_t len)
{
    const track_t *t = &disc->track[ti];
    if (*open_file_i != t->file)
    {
        if (*fh)
            disc->io->close(*fh);
        *open_file_i = -1;
        *fh = open_file(t->file);
        if (!*fh)
            return 0;
        *open_file_i = t->file;
    }
    return disc->io->read_at(*fh, off, dst, len) == len;
}

static unsigned d_tracks(void)
{
    return disc ? (unsigned)disc->ntracks : 0;
}

static uint32_t d_track_start(unsigned t)
{
    return disc && t >= 1 && t <= (unsigned)disc->ntracks ? disc->track[t - 1].start : 0;
}

static int d_track_is_audio(unsigned t)
{
    return disc && t >= 1 && t <= (unsigned)disc->ntracks ? disc->track[t - 1].audio : 0;
}

static uint32_t d_leadout(void)
{
    return disc ? disc->leadout : 0;
}

static int d_read_data(uint32_t lba, uint8_t *out)
{
    if (!disc)
        return 0;
    const int ti = find_track(lba);
    if (ti < 0 || disc->track[ti].audio)
        return 0;
    const track_t *t = &disc->track[ti];
    const uint32_t sec = t->raw ? RAW : DATA;
    const uint64_t off = t->offset + (uint64_t)(lba - t->start) * sec + (t->raw ? 16u : 0u);
    disc->data_sectors++;
    return read_sector(&disc->data_f, &disc->data_file, ti, off, out, DATA);
}

static int d_read_audio(uint32_t lba, int16_t *out)
{
    if (!disc)
        return 0;
    const int ti = find_track(lba);
    if (ti < 0 || !disc->track[ti].audio)
        return 0;
    const track_t *t = &disc->track[ti];
    return read_sector(&disc->audio_f, &disc->audio_file, ti, t->offset + (uint64_t)(lba - t->start) * RAW, out,
                       RAW);
}

static const ng_cd_disc_t disc_if = {d_tracks, d_track_start, d_track_is_audio, d_leadout, d_read_data, d_read_audio};

/* --- Open, close ----------------------------------------------------------------------- */

int ngcd_disc_open(const char *cue_path, const ngcd_io_t *io)
{
    ngcd_disc_close();
    disc = (disc_t *)io->alloc(sizeof(disc_t));
    if (!disc)
        return 0;
    memset(disc, 0, sizeof(*disc));
    disc->io = io;
    disc->data_file = disc->audio_file = -1;
    const char *slash = strrchr(cue_path, '/');
    const size_t dl = slash ? (size_t)(slash - cue_path + 1) : 0;
    if (dl >= sizeof(disc->dir))
    {
        ngcd_disc_close();
        return 0;
    }
    memcpy(disc->dir, cue_path, dl);
    disc->dir[dl] = 0;
    void *h = io->open(cue_path);
    const uint64_t n = h ? io->size(h) : 0;
    char *text = n && n < 64 * 1024 ? (char *)io->alloc((uint32_t)n + 1) : NULL;
    disc->names = text ? (char *)io->alloc((uint32_t)n + 1) : NULL;
    disc->names_cap = disc->names ? (uint32_t)n + 1u : 0;
    int ok = disc->names && io->read_at(h, 0, text, (uint32_t)n) == n;
    if (h)
        io->close(h);
    if (ok)
    {
        text[n] = 0;
        ok = parse_cue(text) == 0;
    }
    else
        printf("disc: cannot read %s\n", cue_path);
    if (text)
        io->free(text);
    if (!ok)
    {
        ngcd_disc_close();
        return 0;
    }
    return 1;
}

void ngcd_disc_close(void)
{
    if (!disc)
        return;
    if (disc->data_f)
        disc->io->close(disc->data_f);
    if (disc->audio_f)
        disc->io->close(disc->audio_f);
    if (disc->names)
        disc->io->free(disc->names);
    disc->io->free(disc);
    disc = NULL;
}

const ng_cd_disc_t *ngcd_disc(void)
{
    return disc ? &disc_if : NULL;
}

int ngcd_disc_track_file(unsigned track, char *path, uint32_t n, uint64_t *offset)
{
    if (!disc || track < 1 || track > (unsigned)disc->ntracks)
        return 0;
    const track_t *t = &disc->track[track - 1];
    snprintf(path, n, "%s%s", disc->dir, &disc->names[disc->file[t->file].name]);
    if (offset)
        *offset = t->offset;
    return 1;
}

uint32_t ngcd_disc_data_sectors(void)
{
    if (!disc)
        return 0;
    const uint32_t n = disc->data_sectors;
    disc->data_sectors = 0;
    return n;
}

void ngcd_disc_print(void)
{
    if (!disc)
        return;
    for (int i = 0; i < disc->ntracks; i++)
    {
        const track_t *t = &disc->track[i];
        printf("  track %2u %s LBA %6u-%6u (%u:%02u.%02u) %s\n", t->number, t->audio ? "audio" : "data ", t->start,
               t->end, (t->start + 150) / 4500, (t->start + 150) / 75 % 60, (t->start + 150) % 75,
               &disc->names[disc->file[t->file].name]);
    }
    printf("  lead-out LBA %u\n", disc->leadout);
}
