/* 主机离线测试用系统调用 shim（Windows）+ 路径根目录隔离。
 *
 * 目标侧 pack_call 发 ARM svc 0；主机编译定义 ZVC_PACK_HOST 后，
 * pack_store.c/pack_import.c 的 pack_call 转发到这里的 zvc_host_pack_call。
 * 所有以 '/' 开头的路径都映射到 zvc_host_set_root 指定的项目内临时根目录，
 * 确保离线测试不会触碰项目外路径。
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "pack_store.h"

static char g_root[512];

void zvc_host_set_root(const char *root)
{
    uint32_t n = 0;
    if (root) {
        while (root[n] && n + 1u < sizeof(g_root)) {
            g_root[n] = root[n];
            ++n;
        }
    }
    while (n && (g_root[n - 1] == '/' || g_root[n - 1] == '\\'))
        --n;
    g_root[n] = 0;
}

static int build_path(const char *in, char *out, uint32_t cap)
{
    if (!in || !in[0])
        return -22;
    uint32_t n = 0;
    if (in[0] == '/') {
        if (!g_root[0])
            return -22;
        while (g_root[n] && n + 1u < cap) {
            out[n] = g_root[n];
            ++n;
        }
    }
    uint32_t i = 0;
    while (in[i] && n + 1u < cap)
        out[n++] = in[i++];
    out[n] = 0;
    return 0;
}

static int to_wide(const char *path, WCHAR *w, int wcap)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wcap);
    return n > 0 ? 0 : -22;
}

static long err_from_win(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return -2;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        return -17;
    case ERROR_ACCESS_DENIED:
        return -13;
    case ERROR_DISK_FULL:
        return -28;
    case ERROR_SHARING_VIOLATION:
        return -16;
    default:
        return -5;
    }
}

#define SHIM_O_WRONLY 1
#define SHIM_O_CREAT 0100
#define SHIM_O_TRUNC 01000
#define SHIM_O_DIRECTORY 040000

#define HOST_MAXFD 64

typedef struct {
    int used;
    int is_dir;
    HANDLE h;
    char path[700];
    uint8_t *ents;
    uint32_t ents_len;
    uint32_t ents_pos;
} HostFd;

static HostFd g_fd[HOST_MAXFD];

static HostFd *fd_get(long fd)
{
    if (fd < 3 || fd >= HOST_MAXFD || !g_fd[fd].used)
        return 0;
    return &g_fd[fd];
}

static long fd_alloc(void)
{
    for (long i = 3; i < HOST_MAXFD; i++) {
        if (!g_fd[i].used) {
            memset(&g_fd[i], 0, sizeof(g_fd[i]));
            g_fd[i].used = 1;
            g_fd[i].h = INVALID_HANDLE_VALUE;
            return i;
        }
    }
    return -24;
}

static void fd_release(HostFd *d)
{
    if (d->h && d->h != INVALID_HANDLE_VALUE)
        CloseHandle(d->h);
    if (d->ents)
        free(d->ents);
    memset(d, 0, sizeof(*d));
    d->h = INVALID_HANDLE_VALUE;
}

static long do_open(const char *in_path, long flags, long mode)
{
    (void)mode;
    char full[700];
    if (build_path(in_path, full, sizeof(full)) < 0)
        return -22;
    WCHAR w[1024];
    if (to_wide(full, w, 1024))
        return -22;
    if (flags & SHIM_O_DIRECTORY) {
        DWORD attr = GetFileAttributesW(w);
        if (attr == INVALID_FILE_ATTRIBUTES)
            return err_from_win(GetLastError());
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY))
            return -20;
        long fd = fd_alloc();
        if (fd < 0)
            return fd;
        HostFd *d = &g_fd[fd];
        d->is_dir = 1;
        uint32_t n = 0;
        while (full[n] && n + 1u < sizeof(d->path))
            n++;
        memcpy(d->path, full, n);
        d->path[n] = 0;
        return fd;
    }
    DWORD access = GENERIC_READ;
    if (flags & SHIM_O_WRONLY)
        access |= GENERIC_WRITE;
    DWORD creation = OPEN_EXISTING;
    if (flags & SHIM_O_CREAT)
        creation = (flags & SHIM_O_TRUNC) ? CREATE_ALWAYS : OPEN_ALWAYS;
    else if (flags & SHIM_O_TRUNC)
        creation = TRUNCATE_EXISTING;
    HANDLE h = CreateFileW(w, access,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           0, creation, FILE_ATTRIBUTE_NORMAL, 0);
    if (h == INVALID_HANDLE_VALUE)
        return err_from_win(GetLastError());
    long fd = fd_alloc();
    if (fd < 0) {
        CloseHandle(h);
        return fd;
    }
    HostFd *d = &g_fd[fd];
    d->h = h;
    return fd;
}

static long do_openat(long dirfd, const char *name, long flags, long mode)
{
    HostFd *d = fd_get(dirfd);
    if (!d || !d->is_dir)
        return -9;
    if (!name || !name[0])
        return -22;
    char full[700];
    uint32_t n = 0;
    while (d->path[n] && n + 1u < sizeof(full)) {
        full[n] = d->path[n];
        ++n;
    }
    if (n && n + 1u < sizeof(full) && full[n - 1] != '/' && full[n - 1] != '\\')
        full[n++] = '\\';
    uint32_t i = 0;
    while (name[i] && n + 1u < sizeof(full))
        full[n++] = name[i++];
    full[n] = 0;
    return do_open(full, flags, mode);
}

static long do_read(long fd, uint8_t *buf, uint32_t count)
{
    HostFd *f = fd_get(fd);
    if (!f || f->is_dir)
        return -9;
    DWORD got = 0;
    if (!ReadFile(f->h, buf, count, &got, 0))
        return err_from_win(GetLastError());
    return (long)got;
}

static long do_write(long fd, const uint8_t *buf, uint32_t count)
{
    HostFd *f = fd_get(fd);
    if (!f || f->is_dir)
        return -9;
    DWORD put = 0;
    if (!WriteFile(f->h, buf, count, &put, 0))
        return err_from_win(GetLastError());
    return (long)put;
}

static long do_close(long fd)
{
    HostFd *f = fd_get(fd);
    if (!f)
        return -9;
    fd_release(f);
    return 0;
}

static long do_unlink(const char *in_path)
{
    char full[700];
    if (build_path(in_path, full, sizeof(full)) < 0)
        return -22;
    WCHAR w[1024];
    if (to_wide(full, w, 1024))
        return -22;
    if (!DeleteFileW(w))
        return err_from_win(GetLastError());
    return 0;
}

static long do_rename(const char *from, const char *to)
{
    char a[700], b[700];
    if (build_path(from, a, sizeof(a)) < 0 || build_path(to, b, sizeof(b)) < 0)
        return -22;
    WCHAR wa[1024], wb[1024];
    if (to_wide(a, wa, 1024) || to_wide(b, wb, 1024))
        return -22;
    if (!MoveFileExW(wa, wb, MOVEFILE_REPLACE_EXISTING))
        return err_from_win(GetLastError());
    return 0;
}

static long do_mkdir(const char *in_path, long mode)
{
    (void)mode;
    char full[700];
    if (build_path(in_path, full, sizeof(full)) < 0)
        return -22;
    WCHAR w[1024];
    if (to_wide(full, w, 1024))
        return -22;
    if (!CreateDirectoryW(w, 0)) {
        DWORD e = GetLastError();
        if (e == ERROR_ALREADY_EXISTS)
            return -17;
        return err_from_win(e);
    }
    return 0;
}

static int append_dirent(uint8_t **buf, uint32_t *cap, uint32_t *len,
                         const char *name, uint8_t type)
{
    uint32_t nl = (uint32_t)strlen(name);
    uint32_t reclen = (19u + nl + 1u + 7u) & ~7u;
    if (*len + reclen > *cap) {
        uint32_t nc = *cap * 2u;
        while (nc < *len + reclen)
            nc *= 2u;
        uint8_t *nb = (uint8_t *)realloc(*buf, nc);
        if (!nb)
            return -12;
        *buf = nb;
        *cap = nc;
    }
    uint8_t *e = *buf + *len;
    memset(e, 0, reclen);
    uint64_t ino = (uint64_t)(*len + 1u);
    memcpy(e, &ino, 8);
    e[16] = (uint8_t)(reclen & 0xffu);
    e[17] = (uint8_t)((reclen >> 8) & 0xffu);
    e[18] = type;
    memcpy(e + 19, name, nl);
    *len += reclen;
    return 0;
}

static int build_dir_listing(HostFd *d)
{
    if (d->ents)
        return 0;
    uint32_t cap = 4096, len = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf)
        return -12;
    char pat[720];
    uint32_t n = 0;
    while (d->path[n] && n + 2u < sizeof(pat)) {
        pat[n] = d->path[n];
        ++n;
    }
    pat[n++] = '\\';
    pat[n++] = '*';
    pat[n] = 0;
    WCHAR wp[1024];
    if (to_wide(pat, wp, 1024)) {
        free(buf);
        return -22;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(wp, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            char name[512];
            int m = WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name,
                                        (int)sizeof(name), 0, 0);
            if (m > 0) {
                uint8_t type = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                                   ? 4
                                   : 8;
                if (append_dirent(&buf, &cap, &len, name, type)) {
                    FindClose(h);
                    free(buf);
                    return -12;
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    d->ents = buf;
    d->ents_len = len;
    d->ents_pos = 0;
    return 0;
}

static long do_getdents(long fd, uint8_t *buf, uint32_t count)
{
    HostFd *d = fd_get(fd);
    if (!d || !d->is_dir)
        return -9;
    if (build_dir_listing(d))
        return -5;
    uint32_t out = 0;
    while (d->ents_pos < d->ents_len) {
        const uint8_t *e = d->ents + d->ents_pos;
        uint16_t rl = (uint16_t)(e[16] | ((uint16_t)e[17] << 8));
        if (!rl || d->ents_pos + rl > d->ents_len)
            return -5;
        if (out + rl > count)
            break;
        memcpy(buf + out, e, rl);
        uint64_t off = (uint64_t)(d->ents_pos + rl);
        memcpy(buf + out + 8, &off, 8);
        out += rl;
        d->ents_pos += rl;
    }
    if (!out && d->ents_pos < d->ents_len)
        return -22;
    return (long)out;
}

long zvc_host_pack_call(long n, intptr_t a, intptr_t b, intptr_t c,
                        intptr_t d, intptr_t e)
{
    (void)e;
    switch (n) {
    case 3:
        return do_read((long)a, (uint8_t *)b, (uint32_t)c);
    case 4:
        return do_write((long)a, (const uint8_t *)b, (uint32_t)c);
    case 5:
        return do_open((const char *)a, (long)b, (long)c);
    case 6:
        return do_close((long)a);
    case 10:
        return do_unlink((const char *)a);
    case 38:
        return do_rename((const char *)a, (const char *)b);
    case 39:
        return do_mkdir((const char *)a, (long)b);
    case 118: {
        HostFd *f = fd_get((long)a);
        if (f && !f->is_dir && f->h != INVALID_HANDLE_VALUE)
            FlushFileBuffers(f->h);
        return 0;
    }
    case 217:
        return do_getdents((long)a, (uint8_t *)b, (uint32_t)c);
    case 322:
        return do_openat((long)a, (const char *)b, (long)c, (long)d);
    case 373:
        return -38;
    default:
        return -38;
    }
}
