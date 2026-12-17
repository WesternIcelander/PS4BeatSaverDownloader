// Step 2: does the console's own HTTPS reach BeatSaver, with certificates validated?
// Runs once at start when /data/beatsaber/beatsaverdownloader/https-test exists; results go to the log.
// The file may list more URLs, one per line: "+<url>" must load, "-<url>" must be refused (e.g. a test server
// with a self-signed root, step 2b).

#include "selftest.h"

#include <stdio.h>
#include <string.h>

#include <orbis/libkernel.h>

#include "beatsaver.h"
#include "cmapi.h"
#include "https.h"
#include "install.h"
#include "beatsaverdownloader.h"
#include "log.h"

#define DATA_DIR     "/data/beatsaber/beatsaverdownloader"
#define TRIGGER_PATH DATA_DIR "/https-test"

#define O_WRONLY_ 0x0001
#define O_CREAT_  0x0200
#define O_TRUNC_  0x0400

typedef struct Test {
    const char *what;
    const char *url;
    int must_work;       // 1: a BeatSaver host or control that must load; 0: a bad certificate that must be refused
    const char *save_as; // file under DATA_DIR for the body, or NULL
} Test;

#define MAX_TESTS 32

static const Test k_tests[] = {
    {"API (Let's Encrypt YE2 -> ISRG Root X1)", "https://api.beatsaver.com/maps/id/2144", 1, "api-2144.json"},
    {"cdn (Let's Encrypt YE1)", "https://cdn.beatsaver.com/avatar/251496.jpg", 1, NULL},
    {"map zip (r2cdn, Google WE1 -> GlobalSign Root CA)",
     "https://r2cdn.beatsaver.com/89cf8bb07afb3c59ae7b5ac00337d62261c36fb4.zip", 1, "2144.zip"},
    {"cover (cfcdn, Google WE1)", "https://cfcdn.beatsaver.com/89cf8bb07afb3c59ae7b5ac00337d62261c36fb4.jpg", 1, NULL},
    {"control: google.com", "https://www.google.com/", 1, NULL},
    {"control: amazon.com (DigiCert, not a bundled root)", "https://www.amazon.com/", 1, NULL},
    {"must fail: expired", "https://expired.badssl.com/", 0, NULL},
    {"must fail: wrong host", "https://wrong.host.badssl.com/", 0, NULL},
    {"must fail: untrusted root", "https://untrusted-root.badssl.com/", 0, NULL},
    {"must fail: self-signed", "https://self-signed.badssl.com/", 0, NULL},
    {"control: badssl.com itself", "https://badssl.com/", 1, NULL},
};

typedef struct Sink {
    int fd;
    char head[121];
    size_t head_len;
} Sink;

static int sink_write(void *ctx, const void *data, size_t size)
{
    Sink *s = ctx;
    if (s->head_len < sizeof(s->head) - 1) {
        size_t n = sizeof(s->head) - 1 - s->head_len;
        if (n > size)
            n = size;
        memcpy(s->head + s->head_len, data, n);
        s->head_len += n;
    }
    if (s->fd >= 0 && (size_t)sceKernelWrite(s->fd, data, size) != size)
        return 1;
    return 0;
}

// Built-in tests plus the "+url" / "-url" lines of the trigger file.
static int load_tests(Test *tests, char *text)
{
    int count = 0;
    for (size_t i = 0; i < sizeof(k_tests) / sizeof(k_tests[0]); i++)
        tests[count++] = k_tests[i];
    for (char *line = text; line && *line && count < MAX_TESTS;) {
        char *next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' '))
            line[--len] = 0;
        if ((line[0] == '+' || line[0] == '-') && len > 1)
            tests[count++] = (Test){line[0] == '+' ? "from https-test (must load)" : "from https-test (must fail)",
                                    line + 1, line[0] == '+', NULL};
        line = next;
    }
    return count;
}

void selftest_run_if_requested(void)
{
    static char text[4096];
    static Test tests[MAX_TESTS];
    int fd = sceKernelOpen(TRIGGER_PATH, 0, 0);
    if (fd < 0)
        return;
    int64_t n = sceKernelRead(fd, text, sizeof(text) - 1);
    sceKernelClose(fd);
    text[n > 0 ? n : 0] = 0;
    int count = load_tests(tests, text);
    LOG("https test: %s found, running %d requests", TRIGGER_PATH, count);
    int good = 0, total = 0;
    for (int i = 0; i < count; i++) {
        const Test *t = &tests[i];
        Sink sink = {.fd = -1};
        if (t->save_as) {
            char path[256];
            snprintf(path, sizeof(path), "%s/%s", DATA_DIR, t->save_as);
            sink.fd = sceKernelOpen(path, O_WRONLY_ | O_CREAT_ | O_TRUNC_, 0666);
        }
        HttpsResult r;
        https_get(t->url, sink_write, &sink, &r);
        if (sink.fd >= 0)
            sceKernelClose(sink.fd);

        int worked = r.rc == 0 && r.status >= 200 && r.status < 400;
        int as_expected = worked == t->must_work;
        good += as_expected;
        total++;
        LOG("%s %s: %s", as_expected ? "PASS" : "FAIL", t->what, t->url);
        LOG("    rc 0x%x%s%s, HTTP %d, %llu bytes (Content-Length %s%llu), %llu ms", (unsigned)r.rc,
            r.failed ? " in " : "", r.failed ? r.failed : "", r.status, (unsigned long long)r.received,
            r.has_length ? "" : "none ", (unsigned long long)r.length, (unsigned long long)r.ms);
        if (r.ssl_err)
            LOG("    sslErr 0x%x detail 0x%x", (unsigned)r.ssl_err, r.ssl_detail);
        if (sink.head_len) {
            for (size_t k = 0; k < sink.head_len; k++)
                if ((unsigned char)sink.head[k] < 0x20 || (unsigned char)sink.head[k] >= 0x7f)
                    sink.head[k] = '.';
            LOG("    body: %s", sink.head);
        }
    }
    LOG("https test: %d of %d as expected", good, total);
    notify("BeatSaverDownloader HTTPS test: %d/%d", good, total);
}

// ---- Step 3: the API client ------------------------------------------------------------------------------------

#define API_TRIGGER_PATH DATA_DIR "/api-test"

static void log_map(const char *prefix, const BsMap *m)
{
    char folder[300];
    bs_folder_name(m, folder, sizeof(folder));
    LOG("%s%s \"%s\" by %s, %.1f BPM, %d s, %d up / %d down, %d diffs, hash %s, installed %d", prefix, m->key,
        m->song_name, m->mapper, m->bpm, m->duration, m->upvotes, m->downvotes, m->diff_count, m->hash,
        g_cm.has_hash(m->hash));
    LOG("%s    folder \"%s\", zip %s", prefix, folder, m->download_url);
}

static void log_page(const char *what, int rc, const BsPage *p, const char *err, uint64_t ms)
{
    if (rc != 0) {
        LOG("FAIL %s: %s (%llu ms)", what, err, (unsigned long long)ms);
        return;
    }
    LOG("PASS %s: %d maps (total %d, pages %d) in %llu ms", what, p->count, p->total, p->pages, (unsigned long long)ms);
    for (int i = 0; i < p->count && i < 3; i++)
        log_map("    ", &p->maps[i]);
}

void selftest_api_if_requested(void)
{
    OrbisKernelStat st;
    if (sceKernelStat(API_TRIGGER_PATH, &st) != 0)
        return;
    LOG("api test: %s found", API_TRIGGER_PATH);
    static BsMap map;
    static BsPage page;
    char err[160] = "", cursor[32] = "";
    uint64_t t = sceKernelGetProcessTime();
    int rc = bs_get_map("2144", &map, err, sizeof(err));
    uint64_t ms = (sceKernelGetProcessTime() - t) / 1000;
    if (rc == 0) {
        LOG("PASS map 2144 in %llu ms", (unsigned long long)ms);
        log_map("    ", &map);
    } else {
        LOG("FAIL map 2144: %s", err);
    }

    // 1021b is in the test library on the console with the same hash as on BeatSaver: has_hash must say 1 once
    // CustomMaps has built its level pack (it fills the hash set then, ~15 s after start; 0 before that).
    rc = bs_get_map("1021b", &map, err, sizeof(err));
    if (rc == 0) {
        int waited = 0, found = 0;
        while (!(found = g_cm.has_hash(map.hash)) && waited < 60) {
            sceKernelUsleep(1000 * 1000);
            waited++;
        }
        LOG("%s installed map 1021b: has_hash(%s) = %d after %d s", found ? "PASS" : "FAIL", map.hash, found, waited);
        LOG("%s not installed map 2144: has_hash = %d", g_cm.has_hash("89cf8bb07afb3c59ae7b5ac00337d62261c36fb4") ?
            "FAIL" : "PASS", g_cm.has_hash("89cf8bb07afb3c59ae7b5ac00337d62261c36fb4"));
    } else {
        LOG("FAIL map 1021b: %s", err);
    }

    rc = bs_get_map("zzzzzz", &map, err, sizeof(err));
    LOG("%s unknown key: %s", rc != 0 ? "PASS" : "FAIL", rc != 0 ? err : "parsed something");

    t = sceKernelGetProcessTime();
    rc = bs_get_latest(NULL, &page, err, sizeof(err));
    log_page("latest", rc, &page, err, (sceKernelGetProcessTime() - t) / 1000);
    if (rc == 0 && page.count > 0) {
        snprintf(cursor, sizeof(cursor), "%s", page.maps[page.count - 1].uploaded);
        t = sceKernelGetProcessTime();
        rc = bs_get_latest(cursor, &page, err, sizeof(err));
        log_page("latest, next page", rc, &page, err, (sceKernelGetProcessTime() - t) / 1000);
        if (rc == 0 && page.count > 0)
            LOG("    %s: first of page 2 uploaded %s, cursor was %s", strcmp(page.maps[0].uploaded, cursor) < 0 ?
                "PASS" : "FAIL", page.maps[0].uploaded, cursor);
    }

    static const char *const queries[] = {"shut up and dance", "\xE5\x88\x9D\xE9\x9F\xB3\xE3\x83\x9F\xE3\x82\xAF", "re:zero",
                                          "zzqqxxnotamap"};
    for (size_t i = 0; i < sizeof(queries) / sizeof(queries[0]); i++) {
        char what[96];
        snprintf(what, sizeof(what), "search \"%s\"", queries[i]);
        t = sceKernelGetProcessTime();
        rc = bs_search(queries[i], "Relevance", 0, &page, err, sizeof(err));
        log_page(what, rc, &page, err, (sceKernelGetProcessTime() - t) / 1000);
    }
    LOG("api test: done");
}

// ---- Step 4: download and install --------------------------------------------------------------------------------

#define INSTALL_TRIGGER_PATH DATA_DIR "/install-test"

static int install_progress(void *ctx, InstallPhase phase, uint64_t done, uint64_t total)
{
    static const char *const names[] = {"downloading", "unzipping", "checking", "done"};
    static uint64_t last;
    if (phase != INSTALL_DOWNLOADING || done == 0 || done - last >= 1024 * 1024) {
        last = done;
        LOG("    progress: %s %llu / %llu", names[phase], (unsigned long long)done, (unsigned long long)total);
    }
    return 0;
}

// The trigger file lists BeatSaver keys, one per line; each is looked up and installed.
void selftest_install_if_requested(void)
{
    static char text[1024];
    int fd = sceKernelOpen(INSTALL_TRIGGER_PATH, 0, 0);
    if (fd < 0)
        return;
    int64_t n = sceKernelRead(fd, text, sizeof(text) - 1);
    sceKernelClose(fd);
    text[n > 0 ? n : 0] = 0;
    LOG("install test: %s found", INSTALL_TRIGGER_PATH);
    static BsMap map;
    char err[200];
    InstallOut io;
    for (char *line = text; line && *line;) {
        char *next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' '))
            line[--len] = 0;
        if (len) {
            if (bs_get_map(line, &map, err, sizeof(err)) != 0) {
                LOG("install test %s: lookup failed: %s", line, err);
            } else {
                InstallStatus st = install_map(&map, install_progress, NULL, &io, err, sizeof(err));
                LOG("install test %s: %s%s%s", line, st == INSTALL_OK ? "installed as " : st == INSTALL_ALREADY ?
                    "already installed" : "FAILED: ", st == INSTALL_OK ? io.folder : "", st == INSTALL_FAILED ? err : "");
                if (st == INSTALL_OK) {
                    // CustomMaps checks the reload request once a second, then rescans.
                    int found = 0;
                    for (int i = 0; i < 60 && !(found = g_cm.has_hash(map.hash)); i++)
                        sceKernelUsleep(500 * 1000);
                    LOG("    CustomMaps %s it", found ? "has" : "does NOT have");
                }
            }
        }
        line = next;
    }
    LOG("install test: done");
}

// ---- Step 5: the queue through the exported interface ---------------------------------------------------------

#define REQUEST_TRIGGER_PATH DATA_DIR "/request-test"

// Uses the exports exactly as another plugin would: found with beatsaverdownloader_find. The trigger file lists one
// request per line: "key <key>" or "url <https URL> [hash]"; each is requested, then all are followed to the end.
void selftest_requests_if_requested(void)
{
    static char text[4096];
    int fd = sceKernelOpen(REQUEST_TRIGGER_PATH, 0, 0);
    if (fd < 0)
        return;
    int64_t n = sceKernelRead(fd, text, sizeof(text) - 1);
    sceKernelClose(fd);
    text[n > 0 ? n : 0] = 0;
    LOG("request test: %s found", REQUEST_TRIGGER_PATH);
    beatsaverdownloader_api_version_fn version = beatsaverdownloader_find("beatsaverdownloader_api_version");
    beatsaverdownloader_request_key_fn req_key = beatsaverdownloader_find("beatsaverdownloader_request_key");
    beatsaverdownloader_request_url_fn req_url = beatsaverdownloader_find("beatsaverdownloader_request_url");
    beatsaverdownloader_request_status_fn status = beatsaverdownloader_find("beatsaverdownloader_request_status");
    beatsaverdownloader_request_cancel_fn cancel = beatsaverdownloader_find("beatsaverdownloader_request_cancel");
    if (!version || !req_key || !req_url || !status || !cancel) {
        LOG("request test: FAIL: exports not found (%p %p %p %p %p)", version, req_key, req_url, status, cancel);
        return;
    }
    LOG("request test: API version %d", version());
    int ids[32], count = 0;
    for (char *line = text; line && *line && count < 32;) {
        char *next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' '))
            line[--len] = 0;
        int id = 0;
        if (strncmp(line, "key ", 4) == 0) {
            id = req_key(line + 4);
        } else if (strncmp(line, "cancelnow ", 10) == 0) { // cancel at once (queued or just started)
            id = req_key(line + 10);
            LOG("request test: cancel #%d -> %d", id, cancel(id));
        } else if (strncmp(line, "cancel ", 7) == 0) { // cancel once some bytes are downloaded
            id = req_key(line + 7);
            BeatSaverDownloaderStatus st;
            for (int t = 0; id > 0 && t < 300; t++) {
                st.size = sizeof(st);
                if (status(id, &st) != 0 || st.state > BEATSAVERDOWNLOADER_DOWNLOADING ||
                    (st.state == BEATSAVERDOWNLOADER_DOWNLOADING && st.done > 0))
                    break;
                sceKernelUsleep(20 * 1000);
            }
            LOG("request test: cancel #%d at %llu bytes -> %d", id, (unsigned long long)st.done, cancel(id));
        } else if (strncmp(line, "url ", 4) == 0) {
            char *url = line + 4, *hash = strchr(url, ' ');
            if (hash)
                *hash++ = 0;
            id = req_url(url, hash);
        }
        if (len)
            LOG("request test: \"%s\" -> %d", line, id);
        if (id > 0)
            ids[count++] = id;
        line = next;
    }
    static const char *names[] = {"queued", "looking up", "downloading", "unzipping", "checking", "INSTALLED",
                                  "ALREADY INSTALLED", "FAILED", "CANCELLED"};
    for (int i = 0; i < count; i++) {
        BeatSaverDownloaderStatus st;
        int last = -1;
        for (int t = 0; t < 1200; t++) { // 2 minutes each at most
            st.size = sizeof(st);
            if (status(ids[i], &st) != 0) {
                LOG("request test: #%d unknown", ids[i]);
                break;
            }
            if (st.state != last) {
                LOG("request test: #%d %s %llu/%llu", ids[i], names[st.state <= 8 ? st.state : 7], (unsigned long long)st.done,
                    (unsigned long long)st.total);
                last = st.state;
            }
            if (st.state >= BEATSAVERDOWNLOADER_INSTALLED)
                break;
            sceKernelUsleep(100 * 1000);
        }
        LOG("request test: #%d done: %s hash=%s folder=\"%s\" error=\"%s\"", ids[i], names[st.state <= 8 ? st.state : 7], st.hash,
            st.folder, st.error);
        if (st.state == BEATSAVERDOWNLOADER_INSTALLED) {
            int found = 0;
            for (int w = 0; w < 60 && !(found = g_cm.has_hash(st.hash)); w++)
                sceKernelUsleep(500 * 1000);
            LOG("    CustomMaps %s it", found ? "has" : "does NOT have");
        }
    }
    LOG("request test: done");
}
