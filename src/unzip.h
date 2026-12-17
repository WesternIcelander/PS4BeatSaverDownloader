#pragma once
// Unzips a map zip into one folder, as PC BeatSaverDownloader does (ZipArchiveEntry.Name): every entry goes to
// <dest>/<its file name>, directories in the zip are dropped, and a name that already exists is not overwritten.
// So no entry can write outside dest. Stored and deflate entries only; CRC and sizes are checked; no zip64, no
// encryption. Streams through miniz's tinfl with a 32 KB window, so memory use doesn't grow with file size.

#include <stdint.h>

typedef struct UnzipLimits {
    int max_entries;
    uint64_t max_file;  // uncompressed bytes per entry
    uint64_t max_total; // uncompressed bytes in all
} UnzipLimits;

#define UNZIP_DEFAULT_LIMITS {4096, 512ull << 20, 1024ull << 20}

typedef struct UnzipResult {
    int files;          // files written
    int skipped;        // directories, empty or "."/".." names, duplicates
    uint64_t bytes;     // uncompressed bytes written
    char error[160];    // empty on success
} UnzipResult;

// dest must exist. Returns 0 on success; on failure res->error says why (files already written stay: the caller
// unzips into a staging folder and deletes it).
int unzip_flat(const char *zip_path, const char *dest, const UnzipLimits *limits, UnzipResult *res);
