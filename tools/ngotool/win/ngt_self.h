/*
 * ngoTool.exe's update of itself, as pico-bootLoader's updateAll does it: the
 * newest release is looked up when the window opens, and when it is newer the
 * window asks whether to update (ngt_gui.c). The new version is downloaded
 * beside this one, takes its name and is started; this one is ngoTool.exe.old
 * until the next start removes it.
 */
#ifndef NGT_SELF_H
#define NGT_SELF_H

#include "ngt_pictures.h"

#define NGT_PROGRAM_ASSET "ngoTool.exe"
#define NGT_RELEASES_PAGE "https://github.com/PicoPlus-devel/pico-neogeo/releases/latest"

/* Whether a release holds a newer ngoTool.exe. 1: it does (rel); 0: it does
 * not, or this is no release's program ("dev", not looked up); -1: not known
 * (err). */
int ngt_self_check(ngt_release_t *rel, char *err, size_t errlen);

/* Whether the new version can be written beside this program */
int ngt_self_writable(void);

/* Downloads rel's program, puts it in place of this one and starts it.
 * progress as ngt_fetch()'s; starting() is called when the download is done,
 * from where it is not stopped any more. 0: the new version runs, and this
 * one is to end; 1: stopped; -1: not (err), this program as it was. */
int ngt_self_install(const ngt_release_t *rel, int (*progress)(void *, uint64_t, uint64_t), void *ctx,
                     void (*starting)(void *), char *err, size_t errlen);

/* Removes the program an update replaced, in the background: it may still be
 * ending */
void ngt_self_clean(void);

#endif
