/*
 * ngt_plat.h on Windows, for ngoTool.exe. The converter works in UTF-8;
 * every call converts to UTF-16 and uses the wide API, so that any path
 * works.
 */
#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <winioctl.h>

#include "ngt_plat.h"
#include "ngt_win32.h"

#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#define USER_AGENT L"ngoTool (pico-neogeo)"

wchar_t *ngt_widen(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = (wchar_t *)malloc((size_t)(n > 0 ? n : 1) * sizeof(*w));
    if (!w)
        abort();
    if (n <= 0 || !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n))
        w[0] = 0;
    return w;
}

char *ngt_narrow(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = (char *)malloc((size_t)(n > 0 ? n : 1));
    if (!s)
        abort();
    if (n <= 0 || !WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL))
        s[0] = 0;
    return s;
}

/* a path for the wide API, '/' turned into '\' */
static wchar_t *wpath(const char *path)
{
    wchar_t *w = ngt_widen(path);
    for (wchar_t *p = w; *p; p++)
        if (*p == L'/')
            *p = L'\\';
    return w;
}

/* --- Stamps ----------------------------------------------------------------------- */

/* 1: path's volume is FAT12/16/32, which keeps local times. Windows gives
 * them in UTC with today's offset from it, so today's offset turns them
 * back into the very time on the disk (FileTimeToLocalFileTime()), the
 * stamp the board sees there. Other file systems keep UTC, which is turned
 * into the local time of its own day (as localtime_r() does on Linux), so
 * that a stamp does not change with daylight saving time. The last volume
 * asked about is remembered. */
static int on_fat(const wchar_t *path)
{
    static wchar_t last[MAX_PATH];
    static int last_fat;
    wchar_t root[MAX_PATH], fs[32];
    if (!GetVolumePathNameW(path, root, MAX_PATH))
        return 0;
    if (!wcscmp(root, last))
        return last_fat;
    last_fat = GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 32) && !wcsncmp(fs, L"FAT", 3);
    wcscpy(last, root);
    return last_fat;
}

static uint32_t fat_stamp(const FILETIME *utc, int fat)
{
    SYSTEMTIME u, t;
    if (fat)
    {
        FILETIME local;
        if (!FileTimeToLocalFileTime(utc, &local) || !FileTimeToSystemTime(&local, &t))
            return 0;
    }
    else if (!FileTimeToSystemTime(utc, &u) || !SystemTimeToTzSpecificLocalTime(NULL, &u, &t))
        return 0; /* the time zone's offset on that day */
    if (t.wYear < 1980)
        return (1u << 5 | 1u) << 16; /* FAT's first day */
    return ((uint32_t)((t.wYear - 1980) << 9 | t.wMonth << 5 | t.wDay) << 16) |
           (uint32_t)(t.wHour << 11 | t.wMinute << 5 | t.wSecond / 2);
}

int ngt_stat(const char *path, ngt_stat_t *st)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    wchar_t *w = wpath(path);
    const BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, &d);
    if (ok)
    {
        st->dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        st->size = st->dir ? 0 : ((uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow);
        st->stamp = fat_stamp(&d.ftLastWriteTime, on_fat(w));
    }
    free(w);
    return ok ? 0 : -1;
}

/* --- Files ------------------------------------------------------------------------ */

FILE *ngt_fopen(const char *path, const char *mode)
{
    wchar_t *w = wpath(path), *m = ngt_widen(mode);
    FILE *f = _wfopen(w, m);
    free(w);
    free(m);
    if (f)
        setvbuf(f, NULL, _IOFBF, 64 * 1024);
    return f;
}

int ngt_seek(FILE *f, uint64_t ofs)
{
    return _fseeki64(f, (__int64)ofs, SEEK_SET);
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char **ngt_list(const char *dir)
{
    size_t len = strlen(dir);
    char *pattern = (char *)malloc(len + 3);
    if (!pattern)
        return NULL;
    memcpy(pattern, dir, len);
    if (len && dir[len - 1] != '\\' && dir[len - 1] != '/')
        pattern[len++] = '\\';
    pattern[len++] = '*';
    pattern[len] = 0;
    wchar_t *w = wpath(pattern);
    free(pattern);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(w, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(w);
    if (h == INVALID_HANDLE_VALUE)
    {
        /* an empty folder (a drive's root has not even . and ..) */
        return GetLastError() == ERROR_FILE_NOT_FOUND ? (char **)calloc(1, sizeof(char *)) : NULL;
    }
    size_t n = 0, cap = 64;
    char **names = (char **)malloc(cap * sizeof(char *));
    do
    {
        if (!names)
            break;
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
            continue;
        if (n + 1 >= cap)
        {
            char **more = (char **)realloc(names, (cap *= 2) * sizeof(char *));
            if (!more)
            {
                names[n] = NULL;
                ngt_free_list(names);
                names = NULL;
                break;
            }
            names = more;
        }
        names[n++] = ngt_narrow(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!names)
        return NULL;
    names[n] = NULL;
    qsort(names, n, sizeof(char *), by_name);
    return names;
}

void ngt_free_list(char **list)
{
    if (!list)
        return;
    for (char **p = list; *p; p++)
        free(*p);
    free(list);
}

int ngt_mkdirs(const char *path)
{
    wchar_t *w = wpath(path);
    size_t n = wcslen(w);
    while (n > 3 && w[n - 1] == L'\\')
        w[--n] = 0;
    int ok = 1;
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES)
    {
        /* each folder from the first one that is not a drive or a share */
        size_t start = 0;
        if (n >= 2 && w[1] == L':')
            start = 3;
        else if (n >= 2 && w[0] == L'\\' && w[1] == L'\\')
        {
            int parts = 0; /* \\server\share\ */
            for (start = 2; start < n && parts < 2; start++)
                if (w[start] == L'\\')
                    parts++;
        }
        for (size_t i = start; ok && i <= n; i++)
        {
            if (i < n && w[i] != L'\\')
                continue;
            const wchar_t keep = w[i];
            w[i] = 0;
            if (!CreateDirectoryW(w, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
                ok = 0;
            w[i] = keep;
        }
        a = GetFileAttributesW(w);
    }
    ok = ok && a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    free(w);
    return ok ? 0 : -1;
}

int ngt_remove(const char *path)
{
    wchar_t *w = wpath(path);
    const BOOL ok = DeleteFileW(w);
    free(w);
    return ok ? 0 : -1;
}

int ngt_rmdir(const char *path)
{
    wchar_t *w = wpath(path);
    const BOOL ok = w && RemoveDirectoryW(w);
    free(w);
    return ok ? 0 : -1;
}

int ngt_temp_dir(char *out, size_t n)
{
    wchar_t tmp[MAX_PATH + 1], dir[MAX_PATH + 64];
    const DWORD l = GetTempPathW(MAX_PATH + 1, tmp); /* ends with a separator */
    if (!l || l > MAX_PATH)
        return -1;
    for (int i = 0; i < 100; i++)
    {
        swprintf(dir, MAX_PATH + 64, L"%lsngoTool-%lu-%d", tmp, (unsigned long)GetCurrentProcessId(), i);
        if (CreateDirectoryW(dir, NULL))
        {
            char *s = ngt_narrow(dir);
            const int r = snprintf(out, n, "%s", s);
            free(s);
            return r > 0 && (size_t)r < n ? 0 : -1;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS)
            return -1;
    }
    return -1;
}

int ngt_rename(const char *from, const char *to)
{
    wchar_t *f = wpath(from), *t = wpath(to);
    const BOOL ok = MoveFileExW(f, t, MOVEFILE_REPLACE_EXISTING);
    free(f);
    free(t);
    return ok ? 0 : -1;
}

int ngt_reserve(FILE *f, uint64_t size)
{
    /* FAT and exFAT give the file its clusters now, in one run when the card
     * has one; the end of the file stays where it is */
    FILE_ALLOCATION_INFO info;
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(f));
    info.AllocationSize.QuadPart = (LONGLONG)size;
    return h != INVALID_HANDLE_VALUE && SetFileInformationByHandle(h, FileAllocationInfo, &info, sizeof(info)) ? 0 : -1;
}

int ngt_extents(const char *path)
{
    wchar_t *w = wpath(path);
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, 0, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    enum { ROOM = 256 };
    union
    {
        RETRIEVAL_POINTERS_BUFFER b;
        uint8_t bytes[sizeof(RETRIEVAL_POINTERS_BUFFER) + ROOM * 2 * sizeof(LARGE_INTEGER)];
    } out;
    STARTING_VCN_INPUT_BUFFER in;
    in.StartingVcn.QuadPart = 0;
    int pieces = 0;
    LONGLONG next_lcn = -1;
    for (;;)
    {
        DWORD got;
        const BOOL ok = DeviceIoControl(h, FSCTL_GET_RETRIEVAL_POINTERS, &in, sizeof(in), &out, sizeof(out), &got, NULL);
        const DWORD err = ok ? 0 : GetLastError();
        if (!ok && err != ERROR_MORE_DATA)
        {
            if (err == ERROR_HANDLE_EOF) /* nothing on the disk (an empty file) */
                break;
            pieces = -1;
            break;
        }
        LONGLONG vcn = out.b.StartingVcn.QuadPart;
        for (DWORD i = 0; i < out.b.ExtentCount; i++)
        {
            const LONGLONG lcn = out.b.Extents[i].Lcn.QuadPart, end = out.b.Extents[i].NextVcn.QuadPart;
            if (lcn != -1 && lcn != next_lcn) /* a piece of its own, not one going on from the last */
                pieces++;
            next_lcn = lcn == -1 ? -1 : lcn + (end - vcn);
            vcn = end;
        }
        if (ok || !out.b.ExtentCount)
            break;
        in.StartingVcn.QuadPart = vcn;
    }
    CloseHandle(h);
    return pieces;
}

uint64_t ngt_free_space(const char *path)
{
    ULARGE_INTEGER avail;
    wchar_t *w = wpath(path);
    const BOOL ok = GetDiskFreeSpaceExW(w, &avail, NULL, NULL);
    free(w);
    return ok ? avail.QuadPart : UINT64_MAX;
}

uint32_t ngt_cluster(const char *path)
{
    wchar_t root[1024];
    DWORD sectors, bytes, free_clusters, clusters;
    wchar_t *w = wpath(path);
    const BOOL ok = GetVolumePathNameW(w, root, 1024) &&
                    GetDiskFreeSpaceW(root, &sectors, &bytes, &free_clusters, &clusters) && sectors && bytes;
    free(w);
    return ok ? sectors * bytes : 32768;
}

double ngt_now(void)
{
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}

/* --- HTTP (as updateAll.exe's ua_http_get(), pico-bootLoader) ------------------------ */

/* the system's text for an error code, without its last period */
static void error_text(DWORD code, HMODULE module, char *out, size_t size)
{
    wchar_t *msg = NULL;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS |
                        (module ? FORMAT_MESSAGE_FROM_HMODULE : FORMAT_MESSAGE_FROM_SYSTEM);
    if (FormatMessageW(flags, module, code, 0, (LPWSTR)&msg, 0, NULL) && msg)
    {
        char *s = ngt_narrow(msg);
        size_t n = strlen(s);
        while (n && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '.'))
            s[--n] = 0;
        snprintf(out, size, "%s", s);
        free(s);
        LocalFree(msg);
    }
    else
        snprintf(out, size, "error %lu", (unsigned long)code);
}

static void http_error(char *err, size_t errlen)
{
    const DWORD code = GetLastError();
    if (code >= 12000 && code <= 12200) /* WINHTTP_ERROR_BASE .. WINHTTP_ERROR_LAST */
        error_text(code, GetModuleHandleW(L"winhttp.dll"), err, errlen);
    else
        error_text(code, NULL, err, errlen);
}

int ngt_http_get(const char *url, ngt_sink sink, void *ctx, int *status, int timeout_s, char *err, size_t errlen)
{
    *status = 0;
    int result = -1;
    HINTERNET session = NULL, conn = NULL, req = NULL;
    wchar_t *wurl = ngt_widen(url), *target = NULL;
    unsigned char *buf = (unsigned char *)malloc(65536);
    URL_COMPONENTS uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength = uc.dwSchemeLength = (DWORD)-1;
    if (!buf || !WinHttpCrackUrl(wurl, 0, 0, &uc) || !uc.dwHostNameLength)
    {
        snprintf(err, errlen, "not a web address: %s", url);
        goto done;
    }
    wchar_t host[256];
    swprintf(host, 256, L"%.*ls", (int)uc.dwHostNameLength, uc.lpszHostName);
    target = (wchar_t *)malloc((uc.dwUrlPathLength + uc.dwExtraInfoLength + 2) * sizeof(*target));
    if (!target)
        goto done;
    swprintf(target, uc.dwUrlPathLength + uc.dwExtraInfoLength + 2, L"%.*ls%.*ls", (int)uc.dwUrlPathLength,
             uc.lpszUrlPath ? uc.lpszUrlPath : L"", (int)uc.dwExtraInfoLength,
             uc.lpszExtraInfo ? uc.lpszExtraInfo : L"");
    if (!*target)
        wcscpy(target, L"/");
    /* the automatic proxy needs Windows 8.1; before that, the configured one */
    session = WinHttpOpen(USER_AGENT, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        session = WinHttpOpen(USER_AGENT, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
    {
        http_error(err, errlen);
        goto done;
    }
    /* Windows 7 and 8 do not offer TLS 1.2 unless asked to */
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)))
    {
        protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_1;
        WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
    }
    const int ms = timeout_s * 1000;
    WinHttpSetTimeouts(session, ms, ms, ms, ms);
    conn = WinHttpConnect(session, host, uc.nPort, 0);
    req = conn ? WinHttpOpenRequest(conn, L"GET", target, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
               : NULL;
    if (!req || !WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, NULL))
    {
        http_error(err, errlen);
        goto done;
    }
    DWORD code = 0, size = sizeof(code);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code,
                        &size, WINHTTP_NO_HEADER_INDEX);
    if (code < 200 || code > 299)
    {
        wchar_t reason[128] = L"";
        size = sizeof(reason);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_TEXT, WINHTTP_HEADER_NAME_BY_INDEX, reason, &size,
                            WINHTTP_NO_HEADER_INDEX);
        char *r = ngt_narrow(reason);
        snprintf(err, errlen, "HTTP %lu %s", (unsigned long)code, r);
        free(r);
        *status = (int)code;
        goto done;
    }
    int64_t total = -1;
    wchar_t length[32];
    size = sizeof(length);
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, length, &size,
                            WINHTTP_NO_HEADER_INDEX))
        total = _wtoi64(length);
    for (;;)
    {
        DWORD got = 0;
        if (!WinHttpReadData(req, buf, 65536, &got))
        {
            http_error(err, errlen);
            goto done;
        }
        if (!got)
            break;
        if (sink(ctx, buf, got, total))
        {
            snprintf(err, errlen, "%s", "stopped");
            goto done;
        }
    }
    result = 0;
done:
    if (req)
        WinHttpCloseHandle(req);
    if (conn)
        WinHttpCloseHandle(conn);
    if (session)
        WinHttpCloseHandle(session);
    free(target);
    free(wurl);
    free(buf);
    return result;
}
