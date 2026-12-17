#include "install.h"

#include <stdio.h>
#include <string.h>

#include <orbis/libkernel.h>

#include "bfs.h"
#include "cmapi.h"
#include "https.h"
#include "log.h"
#include "unzip.h"

#define MAX_ZIP        (300ull << 20) // the largest map zip we accept
#define MAX_NAME_BYTES 240            // folder name, leaving room for " (99)" under the 255-byte limit
#define MAX_RECENT     512

static char g_recent[MAX_RECENT][41]; // lower-case hashes installed since the game started
static int g_recent_count;

void install_cleanup(void)
{
    if (bfs_exists(BSD_TMP_DIR)) {
        LOG("install: removing leftovers in %s", BSD_TMP_DIR);
        bfs_remove_tree(BSD_TMP_DIR);
    }
}

static void lower_hash(const char *in, char out[41])
{
    size_t i = 0;
    for (; i < 40 && in[i]; i++)
        out[i] = (in[i] >= 'A' && in[i] <= 'Z') ? (char)(in[i] + 32) : in[i];
    out[i] = 0;
}

int install_is_installed(const char *hash)
{
    char h[41];
    lower_hash(hash, h);
    for (int i = 0; i < g_recent_count; i++)
        if (strcmp(g_recent[i], h) == 0)
            return 1;
    return g_cm.has_hash && g_cm.has_hash(h);
}

// The PC folder name, cut to MAX_NAME_BYTES on a UTF-8 boundary with the closing ")" kept.
static void folder_name(const BsMap *map, char *out, size_t cap)
{
    char full[1024];
    size_t len = bs_folder_name(map, full, sizeof(full));
    if (len > MAX_NAME_BYTES) {
        size_t n = MAX_NAME_BYTES - 1;
        while (n && ((unsigned char)full[n] & 0xC0) == 0x80)
            n--;
        full[n] = ')';
        full[n + 1] = 0;
    }
    snprintf(out, cap, "%s", full);
}

typedef struct Download {
    int fd;
    uint64_t done;
    const HttpsResult *http; // https_get fills its Content-Length before the body arrives
    install_progress_fn progress;
    void *ctx;
    uint64_t last_report;
    int too_big;
} Download;

static int download_sink(void *ctx, const void *data, size_t size)
{
    Download *d = ctx;
    if (d->done + size > MAX_ZIP) {
        d->too_big = 1;
        return 1;
    }
    if (bfs_write_all(d->fd, data, size) != 0)
        return 1;
    d->done += size;
    if (d->progress && d->done - d->last_report >= 256 * 1024) {
        d->last_report = d->done;
        d->progress(d->ctx, INSTALL_DOWNLOADING, d->done, d->http->has_length ? d->http->length : 0);
    }
    return 0;
}

static int same_hash(const char *a, const char *b)
{
    char x[41], y[41];
    lower_hash(a, x);
    lower_hash(b, y);
    return strlen(x) == 40 && strcmp(x, y) == 0;
}

InstallStatus install_map(const BsMap *map, install_progress_fn progress, void *ctx, char *folder, size_t folder_cap,
                          char *err, size_t errcap)
{
    err[0] = 0;
    if (folder && folder_cap)
        folder[0] = 0;
    if (strlen(map->hash) != 40 || !map->download_url[0]) {
        snprintf(err, errcap, "BeatSaver has no download for this map");
        return INSTALL_FAILED;
    }
    if (install_is_installed(map->hash)) {
        LOG("install %s: already installed (%s)", map->key, map->hash);
        return INSTALL_ALREADY;
    }
    uint64_t t0 = sceKernelGetProcessTime();
    char hash[41], zip[256], stage[256];
    lower_hash(map->hash, hash);
    snprintf(zip, sizeof(zip), "%s/%s.zip", BSD_TMP_DIR, hash);
    snprintf(stage, sizeof(stage), "%s/%s", BSD_TMP_DIR, hash);
    bfs_mkdir(BSD_DATA_DIR);
    bfs_mkdir(BSD_TMP_DIR);
    bfs_remove_tree(stage);
    InstallStatus status = INSTALL_FAILED;

    // 1. Download
    HttpsResult r;
    Download d = {.fd = bfs_open_write(zip), .http = &r, .progress = progress, .ctx = ctx};
    if (d.fd < 0) {
        snprintf(err, errcap, "can't write to %s", BSD_TMP_DIR);
        goto out;
    }
    if (progress)
        progress(ctx, INSTALL_DOWNLOADING, 0, 0);
    https_get(map->download_url, download_sink, &d, &r);
    bfs_close(d.fd);
    if (r.rc != 0 || r.status != 200) {
        if (r.failed && strcmp(r.failed, "sink") == 0)
            snprintf(err, errcap, d.too_big ? "the map is too large" : "can't save the download (disk full?)");
        else if (r.status)
            snprintf(err, errcap, "download failed: HTTP %d", r.status);
        else
            snprintf(err, errcap, "download failed (0x%x%s)", (unsigned)r.rc, r.ssl_err ? ", secure connection" : "");
        goto out;
    }
    if (r.has_length && r.received != r.length) {
        snprintf(err, errcap, "download incomplete (%llu of %llu bytes)", (unsigned long long)r.received,
                 (unsigned long long)r.length);
        goto out;
    }
    uint64_t t_dl = sceKernelGetProcessTime();

    // 2. Unzip into the staging folder
    if (progress)
        progress(ctx, INSTALL_UNZIPPING, 0, r.received);
    if (bfs_mkdir(stage) != 0) {
        snprintf(err, errcap, "can't create %s", stage);
        goto out;
    }
    UnzipLimits limits = UNZIP_DEFAULT_LIMITS;
    UnzipResult u;
    if (unzip_flat(zip, stage, &limits, &u) != 0) {
        snprintf(err, errcap, "bad zip: %s", u.error);
        goto out;
    }
    bfs_remove(zip);
    uint64_t t_unzip = sceKernelGetProcessTime();

    // 3. The folder must hash to BeatSaver's version hash (same as SongCore's level id on PC)
    if (progress)
        progress(ctx, INSTALL_CHECKING, 0, 0);
    char got[41] = "";
    if (g_cm.map_hash(stage, got) != 0) {
        snprintf(err, errcap, "the map can't be read (no Info.dat?)");
        goto out;
    }
    if (!same_hash(got, hash)) {
        snprintf(err, errcap, "the map's files don't match BeatSaver's hash");
        LOG("install %s: hash %s, BeatSaver says %s", map->key, got, hash);
        goto out;
    }

    // 4. Into CustomLevels under the PC name (" (1)", " (2)", ... if taken, as on PC)
    char name[256], dest[512];
    folder_name(map, name, sizeof(name));
    bfs_mkdir(CUSTOM_LEVELS_DIR);
    snprintf(dest, sizeof(dest), "%s/%s", CUSTOM_LEVELS_DIR, name);
    for (int i = 1; bfs_exists(dest) && i < 100; i++)
        snprintf(dest, sizeof(dest), "%s/%s (%d)", CUSTOM_LEVELS_DIR, name, i);
    if (bfs_exists(dest) || bfs_rename(stage, dest) != 0) {
        snprintf(err, errcap, "can't move the map into CustomLevels");
        goto out;
    }
    if (g_recent_count < MAX_RECENT)
        memcpy(g_recent[g_recent_count++], hash, 41);

    // 5. Ask CustomMaps to rescan
    char request[128];
    snprintf(request, sizeof(request), "beatsaverdownloader %s\n", map->key);
    if (bfs_write_text(CM_RELOAD_REQUEST, request) != 0)
        LOG("install %s: can't write %s", map->key, CM_RELOAD_REQUEST);

    const char *installed_as = dest + strlen(CUSTOM_LEVELS_DIR) + 1;
    if (folder)
        snprintf(folder, folder_cap, "%s", installed_as);
    LOG("install %s: \"%s\": %llu bytes in %llu ms, unzipped %d files (%llu bytes) in %llu ms, total %llu ms",
        map->key, installed_as, (unsigned long long)r.received, (unsigned long long)((t_dl - t0) / 1000), u.files,
        (unsigned long long)u.bytes, (unsigned long long)((t_unzip - t_dl) / 1000),
        (unsigned long long)((sceKernelGetProcessTime() - t0) / 1000));
    if (progress)
        progress(ctx, INSTALL_DONE, 0, 0);
    status = INSTALL_OK;
out:
    if (status != INSTALL_OK) {
        LOG("install %s: %s", map->key, err);
        bfs_remove_tree(stage);
    }
    bfs_remove(zip);
    return status;
}
