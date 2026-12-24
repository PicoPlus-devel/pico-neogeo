/*
 * ngoTool.exe's update of itself. See ngt_self.h.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "ngt_job.h"
#include "ngt_plat.h"
#include "ngt_self.h"
#include "ngt_win32.h"

#define MAX_PROGRAM (64u << 20)
#define PROGRAM_TIMEOUT 60

static int fail(char *err, size_t errlen, const char *why)
{
    snprintf(err, errlen, "%s", why);
    return -1;
}

/* this program's path with suffix behind it, free() it; NULL: too long */
static wchar_t *own_path(const wchar_t *suffix)
{
    wchar_t *p = (wchar_t *)malloc((MAX_PATH + 16) * sizeof(*p));
    const DWORD n = p ? GetModuleFileNameW(NULL, p, MAX_PATH) : 0;
    if (!n || n + wcslen(suffix) >= MAX_PATH)
    {
        free(p);
        return NULL;
    }
    wcscpy(p + n, suffix);
    return p;
}

int ngt_self_check(ngt_release_t *rel, char *err, size_t errlen)
{
    if (!ngt_release_newer("v999999999.0", NGT_VERSION)) /* "dev", or a trial's tag */
        return 0;
    if (ngt_release_latest(NGT_PROGRAM_ASSET, rel, NULL, err, errlen) != 0)
        return -1;
    return ngt_release_newer(rel->tag, NGT_VERSION);
}

int ngt_self_writable(void)
{
    wchar_t *probe = own_path(L".new");
    HANDLE h = probe ? CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, NULL)
                     : INVALID_HANDLE_VALUE;
    free(probe);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    CloseHandle(h);
    return 1;
}

/* What was received is a program and calls itself this version, by the title
 * of its window ("ngoTool <version>", ngt_gui.c). Without this a release that
 * holds another version's file would be offered again at every start. */
static int is_program_of(const uint8_t *data, size_t len, const char *tag)
{
    char title[64];
    const size_t n = (size_t)snprintf(title, sizeof(title), "ngoTool %s", tag) + 1; /* its 0 too */
    if (n > sizeof(title) || len < 2 * n || memcmp(data, "MZ", 2))
        return 0;
    for (size_t i = 0; i + 2 * n <= len; i++)
    {
        size_t k = 0;
        while (k < n && data[i + 2 * k] == (uint8_t)title[k] && !data[i + 2 * k + 1])
            k++;
        if (k == n)
            return 1;
    }
    return 0;
}

/* 0: the program at exe runs; 1: it cannot be started, which can pass while
 * antivirus reads a new file; -1: it ended at once */
static int start(const wchar_t *exe)
{
    wchar_t cmd[MAX_PATH + 4];
    swprintf(cmd, MAX_PATH + 4, L"\"%ls\"", exe);
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    /* no box of Windows' own, which this would wait in, for a file it cannot run */
    DWORD mode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &mode);
    const BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
    SetThreadErrorMode(mode, NULL);
    if (!ok)
        return 1;
    WaitForInputIdle(pi.hProcess, 10000);
    const DWORD gone = WaitForSingleObject(pi.hProcess, 500);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return gone == WAIT_OBJECT_0 ? -1 : 0;
}

/* from to to, tried for a second: antivirus may hold a new file */
static int move(const wchar_t *from, const wchar_t *to, DWORD flags)
{
    for (int i = 0; i < 5; i++)
    {
        if (i)
            Sleep(200);
        if (MoveFileExW(from, to, flags))
            return 0;
    }
    return -1;
}

/* the program at wnew in place of the one that runs, which becomes wold, and started */
static int swap(const wchar_t *exe, const wchar_t *wnew, const wchar_t *wold, char *err, size_t errlen)
{
    /* a running program's file cannot be replaced, but it can be renamed */
    SetFileAttributesW(wold, FILE_ATTRIBUTE_NORMAL);
    if (!DeleteFileW(wold) && GetLastError() != ERROR_FILE_NOT_FOUND)
        return fail(err, errlen, "another ngoTool is still running: close it first");
    if (move(exe, wold, 0) != 0)
        return fail(err, errlen, "this program's file cannot be renamed");
    int started = 1;
    const int placed = move(wnew, exe, 0) == 0;
    for (int i = 0; placed && started > 0 && i < 5; i++)
    {
        if (i)
            Sleep(200);
        started = start(exe);
    }
    if (placed && !started)
        return 0;
    /* back to how it was */
    if (move(wold, exe, MOVEFILE_REPLACE_EXISTING) != 0)
    {
        char *o = ngt_narrow(wold), *e = ngt_narrow(exe);
        snprintf(err, errlen, "the new version did not start, and this version could not be put back: rename %s to %s",
                 o ? o : "", e ? e : "");
        free(o);
        free(e);
        return -1;
    }
    return fail(err, errlen, placed ? "the new version did not start, so this version was put back"
                                    : "the new version cannot take this program's place");
}

int ngt_self_install(const ngt_release_t *rel, int (*progress)(void *, uint64_t, uint64_t), void *ctx,
                     void (*starting)(void *), char *err, size_t errlen)
{
    /* two copies must not do this at the same time */
    HANDLE lock = CreateMutexW(NULL, FALSE, L"ngoTool.selfupdate");
    const DWORD got = lock ? WaitForSingleObject(lock, 0) : WAIT_FAILED;
    if (got != WAIT_OBJECT_0 && got != WAIT_ABANDONED)
    {
        if (lock)
            CloseHandle(lock);
        return fail(err, errlen, "another ngoTool is updating itself");
    }
    wchar_t *exe = own_path(L""), *wnew = own_path(L".new"), *wold = own_path(L".old");
    char *new_u = wnew ? ngt_narrow(wnew) : NULL;
    uint8_t *data = NULL;
    size_t len = 0;
    int status, r = -1;
    if (!exe || !wnew || !wold || !new_u)
        fail(err, errlen, "the path of this program is too long");
    else if (ngt_fetch(rel->url, MAX_PROGRAM, PROGRAM_TIMEOUT, progress, ctx, &data, &len, &status, err, errlen) != 0)
        r = progress && progress(ctx, 0, 0) ? 1 : -1;
    else if (progress && progress(ctx, len, len))
        r = 1;
    else if (len != rel->size)
        fail(err, errlen, "the file received is not whole");
    else if (!is_program_of(data, len, rel->tag))
        snprintf(err, errlen, "the file received is not ngoTool %s", rel->tag);
    else
    {
        starting(ctx);
        if (ngt_write_whole(new_u, data, len) != 0)
            fail(err, errlen, "the new version cannot be written beside this program");
        else
            r = swap(exe, wnew, wold, err, errlen);
        if (r != 0)
            DeleteFileW(wnew);
    }
    free(data);
    free(new_u);
    free(wold);
    free(wnew);
    free(exe);
    ReleaseMutex(lock);
    CloseHandle(lock);
    return r;
}

static unsigned __stdcall clean_worker(void *arg)
{
    wchar_t *old = (wchar_t *)arg;
    for (int i = 0; i < 50; i++)
    {
        if (i)
            Sleep(200);
        SetFileAttributesW(old, FILE_ATTRIBUTE_NORMAL);
        if (DeleteFileW(old) || GetLastError() == ERROR_FILE_NOT_FOUND)
            break;
    }
    free(old);
    return 0;
}

void ngt_self_clean(void)
{
    wchar_t *old = own_path(L".old");
    HANDLE t = old && GetFileAttributesW(old) != INVALID_FILE_ATTRIBUTES
                   ? (HANDLE)_beginthreadex(NULL, 0, clean_worker, old, 0, NULL)
                   : NULL;
    if (t)
        CloseHandle(t);
    else
        free(old);
}
