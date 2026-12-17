#include "install.h"

#include <stdio.h>
#include <stdlib.h>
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
static volatile char g_recent_seen[MAX_RECENT]; // CustomMaps has listed it since: its answer counts from then on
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
    int listed = g_cm.has_hash && g_cm.has_hash(h);
    // Installed this session but not listed by CustomMaps yet (it reloads a moment later): installed. Once CustomMaps
    // has listed it, only CustomMaps counts, so a map deleted since (its delete button) is no longer "installed".
    for (int i = 0; i < __atomic_load_n(&g_recent_count, __ATOMIC_ACQUIRE); i++)
        if (strcmp(g_recent[i], h) == 0) {
            if (listed)
                g_recent_seen[i] = 1;
            else if (!g_recent_seen[i])
                return 1;
        }
    return listed;
}

// A folder name cut to MAX_NAME_BYTES on a UTF-8 boundary; a closing ")" (PC names) is kept.
static void cut_name(char *name)
{
    size_t len = strlen(name);
    if (len <= MAX_NAME_BYTES)
        return;
    int paren = name[len - 1] == ')';
    size_t n = MAX_NAME_BYTES - (paren ? 1 : 0);
    while (n && ((unsigned char)name[n] & 0xC0) == 0x80)
        n--;
    if (paren)
        name[n++] = ')';
    name[n] = 0;
}

// The PC folder name of a BeatSaver map.
static void folder_name(const BsMap *map, char *out, size_t cap)
{
    char full[1024];
    bs_folder_name(map, full, sizeof(full));
    cut_name(full);
    snprintf(out, cap, "%s", full);
}

// For a map that isn't on BeatSaver: "<song name> - <mapper>" from its Info.dat (v2: _songName, _levelAuthorName;
// v4: song.title, beatmapAuthors.mappers[0]), else "map <hash>".
static void info_dat_name(const char *stage, const char *hash, char *out, size_t cap)
{
    char path[300], song[256] = "", mapper[128] = "";
    snprintf(path, sizeof(path), "%s/Info.dat", stage);
    int fd = bfs_open_read(path);
    if (fd < 0) {
        snprintf(path, sizeof(path), "%s/info.dat", stage);
        fd = bfs_open_read(path);
    }
    int64_t size = fd >= 0 ? bfs_size(fd) : -1;
    if (size > 0 && size < 4 * 1024 * 1024) {
        char *text = malloc((size_t)size);
        CmJson *json = NULL;
        char jerr[64];
        if (text && bfs_read(fd, text, (size_t)size) == size)
            json = g_cm.json_parse(text, (size_t)size, jerr, sizeof(jerr));
        const CmJsonNode *root = json ? g_cm.json_root(json) : NULL, *n;
        if (root) {
            if ((n = g_cm.json_get(root, "_songName")) && n->type == CM_JSON_STRING)
                snprintf(song, sizeof(song), "%s", n->str);
            if ((n = g_cm.json_get(root, "_levelAuthorName")) && n->type == CM_JSON_STRING)
                snprintf(mapper, sizeof(mapper), "%s", n->str);
            const CmJsonNode *s4 = g_cm.json_get(root, "song"), *a4 = g_cm.json_get(root, "beatmapAuthors");
            if (!song[0] && s4 && (n = g_cm.json_get(s4, "title")) && n->type == CM_JSON_STRING)
                snprintf(song, sizeof(song), "%s", n->str);
            if (!mapper[0] && a4 && (n = g_cm.json_get(a4, "mappers")) && n->child && n->child->type == CM_JSON_STRING)
                snprintf(mapper, sizeof(mapper), "%s", n->child->str);
        }
        if (json)
            g_cm.json_free(json);
        free(text);
    }
    if (fd >= 0)
        bfs_close(fd);
    char raw[512];
    if (song[0])
        snprintf(raw, sizeof(raw), mapper[0] ? "%s - %s" : "%s", song, mapper);
    else
        snprintf(raw, sizeof(raw), "map %.8s", hash);
    char clean[512];
    bs_sanitize_name(raw, clean, sizeof(clean));
    cut_name(clean);
    snprintf(out, cap, "%s", clean[0] ? clean : "map");
}

typedef struct Download {
    int fd;
    uint64_t done;
    const HttpsResult *http; // https_get fills its Content-Length before the body arrives
    install_progress_fn progress;
    void *ctx;
    uint64_t last_report;
    int too_big;
    int cancelled;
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
        if (d->progress(d->ctx, INSTALL_DOWNLOADING, d->done, d->http->has_length ? d->http->length : 0)) {
            d->cancelled = 1;
            return 1;
        }
    }
    return 0;
}

static int is_hash(const char *h)
{
    if (!h || strlen(h) != 40)
        return 0;
    for (const char *p = h; *p; p++)
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')))
            return 0;
    return 1;
}

static int same_hash(const char *a, const char *b)
{
    char x[41], y[41];
    lower_hash(a, x);
    lower_hash(b, y);
    return strlen(x) == 40 && strcmp(x, y) == 0;
}

// Download `url`, unzip into a staging folder, check the hash (against `expected` if given), name the folder (from
// `meta` if given, else BeatSaver by hash, else Info.dat), move it into CustomLevels and ask CustomMaps to reload.
static InstallStatus install_core(const char *what, const char *url, const char *expected, const BsMap *meta,
                                  install_progress_fn progress, void *ctx, InstallOut *out, char *err, size_t errcap)
{
    static unsigned g_stage_counter;
    uint64_t t0 = sceKernelGetProcessTime();
    char zip[256], stage[256], tag[48];
    if (expected)
        lower_hash(expected, tag);
    else
        snprintf(tag, sizeof(tag), "url-%u", ++g_stage_counter);
    snprintf(zip, sizeof(zip), "%s/%s.zip", BSD_TMP_DIR, tag);
    snprintf(stage, sizeof(stage), "%s/%s", BSD_TMP_DIR, tag);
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
    if (progress && progress(ctx, INSTALL_DOWNLOADING, 0, 0)) {
        snprintf(err, errcap, "cancelled");
        goto out;
    }
    https_get(url, download_sink, &d, &r);
    bfs_close(d.fd);
    if (r.rc != 0 || r.status != 200) {
        if (d.cancelled)
            snprintf(err, errcap, "cancelled");
        else if (r.failed && strcmp(r.failed, "sink") == 0)
            snprintf(err, errcap, d.too_big ? "the map is too large" : "can't save the download (disk full?)");
        else if (r.status == 429)
            snprintf(err, errcap, "BeatSaver asks to slow down (HTTP 429)");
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
    if (progress && progress(ctx, INSTALL_UNZIPPING, 0, r.received)) {
        snprintf(err, errcap, "cancelled");
        goto out;
    }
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

    // 3. The folder's SongCore hash (BeatSaver's version hash, the level id on PC)
    if (progress && progress(ctx, INSTALL_CHECKING, 0, 0)) {
        snprintf(err, errcap, "cancelled");
        goto out;
    }
    char got[41] = "", hash[41];
    if (g_cm.map_hash(stage, got) != 0) {
        snprintf(err, errcap, "the map can't be read (no Info.dat?)");
        goto out;
    }
    lower_hash(got, hash);
    if (out)
        memcpy(out->hash, hash, 41); // the zip's own hash, also when it isn't the one expected
    if (expected && !same_hash(hash, expected)) {
        snprintf(err, errcap, "the map's files don't match the expected hash");
        LOG("install %s: hash %s, expected %s", what, hash, expected);
        goto out;
    }
    if (!expected && install_is_installed(hash)) {
        LOG("install %s: already installed (%s)", what, hash);
        status = INSTALL_ALREADY;
        goto out;
    }

    // 4. Into CustomLevels: the PC name (" (1)", " (2)", ... if taken, as on PC)
    char name[256], dest[512];
    BsMap *found = NULL;
    if (meta) {
        folder_name(meta, name, sizeof(name));
    } else {
        static BsMap lookup; // one install at a time
        char lerr[120];
        int rc = bs_get_map_by_hash(hash, &lookup, lerr, sizeof(lerr));
        for (int retry = 0; retry < 2 && rc != 0 && strstr(lerr, "HTTP 429"); retry++) {
            LOG("install %s: name lookup: BeatSaver asks to slow down: waiting 10 s", what);
            sceKernelUsleep(10 * 1000 * 1000);
            rc = bs_get_map_by_hash(hash, &lookup, lerr, sizeof(lerr));
        }
        if (rc != 0 && strstr(lerr, "HTTP 429")) { // a wrong folder name would stay: fail, the caller may try again
            snprintf(err, errcap, "%s", lerr);
            goto out;
        }
        if (rc == 0) {
            found = &lookup;
            folder_name(found, name, sizeof(name));
        } else {
            LOG("install %s: not on BeatSaver (%s): named from Info.dat", what, lerr);
            info_dat_name(stage, hash, name, sizeof(name));
        }
    }
    bfs_mkdir(CUSTOM_LEVELS_DIR);
    snprintf(dest, sizeof(dest), "%s/%s", CUSTOM_LEVELS_DIR, name);
    for (int i = 1; bfs_exists(dest) && i < 100; i++)
        snprintf(dest, sizeof(dest), "%s/%s (%d)", CUSTOM_LEVELS_DIR, name, i);
    if (bfs_exists(dest) || bfs_rename(stage, dest) != 0) {
        snprintf(err, errcap, "can't move the map into CustomLevels");
        goto out;
    }
    if (g_recent_count < MAX_RECENT) {
        memcpy(g_recent[g_recent_count], hash, 41);
        g_recent_seen[g_recent_count] = 0;
        __atomic_store_n(&g_recent_count, g_recent_count + 1, __ATOMIC_RELEASE);
    }

    // 5. Ask CustomMaps to rescan
    int reload = g_cm.request_reload();
    if (reload != 0)
        LOG("install %s: custommaps_request_reload -> %d", what, reload);

    const char *installed_as = dest + strlen(CUSTOM_LEVELS_DIR) + 1;
    if (out)
        snprintf(out->folder, sizeof(out->folder), "%s", installed_as);
    LOG("install %s: \"%s\": %llu bytes in %llu ms, unzipped %d files (%llu bytes) in %llu ms, total %llu ms", what,
        installed_as, (unsigned long long)r.received, (unsigned long long)((t_dl - t0) / 1000), u.files,
        (unsigned long long)u.bytes, (unsigned long long)((t_unzip - t_dl) / 1000),
        (unsigned long long)((sceKernelGetProcessTime() - t0) / 1000));
    if (progress)
        (void)progress(ctx, INSTALL_DONE, 0, 0); // too late to cancel
    status = INSTALL_OK;
out:
    if (status == INSTALL_FAILED)
        LOG("install %s: %s", what, err);
    if (status != INSTALL_OK)
        bfs_remove_tree(stage);
    bfs_remove(zip);
    return status;
}

InstallStatus install_map(const BsMap *map, install_progress_fn progress, void *ctx, InstallOut *out, char *err,
                          size_t errcap)
{
    err[0] = 0;
    if (out)
        memset(out, 0, sizeof(*out));
    if (!is_hash(map->hash) || !map->download_url[0]) {
        snprintf(err, errcap, "BeatSaver has no download for this map");
        return INSTALL_FAILED;
    }
    if (out)
        lower_hash(map->hash, out->hash);
    if (install_is_installed(map->hash)) {
        LOG("install %s: already installed (%s)", map->key, map->hash);
        return INSTALL_ALREADY;
    }
    return install_core(map->key, map->download_url, map->hash, map, progress, ctx, out, err, errcap);
}

InstallStatus install_url(const char *url, const char *expected_hash, install_progress_fn progress, void *ctx,
                          InstallOut *out, char *err, size_t errcap)
{
    err[0] = 0;
    if (out)
        memset(out, 0, sizeof(*out));
    if (!url || (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0) || strlen(url) >= 1024) {
        snprintf(err, errcap, "only http:// and https:// URLs are accepted");
        return INSTALL_FAILED;
    }
    if (expected_hash && expected_hash[0]) {
        if (!is_hash(expected_hash)) {
            snprintf(err, errcap, "the expected hash isn't 40 hex digits");
            return INSTALL_FAILED;
        }
        if (out)
            lower_hash(expected_hash, out->hash);
        if (install_is_installed(expected_hash)) {
            LOG("install %s: already installed (%s)", url, expected_hash);
            return INSTALL_ALREADY;
        }
    } else {
        expected_hash = NULL;
    }
    return install_core(url, url, expected_hash, NULL, progress, ctx, out, err, errcap);
}
