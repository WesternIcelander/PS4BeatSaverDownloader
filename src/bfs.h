#pragma once
// File access for downloading and unzipping. PS4: bfs.c (sceKernel*). Host tests: tests/host/bfs_host.c (POSIX).
// Named bfs_ so the host test can link CustomMaps' fsys (fs_*) next to it.

#include <stddef.h>
#include <stdint.h>

int bfs_open_read(const char *path);  // fd or < 0
int bfs_open_write(const char *path); // creates or truncates; fd or < 0
int64_t bfs_read(int fd, void *buf, size_t len);
int64_t bfs_pread(int fd, void *buf, size_t len, uint64_t offset);
int bfs_write_all(int fd, const void *buf, size_t len); // 0 on success
void bfs_close(int fd);
int64_t bfs_size(int fd); // -1 on error

int bfs_exists(const char *path); // file or directory
int bfs_mkdir(const char *path);  // 0 on success or if it already exists
int bfs_rename(const char *from, const char *to);
int bfs_remove(const char *path);      // a file
int bfs_remove_tree(const char *path); // a directory and everything in it (no symlinks followed); 0 if gone
int bfs_write_text(const char *path, const char *text);
// Calls fn for each entry of a directory (not "." or ".."). 0, or -1 if it can't be opened.
int bfs_list(const char *path, void (*fn)(const char *name, int is_dir, void *ctx), void *ctx);
