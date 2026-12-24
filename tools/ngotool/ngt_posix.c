/*
 * ngt_plat.h for Linux and macOS: ng_host and ngoTool's host test build.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#define _FILE_OFFSET_BITS 64
#include "ngt_plat.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

/* the FAT date and time (local) of a file, as FatFs gives them */
static uint32_t fat_stamp(time_t t)
{
    struct tm tm;
    localtime_r(&t, &tm);
    if (tm.tm_year < 80)
        return (1u << 5 | 1u) << 16; /* FAT's first day */
    return ((uint32_t)((tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday) << 16) |
           (uint32_t)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2);
}

int ngt_stat(const char *path, ngt_stat_t *st)
{
    struct stat s;
    if (stat(path, &s) != 0)
        return -1;
    st->size = S_ISREG(s.st_mode) ? (uint64_t)s.st_size : 0;
    st->stamp = fat_stamp(s.st_mtime);
    st->dir = S_ISDIR(s.st_mode);
    return 0;
}

FILE *ngt_fopen(const char *path, const char *mode)
{
    return fopen(path, mode);
}

int ngt_seek(FILE *f, uint64_t ofs)
{
    return fseeko(f, (off_t)ofs, SEEK_SET);
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char **ngt_list(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return NULL;
    size_t n = 0, cap = 64;
    char **list = (char **)malloc(cap * sizeof(char *));
    struct dirent *e;
    while (list && (e = readdir(d)))
    {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        if (n + 1 == cap)
        {
            char **more = (char **)realloc(list, (cap *= 2) * sizeof(char *));
            if (!more)
            {
                list[n] = NULL;
                ngt_free_list(list);
                list = NULL;
                break;
            }
            list = more;
        }
        list[n++] = strdup(e->d_name);
    }
    closedir(d);
    if (!list)
        return NULL;
    list[n] = NULL;
    qsort(list, n, sizeof(char *), by_name); /* the same order every time */
    return list;
}

void ngt_free_list(char **list)
{
    for (char **p = list; p && *p; p++)
        free(*p);
    free(list);
}

int ngt_mkdirs(const char *path)
{
    char p[4096];
    snprintf(p, sizeof(p), "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/')
        {
            *s = 0;
            if (mkdir(p, 0755) != 0 && errno != EEXIST)
                return -1;
            *s = '/';
        }
    struct stat st;
    return mkdir(p, 0755) == 0 || (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) ? 0 : -1;
}

int ngt_remove(const char *path)
{
    return remove(path);
}

int ngt_rmdir(const char *path)
{
    return rmdir(path);
}

int ngt_temp_dir(char *out, size_t n)
{
    const char *t = getenv("TMPDIR");
    const int l = snprintf(out, n, "%s/ngotool-XXXXXX", t && *t ? t : "/tmp");
    return l > 0 && (size_t)l < n && mkdtemp(out) ? 0 : -1;
}

int ngt_rename(const char *from, const char *to)
{
    return rename(from, to);
}

int ngt_reserve(FILE *f, uint64_t size)
{
    (void)f, (void)size;
    return 0; /* written in order: a FAT card's driver gives the next free clusters */
}

int ngt_extents(const char *path)
{
    (void)path;
    return -1;
}

uint64_t ngt_free_space(const char *path)
{
    struct statvfs s;
    return statvfs(path, &s) == 0 ? (uint64_t)s.f_bavail * s.f_frsize : UINT64_MAX;
}

uint32_t ngt_cluster(const char *path)
{
    struct statvfs s;
    return statvfs(path, &s) == 0 && s.f_frsize ? (uint32_t)s.f_frsize : 32768;
}

double ngt_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

int ngt_http_get(const char *url, ngt_sink sink, void *ctx, int *status, int timeout_s, char *err, size_t errlen)
{
    (void)url, (void)sink, (void)ctx, (void)timeout_s;
    *status = 0;
    snprintf(err, errlen, "%s", "this build does not download: give the zip with --zip");
    return -1;
}
