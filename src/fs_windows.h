/* Private backend of fs_ops.c. Each *at operation receives one basename;
 * NtCreateFile resolves it relative to the open parent, not a rebuilt path.
 * FILE_OPEN_REPARSE_POINT lets us inspect the object before following it. */
#ifndef FACET_FS_WINDOWS_H
#define FACET_FS_WINDOWS_H

#include "windows_path.h"
#include <winternl.h>
#include <winioctl.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>

#define O_DIRECTORY 0x100000
#define O_NOFOLLOW  0x200000
#define O_CLOEXEC   _O_NOINHERIT
#define WIN_SHARE (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
#define WIN_LINK_MODE 0120000
#define S_ISLNK(mode) (((mode) & _S_IFMT) == WIN_LINK_MODE)

struct win_stat {
    unsigned st_mode;
    DWORD st_dev;
    uint64_t st_ino;
    int64_t st_size;
    bool directory_link;
};

static HANDLE win_handle(int fd) { return (HANDLE)_get_osfhandle(fd); }

static int win_stat_handle(HANDLE h, struct win_stat *st) {
    BY_HANDLE_FILE_INFORMATION i;
    if (!GetFileInformationByHandle(h, &i)) return win_error(GetLastError());
    const DWORD a = i.dwFileAttributes;
    bool dir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    bool link = (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    st->st_mode = link ? WIN_LINK_MODE : dir ? _S_IFDIR : _S_IFREG;
    st->st_mode |= dir ? 0777u : (a & FILE_ATTRIBUTE_READONLY) ? 0444u : 0666u;
    st->directory_link = dir && link;
    st->st_dev = i.dwVolumeSerialNumber;
    st->st_ino = ((uint64_t)i.nFileIndexHigh << 32) | i.nFileIndexLow;
    st->st_size = (int64_t)(((uint64_t)i.nFileSizeHigh << 32) | i.nFileSizeLow);
    return 0;
}

static HANDLE win_open_path(const char *path, DWORD access, bool nofollow) {
    wchar_t *w = win_absolute(path);
    if (!w) return INVALID_HANDLE_VALUE;
    HANDLE h = CreateFileW(w, access, WIN_SHARE, NULL, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | (nofollow ? FILE_FLAG_OPEN_REPARSE_POINT : 0), NULL);
    if (h == INVALID_HANDLE_VALUE) win_error(GetLastError());
    free(w);
    return h;
}

static int win_stat_path(const char *path, struct win_stat *st, bool nofollow) {
    HANDLE h = win_open_path(path, FILE_READ_ATTRIBUTES, nofollow);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int rc = win_stat_handle(h, st);
    CloseHandle(h);
    return rc;
}

static bool win_component(const char *s) {
    return *s && !strpbrk(s, "\\/:") && strcmp(s, ".") && strcmp(s, "..");
}

static HANDLE win_child(int parent, const char *name, DWORD access, ULONG disposition, ULONG options) {
    if (!win_component(name)) { errno = EINVAL; return INVALID_HANDLE_VALUE; }
    /* NTFS components are at most 255 UTF-16 code units. */
    wchar_t w[256];
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, w, 256);
    if (!n) { win_error(GetLastError()); return INVALID_HANDLE_VALUE; }
    UNICODE_STRING u = {(USHORT)((n - 1) * 2), (USHORT)(n * 2), w};
    OBJECT_ATTRIBUTES obj = {0};
    InitializeObjectAttributes(&obj, &u, OBJ_CASE_INSENSITIVE, win_handle(parent), NULL);
    HANDLE h;
    IO_STATUS_BLOCK io;
    NTSTATUS status = NtCreateFile(&h, access | SYNCHRONIZE, &obj, &io, NULL,
        FILE_ATTRIBUTE_NORMAL, WIN_SHARE, disposition,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_REPARSE_POINT | options, NULL, 0);
    if (status < 0) { win_error(RtlNtStatusToDosError(status)); return INVALID_HANDLE_VALUE; }
    return h;
}

static int win_as_fd(HANDLE h, int flags) {
    if (h == INVALID_HANDLE_VALUE) return -1;
    struct win_stat st;
    int rc = win_stat_handle(h, &st);
    if (rc == 0 && (flags & O_NOFOLLOW) && S_ISLNK(st.st_mode)) { errno = ELOOP; rc = -1; }
    if (rc == 0 && (flags & O_DIRECTORY) && !S_ISDIR(st.st_mode)) { errno = ENOTDIR; rc = -1; }
    if (rc == 0) rc = _open_osfhandle((intptr_t)h, (flags & O_WRONLY) | _O_BINARY | _O_NOINHERIT);
    if (rc < 0) CloseHandle(h);
    return rc;
}

static int win_open(const char *path, int flags) {
    return win_as_fd(win_open_path(path, GENERIC_READ, (flags & O_NOFOLLOW) != 0), flags);
}

static int win_openat(int dir, const char *name, int flags, ...) {
    HANDLE h = win_child(dir, name, flags & O_WRONLY ? GENERIC_WRITE | FILE_READ_ATTRIBUTES : GENERIC_READ,
                         flags & O_CREAT ? FILE_CREATE : FILE_OPEN,
                         flags & O_DIRECTORY ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
    return win_as_fd(h, flags);
}

static int win_fstatat(int dir, const char *name, struct win_stat *st) {
    HANDLE h = win_child(dir, name, FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int rc = win_stat_handle(h, st);
    CloseHandle(h);
    return rc;
}

static int win_mode(HANDLE h, mode_t mode) {
    FILE_BASIC_INFO i;
    if (!GetFileInformationByHandleEx(h, FileBasicInfo, &i, sizeof(i))) return win_error(GetLastError());
    if (i.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) return 0; /* ACLs govern directory access. */
    DWORD attr = mode & 0200 ? i.FileAttributes & ~(DWORD)FILE_ATTRIBUTE_READONLY : i.FileAttributes | FILE_ATTRIBUTE_READONLY;
    if (attr == i.FileAttributes) return 0;
    FILE_BASIC_INFO update = {0};
    update.FileAttributes = attr ? attr : FILE_ATTRIBUTE_NORMAL;
    return SetFileInformationByHandle(h, FileBasicInfo, &update, sizeof(update)) ? 0 : win_error(GetLastError());
}

static int win_chmodat(int dir, const char *name, mode_t mode) {
    HANDLE h = win_child(dir, name, FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int rc = win_mode(h, mode);
    CloseHandle(h);
    return rc;
}

static int win_chmod(const char *path, mode_t mode) {
    HANDLE h = win_open_path(path, FILE_WRITE_ATTRIBUTES | FILE_READ_ATTRIBUTES, true);
    if (h == INVALID_HANDLE_VALUE) return -1;
    int rc = win_mode(h, mode);
    CloseHandle(h);
    return rc;
}

static int win_mkdirat(int dir, const char *name) {
    HANDLE h = win_child(dir, name, FILE_READ_ATTRIBUTES, FILE_CREATE, FILE_DIRECTORY_FILE);
    if (h == INVALID_HANDLE_VALUE) return -1;
    CloseHandle(h);
    return 0;
}

static int win_mkdir(const char *name) {
    wchar_t *w = win_absolute(name);
    if (!w) return -1;
    int rc = CreateDirectoryW(w, NULL) ? 0 : win_error(GetLastError());
    free(w);
    return rc;
}

static int win_rmdir(const char *name) {
    wchar_t *w = win_absolute(name);
    if (!w) return -1;
    int rc = RemoveDirectoryW(w) ? 0 : win_error(GetLastError());
    free(w);
    return rc;
}

static char *win_mkdtemp(char *tmpl) {
    static _Atomic unsigned seq;
    char *tail = tmpl + strlen(tmpl) - 6;
    for (int i = 0; i < 256; ++i) {
        unsigned id = atomic_fetch_add_explicit(&seq, 1, memory_order_relaxed) ^ GetCurrentProcessId();
        snprintf(tail, 7, "%06x", id & 0xffffffu);
        if (!win_mkdir(tmpl)) return tmpl;
        if (errno != EEXIST) break;
    }
    return NULL;
}

static int win_move_dir(const char *src, const char *dst) {
    wchar_t *a = win_absolute(src), *b = win_absolute(dst);
    int rc = -1;
    if (a && b) rc = MoveFileExW(a, b, 0) ? 0 : win_error(GetLastError());
    free(a); free(b);
    return rc;
}

static int win_unlinkat(int dir, const char *name) {
    HANDLE h = win_child(dir, name, DELETE, FILE_OPEN, 0);
    if (h == INVALID_HANDLE_VALUE) return -1;
    /* Delete read-only hard links without changing attributes on their other names. */
    FILE_DISPOSITION_INFO_EX ex = {FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE};
    FILE_DISPOSITION_INFO plain = {TRUE};
    int rc = 0;
    if (!SetFileInformationByHandle(h, FileDispositionInfoEx, &ex, sizeof(ex)) &&
        !SetFileInformationByHandle(h, FileDispositionInfo, &plain, sizeof(plain))) rc = win_error(GetLastError());
    CloseHandle(h);
    return rc;
}

/* FILE_LINK_INFORMATION and FILE_RENAME_INFORMATION have the same layout. */
static int win_name_at(int from, const char *src, int to, const char *dst, bool link) {
    if (!win_component(dst)) { errno = EINVAL; return -1; }
    wchar_t *w = win_wide(dst);
    if (!w) return -1;
    size_t n = wcslen(w) * sizeof(*w);
    size_t size = offsetof(FILE_LINK_INFORMATION, FileName) + n;
    if (size < sizeof(FILE_LINK_INFORMATION)) size = sizeof(FILE_LINK_INFORMATION);
    FILE_LINK_INFORMATION *info = calloc(1, size);
    if (!info) { free(w); errno = ENOMEM; return -1; }
    info->ReplaceIfExists = (BOOLEAN)!link;
    info->RootDirectory = win_handle(to);
    info->FileNameLength = (ULONG)n;
    memcpy(info->FileName, w, n);
    free(w);
    HANDLE h = win_child(from, src, FILE_READ_ATTRIBUTES | (link ? 0u : DELETE),
                         FILE_OPEN, FILE_NON_DIRECTORY_FILE);
    int rc = -1;
    if (h != INVALID_HANDLE_VALUE) {
        struct win_stat st;
        if (win_stat_handle(h, &st) == 0) {
            if (!S_ISREG(st.st_mode)) errno = ELOOP;
            else {
                IO_STATUS_BLOCK io;
                NTSTATUS status = NtSetInformationFile(h, &io, info, (ULONG)size,
                    link ? FileLinkInformation : FileRenameInformation);
                if (!link && status < 0 && RtlNtStatusToDosError(status) == ERROR_ACCESS_DENIED) {
                    /* FileRenameInformationEx (65): permit atomic replacement
                     * of a read-only destination without changing its ACL or
                     * attributes (the destination can have other hard links). */
                    DWORD flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS | 0x40u;
                    memcpy(info, &flags, sizeof(flags));
                    status = NtSetInformationFile(h, &io, info, (ULONG)size, (FILE_INFORMATION_CLASS)65);
                }
                rc = status < 0 ? win_error(RtlNtStatusToDosError(status)) : 0;
            }
        }
        CloseHandle(h);
    }
    free(info);
    return rc;
}

static wchar_t *win_final(HANDLE h) {
    DWORD cap = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED);
    if (!cap) { win_error(GetLastError()); return NULL; }
    wchar_t *w = malloc((size_t)cap * sizeof(*w));
    if (!w) { errno = ENOMEM; return NULL; }
    DWORD len = GetFinalPathNameByHandleW(h, w, cap, FILE_NAME_NORMALIZED);
    if (!len || len >= cap) { win_error(len ? ERROR_FILENAME_EXCED_RANGE : GetLastError()); free(w); return NULL; }
    return w;
}

static char *win_realpath(const char *path) {
    HANDLE h = win_open_path(path, FILE_READ_ATTRIBUTES, false);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    wchar_t *w = win_final(h);
    CloseHandle(h);
    if (!w) return NULL;
    char *s = win_display_path(w);
    free(w);
    return s;
}

static char *win_fullpath(const char *path) {
    wchar_t *w = win_absolute(path);
    if (!w) return NULL;
    char *s = win_display_path(w);
    free(w);
    return s;
}

static size_t win_root_len(const char *p) {
    if (p[0] && p[1] == ':' && p[2] == '/') return 3;
    if (p[0] == '/' && p[1] == '/') {
        const char *server = strchr(p + 2, '/');
        const char *share = server ? strchr(server + 1, '/') : NULL;
        return share ? (size_t)(share + 1 - p) : strlen(p);
    }
    return 0;
}

/* Tri-state so overlap and containment checks can both fail closed. */
static int win_path_prefix(const char *prefix, const char *path) {
    wchar_t *a = win_wide(prefix), *b = win_wide(path);
    int same = -1;
    if (a && b) {
        size_t n = wcslen(a);
        while (n && a[n - 1] == L'/') --n;
        same = 0;
        if (wcslen(b) >= n && (!b[n] || b[n] == L'/')) {
            int order = CompareStringOrdinal(a, (int)n, b, (int)n, TRUE);
            same = order ? (order == CSTR_EQUAL) : -1;
        }
    }
    free(a); free(b);
    return same;
}

struct win_dirent { char d_name[4 * 255 + 1]; };
typedef struct {
    int fd;
    FILE_ID_BOTH_DIR_INFO *next;
    bool first;
    struct win_dirent entry;
    _Alignas(FILE_ID_BOTH_DIR_INFO) unsigned char block[16384];
} win_dir;

static win_dir *win_fdopendir(int fd) {
    win_dir *d = calloc(1, sizeof(*d));
    if (d) { d->fd = fd; d->first = true; }
    return d;
}

static struct win_dirent *win_readdir(win_dir *d) {
    if (!d->next) {
        if (!GetFileInformationByHandleEx(win_handle(d->fd), d->first ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo,
                                          d->block, sizeof(d->block))) {
            DWORD error = GetLastError();
            if (error != ERROR_NO_MORE_FILES && error != ERROR_FILE_NOT_FOUND) win_error(error);
            return NULL;
        }
        d->first = false;
        d->next = (FILE_ID_BOTH_DIR_INFO *)(void *)d->block;
    }
    FILE_ID_BOTH_DIR_INFO *i = d->next;
    d->next = i->NextEntryOffset ? (FILE_ID_BOTH_DIR_INFO *)(void *)((char *)i + i->NextEntryOffset) : NULL;
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, i->FileName, (int)(i->FileNameLength / sizeof(wchar_t)),
                                d->entry.d_name, (int)sizeof(d->entry.d_name) - 1, NULL, NULL);
    if (!n) { win_error(GetLastError()); return NULL; }
    d->entry.d_name[n] = '\0';
    return &d->entry;
}

static void win_closedir(win_dir *d) { _close(d->fd); free(d); }

/* Read the actual substitute name, not the user-controlled display name. Refuse
 * junctions, cloud placeholders and other tags rather than traversing them. */
struct win_symlink_data {
    DWORD tag;
    WORD length, reserved, offset, bytes, print_offset, print_bytes;
    DWORD flags;
    wchar_t path[8192];
};

static ssize_t win_readlinkat(int dir, const char *name, char *out, size_t cap) {
    HANDLE h = win_child(dir, name, FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
    if (h == INVALID_HANDLE_VALUE) return -1;
    struct win_symlink_data data;
    DWORD got;
    BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, &data, MAXIMUM_REPARSE_DATA_BUFFER_SIZE, &got, NULL);
    if (!ok) win_error(GetLastError());
    CloseHandle(h);
    if (!ok) return -1;
    size_t start = offsetof(struct win_symlink_data, path);
    if (data.tag != IO_REPARSE_TAG_SYMLINK || got < start || start + data.offset + data.bytes > got ||
        (data.offset | data.bytes) % 2 || !data.bytes) { errno = EINVAL; return -1; }
    wchar_t *target = data.path + data.offset / 2;
    target[data.bytes / 2] = L'\0';
    if (wcslen(target) != (size_t)data.bytes / 2) { errno = EINVAL; return -1; }
    if (!(data.flags & 1)) {
        if (wcsncmp(target, L"\\??\\", 4)) { errno = EINVAL; return -1; }
        target[1] = L'\\'; /* Convert NT's \??\ to Win32's \\?\ for display. */
    } else if (wcschr(target, L':') || target[0] == L'\\' || target[0] == L'/') {
        errno = EINVAL; return -1;
    }
    char *s = win_display_path(target);
    if (!s) return -1;
    size_t n = strlen(s);
    if (!(data.flags & 1) && !win_root_len(s)) { free(s); errno = EINVAL; return -1; }
    if (n > cap) n = cap;
    memcpy(out, s, n); free(s);
    return (ssize_t)n;
}

static int win_symlinkat(const char *target, int dir, const char *name, bool directory) {
    bool absolute = win_root_len(target) != 0;
    wchar_t *w = absolute ? win_absolute(target) : win_wide_path(target);
    if (!w) return -1;
    if (absolute) w[1] = L'?'; /* Win32 \\?\ to NT \??\ */
    size_t n = wcslen(w) * sizeof(*w);
    size_t header = offsetof(struct win_symlink_data, path);
    if (n > MAXIMUM_REPARSE_DATA_BUFFER_SIZE - header) {
        free(w); errno = ENAMETOOLONG; return -1;
    }
    struct win_symlink_data data;
    data.tag = IO_REPARSE_TAG_SYMLINK;
    data.length = (WORD)(header - 8 + n);
    data.reserved = 0;
    data.offset = data.print_offset = 0;
    data.bytes = data.print_bytes = (WORD)n;
    data.flags = absolute ? 0u : 1u;
    memcpy(data.path, w, n);
    free(w);

    HANDLE h = win_child(dir, name, GENERIC_WRITE | DELETE, FILE_CREATE,
                         directory ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
    if (h == INVALID_HANDLE_VALUE) return -1;
    DWORD used;
    int rc = 0;
    if (!DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, &data, (DWORD)(header + n), NULL, 0, &used, NULL)) {
        rc = win_error(GetLastError());
        FILE_DISPOSITION_INFO remove = {TRUE};
        SetFileInformationByHandle(h, FileDispositionInfo, &remove, sizeof(remove));
    }
    CloseHandle(h);
    return rc;
}

/* Keep the shared walk, staging and worker logic independent of the OS. */
#define stat win_stat
#define win_stat(path, info) win_stat_path(path, info, false)
#define lstat(path, info) win_stat_path(path, info, true)
#define fstat(fd, info) win_stat_handle(win_handle(fd), info)
#define fstatat(dir, name, info, flags) win_fstatat(dir, name, info)
#define open win_open
#define openat win_openat
#define close _close
#define read(fd, buf, n) _read(fd, buf, (unsigned)((n) > INT_MAX ? INT_MAX : (n)))
#define write(fd, buf, n) _write(fd, buf, (unsigned)((n) > INT_MAX ? INT_MAX : (n)))
#define fcntl(fd, cmd, arg) _dup(fd)
#define DIR win_dir
#define dirent win_dirent
#define fdopendir win_fdopendir
#define readdir win_readdir
#define closedir win_closedir
#define chmod win_chmod
#define fchmod(fd, mode) win_mode(win_handle(fd), mode)
#define fchmodat(dir, name, mode, flags) win_chmodat(dir, name, mode)
#define mkdir(path, mode) ((void)(mode), win_mkdir(path))
#define mkdirat(dir, name, mode) win_mkdirat(dir, name)
#define unlinkat(dir, name, flags) win_unlinkat(dir, name)
#define rmdir win_rmdir
#define mkdtemp win_mkdtemp
#define rename win_move_dir
#define renameat(from, src, to, dst) win_name_at(from, src, to, dst, false)
#define linkat(from, src, to, dst, flags) win_name_at(from, src, to, dst, true)
#define symlinkat(target, dir, name) win_symlinkat(target, dir, name, false)
#define readlinkat win_readlinkat
#define realpath(path, resolved) win_realpath(path)
#define getpid _getpid
#endif
