/*
 * nglist.h - picoNeoGeo's list of games: the carousel, its panel of choices
 * and the info screen.
 *
 * The carousel is pico_shared's (carousel.h), a copy of its own since it
 * shows more: a picture of each game (128x96: its title screen, a picture of
 * it being played or its box art), beside it its title, year and maker,
 * genres and rating. The buttons are those of pico_shared's rom browser: A
 * plays, START opens the selected game's info screen, with its description,
 * and SELECT the settings menu. B, the browser's way to the folder above,
 * opens a panel over the text: which games are shown (all, the cartridges,
 * the discs), of which genre, in which order, and which picture.
 *
 * The pictures and the texts are the card's, as NeoGeoMetadata.zip and
 * ngoTool put them there (the disc's under /metadata/neogeocd):
 *   /metadata/neogeo/info.tsv                       a line a game
 *   /metadata/neogeo/images/<kind>/<c>/<name>.555   128, ingame or boxart
 *
 * It is drawn with pico_shared's graphical menu (menu_gfx.h), in the theme of
 * the settings. With "Pictures in list" off in the settings menu the list is
 * rows of text, 17 on the screen; the info screen keeps its pictures.
 *
 * All it needs while it is shown is in one block of PSRAM: ngListOpen() takes
 * it, ngListClose() gives it back before a game takes PSRAM. In SRAM it keeps
 * a pointer.
 */
#ifndef NGLIST_H
#define NGLIST_H

#include "menu_gfx.h"
#include <stddef.h>
#include <stdint.h>

#define NGL_MAX_GAMES 512 // the games ngListOpen() takes, at most

// ngListFrame()'s buttons
#define NGL_UP 0x01
#define NGL_DOWN 0x02
#define NGL_LEFT 0x04
#define NGL_RIGHT 0x08
#define NGL_A 0x10
#define NGL_B 0x20
#define NGL_SELECT 0x40 // SELECT pressed and let go alone
#define NGL_START 0x80

#define NGL_SETTINGS (-2) // ngListFrame(): the settings menu is asked for

// The choices of the panel, kept in NEOGEO.CFG
enum
{
    NGL_SHOW_ALL,
    NGL_SHOW_CARTRIDGES,
    NGL_SHOW_DISCS,
    NGL_SHOWS
};
enum
{
    NGL_PIC_TITLE,
    NGL_PIC_INGAME,
    NGL_PIC_BOXART,
    NGL_PICS
};
enum
{
    NGL_SORT_TITLE,
    NGL_SORT_RATING, // the highest first, those without one last
    NGL_SORTS
};
#define NGL_GENRE_LEN 24
struct NgListChoice
{
    uint8_t show;              // NGL_SHOW_*
    uint8_t picture;           // NGL_PIC_*
    char genre[NGL_GENRE_LEN]; // "": all
    uint8_t sort;              // NGL_SORT_*
};

// What the list needs from the program: a const table in flash. Games are
// 0 .. games-1, by title.
struct NgListPort
{
    const char *(*title)(int g);
    bool (*cd)(int g); // a disc
    // The names its pictures and its line in info.tsv may have, k 0-2: its
    // folder or cue sheet, its MAME set, its parent set; nullptr: none
    const char *(*name)(int g, int k, char *buf, size_t n);
    // Its year (0: not known) and maker (nullptr); a disc's come from info.tsv
    int (*by)(int g, const char **maker);
    const char *(*version)(int g); // which version of a title it is, or nullptr
    uint16_t *(*line)(int y);      // row y of the 320x240 screen, RGB555
    int (*theme)(void);            // the menu's colors (MenuGfx::themes)
    bool (*namesOnly)(void);       // rows of text, without the pictures
    // The connected controller's names for A and B, a letter each, and for
    // SELECT: asked for every frame
    void (*names)(char *a, char *b, const char **select);
    const MenuGfx::Code *code;     // where the metadata pack is, shown without one
    void *(*alloc)(uint32_t size); // PSRAM; nullptr: none left
    void (*free)(void *p);
};

// Shows the list, game `sel` selected (another one when the choices leave it
// out). Reads info.tsv. Buttons held now do not count until released. false:
// no PSRAM for it.
bool ngListOpen(const NgListPort &port, int games, int sel, NgListChoice *choice);

// Gives the PSRAM back; nothing when it is not open.
void ngListClose();

// A frame of input, and of reading pictures. Returns the game to start,
// NGL_SETTINGS, or -1. *changed: the choices are to be kept.
int ngListFrame(uint32_t buttons, bool *changed);

// Draws what changed since the last call, top to bottom: right after the
// frame's pace, so that it stays ahead of the scan-out.
void ngListRender();

// The next ngListRender() draws the whole screen (after the settings menu,
// where namesOnly() may have changed).
void ngListRedraw();

// The splash screen is still shown: the list appears in a growing circle.
void ngListReveal();

#endif
