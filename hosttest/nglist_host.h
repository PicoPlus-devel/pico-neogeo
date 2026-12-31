/*
 * nglist_host.h - what nglist.cpp needs from the board, for listsim: FatFs's
 * calls on a folder of the PC (listRoot, the card), and no display to wait
 * for. Every open is counted.
 */
#ifndef NGLIST_HOST_H
#define NGLIST_HOST_H

#include <stdint.h>
#include <stdio.h>
#include <sys/stat.h>

#define HSTX 1 // RGB555

#define FF_MAX_LFN 255
#define FA_READ 1
#define AM_DIR 0x10
typedef unsigned int UINT;
typedef enum { FR_OK, FR_NO_FILE } FRESULT;
struct FIL
{
    FILE *f;
    char pad[592]; // about FatFs's
};
struct FILINFO
{
    uint8_t fattrib;
};

extern const char *listRoot;
extern int listOpen, listOpens, listMissed; // files open now, opened, and not there

static inline FRESULT f_open(FIL *fil, const char *path, int)
{
    char p[1024];
    snprintf(p, sizeof(p), "%s%s", listRoot, path);
    fil->f = fopen(p, "rb");
    if (fil->f)
        listOpen++, listOpens++;
    else
        listMissed++;
    return fil->f ? FR_OK : FR_NO_FILE;
}
static inline FRESULT f_read(FIL *fil, void *buf, UINT n, UINT *br)
{
    *br = (UINT)fread(buf, 1, n, fil->f);
    return FR_OK;
}
static inline FRESULT f_lseek(FIL *fil, uint32_t at)
{
    return fseek(fil->f, (long)at, SEEK_SET) ? FR_NO_FILE : FR_OK;
}
static inline FRESULT f_close(FIL *fil)
{
    fclose(fil->f);
    listOpen--;
    return FR_OK;
}
static inline uint32_t f_size(FIL *fil)
{
    struct stat st;
    return fstat(fileno(fil->f), &st) ? 0 : (uint32_t)st.st_size;
}
static inline FRESULT f_stat(const char *path, FILINFO *fno)
{
    char p[1024];
    struct stat st;
    snprintf(p, sizeof(p), "%s%s", listRoot, path);
    if (stat(p, &st))
        return FR_NO_FILE;
    fno->fattrib = S_ISDIR(st.st_mode) ? AM_DIR : 0;
    return FR_OK;
}

inline uint32_t hostUs = 0; // a frame further each frame (listsim.cpp)
static inline uint32_t time_us_32(void) { return hostUs; }
static inline bool display_frame_begin(void) { return true; }
static inline void display_frame_end(void) {}

#endif
