/*
 * nglist.cpp - picoNeoGeo's list of games, see nglist.h. The carousel's
 * scrolling and layout are pico_shared's carousel.cpp's.
 *
 * The carousel, 320x240:
 *   rows   0- 15  the header: what is shown, and how many games
 *   rows  16-223  the window: slots of 104 rows, a 96-row picture in each,
 *                 the selected slot in the middle (window rows 52-155)
 *   rows 224-239  the footer: the buttons
 * In a slot the picture is at x 12-139; from x 150 the title, twice as large
 * or, when it is too long for that, twice as high, and up to four lines below
 * it. The panel covers that text and leaves the pictures in sight.
 *
 * Without the pictures (NgListPort::namesOnly) the slots are rows of text, 17
 * on the screen: the title and at the right its version. Games that fit all at
 * once stand still. As pico_shared's carousel.cpp does it.
 *
 * Nothing is kept of the drawing: a changed window is drawn again in full.
 */
#ifdef NGLIST_HOST
#include "nglist_host.h"
#else
#include "FrensHelpers.h"
#include "display_sync.h"
#include "ff.h"
#endif
#include "nglist.h"
#include "neogeo/ng_placeholder.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define SCR_W 320
#define SCR_H 240
#define WIN_Y 16
#define WIN_H 208
#define FOOT_Y 224
#define SLOT_H 104
#define PIC_W 128
#define PIC_H 96
#define PIC_X 12
#define PIC_Y 4 // in the slot
#define TEXT_X 150
#define TEXT_X1 314
#define TEXT_COLS 30 // characters kept of a line, cut to the width when it is drawn
#define TITLE_LINES 3
#define TITLE_PITCH 18 // a title line: 16 rows (the font twice as high) and 2
#define SUB_LINES 4
#define SUB_PITCH 10
#define SUB_GAP 6
#define ROW_H 12  // without the pictures: a game's row, as in the emulators' list
#define ROWS_Y 2  // the window row of the first of 17

// A direction held this long after its press scrolls on fast, the selection
// the game in the middle: UP/DOWN a game, LEFT/RIGHT a page of three, in
// FAST_FRAMES frames
#define HOLD_FRAMES 90 // 1.5 s
#define FAST_FRAMES 4
#define ROW_HOLD_FRAMES 30 // rows of text: sooner, 0.5 s
// In the panel and on the info screen: again every 4 frames
#define REPEAT_FRAMES 24
#define REPEAT_EVERY 4

// The pictures: a few in PSRAM, read a piece a frame as they are asked for
#define PIC_WORDS (2 + PIC_W * PIC_H) // {w, h, pixels}, as the files hold them
#define PIC_BYTES (PIC_WORDS * sizeof(uint16_t))
#define PIC_SLOTS 8 // the carousel shows four at most, the info screen asks for three
#define PIC_WANTS 4
#define PIC_PIECE 8192 // read a frame: about 4 ms on the card's SPI
#define PIC_NAMES 3    // a game's names (NgListPort::name)

// info.tsv
#define INFO_GENRES 32
#define INFO_HEAD 1024 // a line's fields before its description, at most
#define INFO_TEXT 4400 // a line, at most (the zip's longest: 2.8 KB)
#define INFO_PART 4096
#define INFO_LINES 200 // the description's lines, at most
#define INFO_X 6
#define INFO_X1 308
#define INFO_PITCH 10
#define INFO_SIDE 8        // the info screen's lines beside the picture
#define INFO_SIDE_PITCH 12
#define NAME_LEN (FF_MAX_LFN + 1)
#define PATH_LEN (NAME_LEN + 64)

#define COLS 40
#define MAX_LIST NGL_MAX_GAMES // games on the card, at most

// info.tsv's and the pictures' folders: the cartridges', the discs'
static const char *const baseDir[2] = {"/metadata/neogeo", "/metadata/neogeocd"};
static const char *const kindDir[NGL_PICS] = {"128", "ingame", "boxart"};

enum
{
    DIRTY_WINDOW = 1,
    DIRTY_FOOTER = 2,
    DIRTY_HEADER = 4,
    DIRTY_ALL = 7,
};

enum
{
    ROW_SHOW,
    ROW_GENRE,
    ROW_SORT,
    ROW_PICTURE,
    ROWS
};

struct GameInfo
{
    uint32_t at;             // its line's place in info.tsv + 1; 0: none
    uint32_t genres;         // bits of NgList::genre
    uint32_t key[PIC_NAMES]; // hashes of the names a line may be for
    uint8_t rating;          // 0-100; 255: none
    uint8_t prio;            // the name its line is by (while reading)
    int8_t pic[NGL_PICS];    // its picture of each kind: 0 not looked for, k + 1 the k-th place
                             // of picturePath(), -1 none
    char by[TEXT_COLS + 1];  // "1996 SNK"
    char kinds[TEXT_COLS + 1]; // "Platform, Puzzle"
};

struct Picture
{
    int16_t game; // -1: none
    uint8_t kind;
    uint32_t used; // when it was last asked for
};

// A run of window rows from one slot, or from none
struct Span
{
    int k; // index, -1: none
    int rows;
    int r0; // its first row in the slot
    const uint16_t *pic;
    const char *title;
    uint16_t start[TITLE_LINES];
    uint8_t len[TITLE_LINES];
    int lines;
    bool large; // the title: else only twice as high
    const char *sub[SUB_LINES]; // nullptr: the rating
    MenuGfx::Ink subFg[SUB_LINES];
    int subs;
    int stars; // the rating, 0-10
    int textTop, subTop; // in the slot
    bool active;
};

// The panel's rows as text
#define PANEL_COLS 21 // "< Card & board (12) >"
struct PanelText
{
    int y0, y1; // on the screen
    int rows;
    int row[ROWS];
    char value[ROWS][PANEL_COLS + 1];
};

struct NgList
{
    const NgListPort *port;
    NgListChoice *choice;
    int ngames, ndiscs;

    // the carousel
    int16_t list[MAX_LIST]; // the games shown
    int n, sel;        // how many, and the selected one, an index into them
    int offset;        // three games or more: the list row at window row 0
    uint32_t prev;     // last frame's buttons
    int hold;          // frames a direction is held since its press, 0: none pressed
    uint8_t dirty;     // DIRTY_*
    char nameA[2], nameB[2]; // the buttons, as the controller names them
    const char *nameSelect;
    bool panel, info;  // shown
    uint8_t reveal;    // the circle: 1 to be started, 2 growing
    uint32_t revealAt; // us
    int circle;        // the radius now, 0: the whole screen
    bool noPack;       // no metadata pack on the card: the link to it
    char header[COLS + 1];
    Span spans[4]; // the window's, while drawing
    PanelText panelText;

    // the panel
    int row;    // ROW_*
    int anchor; // the game selected when it opened: the list stays near it
    bool changed;

    // the info screen
    int infoGame, infoKind, infoTop, infoLines;
    int infoShown; // description lines on the screen
    int sides;
    char side[INFO_SIDE][TEXT_COLS + 1];
    MenuGfx::Ink sideFg[INFO_SIDE];
    uint16_t lineStart[INFO_LINES];
    uint8_t lineLen[INFO_LINES];
    char text[INFO_TEXT + 64]; // the game's line; then its description

    // the pictures; pix is after the struct, nullptr: no room, or none on the card
    uint16_t *pix;
    Picture pic[PIC_SLOTS];
    uint32_t clock;
    int16_t want[PIC_WANTS]; // asked for and not here
    uint8_t wantKind[PIC_WANTS];
    int nwant;
    int slot;     // being read, -1: none
    int intoGame, intoKind, place; // for whom, and the place looked in
    uint32_t done; // bytes read
    FIL picFile;

    // the game info
    GameInfo game[MAX_LIST];
    int nrated;  // games with a rating
    int ngenres; // on the card
    char genre[INFO_GENRES][NGL_GENRE_LEN];
    uint8_t order[INFO_GENRES]; // by name
    FIL file;
    char head[INFO_HEAD];
    char part[INFO_PART];
    frens_pixel_t px[SCR_W]; // the line being drawn
    char name[NAME_LEN], path[PATH_LEN];
};

static NgList *L = nullptr;

namespace C = MenuGfx::Canvas;
using MenuGfx::Ink;

static_assert(sizeof(ng_placeholder) == PIC_BYTES, "the placeholder is a picture");
static_assert((WIN_H - 2 * ROWS_Y) % ROW_H == 0 && (WIN_H - ROW_H) / 2 % ROW_H == ROWS_Y, "whole rows, with one in the middle");

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------

// A line of s from i on, at most cols characters, broken at a space: its
// length, and in *next where the next one starts
static int lineOf(const char *s, int n, int i, int cols, int *next)
{
    int end = i + cols;
    if (end >= n)
        end = n;
    else
    {
        int b = end;
        while (b > i && s[b] != ' ')
            b--;
        if (b > i)
            end = b; // else a word longer than the line: cut
    }
    int e = end;
    while (e > i && s[e - 1] == ' ')
        e--;
    while (end < n && s[end] == ' ')
        end++;
    *next = end;
    return e - i;
}

// s's words that fit in out (of n)
static void fit(char *out, size_t n, const char *s)
{
    int next;
    const int len = lineOf(s, (int)strlen(s), 0, (int)n - 1, &next);
    memcpy(out, s, len);
    out[len] = 0;
}

// "1996 SNK": the maker without what follows " / " or " ("
static void byLine(char *out, size_t n, int year, const char *maker)
{
    char s[64];
    int k = 0;
    if (year > 0)
        k = snprintf(s, sizeof(s), "%d", year);
    if (maker && maker[0])
    {
        int m = (int)strlen(maker);
        const char *cut = strstr(maker, " / ");
        if (cut)
            m = (int)(cut - maker);
        cut = strstr(maker, " (");
        if (cut && cut - maker < m)
            m = (int)(cut - maker);
        snprintf(s + k, sizeof(s) - k, "%s%.*s", k ? " " : "", m, maker);
    }
    else
        s[k] = 0;
    fit(out, n, s);
}

// ---------------------------------------------------------------------------
// Game info: info.tsv, the cartridges' and the discs' ('#' lines, then a line
// a game: "name TAB IGDB TAB year TAB maker TAB rating TAB genres TAB
// description", the genres ", "-separated, the description with "\n" and "\\"
// escaped). A cartridge's line is its set's, a clone's its parent's, a disc's
// its cue sheet's. When the list opens each game's genres, rating and the
// place of its line are kept; the info screen reads the rest.
// ---------------------------------------------------------------------------

static uint32_t hashCase(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++)
        h = (h ^ (uint8_t)tolower((unsigned char)*s)) * 16777619u;
    return h;
}

static int genreOf(const char *name, size_t len)
{
    if (!len || len >= NGL_GENRE_LEN)
        return -1;
    for (int i = 0; i < L->ngenres; i++)
        if (strlen(L->genre[i]) == len && !memcmp(L->genre[i], name, len))
            return i;
    if (L->ngenres == INFO_GENRES)
        return -1;
    memcpy(L->genre[L->ngenres], name, len);
    L->genre[L->ngenres][len] = 0;
    return L->ngenres++;
}

static int split(char *line, char **f, int most)
{
    int nf = 0;
    for (char *p = line; p && nf < most;)
    {
        f[nf++] = p;
        p = nf < most ? strchr(p, '\t') : nullptr;
        if (p)
            *p++ = 0;
    }
    return nf;
}

// A line's fields before the description, at `at` in its file: to the games
// it is for, when it is the best line of each so far
static void infoLine(uint32_t at, bool cd)
{
    char *f[6];
    if (L->head[0] == '#' || split(L->head, f, 6) < 6)
        return;
    const uint32_t h = hashCase(f[0]);
    for (int g = 0; g < L->ngames; g++)
    {
        GameInfo &x = L->game[g];
        for (int k = 0; k < x.prio; k++)
        {
            if (x.key[k] != h || L->port->cd(g) != cd)
                continue;
            const char *name = L->port->name(g, k, L->name, NAME_LEN);
            if (!name || strcasecmp(name, f[0]))
                continue;
            x.prio = (uint8_t)k;
            x.at = at + 1;
            const int rating = atoi(f[4]);
            x.rating = !f[4][0] ? 255 : rating > 100 ? 100 : rating < 0 ? 0 : (uint8_t)rating;
            x.genres = 0;
            x.kinds[0] = 0;
            for (const char *p = f[5]; *p;)
            {
                const char *e = strstr(p, ", ");
                const size_t len = e ? (size_t)(e - p) : strlen(p), have = strlen(x.kinds);
                const int i = genreOf(p, len);
                if (i >= 0)
                    x.genres |= 1u << i;
                if (have + (have ? 2 : 0) + len < sizeof(x.kinds)) // the whole ones that fit
                    snprintf(x.kinds + have, sizeof(x.kinds) - have, "%s%.*s", have ? ", " : "", (int)len, p);
                p += len + (e ? 2 : 0);
            }
            if (!x.by[0])
                byLine(x.by, sizeof(x.by), atoi(f[2]), f[3]);
            break;
        }
    }
}

static void infoFile(bool cd)
{
    snprintf(L->path, PATH_LEN, "%s/info.tsv", baseDir[cd]);
    if (f_open(&L->file, L->path, FA_READ) != FR_OK)
        return;
    uint32_t pos = 0, lineAt = 0;
    int len = 0, tabs = 0;
    bool skip = false; // past the line's fields, or a line too long for them
    UINT br = 0;
    while (f_read(&L->file, L->part, INFO_PART, &br) == FR_OK && br)
        for (UINT i = 0; i < br; i++, pos++)
        {
            const char c = L->part[i];
            const bool end = c == '\n';
            if (!skip && (end || (c == '\t' && ++tabs == 6)))
            {
                L->head[len] = 0;
                infoLine(lineAt, cd);
                skip = true;
            }
            if (end)
            {
                len = tabs = 0;
                skip = false;
                lineAt = pos + 1;
            }
            else if (!skip && c != '\r')
            {
                if (len < INFO_HEAD - 1)
                    L->head[len++] = c;
                else
                    skip = true;
            }
        }
    f_close(&L->file);
}

static void infoRead()
{
    for (int g = 0; g < L->ngames; g++)
    {
        GameInfo &x = L->game[g];
        x.rating = 255;
        x.prio = PIC_NAMES;
        for (int k = 0; k < PIC_NAMES; k++)
        {
            const char *name = L->port->name(g, k, L->name, NAME_LEN);
            x.key[k] = name ? hashCase(name) : 0;
        }
        const char *maker = nullptr;
        const int year = L->port->by(g, &maker);
        byLine(x.by, sizeof(x.by), year, maker);
        L->ndiscs += L->port->cd(g);
    }
    if (L->ndiscs < L->ngames)
        infoFile(false);
    if (L->ndiscs)
        infoFile(true);
    for (int g = 0; g < L->ngames; g++)
        L->nrated += L->game[g].rating != 255;
    for (int i = 0; i < L->ngenres; i++)
    {
        int j = i;
        for (; j > 0 && strcasecmp(L->genre[L->order[j - 1]], L->genre[i]) > 0; j--)
            L->order[j] = L->order[j - 1];
        L->order[j] = (uint8_t)i;
    }
}

// ---------------------------------------------------------------------------
// The games shown
// ---------------------------------------------------------------------------

static bool bothKinds()
{
    return L->ndiscs > 0 && L->ndiscs < L->ngames;
}

static bool shownKind(int g)
{
    const int show = L->choice->show;
    return !bothKinds() || show == NGL_SHOW_ALL || (show == NGL_SHOW_DISCS) == L->port->cd(g);
}

// The games of a genre among those the Show row gives
static int genreGames(int i)
{
    int n = 0;
    for (int g = 0; g < L->ngames; g++)
        n += ((L->game[g].genres >> i) & 1) && shownKind(g);
    return n;
}

// The genre chosen as a place in order[], -1: all
static int genrePlace()
{
    for (int k = 0; L->choice->genre[0] && k < L->ngenres; k++)
        if (!strcasecmp(L->genre[L->order[k]], L->choice->genre))
            return k;
    return -1;
}

static int offsetOf(int k);

// Game a comes before game b in the list: games are numbered by title
static bool before(int a, int b)
{
    if (L->choice->sort == NGL_SORT_RATING)
    {
        const int ra = L->game[a].rating, rb = L->game[b].rating;
        if (ra != rb)
            return ra != 255 && (rb == 255 || ra > rb);
    }
    return a < b;
}

// The list by the choices, with game g selected, or the next one in it; g -1:
// the first one
static void makeList(int g)
{
    static const char *const names[] = {"", "Cartridges", "Neo Geo CD"};
    NgListChoice &c = *L->choice;
    if (g >= L->ngames) // more on the card than the list holds
        g = L->ngames - 1;
    int k = genrePlace();
    if (k >= 0 && !genreGames(L->order[k]))
    {
        c.genre[0] = 0; // none of it on this card, or not among these
        k = -1;
    }
    L->n = 0;
    L->sel = -1;
    for (int i = 0; i < L->ngames; i++)
    {
        if (!shownKind(i) || (k >= 0 && !((L->game[i].genres >> L->order[k]) & 1)))
            continue;
        int at = L->n++;
        for (; at > 0 && before(i, L->list[at - 1]); at--)
            L->list[at] = L->list[at - 1];
        L->list[at] = (int16_t)i;
    }
    for (int i = 0; i < L->n && L->sel < 0; i++)
        if (g < 0 || !before(L->list[i], g))
            L->sel = i;
    if (L->sel < 0)
        L->sel = L->n ? L->n - 1 : 0;
    L->offset = L->n ? offsetOf(L->sel) : 0;
    const char *kind = bothKinds() ? names[c.show] : "";
    const char *genre = k >= 0 ? L->genre[L->order[k]] : "";
    snprintf(L->header, sizeof(L->header), "%s%s%s", kind[0] || genre[0] ? kind : "Neo Geo",
             kind[0] && genre[0] ? " - " : "", genre);
    L->dirty = DIRTY_ALL;
}

// ---------------------------------------------------------------------------
// The pictures
// ---------------------------------------------------------------------------

// The places picture `kind` of game g may be in, by which it is looked for:
// 0-2 the kind's folder, by the game's name, its set's and its parent's; 3-5
// the title screen the same way. false: no such place.
#define PIC_PLACES (2 * PIC_NAMES)
static bool picturePath(int g, int kind, int place)
{
    if (place >= PIC_NAMES && kind == NGL_PIC_TITLE)
        return false;
    const int k = place % PIC_NAMES;
    // (a set's name is mostly the folder's: once is enough)
    if (k && (!L->game[g].key[k] || L->game[g].key[k] == L->game[g].key[k - 1]))
        return false;
    const char *name = L->port->name(g, k, L->name, NAME_LEN);
    if (!name || !name[0])
        return false;
    snprintf(L->path, PATH_LEN, "%s/images/%s/%c/%s.555", baseDir[L->port->cd(g)],
             kindDir[place < PIC_NAMES ? kind : NGL_PIC_TITLE], tolower((unsigned char)name[0]), name);
    return true;
}

// Asked for while drawing: the picture if it is here, nothing for now (the
// read is queued), or the placeholder for a game without one.
static const uint16_t *picture(int g, int kind)
{
    if (!L->pix)
        return nullptr;
    if (L->game[g].pic[kind] < 0)
        return ng_placeholder;
    for (int s = 0; s < PIC_SLOTS; s++)
        if (L->pic[s].game == g && L->pic[s].kind == kind)
        {
            L->pic[s].used = ++L->clock;
            return L->pix + s * PIC_WORDS;
        }
    if (L->slot >= 0 && L->intoGame == g && L->intoKind == kind)
        return nullptr;
    for (int i = 0; i < L->nwant; i++)
        if (L->want[i] == g && L->wantKind[i] == kind)
            return nullptr;
    if (L->nwant < PIC_WANTS)
    {
        L->want[L->nwant] = (int16_t)g;
        L->wantKind[L->nwant++] = (uint8_t)kind;
    }
    return nullptr;
}

// The file of the picture wanted at the place looked in
static bool pictureOpen()
{
    if (f_open(&L->picFile, L->path, FA_READ) != FR_OK)
        return false;
    uint16_t wh[2] = {};
    UINT br = 0;
    if (f_read(&L->picFile, wh, sizeof(wh), &br) == FR_OK && br == sizeof(wh) && wh[0] == PIC_W && wh[1] == PIC_H &&
        f_size(&L->picFile) == PIC_BYTES)
        return true;
    printf("Pictures: %s is not a %dx%d picture\n", L->path, PIC_W, PIC_H);
    f_close(&L->picFile);
    return false;
}

static void picturesDone(int8_t result)
{
    L->game[L->intoGame].pic[L->intoKind] = result;
    L->slot = -1;
    L->dirty |= DIRTY_WINDOW;
}

// A frame's part of the reading: a place looked in, or a piece of a picture
static void picturesRead()
{
    if (!L->pix)
        return;
    if (L->slot < 0)
    {
        if (!L->nwant)
            return;
        L->intoGame = L->want[0];
        L->intoKind = L->wantKind[0];
        L->nwant--;
        memmove(L->want, L->want + 1, L->nwant * sizeof(L->want[0]));
        memmove(L->wantKind, L->wantKind + 1, L->nwant * sizeof(L->wantKind[0]));
        L->slot = 0; // the one asked for longest ago
        for (int i = 1; i < PIC_SLOTS; i++)
            if (L->pic[i].used < L->pic[L->slot].used)
                L->slot = i;
        L->pic[L->slot].game = -1;
        const int known = L->game[L->intoGame].pic[L->intoKind];
        L->place = known > 0 ? known - 1 : 0;
        L->done = 0;
    }
    if (!L->done) // still to be found: an open a frame
    {
        while (L->place < PIC_PLACES && !picturePath(L->intoGame, L->intoKind, L->place))
            L->place++;
        if (L->place == PIC_PLACES)
            picturesDone(-1);
        else if (!pictureOpen())
            L->place++;
        else
            L->done = 2 * sizeof(uint16_t); // the pixels from the next frame on
        return;
    }
    uint8_t *dst = (uint8_t *)(L->pix + L->slot * PIC_WORDS);
    const uint32_t n = PIC_BYTES - L->done < PIC_PIECE ? PIC_BYTES - L->done : PIC_PIECE;
    UINT br = 0;
    const bool ok = f_read(&L->picFile, dst + L->done, n, &br) == FR_OK && br == n;
    if (ok && (L->done += n) < PIC_BYTES)
        return;
    f_close(&L->picFile);
    if (!ok)
    {
        printf("Pictures: cannot read %s's\n", L->port->title(L->intoGame));
        picturesDone(-1);
        return;
    }
    ((uint16_t *)dst)[0] = PIC_W;
    ((uint16_t *)dst)[1] = PIC_H;
    Picture &p = L->pic[L->slot];
    p.game = (int16_t)L->intoGame;
    p.kind = (uint8_t)L->intoKind;
    p.used = ++L->clock;
    picturesDone((int8_t)(L->place + 1));
}

// ---------------------------------------------------------------------------
// Position
// ---------------------------------------------------------------------------

static bool compact()
{
    return L->port->namesOnly();
}

static int slotH()
{
    return compact() ? ROW_H : SLOT_H;
}

// The games that LEFT and RIGHT move
static int page()
{
    return compact() ? 10 : 3;
}

static int listLen()
{
    return L->n * slotH();
}

// All games are on the screen at once: they stand still, else the list scrolls round
static bool still()
{
    return listLen() <= WIN_H;
}

// The scroll position with game k in the middle
static int offsetOf(int k)
{
    const int h = slotH(), len = listLen();
    return still() ? 0 : ((k * h - (WIN_H - h) / 2) % len + len) % len;
}

// The game on window row wy, as an index (-1: none), and its row in the slot
static int slotAt(int wy, int *r)
{
    const int h = slotH(), len = listLen();
    int pos;
    if (compact() && (wy < ROWS_Y || wy >= WIN_H - ROWS_Y)) // whole rows only
        return -1;
    if (still())
    {
        pos = wy - (compact() ? ROWS_Y : (WIN_H - len) / 2);
        if (pos < 0 || pos >= len)
            return -1;
    }
    else
        pos = (wy + L->offset) % len;
    *r = pos % h;
    return pos / h;
}

// ---------------------------------------------------------------------------
// The info screen
// ---------------------------------------------------------------------------

static void addSide(Ink fg, const char *s)
{
    uint16_t start[3];
    uint8_t len[3];
    const int n = MenuGfx::wrapText(s, TEXT_X1 - TEXT_X, start, len, 3);
    for (int i = 0; i < n && L->sides < INFO_SIDE; i++)
    {
        snprintf(L->side[L->sides], TEXT_COLS + 1, "%.*s", len[i], s + start[i]);
        L->sideFg[L->sides++] = fg;
    }
}

// Game g's line read from its file: the lines beside the picture, and the
// description
static void infoOpen(int g)
{
    const GameInfo &x = L->game[g];
    const bool cd = L->port->cd(g);
    L->info = true;
    L->infoGame = g;
    L->infoKind = L->choice->picture;
    L->infoTop = L->infoLines = L->sides = 0;
    L->hold = 0;
    L->nwant = 0;
    L->dirty = DIRTY_ALL;
    char *t = L->text;
    UINT br = 0;
    if (x.at)
    {
        snprintf(L->path, PATH_LEN, "%s/info.tsv", baseDir[cd]);
        if (f_open(&L->file, L->path, FA_READ) == FR_OK)
        {
            if (f_lseek(&L->file, x.at - 1) != FR_OK || f_read(&L->file, t, INFO_TEXT, &br) != FR_OK)
                br = 0;
            f_close(&L->file);
        }
    }
    t[br] = 0;
    t[strcspn(t, "\r\n")] = 0;
    char *f[7];
    const int nf = split(t, f, 7);

    addSide(MenuGfx::SOFT, cd ? "Neo Geo CD" : "Neo Geo");
    const char *version = L->port->version(g);
    if (version)
        addSide(MenuGfx::SOFT, version);
    const char *maker = nullptr;
    int year = L->port->by(g, &maker);
    if (!year && nf >= 6)
        year = atoi(f[2]);
    if (!maker && nf >= 6)
        maker = f[3];
    char s[24];
    if (year)
    {
        snprintf(s, sizeof(s), "%d", year);
        addSide(MenuGfx::TEXT, s);
    }
    if (maker)
        addSide(MenuGfx::TEXT, maker);
    if (nf >= 6)
        addSide(MenuGfx::SOFT, f[5]);
    if (x.rating != 255)
    {
        snprintf(s, sizeof(s), "%d of 100", x.rating);
        addSide(MenuGfx::STAR, s);
    }

    // the description unescaped, to the buffer's start
    char *o = t;
    for (const char *p = nf == 7 ? f[6] : ""; *p; p++)
    {
        if (p[0] == '\\' && (p[1] == 'n' || p[1] == '\\'))
            *o++ = *++p == 'n' ? '\n' : '\\';
        else
            *o++ = *p;
    }
    strcpy(o, o == t ? "There is no description of this game on the card." : "\n\nGame info from IGDB.com");
    L->infoLines = MenuGfx::wrapText(t, INFO_X1 - INFO_X, L->lineStart, L->lineLen, INFO_LINES);
}

// The picture kinds the game has: those not looked for yet count
static bool hasKind(int g, int kind)
{
    const int at = L->game[g].pic[kind];
    return at >= 0 && at <= PIC_NAMES;
}

// The next kind (d 1 or -1) the game has a picture of its own of
static int nextKind(int g, int kind, int d)
{
    for (int i = 0, k = kind; i < NGL_PICS; i++)
    {
        k = (k + d + NGL_PICS) % NGL_PICS;
        if (hasKind(g, k))
            return k;
    }
    return kind;
}

static int infoFrame(uint32_t pressed, uint32_t again)
{
    if (pressed & NGL_B)
    {
        L->info = false;
        L->nwant = 0;
        L->dirty = DIRTY_ALL;
        return -1;
    }
    if (pressed & (NGL_A | NGL_START))
        return L->infoGame;
    int top = L->infoTop, kind = L->infoKind;
    if (again & NGL_UP)
        top--;
    if (again & NGL_DOWN)
        top++;
    const int last = L->infoLines > L->infoShown ? L->infoLines - L->infoShown : 0;
    top = top < 0 ? 0 : top > last ? last : top;
    if (pressed & (NGL_LEFT | NGL_RIGHT))
        kind = nextKind(L->infoGame, kind, pressed & NGL_RIGHT ? 1 : -1);
    // a picture asked for that turned out not to be there: the title screen
    if (!hasKind(L->infoGame, kind))
        kind = NGL_PIC_TITLE;
    if (top != L->infoTop || kind != L->infoKind)
    {
        L->infoTop = top;
        L->infoKind = kind;
        L->dirty |= DIRTY_WINDOW;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// The panel
// ---------------------------------------------------------------------------

// A row that has something to choose on this card
static bool rowOn(int row)
{
    return row == ROW_SHOW    ? bothKinds()
           : row == ROW_GENRE ? L->ngenres > 0
           : row == ROW_SORT  ? L->nrated > 0
                              : L->pix != nullptr && !compact();
}

static void panelFrame(uint32_t pressed, uint32_t again)
{
    if (pressed & (NGL_A | NGL_B | NGL_START | NGL_SELECT))
    {
        L->panel = false;
        L->dirty = DIRTY_ALL;
        return;
    }
    if (again & (NGL_UP | NGL_DOWN))
    {
        const int d = again & NGL_DOWN ? 1 : -1;
        for (int row = L->row + d; row >= 0 && row < ROWS; row += d)
            if (rowOn(row))
            {
                L->row = row;
                L->dirty |= DIRTY_WINDOW;
                break;
            }
        return;
    }
    if (!(again & (NGL_LEFT | NGL_RIGHT)))
        return;
    const int d = again & NGL_RIGHT ? 1 : -1;
    NgListChoice &c = *L->choice;
    if (L->row == ROW_SHOW)
        c.show = (uint8_t)((c.show + d + NGL_SHOWS) % NGL_SHOWS);
    else if (L->row == ROW_SORT)
        c.sort = (uint8_t)((c.sort + d + NGL_SORTS) % NGL_SORTS);
    else if (L->row == ROW_PICTURE)
        c.picture = (uint8_t)((c.picture + d + NGL_PICS) % NGL_PICS);
    else
    {
        // all, then the genres by name that have games here
        int k = genrePlace();
        do
            k = (k + 1 + d + L->ngenres + 1) % (L->ngenres + 1) - 1;
        while (k >= 0 && !genreGames(L->order[k]));
        strcpy(c.genre, k >= 0 ? L->genre[L->order[k]] : "");
    }
    L->changed = true;
    if (L->row == ROW_PICTURE)
        L->dirty |= DIRTY_WINDOW;
    else if (L->row == ROW_SORT)
    {
        makeList(-1); // the first one of the new order
        L->anchor = L->list[L->sel];
    }
    else // by rating the best of the games chosen, by title near the one it was at
        makeList(c.sort == NGL_SORT_RATING ? -1 : L->anchor);
}

static void rowValue(int row, char *s, size_t n)
{
    static const char *const shows[] = {"All games", "Cartridges", "Neo Geo CD"};
    static const char *const sorts[] = {"Title, A to Z", "Highest rating"};
    static const char *const kinds[] = {"Title screen", "In-game", "Box art"};
    const int k = row == ROW_GENRE ? genrePlace() : -1;
    if (row == ROW_SHOW)
        snprintf(s, n, "%s", shows[L->choice->show]);
    else if (row == ROW_SORT)
        snprintf(s, n, "%s", sorts[L->choice->sort]);
    else if (row == ROW_PICTURE)
        snprintf(s, n, "%s", kinds[L->choice->picture]);
    else if (k < 0)
        snprintf(s, n, "All");
    else
        snprintf(s, n, "%s (%d)", L->genre[L->order[k]], L->n);
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

bool ngListOpen(const NgListPort &port, int games, int sel, NgListChoice *choice)
{
    ngListClose();
    const uint32_t t0 = time_us_32();
    const uint32_t size = (sizeof(NgList) + 7) & ~7u, pixels = PIC_SLOTS * PIC_BYTES;
    bool pictures = true;
    L = (NgList *)port.alloc(size + pixels);
    if (!L)
    {
        pictures = false;
        L = (NgList *)port.alloc(size);
    }
    if (!L)
        return false;
    memset(L, 0, sizeof(*L));
    L->port = &port;
    L->choice = choice;
    L->ngames = games < MAX_LIST ? games : MAX_LIST;
    L->slot = -1;
    L->prev = ~0u; // held buttons do not count until released
    for (int i = 0; i < PIC_SLOTS; i++)
        L->pic[i].game = -1;
    infoRead();
    // without the pictures' folder no placeholders either
    FILINFO *fno = (FILINFO *)L->part;
    static_assert(sizeof(FILINFO) <= INFO_PART, "part");
    bool found = false;
    for (int cd = 0; cd < 2 && !found; cd++)
    {
        snprintf(L->path, PATH_LEN, "%s/images", baseDir[cd]);
        found = f_stat(L->path, fno) == FR_OK && (fno->fattrib & AM_DIR);
    }
    L->noPack = !found && port.code;
    if (pictures && found)
        L->pix = (uint16_t *)((uint8_t *)L + size);
    MenuGfx::begin(port.line, port.theme(), 0, 0, L->px);
    makeList(sel);
    int with = 0;
    for (int g = 0; g < L->ngames; g++)
        with += L->game[g].at != 0;
    printf("List: %d of %d games, game info of %d, %d genres; pictures: %s; %lu KB, %lu ms\n", L->n, L->ngames, with,
           L->ngenres, L->pix ? "yes" : found ? "no room" : "none on the card",
           (unsigned long)((size + (pictures ? pixels : 0)) / 1024), (unsigned long)((time_us_32() - t0) / 1000));
    return true;
}

void ngListClose()
{
    if (!L)
        return;
    if (L->slot >= 0 && L->done)
        f_close(&L->picFile);
    MenuGfx::end();
    const NgListPort *port = L->port;
    port->free(L);
    L = nullptr;
}

void ngListRedraw()
{
    if (!L)
        return;
    MenuGfx::end(); // the settings menu had it, or another theme is chosen
    MenuGfx::begin(L->port->line, L->port->theme(), 0, 0, L->px);
    L->reveal = 0;
    // The button that left the settings menu, often still held, is not for the list
    L->prev = ~0u;
    L->hold = 0;
    L->offset = L->n ? offsetOf(L->sel) : 0; // namesOnly() may have changed
    L->dirty = DIRTY_ALL;
}

void ngListReveal()
{
    if (L)
        L->reveal = 1;
}

// The carousel's own input. Returns the game to start, or -1.
static int carouselFrame(uint32_t held, uint32_t pressed, uint32_t again)
{
    const int n = L->n;
    if (!still() && L->hold >= (compact() ? ROW_HOLD_FRAMES : HOLD_FRAMES))
    {
        // the list runs on, the game in the middle selected; when the button
        // is let go the scroll below settles on it
        const int game = (slotH() + FAST_FRAMES - 1) / FAST_FRAMES; // pixels a frame
        int v = 0;
        if (held & NGL_DOWN)
            v += game;
        if (held & NGL_UP)
            v -= game;
        if (held & NGL_RIGHT)
            v += page() * game;
        if (held & NGL_LEFT)
            v -= page() * game;
        if (v)
        {
            const int len = listLen();
            L->offset = ((L->offset + v) % len + len) % len;
            int r;
            L->sel = slotAt(WIN_H / 2, &r);
            L->dirty |= DIRTY_WINDOW | DIRTY_HEADER;
            return -1;
        }
    }

    int sel = L->sel;
    // rows of text that stand still: the selection runs on while a direction is held
    const uint32_t step = compact() && still() ? again : pressed;
    if (step & NGL_UP)
        sel--;
    if (step & NGL_DOWN)
        sel++;
    if (n > 2)
    {
        // a page: no further than the first or last game
        const int by = page();
        if (pressed & NGL_LEFT)
            sel = (sel == 0) ? n - 1 : (sel < by ? 0 : sel - by);
        if (pressed & NGL_RIGHT)
            sel = (sel == n - 1) ? 0 : (sel + by >= n ? n - 1 : sel + by);
    }
    sel = (sel + n) % n;
    if (sel != L->sel)
    {
        L->sel = sel;
        L->dirty |= DIRTY_WINDOW | DIRTY_HEADER;
    }
    if (!still())
    {
        // scroll 8 pixels a frame (rows of text: 3) towards the selection, the short
        // way round, faster when it is more than a game away
        const int len = listLen(), target = offsetOf(L->sel);
        if (L->offset != target)
        {
            const int diff = ((target - L->offset) % len + len) % len;
            const bool fwd = diff < len / 2;
            const int dist = fwd ? diff : len - diff;
            const int most = dist > slotH() ? (compact() ? 12 : 24) : (compact() ? 3 : 8);
            const int move = dist < most ? dist : most;
            L->offset = fwd ? (L->offset + move) % len : (L->offset - move + len) % len;
            L->dirty |= DIRTY_WINDOW;
        }
    }
    return pressed & NGL_A ? L->list[L->sel] : -1;
}

int ngListFrame(uint32_t buttons, bool *changed)
{
    *changed = false;
    if (!L || !L->n)
        return -1;
    const uint32_t pressed = buttons & ~L->prev, dirs = buttons & (NGL_UP | NGL_DOWN | NGL_LEFT | NGL_RIGHT);
    L->prev = buttons;
    // held since its press (a button held when the list opened has no press
    // and does not count)
    if (pressed & dirs)
        L->hold = 1;
    else if (!dirs)
        L->hold = 0;
    else if (L->hold && L->hold < HOLD_FRAMES + REPEAT_EVERY)
        L->hold++;
    else if (L->hold)
        L->hold = HOLD_FRAMES + 1;
    const uint32_t again = L->hold > REPEAT_FRAMES && L->hold % REPEAT_EVERY == 0 ? dirs : pressed;

    int g = -1;
    if (L->info)
        g = infoFrame(pressed, again);
    else if (L->panel)
    {
        panelFrame(pressed, again);
        if (!L->panel && L->changed)
        {
            L->changed = false;
            *changed = true;
        }
    }
    else if (pressed & NGL_SELECT)
        g = NGL_SETTINGS;
    else if (pressed & NGL_B)
    {
        L->row = 0;
        while (L->row < ROWS && !rowOn(L->row))
            L->row++;
        if (L->row < ROWS)
        {
            L->panel = true;
            L->anchor = L->list[L->sel];
            L->hold = 0;
            L->dirty = DIRTY_ALL;
        }
    }
    else if (pressed & NGL_START)
        infoOpen(L->list[L->sel]);
    else
        g = carouselFrame(buttons, pressed, again);
    if (g < 0)
        picturesRead();
    return g;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

// A picture pixel of a game not selected: grey, a quarter darker
static inline uint16_t grey(uint16_t c)
{
    const unsigned r = (c >> 10) & 31, g = (c >> 5) & 31, b = c & 31;
    const unsigned y = ((r * 77 + g * 150 + b * 29) * 3) >> 10;
    return (uint16_t)((y << 10) | (y << 5) | y);
}

// n characters of s in the middle of x0..x1
static void centred(int x0, int top, int x1, const char *s, int n, Ink c, C::Size size)
{
    const int w = MenuGfx::textWidth(s, n) * (size == C::Size::LARGE ? 2 : 1);
    C::part(x0 + (x1 - x0 - w) / 2, top, x1, s, n, c, size);
}

// The bars at the top and the bottom
static void header()
{
    char at[24];
    snprintf(at, sizeof(at), "%d / %d", L->sel + 1, L->n);
    for (int y = 0; y < WIN_Y; y++)
    {
        C::line(y, MenuGfx::BAND);
        C::fill(0, WIN_Y - 1, SCR_W, 1, MenuGfx::ACCENT);
        C::text(6, 4, SCR_W - 70, L->header, MenuGfx::BAND_TEXT);
        C::textRight(SCR_W - 66, 4, SCR_W - 6, at, MenuGfx::BAND_SOFT);
        C::show(L->circle);
    }
}

static void footer(const char *s)
{
    for (int y = FOOT_Y; y < SCR_H; y++)
    {
        C::line(y, MenuGfx::BAND);
        C::textCentre(4, FOOT_Y + 4, SCR_W - 4, s, MenuGfx::BAND_TEXT);
        C::show(L->circle);
    }
}

// The lines of a title that is `width` wide: large when it fits in `most`
// lines, else only twice as high
static int titleLines(const char *s, int width, int most, uint16_t *start, uint8_t *len, bool *large)
{
    uint16_t st[TITLE_LINES + 1];
    uint8_t ln[TITLE_LINES + 1];
    int n = MenuGfx::wrapText(s, width / 2, st, ln, most + 1);
    *large = n <= most;
    for (int i = 0; i < n && *large; i++)
        *large = MenuGfx::textWidth(s + st[i], ln[i]) - 1 <= width / 2; // (a word cut in two)
    if (*large)
        for (int i = 0; i + 1 < n; i++)
            *large = *large && s[st[i] + ln[i]] == ' ';
    if (!*large)
        n = MenuGfx::wrapText(s, width, st, ln, most);
    memcpy(start, st, n * sizeof(st[0]));
    memcpy(len, ln, n * sizeof(ln[0]));
    return n;
}

static void spanText(Span &s, int g)
{
    const GameInfo &x = L->game[g];
    s.title = L->port->title(g);
    s.lines = titleLines(s.title, TEXT_X1 - TEXT_X, TITLE_LINES, s.start, s.len, &s.large);
    auto add = [&](const char *t, Ink fg) {
        if (t && !t[0])
            return;
        s.sub[s.subs] = t;
        s.subFg[s.subs++] = s.active ? fg : MenuGfx::SOFT;
    };
    add(x.by, MenuGfx::TEXT);
    add(x.kinds, MenuGfx::SOFT);
    if (x.rating != 255)
    {
        s.stars = (x.rating + 5) / 10;
        add(nullptr, MenuGfx::STAR);
    }
    const char *version = L->port->version(g);
    add(version ? version : L->port->cd(g) ? "Neo Geo CD" : "", MenuGfx::FOLDER);
    if (L->noPack && s.active)
        add("Scan to get the pictures", MenuGfx::STAR);
    const int th = s.lines ? s.lines * TITLE_PITCH - 2 : 0;
    const int h = th + (s.subs ? SUB_GAP + s.subs * SUB_PITCH - 2 : 0);
    s.textTop = PIC_Y + (PIC_H - h) / 2;
    s.subTop = s.textTop + th + SUB_GAP;
}

static int spansOf(Span *s)
{
    int k = 0;
    for (int wy = 0; wy < WIN_H; wy++)
    {
        int r = 0;
        const int slot = slotAt(wy, &r);
        if (k && s[k - 1].k == slot)
        {
            s[k - 1].rows++;
            continue;
        }
        Span &t = s[k++];
        memset(&t, 0, sizeof(t));
        t.k = slot;
        t.rows = 1;
        t.r0 = r;
        t.active = slot == L->sel;
        if (slot >= 0)
        {
            t.pic = picture(L->list[slot], L->choice->picture);
            spanText(t, L->list[slot]);
        }
    }
    return k;
}

// Row r of a slot, on screen row y
static void codeAt(int top)
{
    const int side = 2 * L->port->code->size + 16;
    C::code(PIC_X + (PIC_W - side) / 2, top + (PIC_H - side) / 2, *L->port->code);
}

static void slotRow(const Span &s, int r, int y)
{
    if (s.k < 0)
        return;
    const int top = y - r, py = r - PIC_Y; // the slot's
    if (L->noPack && s.active)
        codeAt(top + PIC_Y);
    if (s.pic && s.active)
        C::box(PIC_X - 2, top + PIC_Y - 2, PIC_X + PIC_W + 2, PIC_H + 4, 1, MenuGfx::ACCENT);
    if (s.pic && py >= 0 && py < PIC_H)
    {
        const uint16_t *src = s.pic + 2 + py * PIC_W;
        uint16_t *d = MenuGfx::lineBuffer() + PIC_X;
        if (s.active)
            memcpy(d, src, PIC_W * sizeof(uint16_t));
        else
            for (int x = 0; x < PIC_W; x++)
                d[x] = grey(src[x]);
    }
    if (L->panel)
        return; // over the text
    const C::Size size = s.large ? C::Size::LARGE : C::Size::TALL;
    for (int i = 0; i < s.lines; i++)
        C::part(TEXT_X, top + s.textTop + i * TITLE_PITCH, TEXT_X1, s.title + s.start[i], s.len[i],
                s.active ? MenuGfx::TEXT : MenuGfx::SOFT, size);
    for (int i = 0; i < s.subs; i++)
    {
        const int t = top + s.subTop + i * SUB_PITCH;
        if (s.sub[i])
            C::text(TEXT_X, t, TEXT_X1, s.sub[i], s.subFg[i]);
        else if (s.active)
            C::stars(TEXT_X, t - 1, s.stars);
    }
}

// The panel, beside the pictures: a row's name, and below it its value
#define PANEL_X 146
#define PANEL_X1 316
#define PANEL_ROW 28
static void makePanel(PanelText &p)
{
    p.rows = 0;
    for (int row = 0; row < ROWS; row++)
        if (rowOn(row))
        {
            rowValue(row, p.value[p.rows], sizeof(p.value[0]));
            p.row[p.rows++] = row;
        }
    const int h = p.rows * PANEL_ROW + 10;
    p.y0 = WIN_Y + (WIN_H - h) / 2;
    p.y1 = p.y0 + h;
}

static void panelRow(const PanelText &p, int y)
{
    static const char *const names[] = {"Show", "Genre", "Sort", "Picture"};
    if (y < p.y0 || y >= p.y1)
        return;
    C::fill(PANEL_X, p.y0, PANEL_X1, p.y1 - p.y0, MenuGfx::ACCENT);
    C::fill(PANEL_X + 1, p.y0 + 3, PANEL_X1 - 1, p.y1 - p.y0 - 4, MenuGfx::PANEL);
    const int r = y - p.y0 - 5;
    if (r < 0 || r >= p.rows * PANEL_ROW)
        return;
    const int i = r / PANEL_ROW, top = p.y0 + 5 + i * PANEL_ROW;
    const bool on = p.row[i] == L->row;
    const Ink c = on ? MenuGfx::ON_ACCENT : MenuGfx::TEXT;
    if (on)
        C::box(PANEL_X + 4, top + 11, PANEL_X1 - 4, 14, 2, MenuGfx::ACCENT);
    C::text(PANEL_X + 8, top + 1, PANEL_X1 - 8, names[p.row[i]], MenuGfx::SOFT);
    C::text(PANEL_X + (on ? 20 : 8), top + 14, PANEL_X1 - 20, p.value[i], c);
    if (on)
    {
        C::text(PANEL_X + 8, top + 14, PANEL_X1 - 8, "<", c);
        C::textRight(PANEL_X + 8, top + 14, PANEL_X1 - 8, ">", c);
    }
}

// The info screen, all of it: the title (up to two lines), the picture with
// the lines beside it and its kind below it, the description
static void infoRender()
{
    static const char *const kinds[] = {"Title screen", "In-game", "Box art"};
    const int g = L->infoGame;
    // all three asked for: the one shown first, then what LEFT/RIGHT gives
    const uint16_t *pic = picture(g, L->infoKind);
    int own = 0;
    for (int k = 0; k < NGL_PICS; k++)
    {
        if (k != L->infoKind)
            picture(g, k);
        own += L->game[g].pic[k] > 0 && hasKind(g, k);
    }
    char caption[24] = "";
    if (L->noPack)
        snprintf(caption, sizeof(caption), "Scan for pictures");
    if (pic && pic != ng_placeholder)
        snprintf(caption, sizeof(caption), own > 1 ? "< %s >" : "%s", kinds[L->infoKind]);

    const char *title = L->port->title(g);
    uint16_t start[2];
    uint8_t len[2];
    bool large;
    // twice as wide only when that is one line: a second one costs two lines of the description
    int tl = titleLines(title, INFO_X1 - INFO_X, 1, start, len, &large);
    if (!large)
        tl = MenuGfx::wrapText(title, INFO_X1 - INFO_X, start, len, 2);
    const int bandH = 4 + TITLE_PITCH * tl;
    const int picY = bandH + 5, capY = picY + PIC_H + 4, textY = capY + 13;
    L->infoShown = (FOOT_Y - textY) / INFO_PITCH;
    const int last = L->infoLines > L->infoShown ? L->infoLines - L->infoShown : 0;
    if (L->infoTop > last)
        L->infoTop = last;
    const int rating = L->game[g].rating;

    for (int y = 0; y < FOOT_Y; y++)
    {
        C::line(y, MenuGfx::BG);
        C::fill(0, 0, SCR_W, bandH, MenuGfx::BAND);
        C::fill(0, bandH, SCR_W, 1, MenuGfx::ACCENT);
        for (int i = 0; i < tl; i++)
            centred(INFO_X, 3 + i * TITLE_PITCH, INFO_X1, title + start[i], len[i], MenuGfx::BAND_TEXT,
                    large ? C::Size::LARGE : C::Size::TALL);
        const int py = y - picY;
        if (L->noPack)
            codeAt(picY);
        if (pic)
            C::box(PIC_X - 2, picY - 2, PIC_X + PIC_W + 2, PIC_H + 4, 1, MenuGfx::LINE);
        if (pic && py >= 0 && py < PIC_H)
            memcpy(MenuGfx::lineBuffer() + PIC_X, pic + 2 + py * PIC_W, PIC_W * sizeof(uint16_t));
        for (int i = 0; i < L->sides; i++)
            C::text(TEXT_X, picY + 2 + i * INFO_SIDE_PITCH, TEXT_X1, L->side[i], L->sideFg[i]);
        if (rating != 255)
            C::stars(TEXT_X, picY + 2 + L->sides * INFO_SIDE_PITCH, (rating + 5) / 10);
        C::textCentre(PIC_X, capY, PIC_X + PIC_W, caption, MenuGfx::SOFT);
        const int r = y - textY, l = L->infoTop + r / INFO_PITCH;
        if (r >= 0 && r / INFO_PITCH < L->infoShown && l < L->infoLines)
            C::part(INFO_X, textY + r / INFO_PITCH * INFO_PITCH, INFO_X1, L->text + L->lineStart[l], L->lineLen[l],
                    MenuGfx::TEXT);
        C::scrollBar(312, textY, L->infoShown * INFO_PITCH - 2, L->infoTop, L->infoShown, L->infoLines);
        C::show();
    }
    char keys[40];
    snprintf(keys, sizeof(keys), "%s Play  %s Back%s", L->nameA, L->nameB, last ? "  UP/DOWN Scroll" : "");
    footer(keys);
}

// The window without the pictures: a game a row, the title and at the right its version
static void rowsRender()
{
    constexpr int X0 = 3, X1 = SCR_W - 3, TITLE_X = X0 + 6, SUB_X1 = X1 - 6, GAP = 10;
    int shown = -1, titleX1 = SUB_X1;
    const char *title = nullptr, *sub = nullptr;
    L->nwant = 0;
    if (L->panel)
        makePanel(L->panelText);
    for (int wy = 0; wy < WIN_H; wy++)
    {
        const int y = WIN_Y + wy;
        int r = 0;
        const int k = slotAt(wy, &r);
        C::line(y, MenuGfx::BG);
        if (k >= 0)
        {
            if (k != shown)
            {
                shown = k;
                const int g = L->list[k];
                title = L->port->title(g);
                sub = L->port->version(g);
                if (!sub && L->port->cd(g))
                    sub = "CD";
                // the title is the more important one: what is left is for the version
                titleX1 = SUB_X1;
                if (sub)
                {
                    const int end = TITLE_X + MenuGfx::textWidth(title) + GAP, room = SUB_X1 - 60;
                    titleX1 = end < room ? end : room;
                }
            }
            const int top = y - r;
            const bool on = k == L->sel;
            if (on)
                C::box(X0, top, L->panel ? PANEL_X1 : X1, ROW_H, 2, MenuGfx::ACCENT); // not past the panel
            else if (r == 0 && k == 0 && !still())
                C::fill(X0, top, X1, 1, MenuGfx::LINE); // where the list begins again
            C::text(TITLE_X, top + 2, titleX1, title, on ? MenuGfx::ON_ACCENT : MenuGfx::TEXT);
            if (sub)
                C::textRight(titleX1, top + 2, SUB_X1, sub, on ? MenuGfx::ON_ACCENT : MenuGfx::SOFT);
        }
        if (L->panel)
            panelRow(L->panelText, y);
        C::show(L->circle);
    }
}

static void carouselRender(uint8_t dirty)
{
    if (dirty & DIRTY_HEADER)
        header();
    if ((dirty & DIRTY_WINDOW) && compact())
        rowsRender();
    else if (dirty & DIRTY_WINDOW)
    {
        L->nwant = 0; // only what is in sight now
        picture(L->list[L->sel], L->choice->picture); // the selected one first
        const int nspans = spansOf(L->spans);
        if (L->panel)
            makePanel(L->panelText);
        int y = WIN_Y;
        for (const Span *s = L->spans; s < L->spans + nspans; s++)
            for (int i = 0; i < s->rows; i++, y++)
            {
                C::line(y, MenuGfx::BG);
                slotRow(*s, s->r0 + i, y);
                if (L->panel)
                    panelRow(L->panelText, y);
                C::show(L->circle);
            }
    }
    if (dirty & DIRTY_FOOTER)
    {
        char keys[56];
        if (L->panel)
            snprintf(keys, sizeof(keys), "UP/DOWN and LEFT/RIGHT Choose  %s Close", L->nameB);
        else
            snprintf(keys, sizeof(keys), "%s Play  %s Filter  START Info  %s Settings", L->nameA, L->nameB, L->nameSelect);
        footer(keys);
    }
}

void ngListRender()
{
    if (!L || !L->n)
        return;
    // Another controller: its names in the footer
    char a[2], b[2];
    const char *select;
    L->port->names(a, b, &select);
    if (a[0] != L->nameA[0] || b[0] != L->nameB[0] || select != L->nameSelect)
    {
        memcpy(L->nameA, a, sizeof(a));
        memcpy(L->nameB, b, sizeof(b));
        L->nameSelect = select;
        L->dirty |= DIRTY_FOOTER;
    }
    if (!L->dirty && !L->reveal)
        return;
    // An SPI LCD (FRENS_LCD) still sending the last frame: drawn next time, not torn while it
    // scrolls. Elsewhere always true.
    if (!display_frame_begin())
        return;
    if (L->reveal)
    {
        constexpr uint32_t TIME_US = 667000;
        const uint32_t now = time_us_32();
        if (L->reveal == 1)
            L->revealAt = now;
        L->reveal = 2;
        const uint32_t t = (now - L->revealAt) / 1000;
        L->circle = 1 + (int)(t * t * (MenuGfx::CIRCLE_ALL - 1) / ((TIME_US / 1000) * (TIME_US / 1000)));
        if (L->circle >= MenuGfx::CIRCLE_ALL || L->info || L->panel)
            L->circle = L->reveal = 0;
        L->dirty = DIRTY_ALL;
    }
    const uint8_t dirty = L->dirty;
    L->dirty = 0;
    if (L->info)
        infoRender();
    else
        carouselRender(dirty);
    L->circle = 0;
    display_frame_end();
}

#ifdef NGLIST_HOST
const char *ngListHeader() // listsim's check
{
    return L->header;
}
bool ngListOpened() // the panel or the info screen
{
    return L->panel || L->info;
}
int ngListInfoRows() // lines of the description on the info screen
{
    return L->info ? L->infoShown : 0;
}
int ngListSelected()
{
    return L->sel;
}
int ngListGame(int k) // the k-th of the games shown, -1: no more
{
    return k < L->n ? L->list[k] : -1;
}
#endif
