/*
 * ngoTool's command line, the same in ngoTool.exe and the host test build
 * (and as ngotool.pyz takes it):
 *
 *   ngotool convert SOURCE... (--card ROOT | --out DIR) [--sets A,B] [--list] [--force]
 *   ngotool list SOURCE...
 *
 * A SOURCE is a game (a Darksoft or MAME folder, a .neo file, a zip) or a
 * folder of games. --card writes the copies to ROOT/roms/neogeo/<set>/
 * <set>.NGO, as the board takes them, and leaves out a game whose folder on
 * the card holds its source files; --out writes DIR/<set>/<set>.NGO. A copy
 * that is current is not made again, unless --force.
 */
#ifndef NGT_CLI_H
#define NGT_CLI_H

#ifdef __cplusplus
extern "C" {
#endif

/* out gets each line (no newline). The exit status: 0 when nothing failed. */
int ngt_cli(int argc, char **argv, void (*out)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif

#endif
