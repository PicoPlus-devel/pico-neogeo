/*
 * ngt_win32.c's own functions, for ngoTool.exe's window and command line.
 */
#ifndef NGT_WIN32_H
#define NGT_WIN32_H

#include <wchar.h>

/* UTF-8 to UTF-16 and back; free() the result */
wchar_t *ngt_widen(const char *s);
char *ngt_narrow(const wchar_t *w);

#endif
