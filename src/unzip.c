#include "unzip.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bfs.h"
#include "miniz_tinfl.h"

#define EOCD_SIG    0x06054b50u
#define CDIR_SIG    0x02014b50u
#define LOCAL_SIG   0x04034b50u
#define EOCD_SIZE   22
#define MAX_COMMENT 0xFFFF
#define MAX_CDIR    (8u << 20)
#define IN_CHUNK    (64 * 1024)

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static uint32_t g_crc_table[256];

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
    if (!g_crc_table[1]) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            g_crc_table[i] = c;
        }
    }
    crc = ~crc;
    while (n--)
        crc = g_crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static int fail(UnzipResult *res, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(res->error, sizeof(res->error), fmt, args);
    va_end(args);
    return -1;
}

typedef struct Entry {
    char name[256];      // flattened file name
    uint16_t flags, method;
    uint32_t crc, csize, usize, local_offset;
} Entry;

// The part after the last '/' or '\'; empty for directories. Returns 0 if the name must be skipped.
static int flat_name(const uint8_t *raw, size_t len, char *out, size_t cap)
{
    size_t start = 0;
    for (size_t i = 0; i < len; i++) {
        if (raw[i] == 0)
            return 0; // a NUL inside the name: not a real file name
        if (raw[i] == '/' || raw[i] == '\\')
            start = i + 1;
    }
    size_t n = len - start;
    if (n == 0 || n >= cap)
        return 0;
    memcpy(out, raw + start, n);
    out[n] = 0;
    return strcmp(out, ".") != 0 && strcmp(out, "..") != 0;
}

// Copies or inflates one entry from the zip into out_fd, checking size and CRC.
static int extract(int zip_fd, uint64_t data_off, const Entry *e, int out_fd, uint8_t *in, uint8_t *dict,
                   tinfl_decompressor *inf, UnzipResult *res)
{
    uint64_t remaining = e->csize, written = 0;
    uint32_t crc = 0;
    if (e->method == 0) {
        if (e->csize != e->usize)
            return fail(res, "%s: stored entry with different sizes", e->name);
        while (remaining) {
            size_t n = remaining < IN_CHUNK ? (size_t)remaining : IN_CHUNK;
            if (bfs_pread(zip_fd, in, n, data_off) != (int64_t)n)
                return fail(res, "%s: zip truncated", e->name);
            if (bfs_write_all(out_fd, in, n) != 0)
                return fail(res, "%s: can't write (disk full?)", e->name);
            crc = crc32_update(crc, in, n);
            data_off += n;
            remaining -= n;
            written += n;
        }
    } else {
        tinfl_init(inf);
        size_t in_pos = 0, in_avail = 0, dict_ofs = 0;
        for (;;) {
            if (in_avail == 0 && remaining) {
                size_t n = remaining < IN_CHUNK ? (size_t)remaining : IN_CHUNK;
                if (bfs_pread(zip_fd, in, n, data_off) != (int64_t)n)
                    return fail(res, "%s: zip truncated", e->name);
                data_off += n;
                remaining -= n;
                in_pos = 0;
                in_avail = n;
            }
            size_t in_bytes = in_avail, out_bytes = TINFL_LZ_DICT_SIZE - dict_ofs;
            tinfl_status status = tinfl_decompress(inf, in + in_pos, &in_bytes, dict, dict + dict_ofs, &out_bytes,
                                                   remaining ? TINFL_FLAG_HAS_MORE_INPUT : 0);
            in_pos += in_bytes;
            in_avail -= in_bytes;
            if (out_bytes) {
                written += out_bytes;
                if (written > e->usize)
                    return fail(res, "%s: more data than the zip says", e->name);
                if (bfs_write_all(out_fd, dict + dict_ofs, out_bytes) != 0)
                    return fail(res, "%s: can't write (disk full?)", e->name);
                crc = crc32_update(crc, dict + dict_ofs, out_bytes);
                dict_ofs = (dict_ofs + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
            }
            if (status == TINFL_STATUS_DONE)
                break;
            if (status < 0)
                return fail(res, "%s: corrupt data", e->name);
            if (status == TINFL_STATUS_NEEDS_MORE_INPUT && in_avail == 0 && remaining == 0)
                return fail(res, "%s: compressed data ends early", e->name);
        }
    }
    if (written != e->usize)
        return fail(res, "%s: %llu bytes, the zip says %u", e->name, (unsigned long long)written, e->usize);
    if (crc != e->crc)
        return fail(res, "%s: CRC mismatch", e->name);
    res->bytes += written;
    return 0;
}

int unzip_flat(const char *zip_path, const char *dest, const UnzipLimits *limits, UnzipResult *res)
{
    memset(res, 0, sizeof(*res));
    int fd = bfs_open_read(zip_path);
    if (fd < 0)
        return fail(res, "can't open the zip");
    uint8_t *cdir = NULL, *tail = NULL, *in = NULL, *dict = NULL;
    tinfl_decompressor *inf = NULL;
    int rc = -1;

    int64_t size = bfs_size(fd);
    if (size < EOCD_SIZE) {
        fail(res, "not a zip (too small)");
        goto out;
    }
    // End of central directory: the last EOCD signature within the last 22 + 65535 bytes.
    size_t tail_len = (size_t)(size < EOCD_SIZE + MAX_COMMENT ? size : EOCD_SIZE + MAX_COMMENT);
    tail = malloc(tail_len);
    if (!tail || bfs_pread(fd, tail, tail_len, (uint64_t)size - tail_len) != (int64_t)tail_len) {
        fail(res, "can't read the zip");
        goto out;
    }
    const uint8_t *eocd = NULL;
    for (size_t i = tail_len - EOCD_SIZE + 1; i-- > 0;)
        if (le32(tail + i) == EOCD_SIG) {
            eocd = tail + i;
            break;
        }
    if (!eocd) {
        fail(res, "not a zip (no central directory)");
        goto out;
    }
    uint64_t eocd_pos = (uint64_t)size - tail_len + (uint64_t)(eocd - tail);
    uint16_t entries = le16(eocd + 10);
    uint32_t cdir_size = le32(eocd + 12), cdir_off = le32(eocd + 16);
    if (entries == 0xFFFF || cdir_size == 0xFFFFFFFFu || cdir_off == 0xFFFFFFFFu) {
        fail(res, "zip64 is not supported");
        goto out;
    }
    if (le16(eocd + 4) != 0 || le16(eocd + 6) != 0 || le16(eocd + 8) != entries) {
        fail(res, "multi-part zips are not supported");
        goto out;
    }
    if ((uint64_t)cdir_off + cdir_size > eocd_pos || cdir_size > MAX_CDIR) {
        fail(res, "bad central directory");
        goto out;
    }
    if (entries > limits->max_entries) {
        fail(res, "too many files (%u)", entries);
        goto out;
    }
    cdir = malloc(cdir_size ? cdir_size : 1);
    in = malloc(IN_CHUNK);
    dict = malloc(TINFL_LZ_DICT_SIZE);
    inf = malloc(sizeof(*inf));
    if (!cdir || !in || !dict || !inf) {
        fail(res, "out of memory");
        goto out;
    }
    if (bfs_pread(fd, cdir, cdir_size, cdir_off) != (int64_t)cdir_size) {
        fail(res, "can't read the central directory");
        goto out;
    }

    uint64_t total = 0;
    size_t pos = 0;
    for (unsigned i = 0; i < entries; i++) {
        if (pos + 46 > cdir_size || le32(cdir + pos) != CDIR_SIG) {
            fail(res, "bad central directory entry %u", i);
            goto out;
        }
        const uint8_t *h = cdir + pos;
        Entry e;
        e.flags = le16(h + 8);
        e.method = le16(h + 10);
        e.crc = le32(h + 16);
        e.csize = le32(h + 20);
        e.usize = le32(h + 24);
        uint16_t name_len = le16(h + 28), extra_len = le16(h + 30), comment_len = le16(h + 32);
        e.local_offset = le32(h + 42);
        if (pos + 46 + name_len + extra_len + comment_len > cdir_size) {
            fail(res, "bad central directory entry %u", i);
            goto out;
        }
        int keep = flat_name(h + 46, name_len, e.name, sizeof(e.name));
        pos += 46u + name_len + extra_len + comment_len;
        if (!keep) {
            res->skipped++;
            continue;
        }
        if (e.flags & 1) {
            fail(res, "%s: encrypted", e.name);
            goto out;
        }
        if (e.method != 0 && e.method != 8) {
            fail(res, "%s: compression method %u is not supported", e.name, e.method);
            goto out;
        }
        if (e.csize == 0xFFFFFFFFu || e.usize == 0xFFFFFFFFu || e.local_offset == 0xFFFFFFFFu) {
            fail(res, "%s: zip64 is not supported", e.name);
            goto out;
        }
        if (e.usize > limits->max_file || (total += e.usize) > limits->max_total) {
            fail(res, "%s: too large", e.name);
            goto out;
        }
        uint8_t local[30];
        if (bfs_pread(fd, local, sizeof(local), e.local_offset) != (int64_t)sizeof(local) ||
            le32(local) != LOCAL_SIG) {
            fail(res, "%s: bad local header", e.name);
            goto out;
        }
        uint64_t data_off = (uint64_t)e.local_offset + 30 + le16(local + 26) + le16(local + 28);
        if (data_off + e.csize > cdir_off) {
            fail(res, "%s: data overlaps the central directory", e.name);
            goto out;
        }
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dest, e.name);
        if (bfs_exists(path)) { // PC: an existing file is not overwritten
            res->skipped++;
            continue;
        }
        int out_fd = bfs_open_write(path);
        if (out_fd < 0) {
            fail(res, "%s: can't create the file", e.name);
            goto out;
        }
        int ok = extract(fd, data_off, &e, out_fd, in, dict, inf, res) == 0;
        bfs_close(out_fd);
        if (!ok)
            goto out;
        res->files++;
    }
    if (res->files == 0) {
        fail(res, "the zip has no files");
        goto out;
    }
    rc = 0;
out:
    free(inf);
    free(dict);
    free(in);
    free(cdir);
    free(tail);
    bfs_close(fd);
    return rc;
}
