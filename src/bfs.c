#include "bfs.h"

#include <stdio.h>
#include <string.h>

#include <orbis/libkernel.h>

#define O_RDONLY_    0x0000
#define O_WRONLY_    0x0001
#define O_CREAT_     0x0200
#define O_TRUNC_     0x0400
#define O_DIRECTORY_ 0x20000
#define DT_DIR_      4
#define SEEK_END_    2
#define ORBIS_EEXIST 0x80020011

typedef struct {
    uint32_t d_fileno;
    uint16_t d_reclen;
    uint8_t d_type;
    uint8_t d_namlen;
    char d_name[256];
} KDirent;

int bfs_open_read(const char *path) { return sceKernelOpen(path, O_RDONLY_, 0); }
int bfs_open_write(const char *path) { return sceKernelOpen(path, O_WRONLY_ | O_CREAT_ | O_TRUNC_, 0666); }
int64_t bfs_read(int fd, void *buf, size_t len) { return sceKernelRead(fd, buf, len); }
int64_t bfs_pread(int fd, void *buf, size_t len, uint64_t offset) { return sceKernelPread(fd, buf, len, (int64_t)offset); }
void bfs_close(int fd) { sceKernelClose(fd); }

int bfs_write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len) {
        int64_t n = sceKernelWrite(fd, p, len);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int64_t bfs_size(int fd)
{
    OrbisKernelStat st;
    return sceKernelFstat(fd, &st) == 0 ? (int64_t)st.st_size : -1;
}

int bfs_exists(const char *path)
{
    OrbisKernelStat st;
    return sceKernelStat(path, &st) == 0;
}

int bfs_mkdir(const char *path)
{
    int rc = sceKernelMkdir(path, 0777);
    return rc == 0 || (uint32_t)rc == ORBIS_EEXIST || bfs_exists(path) ? 0 : -1;
}

int bfs_rename(const char *from, const char *to) { return sceKernelRename(from, to) == 0 ? 0 : -1; }
int bfs_remove(const char *path) { return sceKernelUnlink(path) == 0 ? 0 : -1; }

int bfs_remove_tree(const char *path)
{
    int fd = sceKernelOpen(path, O_RDONLY_ | O_DIRECTORY_, 0);
    if (fd < 0)
        return bfs_exists(path) ? bfs_remove(path) : 0;
    char buf[4096];
    int n;
    while ((n = sceKernelGetdents(fd, buf, sizeof(buf))) > 0) {
        for (int off = 0; off < n;) {
            KDirent *d = (KDirent *)(buf + off);
            if (d->d_reclen == 0)
                break;
            off += d->d_reclen;
            if (d->d_fileno == 0 || strcmp(d->d_name, ".") == 0 || strcmp(d->d_name, "..") == 0)
                continue;
            char child[1024];
            snprintf(child, sizeof(child), "%s/%s", path, d->d_name);
            if (d->d_type == DT_DIR_)
                bfs_remove_tree(child);
            else
                sceKernelUnlink(child);
        }
    }
    sceKernelClose(fd);
    return sceKernelRmdir(path) == 0 || !bfs_exists(path) ? 0 : -1;
}

int bfs_write_text(const char *path, const char *text)
{
    int fd = bfs_open_write(path);
    if (fd < 0)
        return -1;
    int rc = bfs_write_all(fd, text, strlen(text));
    bfs_close(fd);
    return rc;
}

int bfs_list(const char *path, void (*fn)(const char *name, int is_dir, void *ctx), void *ctx)
{
    int fd = sceKernelOpen(path, O_RDONLY_ | O_DIRECTORY_, 0);
    if (fd < 0)
        return -1;
    char buf[4096];
    int n;
    while ((n = sceKernelGetdents(fd, buf, sizeof(buf))) > 0) {
        for (int off = 0; off < n;) {
            KDirent *d = (KDirent *)(buf + off);
            if (d->d_reclen == 0)
                break;
            off += d->d_reclen;
            if (d->d_fileno == 0 || strcmp(d->d_name, ".") == 0 || strcmp(d->d_name, "..") == 0)
                continue;
            fn(d->d_name, d->d_type == DT_DIR_, ctx);
        }
    }
    sceKernelClose(fd);
    return 0;
}
