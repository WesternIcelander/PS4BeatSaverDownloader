// POSIX version of src/bfs.h for host tests.
#define _GNU_SOURCE
#include "bfs.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int bfs_open_read(const char *path) { return open(path, O_RDONLY); }
int bfs_open_write(const char *path) { return open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666); }
int64_t bfs_read(int fd, void *buf, size_t len) { return read(fd, buf, len); }
int64_t bfs_pread(int fd, void *buf, size_t len, uint64_t offset) { return pread(fd, buf, len, (off_t)offset); }
void bfs_close(int fd) { close(fd); }

int bfs_write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int64_t bfs_size(int fd)
{
    struct stat st;
    return fstat(fd, &st) == 0 ? (int64_t)st.st_size : -1;
}

int bfs_exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

int bfs_mkdir(const char *path) { return mkdir(path, 0777) == 0 || bfs_exists(path) ? 0 : -1; }
int bfs_rename(const char *from, const char *to) { return rename(from, to); }
int bfs_remove(const char *path) { return unlink(path); }

int bfs_remove_tree(const char *path)
{
    DIR *d = opendir(path);
    if (!d)
        return bfs_exists(path) ? unlink(path) : 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        char child[1024];
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode))
            bfs_remove_tree(child);
        else
            unlink(child);
    }
    closedir(d);
    return rmdir(path) == 0 || !bfs_exists(path) ? 0 : -1;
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
    DIR *d = opendir(path);
    if (!d)
        return -1;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        char child[1024];
        struct stat st;
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        fn(e->d_name, lstat(child, &st) == 0 && S_ISDIR(st.st_mode), ctx);
    }
    closedir(d);
    return 0;
}
