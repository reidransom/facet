#ifndef FACET_WINDOWS_PATH_H
#define FACET_WINDOWS_PATH_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* All Facet strings, including names obtained from the filesystem, are UTF-8. */
static inline int win_error(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE:
        errno = ENOENT; break;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: errno = EEXIST; break;
    case ERROR_DIRECTORY: errno = ENOTDIR; break;
    case ERROR_DIR_NOT_EMPTY: errno = ENOTEMPTY; break;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_PRIVILEGE_NOT_HELD:
        errno = EACCES; break;
    case ERROR_CANT_RESOLVE_FILENAME: errno = ELOOP; break;
    case ERROR_FILENAME_EXCED_RANGE: errno = ENAMETOOLONG; break;
    case ERROR_NO_UNICODE_TRANSLATION: errno = EILSEQ; break;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: errno = ENOMEM; break;
    case ERROR_NOT_SAME_DEVICE: errno = EXDEV; break;
    case ERROR_DISK_FULL: errno = ENOSPC; break;
    case ERROR_INVALID_NAME: case ERROR_INVALID_PARAMETER: errno = EINVAL; break;
    default: errno = EIO; break;
    }
    return -1;
}

static inline wchar_t *win_wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (!n) { win_error(GetLastError()); return NULL; }
    wchar_t *w = malloc((size_t)n * sizeof(*w));
    if (!w) { errno = ENOMEM; return NULL; }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n)) {
        win_error(GetLastError()); free(w); return NULL;
    }
    return w;
}

static inline char *win_utf8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, NULL, 0, NULL, NULL);
    if (!n) { win_error(GetLastError()); return NULL; }
    char *s = malloc((size_t)n);
    if (!s) { errno = ENOMEM; return NULL; }
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, s, n, NULL, NULL)) {
        win_error(GetLastError()); free(s); return NULL;
    }
    return s;
}

static inline wchar_t *win_wide_path(const char *path) {
    wchar_t *w = win_wide(path);
    if (w) for (wchar_t *p = w; *p; ++p) if (*p == L'/') *p = L'\\';
    return w;
}

static inline char *win_display_path(const wchar_t *w) {
    /* Present DOS and UNC names without the Win32 extended-length prefix. */
    int unc = wcsncmp(w, L"\\\\?\\UNC\\", 8) == 0;
    if (unc) w += 6;
    else if (wcsncmp(w, L"\\\\?\\", 4) == 0) w += 4;
    char *s = win_utf8(w);
    if (s) {
        if (unc) s[0] = '/';
        for (char *p = s; *p; ++p) if (*p == '\\') *p = '/';
    }
    return s;
}

/* Normalize DOS paths before adding the extended-length prefix. Device paths
 * are not filesystem names (e.g. \\.\pipe) and must never reach file I/O. */
static inline wchar_t *win_absolute(const char *path) {
    wchar_t *w = win_wide_path(path);
    if (!w) return NULL;
    if (!wcsncmp(w, L"\\\\.\\", 4) || !wcsncmp(w, L"\\\\?\\", 4)) {
        free(w); errno = EINVAL; return NULL;
    }
    DWORD size = GetFullPathNameW(w, 0, NULL, NULL);
    if (!size) { win_error(GetLastError()); free(w); return NULL; }
    wchar_t *out = malloc(((size_t)size + 8) * sizeof(*out));
    if (!out) { free(w); errno = ENOMEM; return NULL; }
    wchar_t *dos = out + 8;
    DWORD len = GetFullPathNameW(w, size, dos, NULL);
    free(w);
    if (!len || len >= size) {
        win_error(len ? ERROR_FILENAME_EXCED_RANGE : GetLastError()); free(out); return NULL;
    }
    if (dos[0] == L'\\' && dos[1] == L'\\') {
        memmove(out + 8, dos + 2, ((size_t)len - 1) * sizeof(*dos));
        memcpy(out, L"\\\\?\\UNC\\", 8 * sizeof(*dos));
    } else {
        memmove(out + 4, dos, ((size_t)len + 1) * sizeof(*dos));
        memcpy(out, L"\\\\?\\", 4 * sizeof(*dos));
    }
    return out;
}

static inline FILE *win_fopen_read(const char *path) {
    wchar_t *w = win_absolute(path);
    if (!w) return NULL;
    FILE *fp = _wfopen(w, L"rb");
    free(w);
    return fp;
}

#endif
