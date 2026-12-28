/*
 * listsim.cpp - the list of games (nglist.cpp: the carousel, the panel and
 * the info screen) on the PC, drawn to picture files.
 *
 *   listsim CARD OUT GAMES KEYS
 *
 * CARD is a folder that holds metadata/ (NeoGeoMetadata.zip unpacked). GAMES
 * is a list with | between: a MAME set, "cd:<cue sheet's name>", "all" (every
 * set of the table) or "discs" (every disc of info.tsv). KEYS are pressed one
 * after the other:
 *   u d l r   the directions       a  A        b  B       s  SELECT       t  START
 *   U D L R   held for 2.5 s       .  a frame  -  60 frames
 *   =NAME;    OUT/NAME.ppm written  @N;  game N selected (the list opened again)
 *   >TEXT;    the header has to begin with TEXT
 *   m         the settings menu left with each button still held: nothing may happen
 *   i         the info screen of every game: a description of 8 lines, 6 when the title takes two
 *   p         another controller connected (NES, DualShock, Xbox, Genesis Mini 2, NES)
 *   n         "Pictures in list" turned on or off, as in the settings menu (LIST_NAMES=1: off from the start)
 *   ?         the games shown, printed in their order
 */
#include "../nglist.h"
#include "nglist_host.h"
#include "metadata_code.h"
#include "neogeo/ng_games.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <string.h>
#include <strings.h>
#include <vector>

const char *listRoot;
int listOpen, listOpens, listMissed;
const char *ngListHeader(); // nglist.cpp, NGLIST_HOST
bool ngListOpened();
int ngListInfoRows();
int ngListSelected();
int ngListGame(int k);

struct Game
{
    std::string title, folder;
    int id;
    bool cd;
};
static std::vector<Game> games;
static uint16_t screen[240][320];
static size_t blockSize;

static const char *title(int g) { return games[g].title.c_str(); }
static bool isCd(int g) { return games[g].cd; }
static const char *name(int g, int k, char *buf, size_t n)
{
    const Game &x = games[g];
    if (k == 0)
    {
        snprintf(buf, n, "%s", x.folder.c_str());
        return buf;
    }
    if (x.cd || x.id < 0)
        return nullptr;
    if (k == 1)
        return ng_games[x.id].name;
    return ng_games[x.id].parent >= 0 ? ng_games[ng_games[x.id].parent].name : nullptr;
}
static int by(int g, const char **maker)
{
    if (games[g].id < 0)
        return 0;
    *maker = ng_games[games[g].id].maker;
    return ng_games[games[g].id].year;
}
static const char *version(int g)
{
    return games[g].id >= 0 && ng_games[games[g].id].parent >= 0 ? games[g].folder.c_str() : nullptr;
}
static uint16_t *line(int y)
{
    if (y < 0 || y >= 240)
        abort();
    return screen[y];
}
static void *take(uint32_t n)
{
    blockSize = n;
    return malloc(n);
}
static int theme() { return getenv("LIST_THEME") ? atoi(getenv("LIST_THEME")) : 0; }
static int pad; // the controller: a NES or SNES one, a DualShock, an Xbox one, a Genesis Mini 2
static void names(char *a, char *b, const char **select)
{
    static const char *const face[] = {"AB", "OX", "BA", "BA"};
    *a = face[pad][0], *b = face[pad][1];
    a[1] = b[1] = 0;
    *select = pad == 3 ? "MODE" : "SELECT";
}
static bool onlyNames;
static bool namesOnly() { return onlyNames; }
static const NgListPort port = {title, isCd, name, by, version, line, theme, namesOnly, names, &metadataCode, take, free};
namespace Frens // for menu_gfx.cpp
{
    void *f_malloc(size_t n) { return malloc(n); }
    void f_free(void *p) { free(p); }
}

static void dump(const std::string &path)
{
    FILE *f = fopen(path.c_str(), "wb");
    if (!f)
        return perror(path.c_str());
    fprintf(f, "P6\n320 240\n255\n");
    for (auto &row : screen)
        for (uint16_t c : row)
        {
            const uint8_t p[3] = {(uint8_t)(((c >> 10) & 31) * 255 / 31), (uint8_t)(((c >> 5) & 31) * 255 / 31),
                                  (uint8_t)((c & 31) * 255 / 31)};
            fwrite(p, 1, 3, f);
        }
    fclose(f);
}

static void addCart(int id)
{
    const char *t = ng_games[id].title, *alt = strstr(t, " / ");
    games.push_back({std::string(t, alt ? alt - t : strlen(t)), ng_games[id].name, id, false});
}

int main(int argc, char **argv)
{
    if (argc < 5)
    {
        fprintf(stderr, "listsim CARD OUT GAMES KEYS\n");
        return 2;
    }
    listRoot = argv[1];
    for (char *w = strtok(argv[3], "|"); w; w = strtok(nullptr, "|"))
    {
        if (!strcmp(w, "all"))
            for (int i = 0; i < NG_GAME_COUNT && games.size() < NGL_MAX_GAMES; i++)
                addCart(i);
        else if (!strcmp(w, "discs"))
        {
            FILE *f = fopen((std::string(listRoot) + "/metadata/neogeocd/info.tsv").c_str(), "r");
            char l[8192];
            while (f && fgets(l, sizeof(l), f) && games.size() < NGL_MAX_GAMES)
                if (l[0] != '#')
                {
                    const std::string s(l, strcspn(l, "\t"));
                    games.push_back({s.substr(0, 60), s, -1, true});
                }
            if (f)
                fclose(f);
        }
        else if (!strncmp(w, "cd:", 3))
            games.push_back({std::string(w + 3).substr(0, 60), w + 3, -1, true});
        else
        {
            int id = -1;
            for (int i = 0; i < NG_GAME_COUNT; i++)
                if (!strcmp(ng_games[i].name, w))
                    id = i;
            if (id >= 0)
                addCart(id);
            else
                games.push_back({w, w, -1, false});
        }
    }
    std::stable_sort(games.begin(), games.end(),
                     [](const Game &a, const Game &b) { return strcasecmp(a.title.c_str(), b.title.c_str()) < 0; });
    NgListChoice choice = {};
    onlyNames = getenv("LIST_NAMES") != nullptr;
    if (getenv("LIST_GENRE"))
        snprintf(choice.genre, sizeof(choice.genre), "%s", getenv("LIST_GENRE"));
    if (getenv("LIST_SORT"))
        choice.sort = (uint8_t)atoi(getenv("LIST_SORT"));
    int bad = 0, frames = 0;
    double worst = 0;
    if (!ngListOpen(port, (int)games.size(), 0, &choice))
        return 1;
    if (getenv("LIST_REVEAL")) // as after the splash screen
        ngListReveal();
    printf("block %zu bytes\n", blockSize);
    auto frame = [&](uint32_t b) {
        hostUs += 16667;
        bool changed;
        const auto t0 = std::chrono::steady_clock::now();
        ngListRender();
        worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        const int g = ngListFrame(b, &changed);
        frames++;
        if (changed)
            printf("choices: show %d, genre \"%s\", sort %d, picture %d\n", choice.show, choice.genre, choice.sort,
                   choice.picture);
        if (g >= 0)
            printf("start %s (%s)\n", games[g].title.c_str(), games[g].folder.c_str());
        if (g == NGL_SETTINGS)
            printf("settings\n");
        return g;
    };
    for (const char *k = argv[4]; *k; k++)
    {
        static const char keys[] = "udlrabst";
        const char *at = strchr(keys, tolower(*k));
        std::string arg;
        if (strchr("=@>", *k))
        {
            const char c = *k++;
            arg = std::string(k, strcspn(k, ";"));
            k += arg.size();
            if (c == '=')
                dump(std::string(argv[2]) + "/" + arg + ".ppm");
            else if (c == '@')
            {
                ngListClose();
                if (listOpen)
                    printf("FAIL: %d files left open\n", listOpen), bad++;
                ngListOpen(port, (int)games.size(), atoi(arg.c_str()), &choice);
                frame(0);
            }
            else if (strncmp(ngListHeader(), arg.c_str(), arg.size()))
                printf("FAIL: the header is \"%s\", not \"%s\"\n", ngListHeader(), arg.c_str()), bad++;
        }
        else if (*k == 'm')
            for (uint32_t b = NGL_UP; b <= NGL_START; b <<= 1)
            {
                const std::string was = ngListHeader();
                const int sel = ngListSelected();
                const bool open = ngListOpened();
                ngListRedraw();
                for (int i = 0; i < 40; i++)
                    if (frame(b) != -1 || ngListSelected() != sel || ngListHeader() != was || ngListOpened() != open)
                    {
                        printf("FAIL: button %02x held when the settings menu was left was taken\n", (unsigned)b), bad++;
                        break;
                    }
                frame(0);
            }
        else if (*k == 'i')
        {
            int two = 0;
            for (int g = 0; g < (int)games.size(); g++)
            {
                ngListClose();
                ngListOpen(port, (int)games.size(), g, &choice);
                frame(0);
                frame(NGL_START);
                frame(0);
                frame(0);
                const bool one = MenuGfx::textWidth(games[g].title.c_str()) <= 302;
                two += !one;
                if (ngListInfoRows() < (one ? 8 : 6))
                    printf("FAIL: %d lines for \"%s\"\n", ngListInfoRows(), games[g].title.c_str()), bad++;
            }
            printf("%d info screens, %d with a title of two lines\n", (int)games.size(), two);
        }
        else if (*k == 'p')
        {
            pad = (pad + 1) % 4;
            frame(0);
        }
        else if (*k == 'n')
        {
            onlyNames = !onlyNames;
            ngListRedraw();
            frame(0);
        }
        else if (*k == '?')
            for (int i = 0; ngListGame(i) >= 0; i++)
                printf("%d\t%s\n", i, games[ngListGame(i)].folder.c_str());
        else if (at)
        {
            const uint32_t b = 1u << (at - keys);
            const int n = isupper(*k) ? 150 : 2;
            for (int i = 0; i < n; i++)
                frame(b);
            frame(0);
        }
        else
            for (int i = *k == '-' ? 60 : 1; i > 0; i--)
                frame(0);
    }
    ngListClose();
    if (listOpen)
        printf("FAIL: %d files left open\n", listOpen), bad++;
    printf("%d frames, %d files opened, %d not there; slowest drawing %.2f ms here; %d fails\n", frames, listOpens,
           listMissed, worst, bad);
    return bad != 0;
}
