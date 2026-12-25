#include "playlist.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <orbis/libkernel.h>

#include "beatsaver.h"
#include "bfs.h"
#include "cmapi.h"
#include "install.h"
#include "log.h"

#define MAX_PL     8 // playlist requests kept; slot = id % MAX_PL
#define CDN_ZIP    "%s/%s.zip" // any version of a BeatSaver map, by hash, on bs_cdn_base()
#define BS_PL_URL  "https://api.beatsaver.com/"

typedef struct {
    int id; // 0: never used
    char url[1024];
    int cancel;
    BeatSaverDownloaderPlaylistStatus st;
} PlRequest;

static PlRequest g_pl[MAX_PL];
static int g_next_id = 1;
static OrbisPthreadMutex g_lock;
static volatile int g_ok;

// The worker's own: the playlist being worked through.
static int g_cur_id;
static BsPlaylistSong *g_songs;
static int g_song_count;

static int finished(int state)
{
    return state == BEATSAVERDOWNLOADER_INSTALLED || state == BEATSAVERDOWNLOADER_FAILED ||
           state == BEATSAVERDOWNLOADER_CANCELLED;
}

int playlist_init(void)
{
    if (scePthreadMutexInit(&g_lock, NULL, "bsd_playlist") != 0) {
        LOG("playlist: mutex init failed");
        return -1;
    }
    __atomic_store_n(&g_ok, 1, __ATOMIC_RELEASE);
    return 0;
}

static int is_local(const char *url) { return strncmp(url, PLAYLISTS_DIR "/", sizeof(PLAYLISTS_DIR)) == 0; }

int playlist_request(const char *url)
{
    // A local path may hold spaces ("BeatSaver - Curator's Picks.bplist"), a URL may not.
    if (!url || strlen(url) >= sizeof(g_pl[0].url) || strchr(url, '\n') || strchr(url, '\r'))
        return BEATSAVERDOWNLOADER_ERR_ARGUMENT;
    if (is_local(url) ? strstr(url, "/..") != NULL
                      : (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0) || strchr(url, ' '))
        return BEATSAVERDOWNLOADER_ERR_ARGUMENT;
    if (!__atomic_load_n(&g_ok, __ATOMIC_ACQUIRE))
        return BEATSAVERDOWNLOADER_ERR_NOT_RUNNING;
    scePthreadMutexLock(&g_lock);
    int id = 0;
    for (int i = 0; i < MAX_PL && !id; i++)
        if (g_pl[i].id && !finished(g_pl[i].st.state) && strcmp(g_pl[i].url, url) == 0)
            id = g_pl[i].id;
    if (!id) {
        PlRequest *r = &g_pl[g_next_id % MAX_PL];
        if (r->id && !finished(r->st.state)) {
            id = BEATSAVERDOWNLOADER_ERR_FULL;
        } else {
            memset(r, 0, sizeof(*r));
            r->id = id = g_next_id++;
            snprintf(r->url, sizeof(r->url), "%s", url);
            r->st.size = sizeof(r->st);
            r->st.state = BEATSAVERDOWNLOADER_QUEUED;
            LOG("playlist: #%d %s", id, url);
        }
    }
    scePthreadMutexUnlock(&g_lock);
    return id;
}

int playlist_status(int id, BeatSaverDownloaderPlaylistStatus *status)
{
    if (id <= 0 || !status || status->size < sizeof(*status) || !g_ok)
        return -1;
    int rc = -1;
    scePthreadMutexLock(&g_lock);
    PlRequest *r = &g_pl[id % MAX_PL];
    if (r->id == id) {
        *status = r->st;
        rc = 0;
    }
    scePthreadMutexUnlock(&g_lock);
    return rc;
}

int playlist_cancel(int id)
{
    if (id <= 0 || !g_ok)
        return -1;
    int rc = -1;
    scePthreadMutexLock(&g_lock);
    PlRequest *r = &g_pl[id % MAX_PL];
    if (r->id == id && !finished(r->st.state)) {
        r->cancel = 1;
        if (r->st.state == BEATSAVERDOWNLOADER_QUEUED) {
            r->st.state = BEATSAVERDOWNLOADER_CANCELLED;
            snprintf(r->st.error, sizeof(r->st.error), "cancelled");
        }
        rc = 0;
        LOG("playlist: #%d cancel", id);
    }
    scePthreadMutexUnlock(&g_lock);
    return rc;
}

void playlist_path(const char *url, const char *title, char *out, size_t cap)
{
    char name[200];
    bs_sanitize_name(title && title[0] ? title : "Playlist", name, sizeof(name));
    if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        snprintf(name, sizeof(name), "Playlist");
    size_t api = strlen(bs_api_base()); // BeatSaver (or the test API standing in for it)
    if (strncmp(url, BS_PL_URL, strlen(BS_PL_URL)) == 0 || (strncmp(url, bs_api_base(), api) == 0 && url[api] == '/'))
        snprintf(out, cap, PLAYLISTS_DIR "/BeatSaver/BeatSaver - %s.bplist", name);
    else
        snprintf(out, cap, PLAYLISTS_DIR "/%s.bplist", name);
}

// --- Worker ------------------------------------------------------------------------------------------------------

static PlRequest *slot(int id) { return &g_pl[id % MAX_PL]; } // under the lock; check ->id

static int is_cancelled(int id)
{
    scePthreadMutexLock(&g_lock);
    int c = slot(id)->id == id && slot(id)->cancel;
    scePthreadMutexUnlock(&g_lock);
    return c;
}

static void end(int id, int state, const char *error)
{
    scePthreadMutexLock(&g_lock);
    PlRequest *r = slot(id);
    if (id > 0 && r->id == id) {
        r->st.state = state;
        r->st.current[0] = 0;
        r->st.map_done = r->st.map_total = 0;
        if (error)
            snprintf(r->st.error, sizeof(r->st.error), "%s", error);
        LOG("playlist: #%d \"%s\": %s (%d maps: %d installed, %d already, %d failed, %d skipped)%s%s", id, r->st.title,
            state == BEATSAVERDOWNLOADER_INSTALLED ? "done" : state == BEATSAVERDOWNLOADER_CANCELLED ? "cancelled" : "FAILED",
            r->st.maps, r->st.installed, r->st.already, r->st.failed, r->st.skipped, r->st.error[0] ? ": " : "",
            r->st.error);
    }
    scePthreadMutexUnlock(&g_lock);
    free(g_songs);
    g_songs = NULL;
    g_song_count = 0;
    g_cur_id = 0;
}

static int write_file(const char *path, const char *data, size_t len)
{
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    int fd = bfs_open_write(tmp);
    if (fd < 0)
        return -1;
    int rc = bfs_write_all(fd, data, len);
    bfs_close(fd);
    if (rc == 0) { // whole files only: CustomMaps may be reading the folder
        bfs_remove(path);
        rc = bfs_rename(tmp, path);
    }
    if (rc != 0)
        bfs_remove(tmp);
    return rc;
}

#define MAX_LOCAL_BYTES (16 * 1024 * 1024) // as CustomMaps reads them (covers make big files)

// A whole file into a malloc'd, NUL-terminated buffer. 0 on success.
static int read_whole(const char *path, char **data, size_t *len)
{
    *data = NULL;
    *len = 0;
    int fd = bfs_open_read(path);
    if (fd < 0)
        return -1;
    int64_t size = bfs_size(fd);
    char *buf = size >= 0 && size <= MAX_LOCAL_BYTES ? malloc((size_t)size + 1) : NULL;
    int rc = -1;
    if (buf && bfs_pread(fd, buf, (size_t)size, 0) == size) {
        buf[size] = 0;
        *data = buf;
        *len = (size_t)size;
        buf = NULL;
        rc = 0;
    }
    free(buf);
    bfs_close(fd);
    return rc;
}

// A playlist already on the console: read it, nothing to save. 0 on success (g_songs filled).
static int open_local(const PlRequest *job)
{
    char err[160] = "", title[128] = "";
    char *data;
    size_t len;
    if (read_whole(job->url, &data, &len) != 0) {
        end(job->id, BEATSAVERDOWNLOADER_FAILED, "can't read the playlist file");
        return -1;
    }
    int rc = bs_parse_bplist(data, len, title, sizeof(title), NULL, 0, &g_songs, &g_song_count, err, sizeof(err));
    free(data);
    if (rc != 0) {
        end(job->id, BEATSAVERDOWNLOADER_FAILED, err[0] ? err : "not a playlist");
        return -1;
    }
    LOG("playlist: #%d \"%s\": %d songs (on the console)", job->id, title, g_song_count);
    scePthreadMutexLock(&g_lock);
    PlRequest *r = slot(job->id);
    if (r->id == job->id) {
        snprintf(r->st.title, sizeof(r->st.title), "%s", title);
        snprintf(r->st.file, sizeof(r->st.file), "%s", job->url);
        r->st.maps = g_song_count;
        r->st.state = BEATSAVERDOWNLOADER_DOWNLOADING;
    }
    scePthreadMutexUnlock(&g_lock);
    return 0;
}

// Fetches and saves the playlist. 0 on success (g_songs filled).
static int fetch(const PlRequest *job)
{
    if (is_local(job->url))
        return open_local(job);
    char err[160] = "", title[128] = "", path[256];
    char *data = NULL;
    size_t len = 0;
    int got = bs_get_raw(job->url, &data, &len, err, sizeof(err));
    for (int retry = 0; retry < 2 && got != 0 && strstr(err, "429") && !is_cancelled(job->id); retry++) {
        LOG("playlist: #%d: BeatSaver asks to slow down: waiting 10 s", job->id);
        sceKernelUsleep(10 * 1000 * 1000);
        got = bs_get_raw(job->url, &data, &len, err, sizeof(err));
    }
    if (got != 0 ||
        bs_parse_bplist(data, len, title, sizeof(title), NULL, 0, &g_songs, &g_song_count, err, sizeof(err)) != 0) {
        free(data);
        end(job->id, BEATSAVERDOWNLOADER_FAILED, err[0] ? err : "can't fetch the playlist");
        return -1;
    }
    playlist_path(job->url, title, path, sizeof(path));
    bfs_mkdir(PLAYLISTS_DIR);
    bfs_mkdir(PLAYLISTS_DIR "/BeatSaver");
    int wrc = write_file(path, data, len);
    free(data);
    if (wrc != 0) {
        end(job->id, BEATSAVERDOWNLOADER_FAILED, "can't save the playlist");
        return -1;
    }
    LOG("playlist: #%d \"%s\": %d songs, saved as %s", job->id, title, g_song_count, path);
    g_cm.request_reload(); // the new pack shows up now, its maps as they come
    scePthreadMutexLock(&g_lock);
    PlRequest *r = slot(job->id);
    if (r->id == job->id) {
        snprintf(r->st.title, sizeof(r->st.title), "%s", title);
        snprintf(r->st.file, sizeof(r->st.file), "%s", path);
        r->st.maps = g_song_count;
        r->st.state = BEATSAVERDOWNLOADER_DOWNLOADING;
    }
    scePthreadMutexUnlock(&g_lock);
    return 0;
}

static int on_progress(void *ctx, InstallPhase phase, uint64_t done, uint64_t total)
{
    int id = (int)(intptr_t)ctx;
    scePthreadMutexLock(&g_lock);
    PlRequest *r = slot(id);
    int cancel = r->id == id && r->cancel;
    if (r->id == id && phase == INSTALL_DOWNLOADING) {
        r->st.map_done = done;
        r->st.map_total = total;
    }
    scePthreadMutexUnlock(&g_lock);
    return cancel;
}

// Installs song i of the current playlist; counts the result.
static void install_song(int id, int i)
{
    const BsPlaylistSong *s = &g_songs[i];
    scePthreadMutexLock(&g_lock);
    PlRequest *r = slot(id);
    if (r->id == id) {
        snprintf(r->st.current, sizeof(r->st.current), "%s", s->name[0] ? s->name : s->key[0] ? s->key : s->hash);
        r->st.map_done = r->st.map_total = 0;
    }
    scePthreadMutexUnlock(&g_lock);

    int outcome; // 0 installed, 1 already, 2 failed, 3 skipped
    char err[160] = "";
    if (!s->hash[0] && !s->key[0]) {
        outcome = 3;
    } else if (s->hash[0] && install_is_installed(s->hash)) {
        outcome = 1;
    } else {
        InstallStatus st = INSTALL_FAILED;
        void *ctx = (void *)(intptr_t)id;
        for (int attempt = 0; attempt < 3; attempt++) { // BeatSaver says "slow down" (429): wait, at most twice
            err[0] = 0;
            if (s->hash[0]) { // the exact version the playlist lists
                char url[256];
                snprintf(url, sizeof(url), CDN_ZIP, bs_cdn_base(), s->hash);
                st = install_url(url, s->hash, on_progress, ctx, NULL, err, sizeof(err));
            } else {
                static BsMap map; // the worker's only
                if (bs_get_map(s->key, &map, err, sizeof(err)) == 0)
                    st = install_map(&map, on_progress, ctx, NULL, err, sizeof(err));
            }
            if (st != INSTALL_FAILED || !strstr(err, "429") || is_cancelled(id) || attempt == 2)
                break;
            LOG("playlist: #%d: BeatSaver asks to slow down: waiting 10 s", id);
            sceKernelUsleep(10 * 1000 * 1000);
        }
        outcome = st == INSTALL_OK ? 0 : st == INSTALL_ALREADY ? 1 : 2;
        if (outcome == 2 && !is_cancelled(id))
            LOG("playlist: #%d: %s (%s): %s", id, s->name, s->hash[0] ? s->hash : s->key, err);
    }
    scePthreadMutexLock(&g_lock);
    r = slot(id);
    if (r->id == id && !(outcome == 2 && r->cancel)) { // a map cut off by Cancel isn't a failure
        r->st.done++;
        if (outcome == 0)
            r->st.installed++;
        else if (outcome == 1)
            r->st.already++;
        else if (outcome == 3)
            r->st.skipped++;
        else {
            r->st.failed++;
            snprintf(r->st.error, sizeof(r->st.error), "%s", err[0] ? err : "failed");
        }
    }
    scePthreadMutexUnlock(&g_lock);
}

int playlist_step(void)
{
    if (!g_ok)
        return 0;
    // The current playlist, or the oldest waiting one.
    PlRequest job;
    int have = 0;
    scePthreadMutexLock(&g_lock);
    if (g_cur_id && slot(g_cur_id)->id == g_cur_id) {
        job = *slot(g_cur_id);
        have = 1;
    } else {
        g_cur_id = 0;
        int best = 0;
        for (int i = 0; i < MAX_PL; i++)
            if (g_pl[i].id && g_pl[i].st.state == BEATSAVERDOWNLOADER_QUEUED && (!best || g_pl[i].id < best))
                best = g_pl[i].id;
        if (best) {
            slot(best)->st.state = BEATSAVERDOWNLOADER_LOOKING_UP;
            job = *slot(best);
            have = 1;
        }
    }
    scePthreadMutexUnlock(&g_lock);
    if (!have) {
        if (g_cur_id || g_songs) // its slot was reused: drop it
            end(g_cur_id, BEATSAVERDOWNLOADER_CANCELLED, NULL);
        return 0;
    }
    if (!g_cur_id) {
        g_cur_id = job.id;
        free(g_songs);
        g_songs = NULL;
        g_song_count = 0;
        if (fetch(&job) != 0)
            return 1;
        scePthreadMutexLock(&g_lock);
        job = *slot(job.id);
        scePthreadMutexUnlock(&g_lock);
    }
    if (job.cancel) {
        end(job.id, BEATSAVERDOWNLOADER_CANCELLED, "cancelled");
        return 1;
    }
    if (job.st.done >= g_song_count) {
        end(job.id, BEATSAVERDOWNLOADER_INSTALLED, NULL);
        return 1;
    }
    install_song(job.id, job.st.done);
    return 1;
}

// --- Playlists on the console ------------------------------------------------------------------------------------

int playlist_read_local(const char *path, PlaylistLocal *pl)
{
    memset(pl, 0, sizeof(*pl));
    snprintf(pl->path, sizeof(pl->path), "%s", path);
    char *data, err[160];
    size_t len;
    if (read_whole(path, &data, &len) != 0)
        return -1;
    BsPlaylistSong *songs = NULL;
    int count = 0;
    int rc = bs_parse_bplist(data, len, pl->title, sizeof(pl->title), pl->author, sizeof(pl->author), &songs, &count,
                             err, sizeof(err));
    free(data);
    if (rc != 0) {
        LOG("playlist: %s: %s", path, err);
        return -1;
    }
    pl->maps = count;
    for (int i = 0; i < count; i++) {
        if (!songs[i].hash[0] && !songs[i].key[0])
            pl->builtin++;
        else if (!songs[i].hash[0] || !install_is_installed(songs[i].hash))
            pl->missing++;
    }
    free(songs);
    if (!pl->title[0]) { // the file name, without folder and extension
        const char *name = strrchr(path, '/');
        snprintf(pl->title, sizeof(pl->title), "%s", name ? name + 1 : path);
        char *dot = strrchr(pl->title, '.');
        if (dot && dot != pl->title)
            *dot = 0;
    }
    return 0;
}

typedef struct {
    char (*paths)[256];
    int count, max;
    const char *dir; // being listed
    int depth;
} ScanCtx;

static int is_playlist_name(const char *name)
{
    size_t n = strlen(name);
    return (n > 7 && strcasecmp(name + n - 7, ".bplist") == 0) || (n > 5 && strcasecmp(name + n - 5, ".json") == 0);
}

static void on_scan_entry(const char *name, int is_dir, void *vctx)
{
    ScanCtx *c = vctx;
    char path[256];
    if ((size_t)snprintf(path, sizeof(path), "%s/%s", c->dir, name) >= sizeof(path))
        return;
    if (is_dir) {
        if (c->depth > 0 || name[0] == '.')
            return;
        const char *dir = c->dir;
        c->dir = path;
        c->depth++;
        bfs_list(path, on_scan_entry, c);
        c->depth--;
        c->dir = dir;
    } else if (is_playlist_name(name) && c->count < c->max) {
        memcpy(c->paths[c->count++], path, sizeof(path));
    }
}

static int cmp_path(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }

int playlist_scan(PlaylistLocal *out, int max)
{
    ScanCtx c = {.paths = malloc(sizeof(*c.paths) * (size_t)(max > 0 ? max : 1)), .max = max, .dir = PLAYLISTS_DIR};
    if (!c.paths)
        return 0;
    bfs_list(PLAYLISTS_DIR, on_scan_entry, &c);
    qsort(c.paths, (size_t)c.count, sizeof(*c.paths), cmp_path);
    int n = 0;
    for (int i = 0; i < c.count; i++)
        if (playlist_read_local(c.paths[i], &out[n]) == 0)
            n++;
    free(c.paths);
    LOG("playlist: %d playlist files on the console", n);
    return n;
}
