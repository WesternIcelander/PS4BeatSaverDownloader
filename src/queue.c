#include "queue.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <orbis/libkernel.h>

#include "beatsaver.h"
#include "bfs.h"
#include "install.h"
#include "log.h"
#include "playlist.h"

#define QUEUE_FILE BSD_DATA_DIR "/queue"
#define MAX_REQ    64 // requests kept (waiting, running or finished); slot = id % MAX_REQ

typedef struct {
    int id;          // 0: slot never used
    int is_url;
    char key[16];
    char url[1024];
    char want[41];   // expected hash for URL requests, or ""
    int cancel;      // queue_cancel was called
    BeatSaverDownloaderStatus st;
} Request;

static Request g_req[MAX_REQ];
static int g_next_id = 1;  // id of the next new request
static int g_next_run = 1; // id of the next request to run
static OrbisPthreadMutex g_lock;
static volatile int g_running;

static int finished(int state)
{
    return state == BEATSAVERDOWNLOADER_INSTALLED || state == BEATSAVERDOWNLOADER_ALREADY_INSTALLED ||
           state == BEATSAVERDOWNLOADER_FAILED || state == BEATSAVERDOWNLOADER_CANCELLED;
}

static int is_hex(const char *s, size_t min, size_t max)
{
    size_t n = s ? strlen(s) : 0;
    if (n < min || n > max)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f') || (s[i] >= 'A' && s[i] <= 'F')))
            return 0;
    return 1;
}

static void lower(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z')
            *s = (char)(*s + 32);
}

// Adds a request (under the lock). Same key, or same URL and expected hash, still unfinished: its id.
static int add(int is_url, const char *key_or_url, const char *want)
{
    char want_lc[41];
    snprintf(want_lc, sizeof(want_lc), "%s", want ? want : "");
    lower(want_lc);
    if (!__atomic_load_n(&g_running, __ATOMIC_ACQUIRE))
        return BEATSAVERDOWNLOADER_ERR_NOT_RUNNING;
    scePthreadMutexLock(&g_lock);
    int id = 0;
    for (int i = 0; i < MAX_REQ && !id; i++) {
        Request *r = &g_req[i];
        if (r->id && !finished(r->st.state) && r->is_url == is_url &&
            strcmp(is_url ? r->url : r->key, key_or_url) == 0 && strcmp(r->want, want_lc) == 0)
            id = r->id;
    }
    if (!id) {
        Request *r = &g_req[g_next_id % MAX_REQ];
        if (r->id && !finished(r->st.state)) {
            id = BEATSAVERDOWNLOADER_ERR_FULL;
        } else {
            memset(r, 0, sizeof(*r));
            r->id = id = g_next_id++;
            r->is_url = is_url;
            snprintf(is_url ? r->url : r->key, is_url ? sizeof(r->url) : sizeof(r->key), "%s", key_or_url);
            memcpy(r->want, want_lc, sizeof(r->want));
            r->st.size = sizeof(r->st);
            r->st.state = BEATSAVERDOWNLOADER_QUEUED;
            LOG("queue: #%d %s", id, key_or_url);
        }
    }
    scePthreadMutexUnlock(&g_lock);
    return id;
}

int queue_request_key(const char *key)
{
    if (!is_hex(key, 1, 10))
        return BEATSAVERDOWNLOADER_ERR_ARGUMENT;
    char k[16];
    snprintf(k, sizeof(k), "%s", key);
    lower(k);
    return add(0, k, NULL);
}

int queue_request_url(const char *url, const char *hash)
{
    if (!url || (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0) ||
        strlen(url) >= sizeof(g_req[0].url) || strchr(url, ' ') ||
        strchr(url, '\n'))
        return BEATSAVERDOWNLOADER_ERR_ARGUMENT;
    if (hash && hash[0] && !is_hex(hash, 40, 40))
        return BEATSAVERDOWNLOADER_ERR_ARGUMENT;
    return add(1, url, hash);
}

int queue_status(int id, BeatSaverDownloaderStatus *status)
{
    if (id <= 0 || !status || status->size < sizeof(BeatSaverDownloaderStatus) || !g_running)
        return -1;
    int rc = -1;
    scePthreadMutexLock(&g_lock);
    Request *r = &g_req[id % MAX_REQ];
    if (r->id == id) {
        *status = r->st;
        rc = 0;
    }
    scePthreadMutexUnlock(&g_lock);
    return rc;
}

int queue_cancel(int id)
{
    if (id <= 0 || !g_running)
        return -1;
    int rc = -1;
    scePthreadMutexLock(&g_lock);
    Request *r = &g_req[id % MAX_REQ];
    if (r->id == id && !finished(r->st.state)) {
        if (r->st.state == BEATSAVERDOWNLOADER_QUEUED) {
            r->st.state = BEATSAVERDOWNLOADER_CANCELLED;
            snprintf(r->st.error, sizeof(r->st.error), "cancelled");
        }
        r->cancel = 1; // a running one sees it at its next progress report
        rc = 0;
        LOG("queue: #%d cancel", id);
    }
    scePthreadMutexUnlock(&g_lock);
    return rc;
}

static int cancelled(int id)
{
    scePthreadMutexLock(&g_lock);
    Request *r = &g_req[id % MAX_REQ];
    int c = r->id == id && r->cancel;
    scePthreadMutexUnlock(&g_lock);
    return c;
}

// --- Worker ------------------------------------------------------------------------------------------------------

static void set_state(int id, int state, uint64_t done, uint64_t total)
{
    scePthreadMutexLock(&g_lock);
    Request *r = &g_req[id % MAX_REQ];
    if (r->id == id) {
        r->st.state = state;
        r->st.done = done;
        r->st.total = total;
    }
    scePthreadMutexUnlock(&g_lock);
}

static int on_progress(void *ctx, InstallPhase phase, uint64_t done, uint64_t total)
{
    int id = (int)(intptr_t)ctx;
    static const int states[] = {BEATSAVERDOWNLOADER_DOWNLOADING, BEATSAVERDOWNLOADER_UNZIPPING,
                                 BEATSAVERDOWNLOADER_CHECKING, BEATSAVERDOWNLOADER_CHECKING};
    set_state(id, states[phase], phase == INSTALL_DOWNLOADING ? done : total, total);
    return cancelled(id);
}

static void run(const Request *job)
{
    static BsMap map; // the worker's only
    char err[160] = "";
    InstallOut out;
    memset(&out, 0, sizeof(out));
    InstallStatus st = INSTALL_FAILED;
    void *ctx = (void *)(intptr_t)job->id;
    for (int attempt = 0; attempt < 3; attempt++) { // BeatSaver says "slow down" (429): wait, at most twice
        err[0] = 0;
        if (job->is_url) {
            st = install_url(job->url, job->want[0] ? job->want : NULL, on_progress, ctx, &out, err, sizeof(err));
        } else {
            set_state(job->id, BEATSAVERDOWNLOADER_LOOKING_UP, 0, 0);
            if (bs_get_map(job->key, &map, err, sizeof(err)) == 0 && !cancelled(job->id))
                st = install_map(&map, on_progress, ctx, &out, err, sizeof(err));
        }
        if (st != INSTALL_FAILED || !strstr(err, "HTTP 429") || cancelled(job->id) || attempt == 2)
            break;
        LOG("queue: #%d: BeatSaver asks to slow down: waiting 10 s", job->id);
        set_state(job->id, BEATSAVERDOWNLOADER_QUEUED, 0, 0);
        sceKernelUsleep(10 * 1000 * 1000);
    }
    scePthreadMutexLock(&g_lock);
    Request *r = &g_req[job->id % MAX_REQ];
    int was_cancelled = r->id == job->id && r->cancel && st != INSTALL_OK;
    if (was_cancelled) {
        snprintf(err, sizeof(err), "cancelled");
        r->st.state = BEATSAVERDOWNLOADER_CANCELLED;
        snprintf(r->st.error, sizeof(r->st.error), "cancelled");
    } else if (r->id == job->id) {
        r->st.state = st == INSTALL_OK ? BEATSAVERDOWNLOADER_INSTALLED
                      : st == INSTALL_ALREADY ? BEATSAVERDOWNLOADER_ALREADY_INSTALLED
                                              : BEATSAVERDOWNLOADER_FAILED;
        memcpy(r->st.hash, out.hash, sizeof(r->st.hash));
        snprintf(r->st.folder, sizeof(r->st.folder), "%s", out.folder);
        snprintf(r->st.error, sizeof(r->st.error), "%s", st == INSTALL_FAILED ? (err[0] ? err : "failed") : "");
    }
    scePthreadMutexUnlock(&g_lock);
    LOG("queue: #%d %s: %s%s", job->id, job->is_url ? job->url : job->key,
        st == INSTALL_OK ? "installed as " : st == INSTALL_ALREADY ? "already installed" : was_cancelled ? "" : "FAILED: ",
        st == INSTALL_OK ? out.folder : st == INSTALL_FAILED ? err : "");
}

// The queue file: one request per line ("<key>", "<http(s) URL> [hash]" or "playlist <http(s) URL of a .bplist, or
// the path of one under /data/beatsaber/Playlists>");
// read once, then deleted.
static void read_queue_file(void)
{
    int fd = bfs_open_read(QUEUE_FILE);
    if (fd < 0)
        return;
    static char text[16384];
    int64_t n = bfs_read(fd, text, sizeof(text) - 1);
    bfs_close(fd);
    bfs_remove(QUEUE_FILE);
    text[n > 0 ? n : 0] = 0;
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' ' || line[len - 1] == '\t'))
            line[--len] = 0;
        while (*line == ' ' || *line == '\t')
            line++;
        if (*line && *line != '#') {
            int id;
            if (strncmp(line, "playlist ", 9) == 0) {
                const char *url = line + 9;
                while (*url == ' ')
                    url++;
                id = playlist_request(url);
            } else if (strncmp(line, "https://", 8) == 0 || strncmp(line, "http://", 7) == 0) {
                char *space = strchr(line, ' ');
                const char *hash = NULL;
                if (space) {
                    *space = 0;
                    hash = space + 1;
                    while (*hash == ' ')
                        hash++;
                }
                id = queue_request_url(line, hash);
            } else {
                id = queue_request_key(line);
            }
            if (id < 0)
                LOG("queue file: \"%s\" refused (%d)", line, id);
        }
        line = next;
    }
}

static void *worker(void *arg)
{
    (void)arg;
    uint64_t last_file_check = 0;
    for (;;) {
        uint64_t now = sceKernelGetProcessTime();
        if (now - last_file_check >= 2 * 1000 * 1000) {
            last_file_check = now;
            read_queue_file();
        }
        Request job;
        int have = 0;
        scePthreadMutexLock(&g_lock);
        if (g_next_run < g_next_id) {
            Request *r = &g_req[g_next_run % MAX_REQ];
            if (r->id == g_next_run && r->st.state == BEATSAVERDOWNLOADER_QUEUED) { // not cancelled meanwhile
                job = *r;
                have = 1;
            }
            g_next_run++;
        }
        scePthreadMutexUnlock(&g_lock);
        if (have)
            run(&job);
        else if (!playlist_step()) // a playlist's next map, when no single map waits
            sceKernelUsleep(200 * 1000);
    }
    return NULL;
}

void queue_start(void)
{
    if (g_running)
        return;
    if (scePthreadMutexInit(&g_lock, NULL, "bsd_queue") != 0) {
        LOG("queue: mutex init failed");
        return;
    }
    if (playlist_init() != 0)
        return;
    __atomic_store_n(&g_running, 1, __ATOMIC_RELEASE);
    OrbisPthread thread;
    int rc = scePthreadCreate(&thread, NULL, worker, NULL, "bsd_queue");
    if (rc != 0) {
        LOG("queue: scePthreadCreate failed: 0x%x", rc);
        __atomic_store_n(&g_running, 0, __ATOMIC_RELEASE);
        return;
    }
    LOG("queue: running (file %s, API version %d)", QUEUE_FILE, BEATSAVERDOWNLOADER_API_VERSION);
}
