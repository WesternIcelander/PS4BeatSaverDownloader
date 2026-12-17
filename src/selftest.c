// Step 2: does the console's own HTTPS reach BeatSaver, with certificates validated?
// Runs once at start when /data/beatsaber/beatsaverdownloader/https-test exists; results go to the log.
// The file may list more URLs, one per line: "+<url>" must load, "-<url>" must be refused (e.g. a test server
// with a self-signed root, step 2b).

#include "selftest.h"

#include <stdio.h>
#include <string.h>

#include <orbis/libkernel.h>

#include "https.h"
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
    if (https_init("BeatSaverDownloader-PS4/0.1") != 0) {
        LOG("https test: init failed, stopping");
        return;
    }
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
