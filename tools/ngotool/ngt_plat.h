/*
 * What ngoTool's converter needs from the operating system. All paths are
 * UTF-8, with '/' or (on Windows) '\' between their parts. ngt_posix.c
 * implements this for Linux and macOS (ng_host and the host test build),
 * win/ngt_win32.c for ngoTool.exe.
 */
#ifndef NGT_PLAT_H
#define NGT_PLAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
#define NGT_SEP '\\'
#else
#define NGT_SEP '/'
#endif

typedef struct
{
    uint64_t size;
    uint32_t stamp; /* its time as FAT keeps it: date << 16 | time, local time */
    int dir;
} ngt_stat_t;

/* 0 and what path is; -1: nothing there */
int ngt_stat(const char *path, ngt_stat_t *st);
FILE *ngt_fopen(const char *path, const char *mode);
/* 0: at ofs */
int ngt_seek(FILE *f, uint64_t ofs);
/* The names in folder dir (files and folders, not . and ..), as a
 * NULL-terminated array that ngt_free_list() frees; NULL: no such folder. */
char **ngt_list(const char *dir);
void ngt_free_list(char **list);
/* 0: path and the folders up to it are there */
int ngt_mkdirs(const char *path);
int ngt_remove(const char *path);
/* 0: the folder at path, which was empty, is gone */
int ngt_rmdir(const char *path);
/* 0: a new, empty folder in the system's folder for temporary files, its path in out */
int ngt_temp_dir(char *out, size_t n);
/* 0: from over to (which may be there already) */
int ngt_rename(const char *from, const char *to);
/* The clusters of an open file taken for size bytes now, in one piece when
 * the disk has one (an SD card's FAT gives a file written bit by bit the
 * next free clusters anyway). 0: done, or nothing to do on this system. */
int ngt_reserve(FILE *f, uint64_t size);
/* The pieces a file lies in on its disk, -1: not known */
int ngt_extents(const char *path);
/* The bytes free on path's disk, UINT64_MAX: not known */
uint64_t ngt_free_space(const char *path);
/* The bytes of a cluster of path's disk, which a file takes whole (an SD card: up to 32 KB, or more) */
uint32_t ngt_cluster(const char *path);
/* seconds, from any start */
double ngt_now(void);
/* GET of an http or https URL, following redirects: the body to sink in
 * pieces (total: its length, -1 when not known; sink returns non-zero to
 * stop). 0: whole; -1: not (err; *status the HTTP status of an answer that
 * is not 2xx, else 0). The host build has no HTTP: ngoTool.exe has it, and
 * the Python version its own. */
typedef int (*ngt_sink)(void *ctx, const void *data, size_t len, int64_t total);
int ngt_http_get(const char *url, ngt_sink sink, void *ctx, int *status, int timeout_s, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif

#endif
