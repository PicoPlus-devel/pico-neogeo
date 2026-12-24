/*
 * ngoTool.exe: its window, and its command line (ngt_cli.h) when it is
 * started with arguments.
 *
 * The window has two tabs. Cartridges lists the games of a folder, with what
 * each one's copy on the SD card (or in a folder) is, and makes the copies of
 * the games ticked; Neo Geo CD discs lists the discs of a folder and copies
 * those ticked as they are (ngt_discs.h). Its
 * Install carousel pictures button installs the standard carousel pictures
 * on the card (or in the folder), or gets every game's online picture
 * (ngt_pictures_online()), its Pick carousel picture button runs the
 * selected game's or disc's attract mode and writes the frame the user picks
 * as its title screen, in-game picture or box art, or one of its online
 * pictures (ngt_online.h). A worker
 * thread does the
 * scanning, converting, installing and running; it tells the window what it
 * does through posted messages, which carry what they report.
 */
#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <dbt.h>
#include <process.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wchar.h>

#include "ngt_cli.h"
#include "ngt_discs.h"
#include "ngt_job.h"
#include "ngt_online.h"
#include "ngt_pictures.h"
#include "ngt_picker.h"
#include "ngt_plat.h"
#include "ngt_self.h"
#include "ngt_win32.h"
#include "resource.h"

#define WIDEN2(s) L##s
#define WIDEN(s) WIDEN2(s)
#define NGT_VERSION_W WIDEN(NGT_VERSION)
#define NGT_UNIBIOS_SITE_W WIDEN(NGT_UNIBIOS_SITE)

enum
{
    WM_APP_LOG = WM_APP + 1, /* lp: a line (wchar_t *, freed here) */
    WM_APP_SCANNED,          /* lp: scan_t *, the games and their copies */
    WM_APP_GAME,             /* wp: the game, lp: what came of it (result_text[]) */
    WM_APP_PROGRESS,         /* wp: per mille done, lp: the status line (wchar_t *, freed here) or NULL */
    WM_APP_STATUS,           /* lp: the conversion's last status line (wchar_t *, freed here) */
    WM_APP_DONE,             /* wp: the job */
    WM_APP_LATEST,           /* to the pictures window: lp: latest_t *, freed there */
    WM_APP_FRAME,            /* to the picker: lp: pick_frame_t *, freed there */
    WM_APP_PICK_TEXT,        /* to the picker: lp: its status line (wchar_t *, freed there) */
    WM_APP_PICK_END,         /* to the picker: lp: why the game did not run (wchar_t *, freed there), NULL: it ran */
    WM_APP_ONLINE,           /* to the picker: lp: an online picture (pick_frame_t *, freed there) */
    WM_APP_ONLINE_END,       /* to the picker: lp: what came of the online pictures (wchar_t *, freed there) */
    WM_APP_CHECK_BIOS,       /* the window is up: the card's BIOS files (check_card_bios()) */
    WM_APP_NEWER,            /* lp: a release with a newer ngoTool (ngt_release_t *, freed here) */
    WM_APP_STARTING,         /* the new ngoTool is downloaded: it is put in place and started */
};
enum { JOB_NONE, JOB_SCAN, JOB_CONVERT, JOB_PICTURES, JOB_COPY, JOB_SELF };
enum { TAB_CARTS, TAB_DISCS, TABS }; /* the window's tabs */
enum { RES_MADE, RES_FAILED, RES_STOPPED, RES_SKIPPED };
static const wchar_t *const result_text[] = {L"made", L"failed", L"stopped", L"left out"};
#define TIMER_SCAN 1
#define TIMER_OFFER 2 /* a newer ngoTool to ask about, as soon as nothing else is going on */

/* How each control follows the window when it is resized. */
enum { MOVE_X = 1, MOVE_Y = 2, GROW_X = 4, GROW_Y = 8 };
static const struct
{
    int id, how;
} anchors[] = {
    {IDC_SRC, GROW_X},           {IDC_SRC_BROWSE, MOVE_X},        {IDC_CARD, GROW_X},  {IDC_TABS, GROW_X},
    {IDC_CARD_BROWSE, MOVE_X},   {IDC_FOLDER, GROW_X},            {IDC_FOLDER_BROWSE, MOVE_X},
    {IDC_FORMATS, GROW_X},       {IDC_NOTICE, GROW_X},            {IDC_GAMES, GROW_X | GROW_Y},
    {IDC_LOG_LABEL, MOVE_Y},
    {IDC_LOG, MOVE_Y | GROW_X},  {IDC_STATUS, MOVE_Y | GROW_X},   {IDC_PROGRESS, MOVE_Y | GROW_X},
    {IDC_SHOW_HELP, MOVE_X | MOVE_Y}, {IDC_PICK, MOVE_X | MOVE_Y},     {IDC_PICTURES, MOVE_X | MOVE_Y},
    {IDOK, MOVE_X | MOVE_Y},
    {IDCANCEL, MOVE_X | MOVE_Y},
};
#define NANCHORS ((int)(sizeof(anchors) / sizeof(anchors[0])))

/* What cannot be changed while the worker converts */
static const int inputs[] = {IDC_SRC,       IDC_SRC_BROWSE, IDC_TO_CARD,       IDC_CARD,       IDC_CARD_BROWSE,
                             IDC_TO_FOLDER, IDC_FOLDER,     IDC_FOLDER_BROWSE, IDC_SELECT_ALL, IDC_GAMES,
                             IDC_TABS};

/* A scan of a tab's folder: its inputs, then what it found */
typedef struct
{
    int tab;              /* TAB_CARTS: the games; TAB_DISCS: the discs */
    char *src;            /* the folder of games or discs, NULL: none */
    char *card, *folder;  /* where the copies go (one of them), both NULL: not chosen */
    int log_games;        /* the source is new: its entries that are no games go to the log */
    ngt_list_t list;      /* the games */
    ngt_disc_list_t discs; /* the discs */
    int *state;           /* each one's enum ngt_state, -1: no destination */
    int64_t *room;        /* what each one's copy takes of the disk, */
    ngt_disk_t disk;      /* and that disk */
} scan_t;

/* A conversion: the games and where their copies go */
typedef struct
{
    char *card, *folder;
    ngt_game_t *g;
    int *index; /* each game's place in the window's list */
    int n;
    uint64_t total, before; /* the bytes of all copies, of those made before this one */
    int at;                 /* the game being made */
    int permille;
} convert_t;

/* A copy of discs: the rows of those ticked (app.discs), and where they go */
typedef struct
{
    char *card, *folder;
    int *index;
    int n;
    uint64_t total, before; /* the bytes of all discs, of those copied before this one */
    int permille;
} copy_t;

/* The standard pictures: the card's set, the newest release, the user's choice */
typedef struct
{
    char *card;            /* the card's root, or the folder for the copies */
    int in_folder;         /* card is the folder for the copies */
    char tag[32];          /* the card's set, "" none */
    int files;
    ngt_release_t rel;     /* the newest release, when have_rel */
    int have_rel;
    wchar_t zip[NGT_PATH]; /* "From a zip file": that zip */
    int replace;           /* the user's own pictures replaced too */
    int permille;
    int online;            /* online pictures for every game (ngt_pictures_online()), not the standard ones */
    int kind;              /* ... their kind (NGT_ONLINE_TITLE ...) */
    int all;               /* ... the standard pictures replaced too */
} pictures_t;

/* A frame of the attract mode, from the picker's worker, or an online picture */
typedef struct
{
    int kind;  /* -1: a frame of the attract mode; else the online picture's (NGT_ONLINE_*) */
    int frame;
    uint16_t pic[NGT_PIC_W * NGT_PIC_H];          /* as the carousel shows it */
    uint16_t shown[NGT_SHOWN_W * NGT_SHOWN_H];    /* as the screen shows it, for the large views */
} pick_frame_t;

/* The picture picker: the game or the disc, its frames shown, the one picked */
typedef struct
{
    HWND dlg;
    ngt_game_t g;
    int is_disc;               /* a Neo Geo CD disc, not g */
    ngt_disc_t d;
    char *card;
    uint8_t *bios;
    wchar_t *bios_from;
    HANDLE thread;
    HANDLE online;             /* the online pictures' worker */
    volatile LONG stop;
    int percent;               /* of the reading, -1: not yet */
    int ran;                   /* the worker is done */
    int online_n;              /* the online pictures, first in the grid */
    int online_done;           /* they are fetched */
    wchar_t run_text[256];     /* the status line: the attract mode's, */
    wchar_t online_text[256];  /* and the online pictures' */
    pick_frame_t **frames;     /* those shown, in the grid's order */
    int n, cap;
    uint16_t now[NGT_ONLINE_KINDS][NGT_PIC_W * NGT_PIC_H]; /* the card's pictures of it */
    int has_now[NGT_ONLINE_KINDS];
    HBITMAP now_bmp;           /* the one of kind */
    int kind;                  /* Use as: what the picture picked is for (NGT_ONLINE_*) */
    int frame_kind;            /* ... for a frame; an online picture is for its own kind */
    int scale;                 /* the thumbnails: the pictures this many times */
    HIMAGELIST images;
    int picked;                /* the frame picked (index), -1: none */
    POINT min_track;
    int need_h;                /* the client height the preview needs (pick_layout()) */
    int sel;                   /* the frame selected (index), shown large beside the grid; -1: none */
    HBITMAP sel_bmp;           /* it, each pixel scale x scale */
    HWND pop;                  /* the popup of the frame the mouse rests on */
    int pop_item;              /* its frame (index), -1: hidden */
    int pop_scale;
    HBITMAP pop_bmp;
} pick_t;

/* The newest release, looked up for the pictures window */
typedef struct
{
    HWND dlg;
    ngt_release_t rel;
    char err[512];
    int ok;
} latest_t;

static struct
{
    HWND dlg;
    wchar_t bios[NGT_PATH]; /* the UniBIOS the user chose, for this session ("": none) */
    wchar_t cd_bios[NGT_PATH]; /* the CD BIOS */
    wchar_t bios_asked[NGT_PATH]; /* the card last asked about its BIOS files (ask_card_bios()) */
    int ready;
    RECT rects[NANCHORS];
    SIZE client0;
    POINT min_track;
    int job;            /* the worker's job, JOB_NONE: idle; the scan runs beside it (scanning) */
    int scanning;       /* the scan's worker runs: the list is not yet that of the inputs */
    int scan_again;     /* the inputs changed while a worker was busy */
    int src_changed;    /* the source changed since the last scan */
    int card_changed;   /* another card was chosen: its games may be the source */
    int card_picked;    /* ... picked from the list or with Browse, not typed: its BIOS files are asked for */
    int after_convert;  /* the scan after a conversion: what failed stays shown */
    int closing;        /* close when the worker is done */
    volatile LONG cancel;
    int setting;        /* the program fills the list, not the user */
    ngt_list_t list;    /* the games, in their rows' order */
    int *state;         /* each one's enum ngt_state, -1: no destination */
    int *result;        /* after a conversion: result_text[], -1: none */
    int has_dest[TABS]; /* the tab's list was scanned with a card or folder chosen */
    int tab;                      /* the tab shown (TAB_CARTS, TAB_DISCS) */
    wchar_t src_text[TABS][NGT_PATH]; /* each tab's folder, while the other is shown */
    int dirty[TABS];              /* the tab's list is to be scanned again when it is shown */
    int *tick[TABS];              /* each tab's ticks, by row (the shown tab's: as the list had them last) */
    ngt_disc_list_t discs;        /* the discs, in their rows' order */
    int *dstate, *dresult;        /* as state and result, of the discs */
    int64_t *room[TABS];          /* what each row's copy takes of the disk (ngt_game_room(), ngt_disc_room()) */
    ngt_disk_t disk[TABS];        /* that disk, as the tab's last scan found it */
    int discs_shown;              /* the discs' tab was shown once */
    wchar_t cd_asked[NGT_PATH];   /* the card last asked about the CD BIOS */
    wchar_t scanned_dest[TABS][NGT_PATH + 2]; /* dest_key() of each tab's last scan */
    int pic_online, pic_kind, pic_all; /* the pictures window's choice, for this session */
    ngt_release_t newer;          /* the release with a newer ngoTool, when there is one */
    int self_result;              /* JOB_SELF: what ngt_self_install() gave */
    char self_error[NGT_PATH];
    int self_permille;
} app;

static HWND item(int id)
{
    return GetDlgItem(app.dlg, id);
}

static wchar_t *wformat(const wchar_t *fmt, ...)
{
    wchar_t *s = (wchar_t *)malloc(2048 * sizeof(wchar_t));
    if (!s)
        abort();
    va_list ap;
    va_start(ap, fmt);
    vswprintf(s, 2048, fmt, ap);
    va_end(ap);
    return s;
}

/* ------------------------------------------------------------------------- */
/* The worker                                                                */
/* ------------------------------------------------------------------------- */

static void post_log(void *ctx, const char *line)
{
    (void)ctx;
    wchar_t *w = ngt_widen(line);
    if (!PostMessageW(app.dlg, WM_APP_LOG, 0, (LPARAM)w))
        free(w);
}

static void scan_free(scan_t *s)
{
    if (!s)
        return;
    free(s->src);
    free(s->card);
    free(s->folder);
    ngt_list_free(&s->list);
    ngt_disc_list_free(&s->discs);
    free(s->state);
    free(s->room);
    free(s);
}

static int by_title(const void *a, const void *b)
{
    const ngt_game_t *x = (const ngt_game_t *)a, *y = (const ngt_game_t *)b;
    const int t = strcasecmp(x->title[0] ? x->title : x->set, y->title[0] ? y->title : y->set);
    return t ? t : strcasecmp(x->set, y->set);
}

/* the discs of s->src, and their copies */
static void scan_discs(scan_t *s)
{
    if (s->src)
        ngt_disc_scan(s->src, &s->discs, s->log_games ? post_log : NULL, NULL);
    s->state = (int *)malloc(sizeof(int) * (size_t)(s->discs.n ? s->discs.n : 1));
    s->room = (int64_t *)calloc((size_t)s->discs.n + 1, sizeof(int64_t));
    char dest[NGT_PATH] = "";
    if (s->card || s->folder)
    {
        ngt_disc_dest(dest, sizeof(dest), s->card, s->folder);
        ngt_disk(dest, &s->disk);
    }
    for (int i = 0; s->state && i < s->discs.n; i++)
    {
        const ngt_disc_t *d = &s->discs.d[i];
        s->state[i] = dest[0] ? ngt_disc_state(dest, d) : -1;
        if (s->room && dest[0] && s->state[i] != NGT_LEFT_OUT)
            s->room[i] = ngt_disc_room(dest, d, &s->disk);
        if (s->log_games && d->problem[0])
        {
            char line[NGT_PATH];
            snprintf(line, sizeof(line), "%s: left out: %s", d->name, d->problem);
            post_log(NULL, line);
        }
    }
}

static unsigned __stdcall scan_worker(void *arg)
{
    scan_t *s = (scan_t *)arg;
    if (s->tab == TAB_DISCS)
    {
        scan_discs(s);
        if (!PostMessageW(app.dlg, WM_APP_SCANNED, 0, (LPARAM)s))
            scan_free(s);
        PostMessageW(app.dlg, WM_APP_DONE, JOB_SCAN, 0);
        return 0;
    }
    if (s->src)
    {
        const char *src[1] = {s->src};
        ngt_gather(src, 1, &s->list, s->log_games ? post_log : NULL, NULL);
        if (s->list.n)
            qsort(s->list.g, (size_t)s->list.n, sizeof(ngt_game_t), by_title);
    }
    s->state = (int *)malloc(sizeof(int) * (size_t)(s->list.n ? s->list.n : 1));
    s->room = (int64_t *)calloc((size_t)s->list.n + 1, sizeof(int64_t));
    ngt_dest_t d;
    const int dest = (s->card || s->folder) && ngt_dest_open(&d, s->card, s->folder, 0) == 0;
    if (dest)
        ngt_disk(d.dir, &s->disk);
    for (int i = 0; s->state && i < s->list.n; i++)
    {
        char note[NGT_PATH + 256];
        s->state[i] = dest ? ngt_dest_state(&d, &s->list.g[i], note, sizeof(note)) : -1;
        if (s->room && dest && s->state[i] != NGT_LEFT_OUT && s->state[i] != NGT_ONLY_COPY)
            s->room[i] = ngt_game_room(&d, &s->list.g[i], &s->disk);
        if (dest && note[0] && s->log_games)
            post_log(NULL, note);
    }
    if (dest)
        ngt_dest_close(&d);
    if (!PostMessageW(app.dlg, WM_APP_SCANNED, 0, (LPARAM)s))
        scan_free(s);
    PostMessageW(app.dlg, WM_APP_DONE, JOB_SCAN, 0);
    return 0;
}

static int convert_progress(void *ctx, uint32_t done, uint32_t total)
{
    convert_t *c = (convert_t *)ctx;
    (void)total;
    const int pm = c->total ? (int)((c->before + done) * 1000 / c->total) : 0;
    if (pm != c->permille)
    {
        c->permille = pm;
        PostMessageW(app.dlg, WM_APP_PROGRESS, (WPARAM)pm, 0);
    }
    return app.cancel != 0;
}

static uint64_t game_bytes(const ngt_game_t *g)
{
    ngo_header_t h;
    ngo_layout(&h, g->set, g->size, g->stamp);
    return h.total;
}

static unsigned __stdcall convert_worker(void *arg)
{
    convert_t *c = (convert_t *)arg;
    ngt_dest_t d;
    char line[2 * NGT_PATH];
    int made = 0, failed = 0, skipped = 0;
    if (ngt_dest_open(&d, c->card, c->folder, 1) != 0)
    {
        post_log(NULL, "");
        snprintf(line, sizeof(line), "%s: cannot be made", d.dir);
        post_log(NULL, line);
    }
    else
    {
        post_log(NULL, "");
        ngt_banner(&d, line, sizeof(line));
        post_log(NULL, line);
        for (int i = 0; i < c->n; i++)
            c->total += game_bytes(&c->g[i]);
        for (c->at = 0; c->at < c->n && !app.cancel; c->at++)
        {
            const ngt_game_t *g = &c->g[c->at];
            wchar_t *set = ngt_widen(g->set);
            PostMessageW(app.dlg, WM_APP_PROGRESS, (WPARAM)c->permille,
                         (LPARAM)wformat(L"Converting %ls (%d of %d)...", set, c->at + 1, c->n));
            free(set);
            const int state = ngt_dest_state(&d, g, line, sizeof(line));
            if (line[0])
                post_log(NULL, line);
            int res;
            if (state == NGT_LEFT_OUT || state == NGT_ONLY_COPY)
                res = RES_SKIPPED, skipped++;
            else
            {
                const int r = ngt_make_copy(&d, g, convert_progress, c, post_log, NULL);
                res = r > 0 ? RES_MADE : r < 0 ? RES_STOPPED : RES_FAILED;
                made += r > 0;
                failed += r == 0;
            }
            PostMessageW(app.dlg, WM_APP_GAME, (WPARAM)c->index[c->at], res);
            c->before += game_bytes(g);
        }
        snprintf(line, sizeof(line), "%d made, %d failed, %d left out%s", made, failed, skipped,
                 app.cancel ? ", the rest stopped" : "");
        post_log(NULL, line);
        ngt_dest_count(&d, line, sizeof(line));
        if (line[0])
            post_log(NULL, line);
        ngt_dest_close(&d);
    }
    PostMessageW(app.dlg, WM_APP_PROGRESS, app.cancel ? (WPARAM)c->permille : 1000, 0);
    PostMessageW(app.dlg, WM_APP_STATUS, 0,
                 (LPARAM)wformat(app.cancel ? L"Stopped: %d made, %d failed." : L"Done: %d made, %d failed.", made,
                                 failed));
    free(c->card);
    free(c->folder);
    free(c->g);
    free(c->index);
    free(c);
    PostMessageW(app.dlg, WM_APP_DONE, JOB_CONVERT, 0);
    return 0;
}

static int pictures_progress(void *ctx, uint64_t done, uint64_t total)
{
    pictures_t *p = (pictures_t *)ctx;
    if (!total)
        total = p->rel.size;
    const int pm = total ? (int)(done * 1000 / total) : 0;
    if (pm != p->permille)
    {
        p->permille = pm;
        PostMessageW(app.dlg, WM_APP_PROGRESS, (WPARAM)pm, 0);
    }
    return app.cancel != 0;
}

static void pictures_free(pictures_t *p)
{
    if (p)
        free(p->card);
    free(p);
}

static int every_online_progress(void *ctx, int done, int total)
{
    pictures_t *p = (pictures_t *)ctx;
    const int pm = total ? (int)((int64_t)done * 1000 / total) : 0;
    p->permille = pm;
    PostMessageW(app.dlg, WM_APP_PROGRESS, (WPARAM)pm,
                 (LPARAM)(done < total ? wformat(L"Getting the online pictures: %d of %d games and discs...", done + 1,
                                                 total)
                                       : NULL));
    return app.cancel != 0;
}

/* every game's online picture (ngt_pictures_online()) */
static void online_pictures(pictures_t *p)
{
    char line[NGT_PATH + 160];
    snprintf(line, sizeof(line), "Online pictures: %s from libretro-thumbnails (github.com/libretro-thumbnails)%s",
             ngt_online_kind_plural[p->kind], p->all ? ", in place of every picture" : ", for those without one");
    post_log(NULL, line);
    PostMessageW(app.dlg, WM_APP_PROGRESS, 0, (LPARAM)wformat(L"Looking for the games and discs..."));
    ngt_online_report_t rep;
    char err[512];
    const int r = ngt_pictures_online(p->card, p->in_folder, p->kind, p->all, every_online_progress, p, &rep, post_log,
                                      NULL, err, sizeof(err));
    if (r != 0)
    {
        snprintf(line, sizeof(line), "Stopped%s%s", r < 0 ? ": " : ".", r < 0 ? err : "");
        post_log(NULL, line);
    }
    snprintf(line, sizeof(line),
             "%d games and discs: %d written, %d with their picture kept, %d not online, %d failed", rep.games,
             rep.written, rep.kept, rep.none, rep.failed);
    post_log(NULL, line);
    PostMessageW(app.dlg, WM_APP_PROGRESS, r == 0 ? 1000 : (WPARAM)p->permille, 0);
    PostMessageW(app.dlg, WM_APP_STATUS, 0,
                 (LPARAM)(r == 1                  ? wformat(L"Stopped: %d %ls written.", rep.written,
                                                            rep.written == 1 ? L"picture" : L"pictures")
                          : r < 0 || rep.failed    ? wformat(L"Not all pictures were written: see the log.")
                          : !rep.games             ? wformat(L"There are no games or discs to get pictures for.")
                                                   : wformat(L"Done: %d %ls written, %d %ls not online.", rep.written,
                                                             rep.written == 1 ? L"picture" : L"pictures", rep.none,
                                                             rep.none == 1 ? L"game or disc" : L"games and discs")));
}

static unsigned __stdcall pictures_worker(void *arg)
{
    pictures_t *p = (pictures_t *)arg;
    if (p->online)
    {
        post_log(NULL, "");
        if (p->in_folder)
        {
            char line[NGT_PATH + 128];
            snprintf(line, sizeof(line), "Into %s%sMetadata\\neogeo and \\neogeocd: copy the Metadata folder to the root of the SD card",
                     p->card, p->card[0] && p->card[strlen(p->card) - 1] == '\\' ? "" : "\\");
            post_log(NULL, line);
        }
        online_pictures(p);
        pictures_free(p);
        PostMessageW(app.dlg, WM_APP_DONE, JOB_PICTURES, 0);
        return 0;
    }
    char *zip = p->zip[0] ? ngt_narrow(p->zip) : NULL;
    wchar_t *tag = ngt_widen(p->rel.tag);
    post_log(NULL, "");
    if (p->in_folder)
    {
        char line[NGT_PATH + 128];
        snprintf(line, sizeof(line), "Into %s%sMetadata\\neogeo and \\neogeocd: copy the Metadata folder to the root of the SD card",
                 p->card, p->card[0] && p->card[strlen(p->card) - 1] == '\\' ? "" : "\\");
        post_log(NULL, line);
    }
    PostMessageW(app.dlg, WM_APP_PROGRESS, 0,
                 (LPARAM)(zip ? wformat(L"Installing the pictures from the zip file...")
                              : wformat(L"Downloading the pictures of %ls...", tag)));
    free(tag);
    /* the user asked for this set: every file is checked */
    const int r = ngt_pictures_update(p->card, zip, zip ? NULL : &p->rel, 1, p->replace, pictures_progress, p, post_log,
                                      NULL);
    PostMessageW(app.dlg, WM_APP_PROGRESS, r >= 0 ? 1000 : (WPARAM)p->permille, 0);
    PostMessageW(app.dlg, WM_APP_STATUS, 0,
                 (LPARAM)wformat(r > 0            ? L"The pictures are installed."
                                 : r == 0         ? L"These pictures are already installed."
                                 : app.cancel     ? L"Stopped: the pictures are not installed."
                                                  : L"The pictures are not installed: see the log."));
    free(zip);
    pictures_free(p);
    PostMessageW(app.dlg, WM_APP_DONE, JOB_PICTURES, 0);
    return 0;
}

static unsigned __stdcall latest_worker(void *arg)
{
    latest_t *l = (latest_t *)arg;
    l->ok = ngt_pictures_latest(&l->rel, l->err, sizeof(l->err)) == 0;
    if (!PostMessageW(l->dlg, WM_APP_LATEST, 0, (LPARAM)l))
        free(l); /* the pictures window is closed */
    return 0;
}

/* at the start: whether there is a newer ngoTool */
static unsigned __stdcall newer_worker(void *arg)
{
    (void)arg;
    char err[512], line[640];
    ngt_release_t *rel = (ngt_release_t *)calloc(1, sizeof(*rel));
    const int r = rel ? ngt_self_check(rel, err, sizeof(err)) : 0;
    if (r < 0)
    {
        snprintf(line, sizeof(line), "Not known whether there is a newer ngoTool: %s", err);
        post_log(NULL, line);
    }
    if (r <= 0 || !PostMessageW(app.dlg, WM_APP_NEWER, 0, (LPARAM)rel))
        free(rel);
    return 0;
}

static int self_progress(void *ctx, uint64_t done, uint64_t total)
{
    (void)ctx, (void)total;
    const int pm = app.newer.size ? (int)(done * 1000 / app.newer.size) : 0;
    if (pm != app.self_permille && pm <= 1000)
    {
        app.self_permille = pm;
        PostMessageW(app.dlg, WM_APP_PROGRESS, (WPARAM)pm, 0);
    }
    return app.cancel != 0;
}

static void self_starting(void *ctx)
{
    (void)ctx;
    PostMessageW(app.dlg, WM_APP_STARTING, 0, 0);
}

static unsigned __stdcall self_worker(void *arg)
{
    (void)arg;
    app.self_result = ngt_self_install(&app.newer, self_progress, NULL, self_starting, app.self_error,
                                       sizeof(app.self_error));
    PostMessageW(app.dlg, WM_APP_DONE, JOB_SELF, 0);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* The window                                                                */
/* ------------------------------------------------------------------------- */

static int copy_progress(void *ctx, uint64_t done, uint64_t total)
{
    copy_t *c = (copy_t *)ctx;
    (void)total;
    const int pm = c->total ? (int)((c->before + done) * 1000 / c->total) : 0;
    if (pm != c->permille)
    {
        c->permille = pm;
        PostMessageW(app.dlg, WM_APP_PROGRESS, (WPARAM)pm, 0);
    }
    return app.cancel != 0;
}

/* The discs ticked, copied. While it runs the list of discs is not scanned
 * again (start_scan() waits for the job), so app.discs stays as it is. */
static unsigned __stdcall copy_worker(void *arg)
{
    copy_t *c = (copy_t *)arg;
    char dest[NGT_PATH], line[2 * NGT_PATH];
    int copied = 0, failed = 0, skipped = 0;
    ngt_disc_dest(dest, sizeof(dest), c->card, c->folder);
    post_log(NULL, "");
    if (ngt_mkdirs(dest) != 0)
    {
        snprintf(line, sizeof(line), "%s: cannot be made", dest);
        post_log(NULL, line);
    }
    else
    {
        ngt_disc_banner(dest, line, sizeof(line));
        post_log(NULL, line);
        for (int i = 0; i < c->n; i++)
            c->total += app.discs.d[c->index[i]].total;
        for (int i = 0; i < c->n && !app.cancel; i++)
        {
            const ngt_disc_t *d = &app.discs.d[c->index[i]];
            wchar_t *name = ngt_widen(d->name);
            PostMessageW(app.dlg, WM_APP_PROGRESS, (WPARAM)c->permille,
                         (LPARAM)wformat(L"Copying %ls (%d of %d)...", name, i + 1, c->n));
            free(name);
            int res;
            if (ngt_disc_state(dest, d) == NGT_LEFT_OUT)
            {
                snprintf(line, sizeof(line), "%s: left out: %s", d->name, d->problem);
                post_log(NULL, line);
                res = RES_SKIPPED, skipped++;
            }
            else
            {
                const int r = ngt_disc_copy(dest, d, copy_progress, c, post_log, NULL);
                res = r > 0 ? RES_MADE : r < 0 ? RES_STOPPED : RES_FAILED;
                copied += r > 0;
                failed += r == 0;
            }
            PostMessageW(app.dlg, WM_APP_GAME, (WPARAM)c->index[i], res);
            c->before += d->total;
        }
        snprintf(line, sizeof(line), "%d copied, %d failed, %d left out%s", copied, failed, skipped,
                 app.cancel ? ", the rest stopped" : "");
        post_log(NULL, line);
        if (c->card)
        {
            ngt_disc_count(dest, line, sizeof(line));
            if (line[0])
                post_log(NULL, line);
        }
    }
    PostMessageW(app.dlg, WM_APP_PROGRESS, app.cancel ? (WPARAM)c->permille : 1000, 0);
    PostMessageW(app.dlg, WM_APP_STATUS, 0,
                 (LPARAM)wformat(app.cancel ? L"Stopped: %d copied, %d failed." : L"Done: %d copied, %d failed.",
                                 copied, failed));
    free(c->card);
    free(c->folder);
    free(c->index);
    free(c);
    PostMessageW(app.dlg, WM_APP_DONE, JOB_COPY, 0);
    return 0;
}

static int busy(void)
{
    return app.job == JOB_CONVERT || app.job == JOB_PICTURES || app.job == JOB_COPY || app.job == JOB_SELF;
}

static void log_text(const wchar_t *s)
{
    HWND log = item(IDC_LOG);
    const int end = GetWindowTextLengthW(log);
    SendMessageW(log, EM_SETSEL, (WPARAM)end, (LPARAM)end);
    SendMessageW(log, EM_REPLACESEL, FALSE, (LPARAM)s);
}

static void log_line(const wchar_t *s)
{
    log_text(s);
    log_text(L"\r\n");
}

/* A field's text, trimmed, with quotes taken off, as a full path; "" when empty */
static void field_path(int id, wchar_t *out, int size)
{
    wchar_t text[NGT_PATH];
    GetDlgItemTextW(app.dlg, id, text, NGT_PATH);
    wchar_t *s = text;
    while (*s == L' ' || *s == L'"')
        s++;
    size_t n = wcslen(s);
    while (n && (s[n - 1] == L' ' || s[n - 1] == L'"'))
        s[--n] = 0;
    out[0] = 0;
    if (*s && !GetFullPathNameW(s, (DWORD)size, out, NULL))
        swprintf(out, (size_t)size, L"%ls", s);
}

/* The card's root: a drive picked from the list, or whatever was typed */
static void card_path(wchar_t *out, int size)
{
    HWND combo = item(IDC_CARD);
    wchar_t text[NGT_PATH], entry[NGT_PATH];
    GetWindowTextW(combo, text, NGT_PATH);
    const int n = (int)SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (int i = 0; i < n; i++)
    {
        if (SendMessageW(combo, CB_GETLBTEXTLEN, (WPARAM)i, 0) >= NGT_PATH)
            continue;
        SendMessageW(combo, CB_GETLBTEXT, (WPARAM)i, (LPARAM)entry);
        if (!wcscmp(entry, text))
        {
            swprintf(out, (size_t)size, L"%c:\\", (wchar_t)SendMessageW(combo, CB_GETITEMDATA, (WPARAM)i, 0));
            return;
        }
    }
    field_path(IDC_CARD, out, size);
}

static int to_card(void)
{
    return IsDlgButtonChecked(app.dlg, IDC_TO_CARD) == BST_CHECKED;
}

/* where the copies go, as UTF-8 (free()), both NULL when not chosen */
static void destination(char **card, char **folder)
{
    wchar_t path[NGT_PATH];
    *card = *folder = NULL;
    if (to_card())
        card_path(path, NGT_PATH);
    else
        field_path(IDC_FOLDER, path, NGT_PATH);
    if (path[0])
        *(to_card() ? card : folder) = ngt_narrow(path);
}

static int has_neogeo(wchar_t letter)
{
    wchar_t path[16];
    swprintf(path, 16, L"%c:\\roms\\neogeo", letter);
    const DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* The removable drives that hold a medium. With choose set, or when the
 * field is empty, one is picked: the drive this program was started from
 * when it has /roms/neogeo, else the first removable drive that has it,
 * else the first removable drive. */
static void fill_drives(int choose)
{
    HWND combo = item(IDC_CARD);
    wchar_t keep[NGT_PATH];
    GetWindowTextW(combo, keep, NGT_PATH);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    int first = -1, first_card = -1;
    const DWORD mask = GetLogicalDrives();
    for (int d = 2; d < 26; d++) /* not A: and B: */
    {
        wchar_t root[4] = {(wchar_t)(L'A' + d), L':', L'\\', 0}, label[MAX_PATH + 1] = L"";
        if (!(mask & (1u << d)) || GetDriveTypeW(root) != DRIVE_REMOVABLE ||
            !GetVolumeInformationW(root, label, MAX_PATH + 1, NULL, NULL, NULL, NULL, 0))
            continue;
        wchar_t text[MAX_PATH + 16];
        if (*label)
            swprintf(text, MAX_PATH + 16, L"%ls  (%ls)", root, label);
        else
            swprintf(text, MAX_PATH + 16, L"%ls", root);
        const int i = (int)SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)text);
        SendMessageW(combo, CB_SETITEMDATA, (WPARAM)i, root[0]);
        if (first < 0)
            first = d;
        if (first_card < 0 && has_neogeo(root[0]))
            first_card = d;
    }
    if (!choose && *keep)
    {
        SetWindowTextW(combo, keep);
        return;
    }
    wchar_t exe[MAX_PATH];
    int pick;
    if (GetModuleFileNameW(NULL, exe, MAX_PATH) && exe[1] == L':' && has_neogeo(exe[0]))
        pick = (exe[0] & ~0x20) - L'A';
    else
        pick = first_card >= 0 ? first_card : first;
    if (pick < 0)
        return;
    const int n = (int)SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (int i = 0; i < n; i++)
        if ((int)SendMessageW(combo, CB_GETITEMDATA, (WPARAM)i, 0) == L'A' + pick)
        {
            SendMessageW(combo, CB_SETCURSEL, (WPARAM)i, 0);
            return;
        }
    wchar_t root[4] = {(wchar_t)(L'A' + pick), L':', L'\\', 0}; /* not removable, but the card */
    SetWindowTextW(combo, root);
}

/* With the card chosen and no source yet: the card's own games */
static void source_from_card(void)
{
    wchar_t src[NGT_PATH], card[NGT_PATH], games[NGT_PATH + 16];
    if (app.tab == TAB_CARTS)
        field_path(IDC_SRC, src, NGT_PATH);
    else
        swprintf(src, NGT_PATH, L"%ls", app.src_text[TAB_CARTS]);
    if (src[0] || !to_card())
        return;
    card_path(card, NGT_PATH);
    if (!card[0])
        return;
    const size_t n = wcslen(card);
    swprintf(games, NGT_PATH + 16, L"%ls%lsroms\\neogeo", card, n && card[n - 1] == L'\\' ? L"" : L"\\");
    const DWORD a = GetFileAttributesW(games);
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY))
    {
        if (app.tab != TAB_CARTS)
        {
            swprintf(app.src_text[TAB_CARTS], NGT_PATH, L"%ls", games);
            app.dirty[TAB_CARTS] = 1;
            return;
        }
        app.setting = 1;
        SetDlgItemTextW(app.dlg, IDC_SRC, games);
        app.setting = 0;
        app.src_changed = 1;
    }
}

static void dest_key(wchar_t *out, int size);

/* The shown tab's rows */
static int rows(void)
{
    return app.tab == TAB_DISCS ? app.discs.n : app.list.n;
}

static int row_state(int r)
{
    return app.tab == TAB_DISCS ? app.dstate[r] : app.state[r];
}

static int *results(void)
{
    return app.tab == TAB_DISCS ? app.dresult : app.result;
}

/* the column that says what is to be done */
static int copy_col(void)
{
    return app.tab == TAB_DISCS ? 4 : 5;
}

/* the row's box is ticked (ListView_GetCheckState() is also true for a row without a box) */
static int ticked(int r)
{
    return (ListView_GetItemState(item(IDC_GAMES), r, LVIS_STATEIMAGEMASK) >> 12) == 2;
}

static int checked_count(void)
{
    int n = 0;
    for (int r = 0; r < rows(); r++)
        n += ticked(r);
    return n;
}

/* a row with a box: not left out, not only a copy, with a destination */
static int can_tick(int r)
{
    return app.has_dest[app.tab] && row_state(r) != NGT_LEFT_OUT && row_state(r) != NGT_ONLY_COPY;
}

static void set_notice(void);

/* the rows ticked: what their copies take of the disk */
static void selected_room(ngt_need_t *s)
{
    memset(s, 0, sizeof(*s));
    for (int r = 0; app.room[app.tab] && r < rows(); r++)
        if (ticked(r))
            ngt_need_add(s, app.room[app.tab][r]);
}

static void update_buttons(void)
{
    const int working = busy();
    wchar_t card[NGT_PATH] = L"", folder[NGT_PATH] = L"";
    if (to_card())
        card_path(card, NGT_PATH);
    else
        field_path(IDC_FOLDER, folder, NGT_PATH);
    const int idle = app.job == JOB_NONE && !app.scanning;
    EnableWindow(item(IDOK), idle && checked_count() > 0);
    /* the pictures need no list: as soon as there is a card or a folder, also while the games are looked for */
    EnableWindow(item(IDC_PICTURES), app.job == JOB_NONE && (card[0] || folder[0]));
    const int sel = ListView_GetNextItem(item(IDC_GAMES), -1, LVNI_SELECTED);
    EnableWindow(item(IDC_PICK), idle && card[0] && sel >= 0 &&
                                     (app.tab == TAB_CARTS ? sel < app.list.n
                                                           : sel < app.discs.n && !app.discs.d[sel].problem[0]));
    SetDlgItemTextW(app.dlg, IDCANCEL, working ? L"Stop" : L"Close");
    EnableWindow(item(IDCANCEL), TRUE);
    for (size_t i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++)
        EnableWindow(item(inputs[i]), !working);
    if (!working)
    {
        EnableWindow(item(IDC_CARD), to_card());
        EnableWindow(item(IDC_CARD_BROWSE), to_card());
        EnableWindow(item(IDC_FOLDER), !to_card());
        EnableWindow(item(IDC_FOLDER_BROWSE), !to_card());
    }
    int on = 0, all = 0;
    for (int r = 0; r < rows(); r++)
        if (can_tick(r))
        {
            all++;
            on += ticked(r);
        }
    CheckDlgButton(app.dlg, IDC_SELECT_ALL, !on ? BST_UNCHECKED : on == all ? BST_CHECKED : BST_INDETERMINATE);
    if (!working)
        set_notice();
}

static void set_notice(void)
{
    int count[5] = {0};
    const int n = rows(), discs = app.tab == TAB_DISCS;
    for (int r = 0; r < n; r++)
        if (row_state(r) >= 0)
            count[row_state(r)]++;
    wchar_t text[256], was[256];
    const wchar_t *what = discs ? (n == 1 ? L"disc" : L"discs") : n == 1 ? L"game" : L"games";
    if (!n)
        text[0] = 0;
    else if (!app.has_dest[app.tab])
        swprintf(text, 256, L"%d %ls", n, what);
    else
    {
        int at = swprintf(text, 256, discs ? L"%d %ls: %d to copy, %d current" : L"%d %ls: %d without a copy, %d current",
                          n, what, count[NGT_MISSING] + count[NGT_OLD], count[NGT_CURRENT]);
        if (count[NGT_LEFT_OUT])
            at += swprintf(text + at, 256 - (size_t)at, L", %d left out", count[NGT_LEFT_OUT]);
        if (count[NGT_ONLY_COPY])
            at += swprintf(text + at, 256 - (size_t)at, L", %d only a copy", count[NGT_ONLY_COPY]);
        /* the ones ticked, and the room for them */
        ngt_need_t s;
        selected_room(&s);
        const ngt_disk_t *k = &app.disk[app.tab];
        if (s.n && k->free != UINT64_MAX)
            swprintf(text + at, 256 - (size_t)at, L"  \u2022  %d selected: %u MB, %ls%u MB free", s.n,
                     (unsigned)((s.most + (1 << 20) - 1) >> 20),
                     s.most > 0 && k->free < ngt_need_total(&s, k) ? L"only " : L"", (unsigned)(k->free >> 20));
    }
    GetDlgItemTextW(app.dlg, IDC_NOTICE, was, 256);
    if (wcscmp(was, text))
        SetDlgItemTextW(app.dlg, IDC_NOTICE, text);
}

static const wchar_t *copy_text(int r)
{
    static const wchar_t *const text[] = {L"to make", L"to make again", L"current", L"left out", L"only a copy"};
    static const wchar_t *const disc_text[] = {L"to copy", L"to copy again", L"current", L"left out", L""};
    const int discs = app.tab == TAB_DISCS, res = results()[r], state = row_state(r);
    if (res >= 0)
        return discs && res == RES_MADE ? L"copied" : result_text[res];
    return state < 0 ? L"" : discs ? disc_text[state] : text[state];
}

static void set_cell(int r, int col, const wchar_t *text)
{
    LVITEMW it = {0};
    it.iSubItem = col;
    it.pszText = (LPWSTR)text;
    SendMessageW(item(IDC_GAMES), LVM_SETITEMTEXTW, (WPARAM)r, (LPARAM)&it);
}

/* The shown tab's ticks, as the list has them, into app.tick[] */
static void sync_ticks(void)
{
    const int n = rows();
    int *t = (int *)realloc(app.tick[app.tab], sizeof(int) * (size_t)(n + 1));
    if (!t)
        return;
    app.tick[app.tab] = t;
    for (int r = 0; r < n; r++)
        t[r] = ticked(r);
}

/* The shown tab's rows, ticked as app.tick[] has them */
static void fill_list(void)
{
    HWND lv = item(IDC_GAMES);
    const int *tick = app.tick[app.tab];
    app.setting = 1;
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(lv);
    for (int r = 0; r < rows(); r++)
    {
        LVITEMW it = {0};
        it.mask = LVIF_TEXT;
        it.iItem = r;
        if (app.tab == TAB_DISCS)
        {
            const ngt_disc_t *d = &app.discs.d[r];
            wchar_t *name = ngt_widen(d->name), *form = ngt_widen(ngt_disc_form_name[d->form]);
            wchar_t files[16], size[32];
            swprintf(files, 16, L"%d", d->nfiles);
            swprintf(size, 32, L"%.1f MB", d->total / 1048576.0);
            it.pszText = name;
            SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it);
            set_cell(r, 1, form);
            set_cell(r, 2, files);
            set_cell(r, 3, size);
            set_cell(r, 4, copy_text(r));
            free(name), free(form);
        }
        else
        {
            const ngt_game_t *g = &app.list.g[r];
            wchar_t *set = ngt_widen(g->set), *title = ngt_widen(g->title[0] ? g->title : g->set);
            wchar_t *year = ngt_widen(g->year), *from = ngt_widen(g->copy_only ? "copy" : ngt_form_name[g->form]);
            wchar_t size[32];
            swprintf(size, 32, L"%.1f MB", game_bytes(g) / 1048576.0);
            it.pszText = set;
            SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it);
            set_cell(r, 1, title);
            set_cell(r, 2, year);
            set_cell(r, 3, from);
            set_cell(r, 4, size);
            set_cell(r, 5, copy_text(r));
            free(set), free(title), free(year), free(from);
        }
        ListView_SetItemState(lv, r, INDEXTOSTATEIMAGEMASK(can_tick(r) ? (tick && tick[r] ? 2 : 1) : 0),
                              LVIS_STATEIMAGEMASK);
    }
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(lv, NULL, TRUE);
    app.setting = 0;
    set_notice();
    update_buttons();
}

/* The disk has room for the rows ticked; else a message says how much is
 * missing, and nothing is started */
static int room_for_selected(const char *card, const char *folder)
{
    const int discs = app.tab == TAB_DISCS;
    char dest[NGT_PATH], line[256];
    ngt_disk_t k;
    ngt_need_t s;
    selected_room(&s);
    ngt_disc_dest(dest, sizeof(dest), card, folder); /* on the same disk as the cartridges' folder */
    ngt_disk(dest, &k);
    if (ngt_enough(&s, &k, discs ? "disc" : "game", line, sizeof(line)))
        return 1;
    app.disk[app.tab] = k;
    set_notice();
    wchar_t *w = ngt_widen(line);
    log_line(L"");
    log_line(w);
    SetDlgItemTextW(app.dlg, IDC_STATUS, discs ? L"Not enough free space: nothing is copied."
                                               : L"Not enough free space: nothing is converted.");
    wchar_t *text = wformat(L"%ls\n\n%ls", w,
                            s.n == 1 ? (card ? L"Make room on the SD card first." : L"Make room on the disk first.")
                            : card   ? L"Select fewer, or make room on the SD card first."
                                     : L"Select fewer, or make room on the disk first.");
    MessageBoxW(app.dlg, text, L"ngoTool", MB_OK | MB_ICONWARNING);
    free(text);
    free(w);
    return 0;
}

static void start_scan(void)
{
    if (app.job != JOB_NONE || app.scanning)
    {
        app.scan_again = 1;
        return;
    }
    scan_t *s = (scan_t *)calloc(1, sizeof(scan_t));
    if (!s)
        return;
    s->tab = app.tab;
    wchar_t src[NGT_PATH];
    field_path(IDC_SRC, src, NGT_PATH);
    if (src[0])
        s->src = ngt_narrow(src);
    destination(&s->card, &s->folder);
    s->log_games = app.src_changed;
    dest_key(app.scanned_dest[s->tab], NGT_PATH + 2);
    const wchar_t *looking = s->tab == TAB_DISCS ? L"Looking for discs..." : L"Looking for games...";
    if (app.src_changed && s->src)
    {
        log_line(L"");
        log_line(looking);
    }
    app.src_changed = 0;
    app.dirty[s->tab] = 0;
    app.scanning = 1;
    if (!app.after_convert)
        SetDlgItemTextW(app.dlg, IDC_STATUS, looking);
    update_buttons();
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, scan_worker, s, 0, NULL);
    if (t)
        CloseHandle(t);
    else
    {
        scan_free(s);
        app.scanning = 0;
        update_buttons();
    }
}

/* the new rows' ticks: a row whose game had the same state keeps its tick,
 * else it is ticked when its copy is to be made; and their results: after a
 * job, what failed or stopped stays shown */
static void carry(const int *state, int *tick, int *result, const int *old_state, const int *old_tick,
                  const int *old_result, int r, int k)
{
    if (old_state[k] != state[r])
        return;
    if (old_tick)
        tick[r] = old_tick[k];
    if (app.after_convert && state[r] != NGT_CURRENT && (old_result[k] == RES_FAILED || old_result[k] == RES_STOPPED))
        result[r] = old_result[k];
}

static void scanned(scan_t *s)
{
    const int tab = s->tab, shown = tab == app.tab;
    if (shown)
        sync_ticks();
    const int *old_tick = app.tick[tab];
    int n, *state, *tick, *result;
    if (tab == TAB_DISCS)
    {
        ngt_disc_list_t old = app.discs;
        int *old_state = app.dstate, *old_result = app.dresult;
        app.discs = s->discs;
        memset(&s->discs, 0, sizeof(s->discs));
        state = app.dstate = s->state;
        s->state = NULL;
        n = app.discs.n;
        result = app.dresult = (int *)malloc(sizeof(int) * (size_t)(n + 1));
        tick = (int *)malloc(sizeof(int) * (size_t)(n + 1));
        for (int r = 0; result && tick && state && r < n; r++)
        {
            result[r] = -1;
            tick[r] = state[r] == NGT_MISSING || state[r] == NGT_OLD;
            for (int k = 0; k < old.n; k++)
                if (!strcasecmp(old.d[k].name, app.discs.d[r].name))
                    carry(state, tick, result, old_state, old_tick, old_result, r, k);
        }
        ngt_disc_list_free(&old);
        free(old_state);
        free(old_result);
    }
    else
    {
        ngt_list_t old = app.list;
        int *old_state = app.state, *old_result = app.result;
        app.list = s->list;
        s->list.g = NULL;
        s->list.n = 0;
        state = app.state = s->state;
        s->state = NULL;
        n = app.list.n;
        result = app.result = (int *)malloc(sizeof(int) * (size_t)(n + 1));
        tick = (int *)malloc(sizeof(int) * (size_t)(n + 1));
        for (int r = 0; result && tick && state && r < n; r++)
        {
            result[r] = -1;
            tick[r] = state[r] == NGT_MISSING || state[r] == NGT_OLD;
            for (int k = 0; k < old.n; k++)
                if (!strcasecmp(old.g[k].set, app.list.g[r].set))
                    carry(state, tick, result, old_state, old_tick, old_result, r, k);
        }
        ngt_list_free(&old);
        free(old_state);
        free(old_result);
    }
    free(app.tick[tab]);
    app.tick[tab] = tick;
    free(app.room[tab]);
    app.room[tab] = s->room;
    s->room = NULL;
    app.disk[tab] = s->disk;
    app.has_dest[tab] = s->card || s->folder;
    const int after_convert = app.after_convert;
    app.after_convert = 0;
    if (shown)
    {
        fill_list();
        if (!after_convert && !busy()) /* else the job's last line, or the pictures' line, stays */
            SetDlgItemTextW(app.dlg, IDC_STATUS,
                            s->src && !n ? (tab == TAB_DISCS ? L"No discs there." : L"No games there.") : L"");
    }
    scan_free(s);
}

/* ------------------------------------------------------------------------- */
/* The BIOS files on the card                                                */
/* ------------------------------------------------------------------------- */

/* The download (ngt_bios_download()) on a thread while a task dialog shows
 * its progress. Cancel leaves the thread to end on its own: whichever of the
 * two comes last frees it. */
enum { DL_RUNNING, DL_DONE, DL_LEFT };
typedef struct
{
    char *card;
    int mask;                 /* the files (bits 1 << i) */
    int want;                 /* the one whose bytes are wanted */
    volatile LONG state, cancel;
    volatile LONG at;         /* the file being downloaded */
    volatile LONG got, total; /* its bytes */
    int shown;                /* the file the dialog names, -1: none */
    wchar_t title[64];
    uint8_t *bios;            /* that one */
    char path[NGT_BIOS_FILES][NGT_PATH], err[NGT_BIOS_FILES][512];
} bios_dl_t;

static void bios_dl_free(bios_dl_t *d)
{
    free(d->card);
    free(d->bios);
    free(d);
}

static int bios_dl_progress(void *ctx, uint64_t got, uint64_t total)
{
    bios_dl_t *d = (bios_dl_t *)ctx;
    InterlockedExchange(&d->got, (LONG)got);
    InterlockedExchange(&d->total, (LONG)total);
    return d->cancel != 0;
}

static DWORD WINAPI bios_dl_worker(void *arg)
{
    bios_dl_t *d = (bios_dl_t *)arg;
    for (int i = 0; i < NGT_BIOS_FILES && !d->cancel; i++)
    {
        if (!(d->mask & 1 << i))
            continue;
        InterlockedExchange(&d->total, 0);
        InterlockedExchange(&d->got, 0);
        InterlockedExchange(&d->at, i);
        uint8_t *b = ngt_bios_download(d->card, i, bios_dl_progress, d, d->path[i], sizeof(d->path[i]), d->err[i],
                                       sizeof(d->err[i]));
        if (i == d->want)
            d->bios = b;
        else
            free(b);
    }
    if (InterlockedExchange(&d->state, DL_DONE) == DL_LEFT)
        bios_dl_free(d);
    return 0;
}

static HRESULT CALLBACK bios_dl_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, LONG_PTR ref)
{
    (void)lp;
    bios_dl_t *d = (bios_dl_t *)ref;
    switch (msg)
    {
    case TDN_CREATED:
        SendMessageW(h, TDM_SET_PROGRESS_BAR_MARQUEE, TRUE, 30);
        break;
    case TDN_TIMER:
        if (d->at != d->shown)
        {
            int n = 0, k = 0;
            for (int i = 0; i < NGT_BIOS_FILES; i++)
                if (d->mask & 1 << i)
                    n++, k += i <= d->at;
            d->shown = d->at;
            wchar_t *name = ngt_widen(ngt_bios_name(d->shown));
            _snwprintf(d->title, 63, L"Downloading %ls (%d of %d)...", name, k, n);
            free(name);
            SendMessageW(h, TDM_SET_ELEMENT_TEXT, TDE_MAIN_INSTRUCTION, (LPARAM)d->title);
        }
        if (d->total > 0)
        {
            SendMessageW(h, TDM_SET_MARQUEE_PROGRESS_BAR, FALSE, 0);
            SendMessageW(h, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 1000));
            SendMessageW(h, TDM_SET_PROGRESS_BAR_POS, (WPARAM)((int64_t)d->got * 1000 / d->total), 0);
        }
        if (d->state == DL_DONE)
            SendMessageW(h, TDM_CLICK_BUTTON, IDCANCEL, 0); /* its only button: closes it */
        break;
    case TDN_BUTTON_CLICKED:
        if (wp == IDCANCEL && d->state != DL_DONE)
            InterlockedExchange(&d->cancel, 1);
        break;
    }
    return S_OK;
}

/* The files of mask (bits 1 << i) onto the card, with their progress, a line
 * each in the log and a message for those that failed; title the dialogs'.
 * File want when it was one of them and came (want_from its path, free()),
 * else NULL. */
static uint8_t *download_bios(const char *card, int mask, const wchar_t *title, int want, wchar_t **want_from)
{
    bios_dl_t *d = (bios_dl_t *)calloc(1, sizeof(bios_dl_t));
    if (!d || !(d->card = _strdup(card)))
    {
        free(d);
        return NULL;
    }
    d->mask = mask;
    d->want = want;
    d->shown = -1;
    wchar_t content[512];
    int len = 0;
    for (int i = 0; i < NGT_BIOS_FILES; i++)
        if (mask & 1 << i)
        {
            wchar_t *name = ngt_widen(ngt_bios_name(i)), *site = ngt_widen(ngt_bios_site(i));
            len += _snwprintf(content + len, 511 - len, L"%ls%ls%ls from %ls", len ? L", " : L"",
                              i == NGT_BIOS_UNI  ? L"the Universe BIOS 4.0, "
                              : i == NGT_BIOS_CD ? L"the Universe BIOS CD 3.3, "
                                                 : L"",
                              name, site);
            free(name);
            free(site);
        }
    _snwprintf(content + len, 511 - len, L"; onto the SD card in \\bios.");
    content[511] = 0;
    HANDLE t = CreateThread(NULL, 0, bios_dl_worker, d, 0, NULL);
    if (!t)
    {
        bios_dl_free(d);
        return NULL;
    }
    CloseHandle(t);
    TASKDIALOGCONFIG c;
    memset(&c, 0, sizeof(c));
    c.cbSize = sizeof(c);
    c.hwndParent = app.dlg;
    c.dwFlags = TDF_SHOW_MARQUEE_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_POSITION_RELATIVE_TO_WINDOW |
                TDF_ALLOW_DIALOG_CANCELLATION;
    c.pszWindowTitle = title;
    c.pszMainInstruction = L"Downloading the Neo Geo BIOS...";
    c.pszContent = content;
    c.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    c.pfCallback = bios_dl_proc;
    c.lpCallbackData = (LONG_PTR)d;
    TaskDialogIndirect(&c, NULL, NULL, NULL);
    if (InterlockedCompareExchange(&d->state, DL_LEFT, DL_RUNNING) == DL_RUNNING)
    {
        log_line(L"");
        log_line(L"The BIOS download is stopped.");
        return NULL; /* the thread frees it */
    }
    uint8_t *b = d->bios;
    d->bios = NULL;
    wchar_t failed[1024] = L"";
    log_line(L"");
    for (int i = 0; i < NGT_BIOS_FILES; i++)
    {
        if (!(d->mask & 1 << i) || (!d->path[i][0] && !d->err[i][0]))
            continue; /* not this one, or not reached */
        wchar_t *name = ngt_widen(ngt_bios_name(i)), *site = ngt_widen(ngt_bios_site(i));
        wchar_t *path = ngt_widen(d->path[i]);
        wchar_t *why = ngt_widen(d->err[i]);
        const int ok = d->path[i][0] && !d->err[i][0];
        wchar_t *line = ok ? wformat(L"%ls from %ls: %ls", name, site, path)
                           : wformat(L"%ls: not downloaded: %ls", name, why);
        log_line(line);
        if (!ok && !d->cancel)
        {
            const size_t l = wcslen(failed);
            _snwprintf(failed + l, 1023 - l, L"%ls\n\n", line);
        }
        if (ok && i == want && want_from)
            *want_from = path, path = NULL;
        free(line);
        free(why);
        free(path);
        free(site);
        free(name);
    }
    if (failed[0])
    {
        failed[1023] = 0;
        wchar_t *text = wformat(L"Not every BIOS file could be downloaded:\n\n%ls", failed);
        MessageBoxW(app.dlg, text, title, MB_OK | MB_ICONWARNING);
        free(text);
    }
    if (d->cancel)
        log_line(L"The BIOS download is stopped.");
    bios_dl_free(d);
    return b;
}

/* The BIOS files the card at card lacks: the user is asked, once a session
 * for a card, and those wanted are downloaded onto it */
static void ask_card_bios(const char *card)
{
    wchar_t *wcard = ngt_widen(card);
    const int asked = !_wcsicmp(wcard, app.bios_asked);
    const int missing = asked ? 0 : ngt_bios_missing(card);
    if (!missing)
    {
        free(wcard);
        return;
    }
    wcsncpy(app.bios_asked, wcard, NGT_PATH - 1);
    wchar_t files[512] = L"";
    int n = 0;
    for (int i = 0; i < NGT_BIOS_FILES; i++)
        if (missing & 1 << i)
        {
            wchar_t *name = ngt_widen(ngt_bios_name(i)), *site = ngt_widen(ngt_bios_site(i));
            const size_t l = wcslen(files);
            _snwprintf(files + l, 512 - l - 1, L"•  %ls, from %ls\n", name, site);
            free(name);
            free(site);
            n++;
        }
    wchar_t *text = wformat(L"picoNeoGeo needs the UniBIOS (uni-bios.rom) to start a game, sfix.sfix and "
                            L"sm1.sm1 for the arcade mode (MVS), and the UniBIOS CD (uni-bioscd.rom) for the Neo "
                            L"Geo CD discs in \\roms\\neogeocd. The SD card in %ls lacks, in \\bios and "
                            L"\\roms\\neogeo or \\roms\\neogeocd:\n\n%ls\nDownload %ls into \\bios on the card, "
                            L"where updateAll puts %ls too?",
                            wcard, files, n > 1 ? L"them" : L"it", n > 1 ? L"them" : L"it");
    free(wcard);
    TASKDIALOGCONFIG c;
    memset(&c, 0, sizeof(c));
    c.cbSize = sizeof(c);
    c.hwndParent = app.dlg;
    c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    c.pszWindowTitle = L"ngoTool";
    c.pszMainIcon = TD_INFORMATION_ICON;
    c.pszMainInstruction = L"The SD card lacks Neo Geo BIOS files";
    c.pszContent = text;
    c.pszFooterIcon = TD_WARNING_ICON;
    c.pszFooter = WIDEN(NGT_BIOS_COPYRIGHT);
    c.dwCommonButtons = TDCBF_YES_BUTTON | TDCBF_NO_BUTTON;
    c.nDefaultButton = IDYES;
    int pressed = IDNO;
    if (FAILED(TaskDialogIndirect(&c, &pressed, NULL, NULL)))
        pressed = IDNO;
    free(text);
    if (pressed == IDYES)
        free(download_bios(card, missing, L"ngoTool", NGT_BIOS_UNI, NULL));
}

static int is_dir(const wchar_t *path)
{
    const DWORD a = path[0] ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* At the start, and when another card is chosen. A card picked from the list
 * or with Browse... is asked about; one the program chose or the user typed
 * only when it holds /roms/neogeo or /roms/neogeocd (a card for picoNeoGeo,
 * not just the first removable drive or a path half typed). */
static void check_card_bios(int picked)
{
    wchar_t card[NGT_PATH], dir[NGT_PATH + 16], cd[NGT_PATH + 16];
    if (!to_card())
        return;
    card_path(card, NGT_PATH);
    const wchar_t *sep = card[0] && card[wcslen(card) - 1] == L'\\' ? L"" : L"\\";
    _snwprintf(dir, NGT_PATH + 15, L"%ls%lsroms\\neogeo", card, sep);
    dir[NGT_PATH + 15] = 0;
    _snwprintf(cd, NGT_PATH + 15, L"%ls%lsroms\\neogeocd", card, sep);
    cd[NGT_PATH + 15] = 0;
    if (!is_dir(card) || (!picked && !is_dir(dir) && !is_dir(cd)))
        return;
    char *c = ngt_narrow(card);
    if (c)
        ask_card_bios(c);
    free(c);
}

/* Copy, on the discs' tab: the discs ticked */
static void copy_discs(void)
{
    copy_t *c = (copy_t *)calloc(1, sizeof(copy_t));
    const int n = checked_count();
    if (!c || !n)
    {
        free(c);
        return;
    }
    c->index = (int *)malloc(sizeof(int) * (size_t)n);
    destination(&c->card, &c->folder);
    if (!c->index || (!c->card && !c->folder))
    {
        free(c->index), free(c->card), free(c->folder), free(c);
        return;
    }
    if (!room_for_selected(c->card, c->folder))
    {
        free(c->index), free(c->card), free(c->folder), free(c);
        return;
    }
    for (int r = 0; r < app.discs.n && c->n < n; r++)
        if (ticked(r))
            c->index[c->n++] = r;
    if (c->card)
    {
        /* the card's /roms/neogeocd first, so that its check asks for the CD BIOS too */
        char dest[NGT_PATH];
        ngt_disc_dest(dest, sizeof(dest), c->card, NULL);
        ngt_mkdirs(dest);
        wchar_t *w = ngt_widen(c->card);
        if (w && _wcsicmp(w, app.cd_asked) && (ngt_bios_missing(c->card) & 1 << NGT_BIOS_CD))
        {
            wcsncpy(app.cd_asked, w, NGT_PATH - 1);
            app.bios_asked[0] = 0; /* asked again, now with the CD BIOS */
        }
        free(w);
        ask_card_bios(c->card);
    }
    app.cancel = 0;
    app.job = JOB_COPY;
    SendMessageW(item(IDC_PROGRESS), PBM_SETPOS, 0, 0);
    update_buttons();
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, copy_worker, c, 0, NULL);
    if (t)
        CloseHandle(t);
    else
    {
        free(c->index), free(c->card), free(c->folder), free(c);
        app.job = JOB_NONE;
        update_buttons();
    }
}

/* Convert, on the cartridges' tab (Copy on the discs') */
static void convert(void)
{
    if (app.tab == TAB_DISCS)
    {
        copy_discs();
        return;
    }
    convert_t *c = (convert_t *)calloc(1, sizeof(convert_t));
    const int n = checked_count();
    if (!c || !n)
    {
        free(c);
        return;
    }
    c->g = (ngt_game_t *)malloc(sizeof(ngt_game_t) * (size_t)n);
    c->index = (int *)malloc(sizeof(int) * (size_t)n);
    destination(&c->card, &c->folder);
    if (!c->g || !c->index || (!c->card && !c->folder))
    {
        free(c->g), free(c->index), free(c->card), free(c->folder), free(c);
        return;
    }
    if (!room_for_selected(c->card, c->folder))
    {
        free(c->g), free(c->index), free(c->card), free(c->folder), free(c);
        return;
    }
    for (int r = 0; r < app.list.n; r++)
        if (ticked(r))
        {
            c->index[c->n] = r;
            c->g[c->n++] = app.list.g[r];
        }
    if (c->card)
        ask_card_bios(c->card);
    app.cancel = 0;
    app.job = JOB_CONVERT;
    SendMessageW(item(IDC_PROGRESS), PBM_SETPOS, 0, 0);
    update_buttons();
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, convert_worker, c, 0, NULL);
    if (t)
        CloseHandle(t);
    else
    {
        app.job = JOB_NONE;
        update_buttons();
    }
}

/* A newer ngoTool: whether to update, asked once. TIMER_OFFER calls this
 * until nothing else is going on: a question in the middle of a job, or on
 * top of another window of the program (which disables this one), would be in
 * the way. */
static void offer_update(void)
{
    if (busy() || app.closing || !IsWindowEnabled(app.dlg) || GetCapture())
        return;
    KillTimer(app.dlg, TIMER_OFFER);
    wchar_t *tag = ngt_widen(app.newer.tag), *text;
    if (!ngt_self_writable())
    {
        text = wformat(L"ngoTool %ls is available, but the folder of this program cannot be written to: %ls", tag,
                       WIDEN(NGT_RELEASES_PAGE));
        log_line(text);
        free(text);
        free(tag);
        return;
    }
    text = wformat(L"A new version of ngoTool is available: %ls (this is %ls). Update now?\n\n"
                   L"ngoTool closes and starts the new version.", tag, NGT_VERSION_W);
    /* No by default: the user may be typing when this appears */
    const int yes = MessageBoxW(app.dlg, text, L"ngoTool", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
    free(text);
    if (yes && !busy())
    {
        app.cancel = 0;
        app.job = JOB_SELF;
        app.self_permille = 0;
        SendMessageW(item(IDC_PROGRESS), PBM_SETPOS, 0, 0);
        text = wformat(L"Downloading ngoTool %ls...", tag);
        SetDlgItemTextW(app.dlg, IDC_STATUS, text);
        free(text);
        update_buttons();
        HANDLE t = (HANDLE)_beginthreadex(NULL, 0, self_worker, NULL, 0, NULL);
        if (t)
            CloseHandle(t);
        else
        {
            app.job = JOB_NONE;
            update_buttons();
        }
    }
    free(tag);
}

/* the update did not come to its end: this program stays */
static void not_updated(void)
{
    if (app.self_result > 0)
    {
        SetDlgItemTextW(app.dlg, IDC_STATUS, L"Stopped: ngoTool is not updated.");
        return;
    }
    SetDlgItemTextW(app.dlg, IDC_STATUS, L"ngoTool is not updated.");
    char line[NGT_PATH + 64];
    snprintf(line, sizeof(line), "ngoTool is not updated: %s", app.self_error);
    post_log(NULL, line);
    wchar_t *why = ngt_widen(app.self_error);
    wchar_t *text = wformat(L"ngoTool is not updated: %.1000ls.\n\nThe new version can be downloaded from %ls", why,
                            WIDEN(NGT_RELEASES_PAGE));
    MessageBoxW(app.dlg, text, L"ngoTool", MB_OK | MB_ICONWARNING);
    free(text);
    free(why);
}

static void job_done(int job)
{
    if (job == JOB_SELF && !app.self_result) /* the new version runs */
    {
        EndDialog(app.dlg, 0);
        return;
    }
    if (job == JOB_SCAN)
        app.scanning = 0;
    else
        app.job = JOB_NONE;
    if (app.closing && !busy())
    {
        EndDialog(app.dlg, 0);
        return;
    }
    update_buttons();
    if (job == JOB_CONVERT || job == JOB_COPY || app.scan_again)
    {
        /* the copies as they are now */
        app.after_convert |= job == JOB_CONVERT || job == JOB_COPY;
        app.scan_again = 0;
        start_scan();
    }
    if (job == JOB_SELF)
        not_updated();
}

static void close_or_stop(void)
{
    if (busy())
    {
        InterlockedExchange(&app.cancel, 1);
        SetDlgItemTextW(app.dlg, IDC_STATUS, L"Stopping...");
        return;
    }
    EndDialog(app.dlg, 0);
}

/* a file the user picks; 1: out is its path */
static int open_file(HWND owner, const wchar_t *title, const COMDLG_FILTERSPEC *types, UINT ntypes, wchar_t *out,
                     int size)
{
    IFileOpenDialog *d;
    int ok = 0;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d)))
        return 0;
    IFileOpenDialog_SetFileTypes(d, ntypes, types);
    IFileOpenDialog_SetTitle(d, title);
    DWORD opts;
    IFileOpenDialog_GetOptions(d, &opts);
    IFileOpenDialog_SetOptions(d, opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
    IShellItem *result;
    if (SUCCEEDED(IFileOpenDialog_Show(d, owner)) && SUCCEEDED(IFileOpenDialog_GetResult(d, &result)))
    {
        wchar_t *path;
        if (SUCCEEDED(IShellItem_GetDisplayName(result, SIGDN_FILESYSPATH, &path)))
        {
            swprintf(out, (size_t)size, L"%ls", path);
            ok = 1;
            CoTaskMemFree(path);
        }
        IShellItem_Release(result);
    }
    IFileOpenDialog_Release(d);
    return ok;
}

/* a zip file the user picks; 1: out is its path */
static int pick_zip(HWND owner, wchar_t *out, int size)
{
    static const COMDLG_FILTERSPEC types[] = {{L"Zip files", L"*.zip"}, {L"All files", L"*.*"}};
    return open_file(owner, L"Choose " WIDEN(NGT_PICTURES_ASSET), types, 2, out, size);
}

/* the pictures window's controls for its choice: the standard pictures or the online ones */
static void pic_choice(HWND dlg, const pictures_t *p)
{
    const int online = IsDlgButtonChecked(dlg, IDC_PIC_ONLINE) == BST_CHECKED;
    static const int standard_ids[] = {IDC_PIC_WHERE, IDC_PIC_CARD, IDC_PIC_RELEASE, IDC_PIC_LATEST, IDC_PIC_REPLACE,
                                       IDC_PIC_ZIP};
    static const int online_ids[] = {IDC_PIC_ONLINE_TEXT, IDC_PIC_KIND_LABEL, IDC_PIC_KIND, IDC_PIC_ALL};
    for (size_t i = 0; i < sizeof(standard_ids) / sizeof(standard_ids[0]); i++)
        EnableWindow(GetDlgItem(dlg, standard_ids[i]), !online);
    for (size_t i = 0; i < sizeof(online_ids) / sizeof(online_ids[0]); i++)
        EnableWindow(GetDlgItem(dlg, online_ids[i]), online);
    if (online)
        SetDlgItemTextW(dlg, IDOK, L"&Get the pictures");
    else if (p->have_rel)
    {
        wchar_t *tag = ngt_widen(p->rel.tag);
        wchar_t *text = wformat(strcmp(p->tag, p->rel.tag) ? L"&Install %ls" : L"&Install %ls again", tag);
        SetDlgItemTextW(dlg, IDOK, text);
        free(text);
        free(tag);
    }
    else
        SetDlgItemTextW(dlg, IDOK, L"&Install");
    EnableWindow(GetDlgItem(dlg, IDOK), online || p->have_rel);
    SendMessageW(dlg, DM_SETDEFID, online || p->have_rel ? IDOK : IDC_PIC_ZIP, 0);
}

static INT_PTR CALLBACK pictures_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    pictures_t *p = (pictures_t *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg)
    {
    case WM_INITDIALOG:
    {
        p = (pictures_t *)lp;
        SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)p);
        if (p->in_folder)
        {
            SetDlgItemTextW(dlg, IDC_PIC_INTRO,
                            L"The carousel pictures of the games and discs, for \\Metadata\\neogeo and "
                            L"\\Metadata\\neogeocd in the folder for the copies. Copy its Metadata folder to the root "
                            L"of the SD card.");
            SetDlgItemTextW(dlg, IDC_PIC_WHERE, L"In the folder:");
            SetDlgItemTextW(dlg, IDC_PIC_ONLINE, L"&Online pictures, for each game and disc in the folder");
        }
        HWND kind = GetDlgItem(dlg, IDC_PIC_KIND);
        static const wchar_t *const kinds[NGT_ONLINE_KINDS] = {L"Title screens", L"In-game pictures", L"Box art"};
        for (int k = 0; k < NGT_ONLINE_KINDS; k++)
            SendMessageW(kind, CB_ADDSTRING, 0, (LPARAM)kinds[k]);
        SendMessageW(kind, CB_SETCURSEL, (WPARAM)app.pic_kind, 0);
        CheckDlgButton(dlg, IDC_PIC_ALL, app.pic_all ? BST_CHECKED : BST_UNCHECKED);
        CheckRadioButton(dlg, IDC_PIC_STANDARD, IDC_PIC_ONLINE, app.pic_online ? IDC_PIC_ONLINE : IDC_PIC_STANDARD);
        wchar_t *tag = ngt_widen(p->tag);
        wchar_t *text = !p->tag[0]                       ? wformat(L"none")
                        : !strcmp(p->tag, NGT_LOCAL_TAG) ? wformat(L"from a zip file (%d files)", p->files)
                                                         : wformat(L"%ls (%d files)", tag, p->files);
        SetDlgItemTextW(dlg, IDC_PIC_CARD, text);
        free(text);
        free(tag);
        SetDlgItemTextW(dlg, IDC_PIC_LATEST, L"looking it up...");
        pic_choice(dlg, p);
        latest_t *l = (latest_t *)calloc(1, sizeof(latest_t));
        HANDLE t = NULL;
        if (l)
        {
            l->dlg = dlg;
            t = (HANDLE)_beginthreadex(NULL, 0, latest_worker, l, 0, NULL);
        }
        if (t)
            CloseHandle(t);
        else
            free(l), SetDlgItemTextW(dlg, IDC_PIC_LATEST, L"cannot be looked up");
        SetFocus(GetDlgItem(dlg, app.pic_online ? IDOK : IDC_PIC_ZIP));
        return FALSE;
    }

    case WM_APP_LATEST:
    {
        latest_t *l = (latest_t *)lp;
        if (l->ok)
        {
            p->rel = l->rel;
            p->have_rel = 1;
            wchar_t *tag = ngt_widen(l->rel.tag);
            wchar_t *text = wformat(L"%ls (%.1f MB)", tag, l->rel.size / 1048576.0);
            SetDlgItemTextW(dlg, IDC_PIC_LATEST, text);
            free(text);
            free(tag);
        }
        else
        {
            wchar_t *err = ngt_widen(l->err);
            SetDlgItemTextW(dlg, IDC_PIC_LATEST, err);
            free(err);
        }
        pic_choice(dlg, p);
        free(l);
        return TRUE;
    }

    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case IDC_PIC_STANDARD:
        case IDC_PIC_ONLINE:
            if (HIWORD(wp) == BN_CLICKED)
                pic_choice(dlg, p);
            return TRUE;
        case IDOK:
        {
            const LRESULT kind = SendDlgItemMessageW(dlg, IDC_PIC_KIND, CB_GETCURSEL, 0, 0);
            app.pic_online = IsDlgButtonChecked(dlg, IDC_PIC_ONLINE) == BST_CHECKED;
            app.pic_kind = kind >= 0 && kind < NGT_ONLINE_KINDS ? (int)kind : NGT_ONLINE_TITLE;
            app.pic_all = IsDlgButtonChecked(dlg, IDC_PIC_ALL) == BST_CHECKED;
            if (app.pic_online)
            {
                p->online = 1;
                p->kind = app.pic_kind;
                p->all = app.pic_all;
                EndDialog(dlg, 1);
            }
            else if (p->have_rel)
            {
                p->replace = IsDlgButtonChecked(dlg, IDC_PIC_REPLACE) == BST_CHECKED;
                p->zip[0] = 0;
                EndDialog(dlg, 1);
            }
            return TRUE;
        }
        case IDC_PIC_ZIP:
            if (pick_zip(dlg, p->zip, NGT_PATH))
            {
                p->replace = IsDlgButtonChecked(dlg, IDC_PIC_REPLACE) == BST_CHECKED;
                EndDialog(dlg, 1);
            }
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, 0);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* the Pictures button: its window, then the worker. With the copies to a
 * folder, the pictures go to that folder's \Metadata\neogeo, which the user
 * copies to the card's root. */
static void pictures(void)
{
    char *card, *folder;
    destination(&card, &folder);
    pictures_t *p = card || folder ? (pictures_t *)calloc(1, sizeof(pictures_t)) : NULL;
    if (!p)
    {
        free(card);
        free(folder);
        return;
    }
    p->card = card ? card : folder;
    p->in_folder = !card;
    p->permille = -1;
    ngt_pictures_card(p->card, p->tag, sizeof(p->tag), &p->files);
    if (DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_PICTURES), app.dlg, pictures_proc, (LPARAM)p) != 1)
    {
        pictures_free(p);
        return;
    }
    if (p->in_folder)
    {
        ngt_stat_t st;
        if (ngt_stat(p->card, &st) != 0 && ngt_mkdirs(p->card) != 0)
        {
            log_line(L"");
            char line[NGT_PATH + 64];
            snprintf(line, sizeof(line), "%s: the folder cannot be made", p->card);
            post_log(NULL, line);
            SetDlgItemTextW(app.dlg, IDC_STATUS, L"The pictures are not installed: see the log.");
            pictures_free(p);
            return;
        }
    }
    else
        ask_card_bios(p->card);
    app.cancel = 0;
    app.job = JOB_PICTURES;
    SendMessageW(item(IDC_PROGRESS), PBM_SETPOS, 0, 0);
    update_buttons();
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, pictures_worker, p, 0, NULL);
    if (t)
        CloseHandle(t);
    else
    {
        pictures_free(p);
        app.job = JOB_NONE;
        update_buttons();
    }
}

/* ------------------------------------------------------------------------- */
/* The picture picker                                                        */
/* ------------------------------------------------------------------------- */

static void pick_text(pick_t *p, wchar_t *text)
{
    if (!PostMessageW(p->dlg, WM_APP_PICK_TEXT, 0, (LPARAM)text))
        free(text);
}

static int pick_reading(void *ctx, uint32_t done, uint32_t total)
{
    pick_t *p = (pick_t *)ctx;
    const int pc = total ? (int)((uint64_t)done * 100 / total) : 0;
    if (pc != p->percent)
    {
        p->percent = pc;
        pick_text(p, wformat(L"Reading the game: %d%%", pc));
    }
    return p->stop != 0;
}

static int pick_frame(void *ctx, int f, const uint16_t *fb)
{
    pick_t *p = (pick_t *)ctx;
    if (p->stop)
        return 1;
    pick_frame_t *pf = (pick_frame_t *)malloc(sizeof(pick_frame_t));
    if (pf)
    {
        pf->kind = -1;
        pf->frame = f;
        ngt_shrink(fb, pf->pic);
        for (int y = 0; y < NGT_SHOWN_H; y++)
            memcpy(pf->shown + y * NGT_SHOWN_W, fb + y * NGT_FB_W + NGT_SHOWN_X, NGT_SHOWN_W * sizeof(uint16_t));
        if (!PostMessageW(p->dlg, WM_APP_FRAME, 0, (LPARAM)pf))
            free(pf);
    }
    return p->stop != 0;
}

static int pick_unpacking(void *ctx, uint64_t done, uint64_t total)
{
    pick_t *p = (pick_t *)ctx;
    const int pc = total ? (int)(done * 100 / total) : 0;
    if (pc != p->percent)
    {
        p->percent = pc;
        pick_text(p, wformat(L"Unpacking the disc: %d%%", pc));
    }
    return p->stop != 0;
}

/* the disc's attract mode, from its sheet: its own, the card's copy's, or a
 * zip unpacked for it. What went wrong, NULL: nothing. */
static wchar_t *run_disc(pick_t *p)
{
    char dest[NGT_PATH], cue[NGT_PATH], temp[NGT_PATH], why[2 * NGT_PATH] = "";
    ngt_disc_dest(dest, sizeof(dest), p->card, NULL);
    pick_text(p, wformat(L"Reading the disc..."));
    const int r = ngt_disc_open(dest, &p->d, cue, sizeof(cue), temp, sizeof(temp), pick_unpacking, p, why, sizeof(why));
    int ok = r != 0;
    if (r == 1)
    {
        ok = ngt_run_disc(cue, p->bios, NGT_FIRST_FRAME, NGT_FRAME_STEP, NGT_LAST_DISC_FRAME, pick_frame, p, why,
                          sizeof(why));
        ngt_disc_close(&p->d, temp);
    }
    if (ok || p->stop)
        return NULL;
    wchar_t *w = ngt_widen(why), *end = wformat(L"The disc does not run: %ls", w);
    free(w);
    return end;
}

static unsigned __stdcall pick_worker(void *arg)
{
    pick_t *p = (pick_t *)arg;
    if (p->is_disc)
    {
        wchar_t *e = run_disc(p);
        if (!PostMessageW(p->dlg, WM_APP_PICK_END, 0, (LPARAM)e))
            free(e);
        return 0;
    }
    ngo_header_t h;
    char why[256];
    wchar_t *end = NULL;
    pick_text(p, wformat(L"Reading the game..."));
    uint8_t *copy = ngt_make_memory(&p->g, pick_reading, p, &h, why, sizeof(why));
    if (!copy && !p->stop)
    {
        wchar_t *w = ngt_widen(why);
        end = wformat(L"The game cannot be read: %ls", w);
        free(w);
    }
    else if (copy && !ngt_run_attract(copy, p->bios, NGT_FIRST_FRAME, NGT_FRAME_STEP, NGT_LAST_FRAME, pick_frame, p))
        end = wformat(L"The game does not run: its data does not make a cartridge.");
    free(copy);
    if (!PostMessageW(p->dlg, WM_APP_PICK_END, 0, (LPARAM)end))
        free(end);
    return 0;
}

static void pick_status(pick_t *p);

static int online_progress(void *ctx, uint64_t done, uint64_t total)
{
    (void)done;
    (void)total;
    return ((pick_t *)ctx)->stop != 0;
}

/* The online pictures' worker: the game's title screen, in-game picture and
 * box art from libretro-thumbnails, each posted as it comes */
static unsigned __stdcall online_worker(void *arg)
{
    pick_t *p = (pick_t *)arg;
    static const wchar_t *const what[NGT_ONLINE_KINDS] = {L"title screen", L"in-game picture", L"box art"};
    const wchar_t *missing[NGT_ONLINE_KINDS];
    int got = 0, nmissing = 0;
    char err[512] = "";
    for (int k = 0; k < NGT_ONLINE_KINDS && !p->stop; k++)
    {
        pick_frame_t *pf = (pick_frame_t *)malloc(sizeof(pick_frame_t));
        if (!pf)
        {
            snprintf(err, sizeof(err), "%s", "out of memory");
            break;
        }
        char why[512];
        const int r = p->is_disc
                          ? ngt_online_get_disc(p->d.name, k, pf->pic, pf->shown, online_progress, p, why, sizeof(why))
                          : ngt_online_get(p->g.set, k, pf->pic, pf->shown, online_progress, p, why, sizeof(why));
        if (r == 0)
        {
            pf->kind = k;
            pf->frame = 0;
            if (PostMessageW(p->dlg, WM_APP_ONLINE, 0, (LPARAM)pf))
                got++;
            else
                free(pf);
            continue;
        }
        free(pf);
        if (r == 1)
            missing[nmissing++] = what[k];
        else if (!err[0])
            snprintf(err, sizeof(err), "%s", why);
    }
    wchar_t *text;
    if (p->stop)
        text = NULL;
    else if (err[0])
    {
        wchar_t *w = ngt_widen(err);
        text = got ? wformat(L"Online pictures: %d of 3 (%ls).", got, w)
                   : wformat(L"The online pictures cannot be fetched: %ls.", w);
        free(w);
    }
    else if (!got)
        text = wformat(L"libretro-thumbnails has no pictures of this game.");
    else if (nmissing == 1)
        text = wformat(L"Online pictures added; libretro-thumbnails has no %ls of this game.", missing[0]);
    else if (nmissing == 2)
        text = wformat(L"Online picture added; libretro-thumbnails has no %ls or %ls of this game.", missing[0],
                       missing[1]);
    else
        text = wformat(L"Online pictures added.");
    if (!PostMessageW(p->dlg, WM_APP_ONLINE_END, (WPARAM)got, (LPARAM)text))
        free(text);
    return 0;
}

/* Get online pictures: the worker started (once they are in the grid, the button stays off) */
static void pick_online(pick_t *p)
{
    if (p->online || p->online_done)
        return;
    EnableWindow(GetDlgItem(p->dlg, IDC_PK_ONLINE), FALSE);
    swprintf(p->online_text, 256, L"%ls", L"Fetching the online pictures...");
    pick_status(p);
    p->online = (HANDLE)_beginthreadex(NULL, 0, online_worker, p, 0, NULL);
    if (!p->online)
    {
        swprintf(p->online_text, 256, L"%ls", L"The online pictures cannot be fetched (no thread).");
        pick_status(p);
        EnableWindow(GetDlgItem(p->dlg, IDC_PK_ONLINE), TRUE);
    }
}

/* RGB555 pixels (pw x ph) as a bitmap, each pixel scale x scale */
static HBITMAP rgb_bitmap(const uint16_t *pic, int pw, int ph, int scale)
{
    const int w = pw * scale, h = ph * scale;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; /* top down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC dc = GetDC(NULL);
    HBITMAP b = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!b)
        return NULL;
    uint32_t *px = (uint32_t *)bits;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            const uint16_t c = pic[(y / scale) * pw + x / scale];
            const uint32_t r = ((c >> 10) & 31) * 255 / 31, g = ((c >> 5) & 31) * 255 / 31, bl = (c & 31) * 255 / 31;
            px[y * w + x] = r << 16 | g << 8 | bl;
        }
    return b;
}

/* a picture (NGT_PIC_W x NGT_PIC_H) as a bitmap, each pixel scale x scale */
static HBITMAP pic_bitmap(const uint16_t *pic, int scale)
{
    return rgb_bitmap(pic, NGT_PIC_W, NGT_PIC_H, scale);
}

static void pick_free(pick_t *p)
{
    for (int i = 0; i < p->n; i++)
        free(p->frames[i]);
    free(p->frames);
    if (p->now_bmp)
        DeleteObject(p->now_bmp);
    if (p->sel_bmp)
        DeleteObject(p->sel_bmp);
    if (p->pop_bmp)
        DeleteObject(p->pop_bmp);
    if (p->is_disc)
        ngt_disc_free(&p->d);
    free(p->card);
    free(p->bios);
    free(p->bios_from);
    free(p);
}

/* the worker stopped, and what it posted that is not taken yet freed */
static void pick_stop(pick_t *p)
{
    if (!p->thread && !p->online)
        return;
    InterlockedExchange(&p->stop, 1);
    HANDLE *t[2] = {&p->thread, &p->online};
    for (int i = 0; i < 2; i++)
        if (*t[i])
        {
            WaitForSingleObject(*t[i], INFINITE);
            CloseHandle(*t[i]);
            *t[i] = NULL;
        }
    MSG m;
    while (PeekMessageW(&m, p->dlg, WM_APP_FRAME, WM_APP_ONLINE_END, PM_REMOVE))
        free((void *)m.lParam);
}

static int pick_dpi(void)
{
    HDC dc = GetDC(NULL);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    return dpi;
}

/* --- The frames large: the one selected beside the grid, the one the mouse rests on in a popup --- */

#define POP_WAIT 500 /* ms the mouse rests on a frame before its popup shows */
static const wchar_t pop_class[] = L"ngoToolFramePopup";

static const wchar_t *const online_label[NGT_ONLINE_KINDS] = {L"Title screen", L"In-game", L"Box art"};
enum { GROUP_ONLINE = 1, GROUP_FRAMES = 2 }; /* the grid's sections */

static void frame_label(const pick_t *p, int i, wchar_t *out, size_t n)
{
    const pick_frame_t *f = p->frames[i];
    int on_card = 0;
    for (int k = 0; k < NGT_ONLINE_KINDS; k++)
        on_card |= p->has_now[k] && !memcmp(f->pic, p->now[k], sizeof(p->now[k]));
    if (f->kind >= 0)
        swprintf(out, n, L"%ls%ls", online_label[f->kind], on_card ? L", on the card" : L"");
    else
        swprintf(out, n, L"%.1f s%ls", f->frame / NGT_FRAME_RATE, on_card ? L", on the card" : L"");
}

/* the status line: what the online pictures came to, then the attract mode's */
static void pick_status(pick_t *p)
{
    wchar_t text[520];
    swprintf(text, 520, L"%ls%ls%ls", p->online_text, p->online_text[0] && p->run_text[0] ? L"  " : L"",
             p->run_text);
    SetDlgItemTextW(p->dlg, IDC_PK_STATUS, text);
}

static void pick_run_text(pick_t *p, const wchar_t *text)
{
    swprintf(p->run_text, 256, L"%ls", text);
    pick_status(p);
}

/* Use as set to kind, and the card's picture of that kind shown */
static void pick_kind(pick_t *p, int kind)
{
    p->kind = kind;
    SendDlgItemMessageW(p->dlg, IDC_PK_KIND, CB_SETCURSEL, (WPARAM)kind, 0);
    if (p->now_bmp)
        DeleteObject(p->now_bmp);
    p->now_bmp = p->has_now[kind] ? pic_bitmap(p->now[kind], p->scale) : NULL;
    static const wchar_t *const text[NGT_ONLINE_KINDS] = {L"On the card now, title screen:",
                                                          L"On the card now, in-game picture:",
                                                          L"On the card now, box art:"};
    SetDlgItemTextW(p->dlg, IDC_PK_NOW_LABEL, text[kind]);
    InvalidateRect(GetDlgItem(p->dlg, IDC_PK_NOW), NULL, FALSE);
}

/* the frame selected in the grid shown large (sel -1: none) */
static void pick_select(pick_t *p, int sel)
{
    if (!p || sel == p->sel || sel >= p->n)
        return;
    p->sel = sel;
    if (p->sel_bmp)
        DeleteObject(p->sel_bmp);
    p->sel_bmp = sel >= 0 ? rgb_bitmap(p->frames[sel]->shown, NGT_SHOWN_W, NGT_SHOWN_H, p->scale) : NULL;
    wchar_t text[96] = L"Selected:";
    if (sel >= 0)
    {
        wchar_t label[64];
        frame_label(p, sel, label, 64);
        swprintf(text, 96, L"Selected: %ls", label);
    }
    SetDlgItemTextW(p->dlg, IDC_PK_SEL_LABEL, text);
    InvalidateRect(GetDlgItem(p->dlg, IDC_PK_SEL), NULL, FALSE);
    const int kind = sel >= 0 && p->frames[sel]->kind >= 0 ? p->frames[sel]->kind : p->frame_kind;
    if (sel >= 0 && kind != p->kind)
        pick_kind(p, kind);
}

static void sel_draw(const pick_t *p, const DRAWITEMSTRUCT *di)
{
    /* only the border: a fill below the picture would show for a moment */
    FrameRect(di->hDC, &di->rcItem, GetSysColorBrush(COLOR_3DSHADOW));
    RECT r = di->rcItem;
    InflateRect(&r, -1, -1);
    if (p->sel_bmp)
    {
        HDC mem = CreateCompatibleDC(di->hDC);
        HGDIOBJ old = SelectObject(mem, p->sel_bmp);
        BitBlt(di->hDC, r.left, r.top, NGT_SHOWN_W * p->scale, NGT_SHOWN_H * p->scale, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
        return;
    }
    FillRect(di->hDC, &r, GetSysColorBrush(COLOR_BTNFACE));
    static const wchar_t hint[] = L"Click a frame to see it here, or rest the mouse pointer on one.";
    HGDIOBJ font = SelectObject(di->hDC, (HFONT)SendMessageW(p->dlg, WM_GETFONT, 0, 0));
    SetBkMode(di->hDC, TRANSPARENT);
    SetTextColor(di->hDC, GetSysColor(COLOR_GRAYTEXT));
    InflateRect(&r, -8, -8);
    RECT t = r; /* its height for the width, then centred */
    DrawTextW(di->hDC, hint, -1, &t, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
    const int th = t.bottom - t.top;
    t = r;
    t.top += (r.bottom - r.top - th) / 2;
    DrawTextW(di->hDC, hint, -1, &t, DT_CENTER | DT_WORDBREAK);
    SelectObject(di->hDC, font);
}

static LRESULT CALLBACK pop_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    pick_t *p = (pick_t *)GetWindowLongPtrW(w, GWLP_USERDATA);
    switch (msg)
    {
    case WM_NCHITTEST:
        return HTTRANSPARENT; /* the mouse goes on to the grid below */
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        RECT c;
        GetClientRect(w, &c);
        if (p && p->pop_bmp && p->pop_item >= 0 && p->pop_item < p->n)
        {
            const int iw = NGT_SHOWN_W * p->pop_scale, ih = NGT_SHOWN_H * p->pop_scale;
            HDC mem = CreateCompatibleDC(dc);
            HGDIOBJ old = SelectObject(mem, p->pop_bmp);
            BitBlt(dc, 0, 0, iw, ih, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteDC(mem);
            RECT strip = {0, ih, c.right, c.bottom};
            FillRect(dc, &strip, GetSysColorBrush(COLOR_INFOBK));
            wchar_t label[64];
            frame_label(p, p->pop_item, label, 64);
            HGDIOBJ font = SelectObject(dc, (HFONT)SendMessageW(p->dlg, WM_GETFONT, 0, 0));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, GetSysColor(COLOR_INFOTEXT));
            DrawTextW(dc, label, -1, &strip, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, font);
        }
        EndPaint(w, &ps);
        return 0;
    }
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static void pop_create(pick_t *p)
{
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = pop_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = pop_class;
    RegisterClassExW(&wc); /* the second time: already there */
    /* owned by the picker: goes with it */
    p->pop = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, pop_class, L"", WS_POPUP | WS_BORDER,
                             0, 0, 0, 0, p->dlg, NULL, GetModuleHandleW(NULL), NULL);
    if (p->pop)
        SetWindowLongPtrW(p->pop, GWLP_USERDATA, (LONG_PTR)p);
}

static void pop_hide(pick_t *p)
{
    if (p->pop && p->pop_item >= 0)
        ShowWindow(p->pop, SW_HIDE);
    p->pop_item = -1;
}

/* frame i, the mouse resting on it in the grid, shown twice as large as the
 * one selected (smaller when the screen is too small): beside it, else
 * below or above it, within the screen */
static void pop_show(pick_t *p, int i)
{
    if (!p->pop || i < 0 || i >= p->n || i == p->pop_item)
        return;
    HWND lv = GetDlgItem(p->dlg, IDC_PK_FRAMES);
    RECT it;
    if (!ListView_GetItemRect(lv, i, &it, LVIR_BOUNDS))
        return;
    MapWindowPoints(lv, NULL, (POINT *)&it, 2);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromRect(&it, MONITOR_DEFAULTTONEAREST), &mi))
        return;
    const RECT wa = mi.rcWork;
    HDC dc = GetDC(p->pop);
    HGDIOBJ font = SelectObject(dc, (HFONT)SendMessageW(p->dlg, WM_GETFONT, 0, 0));
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, font);
    ReleaseDC(p->pop, dc);
    const int strip = tm.tmHeight + tm.tmHeight / 2, bx = 2 * GetSystemMetrics(SM_CXBORDER),
              by = 2 * GetSystemMetrics(SM_CYBORDER), gap = tm.tmAveCharWidth;
    int k = 2 * p->scale;
    while (k > 1 && (NGT_SHOWN_W * k + bx > wa.right - wa.left || NGT_SHOWN_H * k + strip + by > wa.bottom - wa.top))
        k--;
    const int w = NGT_SHOWN_W * k + bx, h = NGT_SHOWN_H * k + strip + by;
    int x, y;
    if (it.right + gap + w <= wa.right || it.left - gap - w >= wa.left)
    {
        x = it.right + gap + w <= wa.right ? it.right + gap : it.left - gap - w;
        y = (it.top + it.bottom - h) / 2;
    }
    else
    {
        x = (it.left + it.right - w) / 2;
        y = it.bottom + gap + h <= wa.bottom ? it.bottom + gap : it.top - gap - h;
    }
    x = x + w > wa.right ? wa.right - w : x;
    x = x < wa.left ? wa.left : x;
    y = y + h > wa.bottom ? wa.bottom - h : y;
    y = y < wa.top ? wa.top : y;
    if (p->pop_bmp)
        DeleteObject(p->pop_bmp);
    p->pop_bmp = rgb_bitmap(p->frames[i]->shown, NGT_SHOWN_W, NGT_SHOWN_H, k);
    p->pop_scale = k;
    p->pop_item = i;
    SetWindowPos(p->pop, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(p->pop, NULL, FALSE);
}

/* the frame under the point (the grid's client coordinates), -1: none */
static int frame_at(HWND lv, LPARAM lp)
{
    LVHITTESTINFO h;
    memset(&h, 0, sizeof(h));
    h.pt.x = (short)LOWORD(lp);
    h.pt.y = (short)HIWORD(lp);
    const int i = ListView_HitTest(lv, &h);
    return i >= 0 && (h.flags & LVHT_ONITEM) ? i : -1;
}

/* The grid: the mouse resting on a frame shows its popup; moving off it, a
 * click, a key, the wheel or scrolling hides it */
static LRESULT CALLBACK frames_proc(HWND lv, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    pick_t *p = (pick_t *)ref;
    switch (msg)
    {
    case WM_MOUSEMOVE:
    {
        TRACKMOUSEEVENT t;
        t.cbSize = sizeof(t);
        t.dwFlags = TME_HOVER | TME_LEAVE;
        t.hwndTrack = lv;
        t.dwHoverTime = POP_WAIT;
        TrackMouseEvent(&t);
        if (p->pop_item >= 0 && frame_at(lv, lp) != p->pop_item)
            pop_hide(p);
        break;
    }
    case WM_MOUSEHOVER:
        pop_show(p, frame_at(lv, lp));
        break;
    case WM_MOUSELEAVE:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MOUSEWHEEL:
    case WM_KEYDOWN:
    case WM_VSCROLL:
        pop_hide(p);
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(lv, frames_proc, id);
        break;
    }
    return DefSubclassProc(lv, msg, wp, lp);
}

/* the controls placed for the window's size: on the left the picture on the
 * card and below it the frame selected, large; the frames' grid filling the
 * rest */
static void pick_layout(pick_t *p)
{
    HWND dlg = p->dlg;
    RECT c, u = {7, 8, 90, 14}, v = {4, 0, 53, 0}, k = {28, 60, 74, 0};
    GetClientRect(dlg, &c);
    MapDialogRect(dlg, &u); /* margin, a line of text, the button's width and height */
    MapDialogRect(dlg, &v); /* the gap, Cancel's width */
    MapDialogRect(dlg, &k); /* Use as: the label's width, the list's height and width */
    const int m = u.left, line = u.top, bw = u.right, bh = u.bottom, gap = v.left, cw = v.right;
    const int pw = NGT_PIC_W * p->scale + 2, ph = NGT_PIC_H * p->scale + 2;
    const int lw = NGT_SHOWN_W * p->scale + 2, lh = NGT_SHOWN_H * p->scale + 2;
    const int W = c.right, H = c.bottom, top = m + 3 * line + gap * 2;
    const int gx = m + lw + 2 * m, by = H - m - bh, sy = top + line + gap + ph + 3 * gap;
    p->need_h = sy + line + gap + lh + 2 * gap + bh + m;
    const int ox = W - m - cw - gap - bw, kx = ox - 2 * gap - k.right; /* Use this picture, Use as */
    HDWP d = BeginDeferWindowPos(12);
#define PLACE(id, x, y, w, h)                                                                                         \
    if (d)                                                                                                             \
    d = DeferWindowPos(d, GetDlgItem(dlg, id), NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE)
    PLACE(IDC_PK_INFO, m, m, W - 2 * m, 3 * line + gap);
    PLACE(IDC_PK_NOW_LABEL, m, top, lw, line);
    PLACE(IDC_PK_NOW, m, top + line + gap, pw, ph);
    PLACE(IDC_PK_SEL_LABEL, m, sy, lw, line);
    PLACE(IDC_PK_SEL, m, sy + line + gap, lw, lh);
    PLACE(IDC_PK_FRAMES, gx, top, W - gx - m, by - gap * 2 - top);
    PLACE(IDC_PK_ONLINE, m, by, bw, bh);
    PLACE(IDC_PK_STATUS, m + bw + 2 * gap, by + (bh - line) / 2, kx - k.left - 2 * gap - (m + bw + 2 * gap), line);
    PLACE(IDC_PK_KIND_LABEL, kx - k.left, by + (bh - line) / 2, k.left, line);
    PLACE(IDC_PK_KIND, kx, by, k.right, k.top);
    PLACE(IDOK, ox, by, bw, bh);
    PLACE(IDCANCEL, W - m - cw, by, cw, bh);
#undef PLACE
    if (d)
        EndDeferWindowPos(d);
}

static void pick_init(pick_t *p, HWND dlg)
{
    p->dlg = dlg;
    p->picked = -1;
    p->percent = -1;
    p->sel = -1;
    p->pop_item = -1;
    const int dpi = pick_dpi();
    p->scale = (dpi + 48) / 96 < 1 ? 1 : (dpi + 48) / 96;
    wchar_t *title = ngt_widen(p->is_disc ? p->d.name : p->g.title[0] ? p->g.title : p->g.set);
    wchar_t *set = p->is_disc ? wformat(L"Neo Geo CD") : ngt_widen(p->g.set);
    int online = !p->is_disc && ngt_online_kinds(p->g.set) != 0;
    for (int k = 0; p->is_disc && k < NGT_ONLINE_KINDS; k++)
        online |= ngt_online_disc(p->d.name, k) != NULL;
    wchar_t *text = wformat(L"%ls (%ls): its attract mode from power on, a frame every half second for %ls minutes, "
                            L"each as the carousel shows it. %ls Click a picture to see it larger on the left, or "
                            L"rest the mouse pointer on it. Pick one, and what it is used as. BIOS: %ls",
                            title, set, p->is_disc ? L"three" : L"two",
                            online ? L"Get online pictures adds its title screen, a picture of it being played and "
                                     L"its box art from libretro-thumbnails, in a section above the frames."
                                   : L"libretro-thumbnails has no online pictures of this game.",
                            p->bios_from);
    SetDlgItemTextW(dlg, IDC_PK_INFO, text);
    free(text);
    text = wformat(L"Pick a carousel picture: %ls", title);
    SetWindowTextW(dlg, text);
    free(text);
    free(title);
    free(set);
    /* the pictures on the card now */
    for (int k = 0; k < NGT_ONLINE_KINDS; k++)
    {
        size_t len = 0;
        uint8_t *f = ngt_pictures_get(p->card, p->is_disc ? p->d.name : p->g.set, p->is_disc, k, &len);
        if (f && len == NGT_PIC_FILE && f[0] == NGT_PIC_W && f[1] == 0 && f[2] == NGT_PIC_H && f[3] == 0)
        {
            for (int i = 0; i < NGT_PIC_W * NGT_PIC_H; i++)
                p->now[k][i] = (uint16_t)(f[4 + 2 * i] | f[5 + 2 * i] << 8);
            p->has_now[k] = 1;
        }
        free(f);
        SendDlgItemMessageW(dlg, IDC_PK_KIND, CB_ADDSTRING, 0, (LPARAM)online_label[k]);
    }
    pick_kind(p, NGT_ONLINE_TITLE);
    /* the grid of frames */
    HWND lv = GetDlgItem(dlg, IDC_PK_FRAMES);
    ListView_SetExtendedListViewStyle(lv, LVS_EX_DOUBLEBUFFER);
    /* two sections, each under its heading: the online pictures (shown once there are any), the frames */
    ListView_EnableGroupView(lv, TRUE);
    static wchar_t online_head[] = L"Online pictures, from libretro-thumbnails",
                   frames_head[] = L"Its attract mode, a frame every half second";
    wchar_t *heads[2] = {online_head, frames_head};
    for (int i = 0; i < 2; i++)
    {
        LVGROUP g;
        memset(&g, 0, sizeof(g));
        g.cbSize = sizeof(g);
        g.mask = LVGF_HEADER | LVGF_GROUPID;
        g.pszHeader = heads[i];
        g.iGroupId = i == 0 ? GROUP_ONLINE : GROUP_FRAMES;
        ListView_InsertGroup(lv, i, &g);
    }
    p->images = ImageList_Create(NGT_PIC_W * p->scale, NGT_PIC_H * p->scale, ILC_COLOR32, 0, 64);
    ListView_SetImageList(lv, p->images, LVSIL_NORMAL); /* the list view destroys it */
    const int sx = MulDiv(16, dpi, 96), sy = MulDiv(34, dpi, 96);
    ListView_SetIconSpacing(lv, NGT_PIC_W * p->scale + sx, NGT_PIC_H * p->scale + sy);
    SetWindowSubclass(lv, frames_proc, 1, (DWORD_PTR)p);
    pop_create(p);
    EnableWindow(GetDlgItem(dlg, IDOK), FALSE);
    EnableWindow(GetDlgItem(dlg, IDC_PK_ONLINE), online);
    /* room for five columns of frames, within the screen */
    RECT wr, cr, work;
    GetWindowRect(dlg, &wr);
    GetClientRect(dlg, &cr);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    pick_layout(p); /* need_h */
    const int frame_h = wr.bottom - wr.top - cr.bottom;
    p->min_track.x = wr.right - wr.left;
    p->min_track.y = wr.bottom - wr.top;
    if (p->min_track.y < frame_h + p->need_h) /* the preview whole, within the screen */
        p->min_track.y = frame_h + p->need_h < work.bottom - work.top ? frame_h + p->need_h : work.bottom - work.top;
    RECT u = {7, 0, 0, 0};
    MapDialogRect(dlg, &u);
    const int want_w = (wr.right - wr.left - cr.right) + 4 * u.left + NGT_SHOWN_W * p->scale + 2 +
                       5 * (NGT_PIC_W * p->scale + sx) + GetSystemMetrics(SM_CXVSCROLL) + 8;
    const int want_h = p->min_track.y;
    int w = want_w < work.right - work.left ? want_w : work.right - work.left;
    int h = want_h < work.bottom - work.top ? want_h : work.bottom - work.top;
    if (w < p->min_track.x)
        w = p->min_track.x;
    if (h < p->min_track.y)
        h = p->min_track.y;
    SetWindowPos(dlg, NULL, work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2, w,
                 h, SWP_NOZORDER);
    pick_layout(p);
    SetFocus(lv);
    p->thread = (HANDLE)_beginthreadex(NULL, 0, pick_worker, p, 0, NULL);
    if (!p->thread)
        pick_run_text(p, L"The game cannot be run (no thread).");
}

static void pick_add(pick_t *p, pick_frame_t *pf)
{
    if (p->n == p->cap)
    {
        const int cap = p->cap ? 2 * p->cap : 256;
        pick_frame_t **f = (pick_frame_t **)realloc(p->frames, (size_t)cap * sizeof(*f));
        if (!f)
        {
            free(pf);
            return;
        }
        p->frames = f;
        p->cap = cap;
    }
    HBITMAP b = pic_bitmap(pf->pic, p->scale);
    const int image = b ? ImageList_Add(p->images, b, NULL) : -1;
    if (b)
        DeleteObject(b);
    /* an online picture goes before the frames, after the online pictures before it */
    const int at = pf->kind >= 0 ? p->online_n++ : p->n;
    memmove(p->frames + at + 1, p->frames + at, (size_t)(p->n - at) * sizeof(*p->frames));
    p->frames[at] = pf;
    p->n++;
    if (pf->kind >= 0)
    {
        pop_hide(p);
        if (p->sel >= at)
            p->sel++;
    }
    wchar_t label[64];
    frame_label(p, at, label, 64);
    LVITEMW it;
    memset(&it, 0, sizeof(it));
    it.mask = LVIF_TEXT | LVIF_IMAGE | LVIF_PARAM | LVIF_GROUPID;
    it.iItem = at;
    it.pszText = label;
    it.iImage = image;
    it.lParam = at;
    it.iGroupId = pf->kind >= 0 ? GROUP_ONLINE : GROUP_FRAMES;
    HWND lv = GetDlgItem(p->dlg, IDC_PK_FRAMES);
    SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it);
    if (pf->kind >= 0)
    {
        if (at == 0) /* the first online picture (the title screen, when there is one): selected, the grid at its top */
        {
            ListView_SetItemState(lv, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(lv, 0, FALSE);
            SendMessageW(lv, WM_VSCROLL, MAKEWPARAM(SB_TOP, 0), 0);
        }
        return;
    }
    wchar_t status[96];
    swprintf(status, 96, L"Running its attract mode: %d s of %d s", (int)(pf->frame / NGT_FRAME_RATE),
             (int)((p->is_disc ? NGT_LAST_DISC_FRAME : NGT_LAST_FRAME) / NGT_FRAME_RATE));
    pick_run_text(p, status);
}

static void pick_close(pick_t *p, int use)
{
    const int sel = ListView_GetNextItem(GetDlgItem(p->dlg, IDC_PK_FRAMES), -1, LVNI_SELECTED);
    if (use && (sel < 0 || sel >= p->n))
        return;
    pick_stop(p);
    pop_hide(p);
    p->picked = use ? sel : -1;
    EndDialog(p->dlg, use);
}

static INT_PTR CALLBACK pick_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    pick_t *p = (pick_t *)GetWindowLongPtrW(dlg, DWLP_USER);
    switch (msg)
    {
    case WM_INITDIALOG:
        p = (pick_t *)lp;
        SetWindowLongPtrW(dlg, DWLP_USER, (LONG_PTR)p);
        pick_init(p, dlg);
        return FALSE; /* the focus is set */

    case WM_APP_FRAME:
        pick_add(p, (pick_frame_t *)lp);
        return TRUE;

    case WM_APP_PICK_TEXT:
        pick_run_text(p, (wchar_t *)lp);
        free((void *)lp);
        return TRUE;

    case WM_APP_PICK_END:
        p->ran = 1;
        if (lp)
            pick_run_text(p, (wchar_t *)lp);
        else
            pick_run_text(p, p->n > p->online_n ? L"Pick a picture: it is written to the card."
                                                : L"The game showed no frames.");
        free((void *)lp);
        return TRUE;

    case WM_APP_ONLINE:
        pick_add(p, (pick_frame_t *)lp);
        return TRUE;

    case WM_APP_ONLINE_END:
        if (p->online)
        {
            WaitForSingleObject(p->online, INFINITE);
            CloseHandle(p->online);
            p->online = NULL;
        }
        p->online_done = wp != 0;
        swprintf(p->online_text, 256, L"%ls", lp ? (const wchar_t *)lp : L"");
        free((void *)lp);
        EnableWindow(GetDlgItem(dlg, IDC_PK_ONLINE), !p->online_done);
        pick_status(p);
        return TRUE;

    case WM_DRAWITEM:
    {
        const DRAWITEMSTRUCT *di = (const DRAWITEMSTRUCT *)lp;
        if (p && di->CtlID == IDC_PK_SEL)
        {
            sel_draw(p, di);
            return TRUE;
        }
        if (!p || di->CtlID != IDC_PK_NOW)
            break;
        FrameRect(di->hDC, &di->rcItem, GetSysColorBrush(COLOR_3DSHADOW));
        if (p->now_bmp)
        {
            HDC mem = CreateCompatibleDC(di->hDC);
            HGDIOBJ old = SelectObject(mem, p->now_bmp);
            BitBlt(di->hDC, di->rcItem.left + 1, di->rcItem.top + 1, NGT_PIC_W * p->scale, NGT_PIC_H * p->scale, mem, 0, 0,
                   SRCCOPY);
            SelectObject(mem, old);
            DeleteDC(mem);
        }
        else
        {
            RECT r = di->rcItem;
            InflateRect(&r, -1, -1);
            FillRect(di->hDC, &r, GetSysColorBrush(COLOR_BTNFACE));
            SetBkMode(di->hDC, TRANSPARENT);
            SetTextColor(di->hDC, GetSysColor(COLOR_GRAYTEXT));
            DrawTextW(di->hDC, L"none", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        return TRUE;
    }

    case WM_NOTIFY:
    {
        const NMHDR *nh = (const NMHDR *)lp;
        if (nh->idFrom != IDC_PK_FRAMES)
            break;
        if (nh->code == LVN_ITEMCHANGED)
        {
            const int sel = ListView_GetNextItem(nh->hwndFrom, -1, LVNI_SELECTED);
            EnableWindow(GetDlgItem(dlg, IDOK), sel >= 0);
            pick_select(p, sel);
        }
        else if (nh->code == NM_DBLCLK && ((const NMITEMACTIVATE *)lp)->iItem >= 0)
            pick_close(p, 1);
        break;
    }

    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case IDOK:
            pick_close(p, 1);
            return TRUE;
        case IDCANCEL:
            pick_close(p, 0);
            return TRUE;
        case IDC_PK_ONLINE:
            pick_online(p);
            return TRUE;
        case IDC_PK_KIND:
            if (HIWORD(wp) == CBN_SELCHANGE)
            {
                const LRESULT k = SendMessageW((HWND)lp, CB_GETCURSEL, 0, 0);
                if (k >= 0 && k < NGT_ONLINE_KINDS)
                {
                    pick_kind(p, (int)k);
                    if (p->sel < 0 || p->frames[p->sel]->kind < 0) /* the next frame selected is for it too */
                        p->frame_kind = (int)k;
                }
            }
            return TRUE;
        }
        break;

    case WM_SIZE:
        if (p)
        {
            pop_hide(p);
            pick_layout(p);
        }
        return TRUE;

    case WM_GETMINMAXINFO:
        if (p)
            ((MINMAXINFO *)lp)->ptMinTrackSize = p->min_track;
        return TRUE;
    }
    return FALSE;
}

/* No UniBIOS (cd: no CD BIOS) on the card or beside the games: what to do */
enum { BIOS_DOWNLOAD = 101, BIOS_CHOOSE = 102 };
static int ask_bios(int cd)
{
    static const TASKDIALOG_BUTTON cd_buttons[] = {
        {BIOS_DOWNLOAD, L"Download it onto the SD card\n"
                        L"The Universe BIOS CD 3.3 from its author's site (" NGT_UNIBIOS_SITE_W L"), the file "
                        L"updateAll installs. It goes to \\bios, where picoNeoGeo uses it too."},
        {BIOS_CHOOSE, L"Choose the file\nuni-bioscd.rom or another Neo Geo CD BIOS, or a zip that holds it, such as "
                      L"uni-bioscd-33.zip."},
    };
    static const TASKDIALOG_BUTTON buttons[] = {
        {BIOS_DOWNLOAD, L"Download it onto the SD card\n"
                        L"The Universe BIOS 4.0 from its author's site (" NGT_UNIBIOS_SITE_W L"), the file updateAll "
                        L"installs, with the MVS's sfix.sfix and sm1.sm1 when the card lacks them. They go to "
                        L"\\bios, where picoNeoGeo uses them too."},
        {BIOS_CHOOSE, L"Choose the file\nuni-bios.rom, or a zip that holds it, such as uni-bios-40.zip."},
    };
    TASKDIALOGCONFIG c;
    memset(&c, 0, sizeof(c));
    c.cbSize = sizeof(c);
    c.hwndParent = app.dlg;
    c.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    c.pszWindowTitle = L"Pick a carousel picture";
    c.pszMainIcon = TD_INFORMATION_ICON;
    c.pszMainInstruction = cd ? L"A Neo Geo CD BIOS is needed" : L"The Neo Geo UniBIOS is needed";
    c.pszContent = cd ? L"To pick a picture, ngoTool plays the disc's demo as picoNeoGeo does, with a Neo Geo CD BIOS "
                        L"(uni-bioscd.rom). None is on the SD card, in \\bios or \\roms\\neogeocd, nor beside your "
                        L"discs."
                      : L"To pick a picture, ngoTool plays the game's demo as picoNeoGeo does, with the Universe BIOS "
                        L"(uni-bios.rom). It is not on the SD card, in \\bios or \\roms\\neogeo, nor beside your "
                        L"games.";
    c.pszFooterIcon = TD_WARNING_ICON;
    c.pszFooter = WIDEN(NGT_BIOS_COPYRIGHT);
    c.pButtons = cd ? cd_buttons : buttons;
    c.cButtons = 2;
    c.nDefaultButton = BIOS_DOWNLOAD;
    c.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    int pressed = IDCANCEL;
    if (FAILED(TaskDialogIndirect(&c, &pressed, NULL, NULL)))
        return IDCANCEL;
    return pressed;
}

/* The UniBIOS for p's game, the CD BIOS for its disc: on the card or beside
 * the games, the file chosen before (this session), else what the user says:
 * downloaded onto the card, or a file chosen. NULL: none. */
static uint8_t *pick_bios(pick_t *p)
{
    const int cd = p->is_disc;
    wchar_t *chosen = cd ? app.cd_bios : app.bios;
    char from[NGT_PATH] = "";
    uint8_t *b = cd ? ngt_find_cd_bios(p->card, p->d.where, from, sizeof(from))
                    : ngt_find_bios(p->card, p->g.path, from, sizeof(from));
    if (!b)
    {
        wchar_t src[NGT_PATH];
        field_path(IDC_SRC, src, NGT_PATH);
        char *s = src[0] ? ngt_narrow(src) : NULL;
        if (s)
            b = cd ? ngt_cd_bios_in(s, from, sizeof(from)) : ngt_bios_in(s, 0, from, sizeof(from));
        free(s);
    }
    if (b)
    {
        p->bios_from = ngt_widen(from);
        return b;
    }
    if (chosen[0])
    {
        char *path = ngt_narrow(chosen);
        b = cd ? ngt_cd_bios_file(path) : ngt_bios_file(path);
        free(path);
        if (b)
        {
            p->bios_from = wformat(L"%ls", chosen);
            return b;
        }
        chosen[0] = 0;
    }
    for (;;)
    {
        const int choice = ask_bios(cd);
        if (choice == BIOS_DOWNLOAD)
        {
            /* (the CD's is not asked for here) */
            const int want = cd ? NGT_BIOS_CD : NGT_BIOS_UNI;
            const int missing = (cd ? 0 : ngt_bios_missing(p->card) & ~(1 << NGT_BIOS_CD)) | 1 << want;
            if ((b = download_bios(p->card, missing, L"Pick a carousel picture", want, &p->bios_from)) != NULL)
                return b;
            continue;
        }
        if (choice != BIOS_CHOOSE)
            return NULL;
        static const COMDLG_FILTERSPEC types[] = {{L"The UniBIOS (uni-bios.rom, or its zip)", L"*.rom;*.zip"},
                                                  {L"All files", L"*.*"}};
        static const COMDLG_FILTERSPEC cd_types[] = {{L"A Neo Geo CD BIOS (or its zip)", L"*.rom;*.bin;*.zip"},
                                                     {L"All files", L"*.*"}};
        while (!b && open_file(app.dlg,
                               cd ? L"Choose the Neo Geo CD BIOS (uni-bioscd.rom, or its zip)"
                                  : L"Choose the UniBIOS (uni-bios.rom, or its zip)",
                               cd ? cd_types : types, 2, chosen, NGT_PATH))
        {
            char *path = ngt_narrow(chosen);
            b = cd ? ngt_cd_bios_file(path) : ngt_bios_file(path);
            free(path);
            if (!b)
            {
                MessageBoxW(app.dlg,
                            cd ? L"That is not a Neo Geo CD BIOS: uni-bioscd.rom (512 KB), or a zip holding it, such as "
                                 L"uni-bioscd-33.zip."
                               : L"That is not the UniBIOS: uni-bios.rom (128 KB), or a zip holding it, such as "
                                 L"uni-bios-40.zip.",
                            L"Pick a carousel picture", MB_OK | MB_ICONWARNING);
                chosen[0] = 0;
            }
        }
        if (b)
        {
            p->bios_from = wformat(L"%ls", chosen);
            return b;
        }
    }
}

/* the Pick carousel picture button: the selected game's or disc's picker, then
 * its picture onto the card */
static void pick_picture(void)
{
    const int r = ListView_GetNextItem(item(IDC_GAMES), -1, LVNI_SELECTED);
    wchar_t card[NGT_PATH] = L"";
    if (to_card())
        card_path(card, NGT_PATH);
    const int disc = app.tab == TAB_DISCS;
    if (r < 0 || r >= (disc ? app.discs.n : app.list.n) || !card[0])
        return;
    pick_t *p = (pick_t *)calloc(1, sizeof(pick_t));
    if (!p)
        return;
    if (!disc)
        p->g = app.list.g[r];
    else if (!(p->is_disc = ngt_disc_dup(&p->d, &app.discs.d[r])))
    {
        pick_free(p);
        return;
    }
    p->card = ngt_narrow(card);
    if (!(p->bios = pick_bios(p)))
    {
        pick_free(p);
        return;
    }
    if (DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_PICK), app.dlg, pick_proc, (LPARAM)p) == 1 &&
        p->picked >= 0)
    {
        const pick_frame_t *f = p->frames[p->picked];
        const char *name = disc ? p->d.name : p->g.set, *as = ngt_online_kind_words[p->kind];
        char line[512], err[512];
        if (f->kind >= 0)
            snprintf(line, sizeof(line), "%s: its %s from libretro-thumbnails, as its %s", name,
                     ngt_online_kind_words[f->kind], as);
        else
            snprintf(line, sizeof(line), "%s: the picture of frame %d (%.1f s), as its %s", name, f->frame,
                     f->frame / NGT_FRAME_RATE, as);
        log_line(L"");
        post_log(NULL, line);
        const int n = disc ? ngt_picker_write_disc(p->card, name, p->kind, f->pic, post_log, NULL, err, sizeof(err))
                           : ngt_picker_write(p->card, &p->g, p->kind, f->pic, post_log, NULL, err, sizeof(err));
        if (n < 0)
            post_log(NULL, err);
        wchar_t *set = ngt_widen(name);
        wchar_t *text = n < 0 ? wformat(L"The picture of %ls is not written: see the log.", set)
                              : wformat(L"The picture of %ls is on the card.", set);
        SetDlgItemTextW(app.dlg, IDC_STATUS, text);
        free(text);
        free(set);
    }
    pick_free(p);
}

static void browse(int field, const wchar_t *title)
{
    IFileOpenDialog *d;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&d)))
        return;
    DWORD opts;
    IFileOpenDialog_GetOptions(d, &opts);
    IFileOpenDialog_SetOptions(d, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    IFileOpenDialog_SetTitle(d, title);
    wchar_t current[NGT_PATH];
    if (field == IDC_CARD)
        card_path(current, NGT_PATH);
    else
        field_path(field, current, NGT_PATH);
    IShellItem *folder;
    if (*current && SUCCEEDED(SHCreateItemFromParsingName(current, NULL, &IID_IShellItem, (void **)&folder)))
    {
        IFileOpenDialog_SetFolder(d, folder);
        IShellItem_Release(folder);
    }
    IShellItem *result;
    if (SUCCEEDED(IFileOpenDialog_Show(d, app.dlg)) && SUCCEEDED(IFileOpenDialog_GetResult(d, &result)))
    {
        wchar_t *path;
        if (SUCCEEDED(IShellItem_GetDisplayName(result, SIGDN_FILESYSPATH, &path)))
        {
            SetDlgItemTextW(app.dlg, field, path); /* an edit field's change notification starts a scan */
            CoTaskMemFree(path);
            if (field == IDC_CARD) /* a combo box sends none for text set by the program */
            {
                app.card_changed = 1;
                app.card_picked = 1;
                SetTimer(app.dlg, TIMER_SCAN, 1, NULL);
            }
        }
        IShellItem_Release(result);
    }
    IFileOpenDialog_Release(d);
}

/* ------------------------------------------------------------------------- */
/* Tooltips of the buttons                                                   */
/* ------------------------------------------------------------------------- */

static const struct
{
    int id;
    const wchar_t *text;
} tip_text[] = {
    {IDC_SRC_BROWSE, L"Choose the folder that holds your Neo Geo games."},
    {IDC_CARD_BROWSE, L"Choose the root of the SD card, such as F:\\."},
    {IDC_FOLDER_BROWSE,
     L"Choose a folder for the copies. Copy its folders to \\roms\\neogeo on the card afterwards."},
    {IDC_SHOW_HELP, L"How ngoTool works (F1)."},
    {IDC_PICK, L"Play the selected game's demo and choose a frame, or one of its online pictures, as its picture in "
               L"the carousel. Select a game, with Copies to the SD card chosen."},
    {IDC_PICTURES, L"Download the carousel pictures released with picoNeoGeo and install them on the SD card, or in "
                   L"the folder for the copies, or get a picture of each game and disc from libretro-thumbnails."},
    {IDOK, L"Make the copies (.NGO) of the ticked games."},
    {IDCANCEL, L"Close ngoTool. While a conversion, a copy or a download runs, stop it."},
};
#define NTIPS ((int)(sizeof(tip_text) / sizeof(tip_text[0])))
#define TIP_RECT 0x10000 /* + the button's id: the tool for its rectangle in the window */

static HWND tips;

/* Each button has two tools: the button itself, which gets the mouse while
 * it is enabled, and its rectangle in the window, which gets it while the
 * button is disabled (a disabled window passes the mouse to its parent). */
static void tip_rects(void)
{
    for (int i = 0; tips && i < NTIPS; i++)
    {
        TTTOOLINFOW ti;
        memset(&ti, 0, sizeof(ti));
        ti.cbSize = sizeof(ti);
        ti.hwnd = app.dlg;
        ti.uId = TIP_RECT + tip_text[i].id;
        GetWindowRect(item(tip_text[i].id), &ti.rect);
        MapWindowPoints(NULL, app.dlg, (POINT *)&ti.rect, 2);
        SendMessageW(tips, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
    }
}

/* a button's tip on the shown tab */
static const wchar_t *tip_for(int id)
{
    if (app.tab == TAB_DISCS)
        switch (id)
        {
        case IDC_SRC_BROWSE:
            return L"Choose the folder that holds your Neo Geo CD discs: Redump's zips, or .cue sheets with their "
                   L"tracks.";
        case IDC_FOLDER_BROWSE:
            return L"Choose a folder for the copies. Copy its folders to \\roms\\neogeocd on the card afterwards.";
        case IDC_PICK:
            return L"Play the selected disc's demo and choose a frame, or one of its online pictures, as its picture "
                   L"in the carousel. Select a disc, with Copies to the SD card chosen.";
        case IDOK:
            return L"Copy the ticked discs to the card as they are, zips unpacked.";
        }
    for (int i = 0; i < NTIPS; i++)
        if (tip_text[i].id == id)
            return tip_text[i].text;
    return L"";
}

static void set_tips(void)
{
    for (int i = 0; tips && i < NTIPS; i++)
    {
        TTTOOLINFOW ti;
        memset(&ti, 0, sizeof(ti));
        ti.cbSize = sizeof(ti);
        ti.hwnd = app.dlg;
        ti.lpszText = (LPWSTR)tip_for(tip_text[i].id);
        ti.uId = (UINT_PTR)item(tip_text[i].id);
        SendMessageW(tips, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
        ti.uId = TIP_RECT + tip_text[i].id;
        SendMessageW(tips, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
    }
}

static void add_tips(void)
{
    tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                           CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, app.dlg, NULL,
                           GetModuleHandleW(NULL), NULL);
    if (!tips)
        return;
    RECT w = {0, 0, 200, 0}; /* the width of a tip, in dialog units */
    MapDialogRect(app.dlg, &w);
    SendMessageW(tips, TTM_SETMAXTIPWIDTH, 0, w.right);
    SendMessageW(tips, TTM_SETDELAYTIME, TTDT_AUTOPOP, 20000);
    for (int i = 0; i < NTIPS; i++)
    {
        TTTOOLINFOW ti;
        memset(&ti, 0, sizeof(ti));
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = app.dlg;
        ti.uId = (UINT_PTR)item(tip_text[i].id);
        ti.lpszText = (LPWSTR)tip_text[i].text;
        SendMessageW(tips, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        ti.uFlags = TTF_SUBCLASS;
        ti.uId = TIP_RECT + tip_text[i].id;
        SendMessageW(tips, TTM_ADDTOOLW, 0, (LPARAM)&ti);
    }
    tip_rects();
}

static void layout(void)
{
    RECT rc;
    GetClientRect(app.dlg, &rc);
    const int dx = rc.right - app.client0.cx, dy = rc.bottom - app.client0.cy;
    HDWP dwp = BeginDeferWindowPos(NANCHORS);
    for (int i = 0; i < NANCHORS && dwp; i++)
    {
        const RECT r = app.rects[i];
        int x = r.left, y = r.top, w = r.right - r.left, h = r.bottom - r.top;
        if (anchors[i].how & MOVE_X)
            x += dx;
        if (anchors[i].how & MOVE_Y)
            y += dy;
        if (anchors[i].how & GROW_X)
            w += dx;
        if (anchors[i].how & GROW_Y)
            h += dy;
        if (anchors[i].id == IDC_CARD)
            h += 200; /* a combo box's height includes its list */
        dwp = DeferWindowPos(dwp, item(anchors[i].id), NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (dwp)
        EndDeferWindowPos(dwp);
    /* the title column (a disc's name) takes what the others and a scroll bar leave */
    HWND lv = item(IDC_GAMES);
    RECT lr;
    GetWindowRect(lv, &lr);
    int rest = lr.right - lr.left - 2 * GetSystemMetrics(SM_CXEDGE) - GetSystemMetrics(SM_CXVSCROLL);
    const int wide = app.tab == TAB_DISCS ? 0 : 1, cols = app.tab == TAB_DISCS ? 5 : 6;
    for (int c = 0; c < cols; c++)
        if (c != wide)
            rest -= ListView_GetColumnWidth(lv, c);
    ListView_SetColumnWidth(lv, wide, rest > 80 ? rest : 80);
    tip_rects();
}

/* The list's columns for the shown tab */
static void set_columns(void)
{
    HWND lv = item(IDC_GAMES);
    ListView_SetExtendedListViewStyle(lv, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    typedef struct
    {
        const wchar_t *name;
        int width, right;
    } col_t;
    static const col_t games[] = {{L"Set", 90, 0},  {L"Game", 200, 0}, {L"Year", 40, 0},
                                  {L"From", 95, 0}, {L"Size", 65, 1},  {L"Copy", 85, 0}};
    static const col_t discs[] = {{L"Disc", 260, 0}, {L"From", 70, 0}, {L"Files", 40, 1}, {L"Size", 65, 1},
                                  {L"Copy", 85, 0}};
    const col_t *cols = app.tab == TAB_DISCS ? discs : games;
    const int ncols = app.tab == TAB_DISCS ? 5 : 6;
    app.setting = 1;
    ListView_DeleteAllItems(lv);
    app.setting = 0;
    while (ListView_DeleteColumn(lv, 0))
        ;
    HDC dc = GetDC(NULL);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    for (int c = 0; c < ncols; c++)
    {
        LVCOLUMNW col = {0};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        col.pszText = (LPWSTR)cols[c].name;
        col.cx = MulDiv(cols[c].width, dpi, 96);
        col.fmt = cols[c].right ? LVCFMT_RIGHT : LVCFMT_LEFT;
        SendMessageW(lv, LVM_INSERTCOLUMNW, (WPARAM)c, (LPARAM)&col);
    }
}

/* The help window's text */
static const wchar_t help_text[] =
    L"WHAT NGOTOOL DOES\r\n"
    L"picoNeoGeo plays a game from an optimized copy of it, a .NGO file. When a game has none, the board makes it "
    L"the first time the game is started, which takes up to two minutes for the largest games. ngoTool makes these "
    L"copies on a PC instead, for all your games at once.\r\n"
    L"\r\n"
    L"CONVERTING YOUR GAMES\r\n"
    L"1.  Games in: the folder that holds your Neo Geo games. When it is empty and the SD card is in the PC, the "
    L"card's \\roms\\neogeo folder is chosen for you.\r\n"
    L"2.  Where the copies go:\r\n"
    L"     \u2022  Copies to the SD card: the root of the card, such as F:\\. Each copy goes to "
    L"\\roms\\neogeo\\<set>\\<set>.NGO.\r\n"
    L"     \u2022  Copies to a folder: each copy goes to <folder>\\<set>\\<set>.NGO. Copy those folders to "
    L"\\roms\\neogeo on the card afterwards, and the Metadata folder, if Install carousel pictures... made one "
    L"there, to the root of the card.\r\n"
    L"3.  Tick the games to convert, or Select all, and press Convert. The log shows what was made.\r\n"
    L"\r\n"
    L"The window has two tabs: Cartridges, for the games above, and Neo Geo CD discs. Ctrl+Tab switches between "
    L"them. Where the copies go is the same for both; each tab has its own folder to take its games from.\r\n"
    L"\r\n"
    L"NEO GEO CD DISCS\r\n"
    L"The discs need no conversion: the Neo Geo CD discs tab copies them as they are. Discs in is the folder that "
    L"holds them. Tick the discs and press Copy. Each disc goes to \\roms\\neogeocd\\<its name>\\ on the card, "
    L"or to <folder>\\<its name>\\ with Copies to a folder: copy those folders to \\roms\\neogeocd on the card "
    L"afterwards. Its name is the name of its .cue sheet, which the board shows in its list and uses for its "
    L"picture and its saves.\r\n"
    L"\u2022  Redump zips are unpacked onto the card while they are copied.\r\n"
    L"\u2022  .cue sheets with their BINARY or WAVE tracks are taken loose, or each in a folder of its own.\r\n"
    L"\u2022  CHD images are not read by the board: chdman extractcd makes a .cue sheet and its tracks from one.\r\n"
    L"A disc whose .cue sheet names a track that is missing, or a track the board does not play (MP3, for "
    L"example), is left out, and the log says why. Copy says what is to be done: to copy, to copy again (the copy "
    L"on the card is not whole, or differs in size), current or left out. The board lists up to 64 discs. It needs "
    L"the UniBIOS CD (uni-bioscd.rom) for them, which ngoTool offers to download when the card lacks it.\r\n"
    L"\r\n"
    L"The board lists a game from its copy and starts it without converting. The game's own files may stay on the "
    L"card.\r\n"
    L"\r\n"
    L"GAMES IT TAKES\r\n"
    L"\u2022  MAME sets: zips or unpacked folders named as MAME names the set (kof98.zip). Merged and split sets "
    L"are both taken; a clone needs its parent beside it.\r\n"
    L"\u2022  NeoSD .neo files.\r\n"
    L"\u2022  Darksoft and MiSTer folders (prom, crom0, vroma0, ...).\r\n"
    L"\u2022  Homebrew zips with their own neogeo.xml.\r\n"
    L"The encrypted MAME sets of most cartridges from 1999 on (KOF '99 to 2003, Garou, Metal Slug 3 to 5, SNK vs. "
    L"Capcom) cannot be converted: use their Darksoft, MiSTer or NeoSD version instead. The BIOS is not needed for "
    L"converting.\r\n"
    L"\r\n"
    L"THE LIST OF GAMES\r\n"
    L"Set is the game's MAME name, the name of its copy. From is the form ngoTool found it in. Copy says what is "
    L"to be done:\r\n"
    L"     \u2022  to make: it has no copy yet.\r\n"
    L"     \u2022  to make again: its copy is from other files or an older version, and is made anew.\r\n"
    L"     \u2022  current: its copy is there and up to date.\r\n"
    L"     \u2022  left out: the card's folder of that name holds the game's own files, and the board makes the "
    L"copy there itself.\r\n"
    L"     \u2022  only a copy: a folder that holds only a copy, with nothing to make it from.\r\n"
    L"\r\n"
    L"THE FREE SPACE\r\n"
    L"Above the list, ngoTool shows how much space the games or discs you ticked take, and how much is free. When "
    L"they do not all fit, it says so before it starts, and copies nothing.\r\n"
    L"\r\n"
    L"THE SD CARD\r\n"
    L"Use a card formatted as FAT32. A card can become fragmented over time: after files have been added and "
    L"deleted many times, its free space is scattered in small parts, and a new file is split over them. The "
    L"larger games read part of their graphics from the card while they play, which the board can do only when "
    L"the game's copy is not split into too many parts. ngoTool writes each copy in one piece when the card has "
    L"room for it, and says so in the log when a copy is split into too many parts. In that case, copy the files "
    L"off the card, format it as FAT32, put the files back and convert the games again.\r\n"
    L"\r\n"
    L"The board needs the Neo Geo BIOS on the card: the UniBIOS (uni-bios.rom) to start a game, and sfix.sfix "
    L"and sm1.sm1 for the arcade mode (MVS). ngoTool checks for them when it starts, if the card chosen holds "
    L"\\roms\\neogeo, and as soon as you choose a card from the list or with Browse...; otherwise before it first "
    L"converts to a card or installs pictures on it. When the card lacks them, it offers to download them into "
    L"\\bios, from the sites updateAll uses too.\r\n"
    L"\r\n"
    L"CAROUSEL PICTURES\r\n"
    L"Install carousel pictures... downloads the pictures released with picoNeoGeo and installs them into "
    L"\\Metadata\\neogeo (the cartridges) and \\Metadata\\neogeocd (the Neo Geo CD discs) on the card, or updates "
    L"them: title screens, in-game pictures and box art, which the carousel shows as you choose there, and the "
    L"games' data. It can be used as soon as a card or a folder is chosen, also while ngoTool is still looking for games. "
    L"With Copies to a folder, the pictures go to <folder>\\Metadata instead: copy that Metadata folder to the root "
    L"of the card. Pictures you picked or made yourself are kept.\r\n"
    L"\r\n"
    L"In the same window, Online pictures gets a picture of each game and disc on the card from libretro-thumbnails "
    L"(github.com/libretro-thumbnails), without an account: their title screens, in-game pictures or box art. "
    L"Only games and discs without a picture of that kind get one. With Replace all pictures of this kind ticked, "
    L"every game and disc gets one. A game libretro-thumbnails has no such picture of keeps the one it has. The "
    L"standard pictures, installed later, leave these pictures alone.\r\n"
    L"\r\n"
    L"Pick carousel picture... chooses a picture of a game or a disc from its demo. Select a game or a disc, with "
    L"the SD card as the target. ngoTool plays it from power on, a game for two minutes and a disc for three, and "
    L"shows a frame every half second; click one and press Use this picture. The frame clicked is shown larger on "
    L"the left, and resting the mouse pointer on a frame shows it larger still. Use as says which of the carousel's "
    L"pictures it becomes: the title screen, the in-game picture or the box art. A game's other versions get the "
    L"picture too, unless they have one of their own.\r\n"
    L"\r\n"
    L"Get online pictures, in the same window, adds the game's title screen, a picture of it being played and its "
    L"box art from libretro-thumbnails (github.com/libretro-thumbnails), in a section of their own above the "
    L"frames; it needs no account. The title screen is selected when it arrives. Pick one of them the same way: Use "
    L"as is then set to what it is. A title screen or in-game picture is shown as the monitor shows it, box art "
    L"whole on black.\r\n"
    L"\r\n"
    L"This needs the Neo Geo UniBIOS (uni-bios.rom), as the board does. ngoTool takes it from the card's \\bios or "
    L"\\roms\\neogeo folder, or from beside your games. When there is none, it offers to download it onto the card "
    L"from its author's site, with the MVS files the card lacks, or to let you choose the file. A disc needs a Neo "
    L"Geo CD BIOS (uni-bioscd.rom), from \\bios or \\roms\\neogeocd, in the same way. A disc in a zip is unpacked "
    L"to a temporary folder while it plays, unless the card has it.\r\n"
    L"\r\n"
    L"NEW VERSIONS\r\n"
    L"When it starts, ngoTool looks on GitHub for a newer version of itself, and asks whether to update when there "
    L"is one. With Yes it downloads the new version, takes its place with it and starts it. With No nothing "
    L"changes, and it asks again the next time it starts.\r\n"
    L"\r\n"
    L"COMMAND LINE\r\n"
    L"ngoTool.exe also runs in a command window: ngoTool.exe help lists its commands (convert, list, discs, "
    L"pictures, online, picture).";

static INT_PTR CALLBACK help_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    static SIZE client0;
    static RECT text0, close0;
    switch (msg)
    {
    case WM_INITDIALOG:
    {
        RECT rc;
        GetClientRect(dlg, &rc);
        client0.cx = rc.right;
        client0.cy = rc.bottom;
        GetWindowRect(GetDlgItem(dlg, IDC_HELP_TEXT), &text0);
        MapWindowPoints(NULL, dlg, (POINT *)&text0, 2);
        GetWindowRect(GetDlgItem(dlg, IDOK), &close0);
        MapWindowPoints(NULL, dlg, (POINT *)&close0, 2);
        SetDlgItemTextW(dlg, IDC_HELP_TEXT, help_text);
        SetFocus(GetDlgItem(dlg, IDOK));
        return FALSE; /* the focus is set */
    }
    case WM_SIZE:
    {
        const int dx = LOWORD(lp) - client0.cx, dy = HIWORD(lp) - client0.cy;
        MoveWindow(GetDlgItem(dlg, IDC_HELP_TEXT), text0.left, text0.top, text0.right - text0.left + dx,
                   text0.bottom - text0.top + dy, TRUE);
        MoveWindow(GetDlgItem(dlg, IDOK), close0.left + dx, close0.top + dy, close0.right - close0.left,
                   close0.bottom - close0.top, TRUE);
        return TRUE;
    }
    case WM_CTLCOLORSTATIC: /* the text read-only, on the window's colour as a document */
        if ((HWND)lp == GetDlgItem(dlg, IDC_HELP_TEXT))
        {
            SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW));
            SetTextColor((HDC)wp, GetSysColor(COLOR_WINDOWTEXT));
            return (INT_PTR)GetSysColorBrush(COLOR_WINDOW);
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL)
        {
            EndDialog(dlg, 0);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static void show_help(void)
{
    DialogBoxParamW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDD_HELP), app.dlg, help_proc, 0);
}

/* The games it takes, as the board does, and the ones it cannot convert */
static const wchar_t formats_text[] =
    L"Games it converts, from the folder of games:\n"
    L"\u2022  MAME sets: zips or unpacked folders named as MAME names the set (kof98.zip), merged or split; "
    L"a clone with its parent beside it\n"
    L"\u2022  NeoSD .neo files, Darksoft and MiSTer folders (prom, crom0, vroma0, ...), homebrew zips with their own "
    L"neogeo.xml\n"
    L"Not the encrypted MAME sets of most cartridges from 1999 on (KOF '99 to 2003, Garou, Metal Slug 3 to 5, "
    L"SNK vs. Capcom): use their Darksoft, MiSTer or NeoSD version.";

static const wchar_t discs_text[] =
    L"Discs it copies, as they are, from the folder of discs:\n"
    L"\u2022  Redump zips, unpacked onto the card while they are copied\n"
    L"\u2022  .cue sheets with their BINARY or WAVE tracks, loose or each in a folder of its own\n"
    L"Not CHD images: chdman extractcd makes a .cue sheet and its tracks from one. Each disc goes to "
    L"\\roms\\neogeocd\\<its .cue sheet's name>\\ on the card.";

/* where the copies go, as a key: a tab whose list was scanned for another is scanned again when it is shown */
static void dest_key(wchar_t *out, int size)
{
    wchar_t path[NGT_PATH] = L"";
    if (to_card())
        card_path(path, NGT_PATH);
    else
        field_path(IDC_FOLDER, path, NGT_PATH);
    _snwprintf(out, (size_t)size - 1, L"%lc%ls", to_card() ? L'c' : L'f', path);
    out[size - 1] = 0;
}

/* the source row, the text above the list and the main button, for the shown tab */
static void tab_texts(void)
{
    const int discs = app.tab == TAB_DISCS;
    SetDlgItemTextW(app.dlg, IDC_SRC_LABEL, discs ? L"&Discs in:" : L"&Games in:");
    SendMessageW(item(IDC_SRC), EM_SETCUEBANNER, TRUE,
                 (LPARAM)(discs ? L"A folder of Neo Geo CD discs: Redump zips, .cue sheets with their tracks"
                                : L"A folder of Darksoft or MAME folders, .neo files, MAME zips"));
    SetDlgItemTextW(app.dlg, IDC_FORMATS, discs ? discs_text : formats_text);
    SetDlgItemTextW(app.dlg, IDOK, discs ? L"&Copy" : L"&Convert");
}

static void show_tab(int tab)
{
    if (tab == app.tab || tab < 0 || tab >= TABS || busy())
        return;
    sync_ticks();
    GetDlgItemTextW(app.dlg, IDC_SRC, app.src_text[app.tab], NGT_PATH);
    app.tab = tab;
    if (TabCtrl_GetCurSel(item(IDC_TABS)) != tab)
        TabCtrl_SetCurSel(item(IDC_TABS), tab);
    tab_texts();
    app.setting = 1;
    SetDlgItemTextW(app.dlg, IDC_SRC, app.src_text[tab]);
    app.setting = 0;
    set_columns();
    layout();
    fill_list();
    set_tips();
    if (!app.scanning)
        SetDlgItemTextW(app.dlg, IDC_STATUS, L"");
    wchar_t key[NGT_PATH + 2];
    dest_key(key, NGT_PATH + 2);
    const int first = tab == TAB_DISCS && !app.discs_shown;
    app.discs_shown |= tab == TAB_DISCS;
    if (first || app.dirty[tab] || wcscmp(key, app.scanned_dest[tab]))
    {
        app.src_changed |= first || app.dirty[tab];
        start_scan();
    }
}

/* Ctrl+Tab, Ctrl+Shift+Tab, Ctrl+PgDn and Ctrl+PgUp switch the tabs, in the main window (not in the windows it opens) */
static HHOOK tab_hook;

static LRESULT CALLBACK tab_keys(int code, WPARAM wp, LPARAM lp)
{
    const MSG *m = (const MSG *)lp;
    if (code == MSGF_DIALOGBOX && m->message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000) &&
        (m->wParam == VK_TAB || m->wParam == VK_NEXT || m->wParam == VK_PRIOR) && m->hwnd &&
        GetAncestor(m->hwnd, GA_ROOT) == app.dlg && IsWindowEnabled(item(IDC_TABS)))
    {
        const int back = m->wParam == VK_PRIOR || (m->wParam == VK_TAB && (GetKeyState(VK_SHIFT) & 0x8000));
        show_tab((app.tab + (back ? TABS - 1 : 1)) % TABS);
        return 1;
    }
    return CallNextHookEx(tab_hook, code, wp, lp);
}

static void init_dialog(HWND dlg)
{
    app.dlg = dlg;
    SetWindowTextW(dlg, L"ngoTool " NGT_VERSION_W);
    HINSTANCE inst = GetModuleHandleW(NULL);
    SendMessageW(dlg, WM_SETICON, ICON_BIG,
                 (LPARAM)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                    GetSystemMetrics(SM_CYICON), 0));
    SendMessageW(dlg, WM_SETICON, ICON_SMALL,
                 (LPARAM)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                    GetSystemMetrics(SM_CYSMICON), 0));
    RECT rc;
    GetClientRect(dlg, &rc);
    app.client0.cx = rc.right;
    app.client0.cy = rc.bottom;
    for (int i = 0; i < NANCHORS; i++)
    {
        GetWindowRect(item(anchors[i].id), &app.rects[i]);
        MapWindowPoints(NULL, dlg, (POINT *)&app.rects[i], 2);
    }
    GetWindowRect(dlg, &rc);
    app.min_track.x = rc.right - rc.left;
    app.min_track.y = rc.bottom - rc.top;

    SendMessageW(item(IDC_LOG), EM_SETLIMITTEXT, 0, 0);
    SendMessageW(item(IDC_PROGRESS), PBM_SETRANGE32, 0, 1000);
    SendMessageW(item(IDC_FOLDER), EM_SETCUEBANNER, TRUE, (LPARAM)L"A folder for the copies");
    SendMessageW(item(IDC_CARD), CB_SETCUEBANNER, 0, (LPARAM)L"Root of the SD card");
    static const wchar_t *const tab_name[TABS] = {L"Cartridges", L"Neo Geo CD discs"};
    for (int t = 0; t < TABS; t++)
    {
        TCITEMW ti = {0};
        ti.mask = TCIF_TEXT;
        ti.pszText = (LPWSTR)tab_name[t];
        SendMessageW(item(IDC_TABS), TCM_INSERTITEMW, (WPARAM)t, (LPARAM)&ti);
    }
    /* only the tabs and the line under them: the strip is as high as its tabs */
    RECT tr;
    if (TabCtrl_GetItemRect(item(IDC_TABS), 0, &tr))
        for (int i = 0; i < NANCHORS; i++)
            if (anchors[i].id == IDC_TABS)
            {
                app.rects[i].bottom = app.rects[i].top + tr.bottom + 1;
                SetWindowPos(item(IDC_TABS), NULL, 0, 0, app.rects[i].right - app.rects[i].left,
                             app.rects[i].bottom - app.rects[i].top, SWP_NOMOVE | SWP_NOZORDER);
            }
    app.tab = TAB_CARTS;
    tab_texts();
    set_columns();
    app.list.n = 0;
    app.state = (int *)calloc(1, sizeof(int));
    app.result = (int *)calloc(1, sizeof(int));
    app.dstate = (int *)calloc(1, sizeof(int));
    app.dresult = (int *)calloc(1, sizeof(int));
    tab_hook = SetWindowsHookExW(WH_MSGFILTER, tab_keys, NULL, GetCurrentThreadId());

    log_line(L"ngoTool makes the optimized copies (.NGO) of Neo Geo games for picoNeoGeo, so that the board does not "
             L"have to make them when a game first starts. Each copy goes to /roms/neogeo/<set>/<set>.NGO on the card, "
             L"where the board takes it in place of the game's files. Neo Geo CD discs need no conversion: the Neo Geo "
             L"CD discs tab copies them to /roms/neogeocd on the card as they are. The games are copyright of their "
             L"makers and are not included with this program.");
    CheckRadioButton(dlg, IDC_TO_CARD, IDC_TO_FOLDER, IDC_TO_CARD);
    fill_drives(1);
    source_from_card();
    app.src_changed = 1;
    app.ready = 1;
    add_tips();
    layout();
    update_buttons();
    start_scan();
    PostMessageW(dlg, WM_APP_CHECK_BIOS, 0, 0);
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, newer_worker, NULL, 0, NULL);
    if (t)
        CloseHandle(t);
}

static INT_PTR CALLBACK dlg_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_INITDIALOG:
        init_dialog(dlg);
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case IDOK:
            if (IsWindowEnabled(item(IDOK)))
                convert();
            return TRUE;
        case IDCANCEL:
            close_or_stop();
            return TRUE;
        case IDC_PICTURES:
            if (IsWindowEnabled(item(IDC_PICTURES)))
                pictures();
            return TRUE;
        case IDC_SHOW_HELP:
            show_help();
            return TRUE;
        case IDC_PICK:
            if (IsWindowEnabled(item(IDC_PICK)))
                pick_picture();
            return TRUE;
        case IDC_SRC_BROWSE:
            browse(IDC_SRC, app.tab == TAB_DISCS ? L"Choose the folder of Neo Geo CD discs" : L"Choose the folder of games");
            return TRUE;
        case IDC_CARD_BROWSE:
            browse(IDC_CARD, L"Choose the root of the SD card");
            return TRUE;
        case IDC_FOLDER_BROWSE:
            browse(IDC_FOLDER, L"Choose the folder for the copies");
            return TRUE;
        case IDC_SRC:
            if (HIWORD(wp) == EN_CHANGE && app.ready && !app.setting)
            {
                app.src_changed = 1;
                SetTimer(dlg, TIMER_SCAN, 500, NULL);
            }
            return TRUE;
        case IDC_FOLDER:
            if (HIWORD(wp) == EN_CHANGE && app.ready)
                SetTimer(dlg, TIMER_SCAN, 500, NULL);
            return TRUE;
        case IDC_CARD:
            if (HIWORD(wp) == CBN_EDITCHANGE || HIWORD(wp) == CBN_SELCHANGE)
            {
                app.card_changed = 1;
                app.card_picked = HIWORD(wp) == CBN_SELCHANGE;
                SetTimer(dlg, TIMER_SCAN, 500, NULL); /* after the edit field has the choice */
            }
            return TRUE;
        case IDC_TO_CARD:
        case IDC_TO_FOLDER:
            if (HIWORD(wp) == BN_CLICKED && app.ready)
            {
                update_buttons();
                SetTimer(dlg, TIMER_SCAN, 1, NULL);
            }
            return TRUE;
        case IDC_SELECT_ALL:
            if (HIWORD(wp) == BN_CLICKED)
            {
                int on = 0, all = 0;
                for (int r = 0; r < rows(); r++)
                    if (can_tick(r))
                        all++, on += ticked(r);
                app.setting = 1;
                for (int r = 0; r < rows(); r++)
                    if (can_tick(r))
                        ListView_SetCheckState(item(IDC_GAMES), r, on < all);
                app.setting = 0;
                update_buttons();
            }
            return TRUE;
        }
        break;

    case WM_NOTIFY:
    {
        const NMLISTVIEW *nm = (const NMLISTVIEW *)lp;
        if (nm->hdr.idFrom == IDC_TABS)
        {
            if (nm->hdr.code == TCN_SELCHANGING)
            {
                SetWindowLongPtrW(dlg, DWLP_MSGRESULT, busy()); /* TRUE: the tab stays */
                return TRUE;
            }
            if (nm->hdr.code == TCN_SELCHANGE)
                show_tab(TabCtrl_GetCurSel(item(IDC_TABS)));
            break;
        }
        if (nm->hdr.idFrom == IDC_GAMES && nm->hdr.code == LVN_ITEMCHANGING && !app.setting &&
            (nm->uChanged & LVIF_STATE) && ((nm->uNewState ^ nm->uOldState) & LVIS_STATEIMAGEMASK) &&
            (nm->iItem < 0 || nm->iItem >= rows() || !can_tick(nm->iItem) || busy()))
        {
            SetWindowLongPtrW(dlg, DWLP_MSGRESULT, TRUE); /* no box, or busy: not ticked */
            return TRUE;
        }
        if (nm->hdr.idFrom == IDC_GAMES && nm->hdr.code == LVN_ITEMCHANGED && !app.setting &&
            (nm->uChanged & LVIF_STATE) && ((nm->uNewState ^ nm->uOldState) & (LVIS_STATEIMAGEMASK | LVIS_SELECTED)))
            update_buttons();
        break;
    }

    case WM_HELP: /* F1 */
        show_help();
        return TRUE;

    case WM_TIMER:
        if (wp == TIMER_SCAN)
        {
            KillTimer(dlg, TIMER_SCAN);
            const int card_changed = app.card_changed;
            if (card_changed)
                source_from_card();
            app.card_changed = 0;
            update_buttons(); /* the new card or folder, also when the scan has to wait */
            start_scan();
            if (card_changed) /* after the window shows the new card */
                PostMessageW(dlg, WM_APP_CHECK_BIOS, (WPARAM)app.card_picked, 0);
            app.card_picked = 0;
        }
        else if (wp == TIMER_OFFER)
            offer_update();
        return TRUE;

    case WM_DEVICECHANGE:
        if ((wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) && !busy())
        {
            wchar_t was[NGT_PATH], now[NGT_PATH];
            card_path(was, NGT_PATH);
            fill_drives(0);
            card_path(now, NGT_PATH);
            if (_wcsicmp(was, now)) /* a card put in while the field was empty: chosen by the program */
                app.card_changed = 1;
            SetTimer(dlg, TIMER_SCAN, 400, NULL);
        }
        return TRUE;

    case WM_APP_LOG:
        log_line((const wchar_t *)lp);
        free((void *)lp);
        return TRUE;

    case WM_APP_CHECK_BIOS:
        check_card_bios((int)wp);
        return TRUE;

    case WM_APP_NEWER:
        app.newer = *(ngt_release_t *)lp;
        free((void *)lp);
        SetTimer(dlg, TIMER_OFFER, 300, NULL);
        return TRUE;

    case WM_APP_STARTING: /* antivirus can take seconds over a new program */
        SetDlgItemTextW(dlg, IDC_STATUS, L"Starting the new version...");
        EnableWindow(item(IDCANCEL), FALSE);
        return TRUE;

    case WM_APP_SCANNED:
        scanned((scan_t *)lp);
        return TRUE;

    case WM_APP_GAME:
        if ((int)wp < rows())
        {
            results()[wp] = (int)lp;
            set_cell((int)wp, copy_col(), copy_text((int)wp));
            app.setting = 1;
            if (lp == RES_MADE)
                ListView_SetCheckState(item(IDC_GAMES), (int)wp, FALSE);
            app.setting = 0;
            ListView_EnsureVisible(item(IDC_GAMES), (int)wp, FALSE);
        }
        return TRUE;

    case WM_APP_PROGRESS:
        SendMessageW(item(IDC_PROGRESS), PBM_SETPOS, wp, 0);
        if (lp)
        {
            if (!app.cancel) /* else "Stopping..." stays */
                SetDlgItemTextW(dlg, IDC_STATUS, (const wchar_t *)lp);
            free((void *)lp);
        }
        return TRUE;

    case WM_APP_STATUS:
        SetDlgItemTextW(dlg, IDC_STATUS, (const wchar_t *)lp);
        free((void *)lp);
        return TRUE;

    case WM_APP_DONE:
        job_done((int)wp);
        return TRUE;

    case WM_CLOSE:
        if (busy())
        {
            app.closing = 1;
            close_or_stop();
        }
        else
            EndDialog(dlg, 0);
        return TRUE;

    case WM_SIZE:
        if (app.ready)
            layout();
        return TRUE;

    case WM_GETMINMAXINFO:
        if (app.ready)
            ((MINMAXINFO *)lp)->ptMinTrackSize = app.min_track;
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------------------- */
/* The command line                                                          */
/* ------------------------------------------------------------------------- */

static HANDLE out_h = INVALID_HANDLE_VALUE;
static int out_console; /* out_h is a console: wide text */

static void cli_out(void *ctx, const char *line)
{
    (void)ctx;
    DWORD n;
    if (out_h == INVALID_HANDLE_VALUE)
        return;
    if (out_console)
    {
        wchar_t *w = ngt_widen(line);
        WriteConsoleW(out_h, w, (DWORD)wcslen(w), &n, NULL);
        WriteConsoleW(out_h, L"\r\n", 2, &n, NULL);
        free(w);
    }
    else
    {
        WriteFile(out_h, line, (DWORD)strlen(line), &n, NULL);
        WriteFile(out_h, "\r\n", 2, &n, NULL);
    }
}

/* The program is a windows program, which a console does not wait for: its
 * output goes to where it is sent (a file, a pipe), else to the console it
 * was started from, else to a console of its own. */
static int run_cli(int argc, wchar_t **wargv)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    const DWORD type = h && h != INVALID_HANDLE_VALUE ? GetFileType(h) : FILE_TYPE_UNKNOWN;
    int own = 0;
    if (type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE)
        out_h = h;
    else
    {
        if (!AttachConsole(ATTACH_PARENT_PROCESS))
            own = AllocConsole();
        out_h = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, 0, NULL);
        out_console = out_h != INVALID_HANDLE_VALUE;
        if (out_console && !own)
            cli_out(NULL, ""); /* off the prompt the console shows already */
    }
    char **argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    for (int i = 0; argv && i < argc; i++)
        argv[i] = ngt_narrow(wargv[i]);
    const int status = argv ? ngt_cli(argc, argv, cli_out, NULL) : 1;
    if (own && out_console)
    {
        HANDLE in = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        cli_out(NULL, "Press Enter to close this window.");
        wchar_t c[8];
        DWORD n;
        ReadConsoleW(in, c, 1, &n, NULL);
        CloseHandle(in);
    }
    return status;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)prev, (void)cmd, (void)show;
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1)
        return run_cli(argc, argv);
    INITCOMMONCONTROLSEX icc = {sizeof(icc),
                                ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);
    ngt_self_clean();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    DialogBoxParamW(inst, MAKEINTRESOURCEW(IDD_MAIN), NULL, dlg_proc, 0);
    if (tab_hook)
        UnhookWindowsHookEx(tab_hook);
    CoUninitialize();
    return 0;
}
