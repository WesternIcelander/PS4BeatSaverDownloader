#include "https.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <orbis/Http.h>
#include <orbis/Net.h>
#include <orbis/Ssl.h>
#include <orbis/libkernel.h>

#include "log.h"
#include "roots.h"

// OpenOrbis declares these without a prototype; the real signatures (from the Vita/PS4 SDK docs) are:
typedef int32_t (*https_get_ssl_error_fn)(int32_t id, int32_t *err_num, uint32_t *detail);
typedef int32_t (*http_set_recv_timeout_fn)(int32_t id, uint32_t usec);

#define NET_POOL_SIZE  (64 * 1024)
#define SSL_POOL_SIZE  (256 * 1024)
#define HTTP_POOL_SIZE (256 * 1024)
#define TIMEOUT_US     (20 * 1000 * 1000)

void https_describe(unsigned rc, int ssl_err, char *out, unsigned long cap)
{
    if (ssl_err)
        snprintf(out, cap, "Secure connection to BeatSaver failed (0x%x)", rc);
    else if (rc == HTTPS_ERR_TIMEOUT)
        snprintf(out, cap, "BeatSaver didn't answer: check the internet connection (0x%x)", rc);
    else
        snprintf(out, cap, "Can't reach BeatSaver: check the internet connection (0x%x)", rc);
}

// sceHttpsEnableOption flags (as on Vita). Server verify, CN check and known-CA check are on by default; the
// certificate dates are not (an expired certificate was accepted on the console, 2026-12-17), so turn them on.
#define HTTPS_FLAG_SERVER_VERIFY    0x01
#define HTTPS_FLAG_CN_CHECK         0x04
#define HTTPS_FLAG_NOT_AFTER_CHECK  0x08
#define HTTPS_FLAG_NOT_BEFORE_CHECK 0x10
#define HTTPS_FLAG_KNOWN_CA_CHECK   0x20
#define HTTPS_FLAGS_ALL (HTTPS_FLAG_SERVER_VERIFY | HTTPS_FLAG_CN_CHECK | HTTPS_FLAG_NOT_AFTER_CHECK | \
                         HTTPS_FLAG_NOT_BEFORE_CHECK | HTTPS_FLAG_KNOWN_CA_CHECK)

static int g_template = -1;

// ---- Extra root certificates --------------------------------------------------------------------------------
// Older firmware may lack the roots BeatSaver chains to (ISRG Root X1/X2, GlobalSign Root CA, GTS Root R4), so the
// plugin adds them to its own HTTP context (not the system's or the game's). Users can add more as PEM files in
// CERTS_DIR. The library keeps pointers to the data, so everything here lives until the process ends.

#define CERTS_DIR      "/data/beatsaber/beatsaverdownloader/certs"
#define MAX_ROOTS      64
#define MAX_CERT_FILE  (256 * 1024)
#define O_RDONLY_      0x0000
#define O_DIRECTORY_   0x20000
#define DT_REG_        8

typedef int32_t (*https_load_cert_fn)(int32_t http_ctx, int32_t ca_count, const SslPem *const *ca_list,
                                      const SslPem *cert, const SslPem *key);

typedef struct {
    uint32_t d_fileno;
    uint16_t d_reclen;
    uint8_t d_type;
    uint8_t d_namlen;
    char d_name[256];
} KDirent;

static SslPem g_roots[MAX_ROOTS];
static const SslPem *g_root_list[MAX_ROOTS];
static const char *g_root_names[MAX_ROOTS];
static int g_root_count;

static void add_root(const char *name, const char *pem, size_t size)
{
    if (g_root_count >= MAX_ROOTS) {
        LOG("https: too many root certificates, %s ignored", name);
        return;
    }
    g_roots[g_root_count].ptr = (char *)pem;
    g_roots[g_root_count].size = size;
    g_root_list[g_root_count] = &g_roots[g_root_count];
    g_root_names[g_root_count] = name;
    g_root_count++;
}

static char *read_file(const char *path, size_t *size)
{
    int fd = sceKernelOpen(path, O_RDONLY_, 0);
    if (fd < 0)
        return NULL;
    char *buf = malloc(MAX_CERT_FILE + 1);
    size_t len = 0;
    int64_t n;
    while (buf && len < MAX_CERT_FILE && (n = sceKernelRead(fd, buf + len, MAX_CERT_FILE - len)) > 0)
        len += (size_t)n;
    sceKernelClose(fd);
    if (buf) {
        buf[len] = 0;
        *size = len;
    }
    return buf;
}

// Every "-----BEGIN CERTIFICATE-----" block of every *.pem file in CERTS_DIR becomes one root.
static void add_root_files(void)
{
    static const char begin[] = "-----BEGIN CERTIFICATE-----", end[] = "-----END CERTIFICATE-----";
    int fd = sceKernelOpen(CERTS_DIR, O_RDONLY_ | O_DIRECTORY_, 0);
    if (fd < 0)
        return;
    char dents[4096];
    int n;
    while ((n = sceKernelGetdents(fd, dents, sizeof(dents))) > 0) {
        for (int off = 0; off < n;) {
            KDirent *d = (KDirent *)(dents + off);
            if (d->d_reclen == 0)
                break;
            off += d->d_reclen;
            size_t len = strlen(d->d_name);
            if (d->d_fileno == 0 || d->d_type != DT_REG_ || len < 5 || strcmp(d->d_name + len - 4, ".pem") != 0)
                continue;
            char path[512];
            snprintf(path, sizeof(path), "%s/%s", CERTS_DIR, d->d_name);
            size_t size = 0;
            char *text = read_file(path, &size);
            if (!text) {
                LOG("https: can't read %s", path);
                continue;
            }
            int found = 0;
            for (char *p = strstr(text, begin); p; p = strstr(p, begin)) {
                char *e = strstr(p, end);
                if (!e)
                    break;
                e += sizeof(end) - 1;
                if (*e == '\r')
                    e++;
                if (*e == '\n')
                    e++;
                // Each certificate gets its own NUL-terminated copy, kept for the life of the process.
                size_t cert_len = (size_t)(e - p);
                char *cert = malloc(cert_len + 1);
                char *name = malloc(len + 8);
                if (!cert || !name) {
                    free(cert);
                    free(name);
                    break;
                }
                memcpy(cert, p, cert_len);
                cert[cert_len] = 0;
                snprintf(name, len + 8, "%s#%d", d->d_name, found + 1);
                add_root(name, cert, cert_len);
                found++;
                p = e;
            }
            LOG("https: %s: %d certificate(s)", path, found);
            free(text);
        }
    }
    sceKernelClose(fd);
}

static void load_roots(int http_ctx)
{
    for (size_t i = 0; i < sizeof(k_embedded_roots) / sizeof(k_embedded_roots[0]); i++)
        add_root(k_embedded_roots[i].name, k_embedded_roots[i].pem, strlen(k_embedded_roots[i].pem));
    add_root_files();
    https_load_cert_fn load = (https_load_cert_fn)sceHttpsLoadCert;
    int rc = load(http_ctx, g_root_count, g_root_list, NULL, NULL);
    LOG("https: sceHttpsLoadCert(%d roots) -> 0x%x", g_root_count, rc);
    if (rc >= 0)
        return;
    // Find out which one the library refuses (logged), then load the rest.
    int good = 0;
    for (int i = 0; i < g_root_count; i++) {
        int one = load(http_ctx, 1, &g_root_list[i], NULL, NULL);
        LOG("https:   %s -> 0x%x", g_root_names[i], one);
        if (one >= 0)
            g_root_list[good++] = g_root_list[i];
    }
    if (good && good < g_root_count) {
        rc = load(http_ctx, good, g_root_list, NULL, NULL);
        LOG("https: sceHttpsLoadCert(%d accepted roots) -> 0x%x", good, rc);
    }
}

int https_init(const char *user_agent)
{
    if (g_template >= 0)
        return 0;
    int rc = sceNetInit(); // the game has done this already; a second call is harmless
    (void)rc;
    LOGD("sceNetInit -> 0x%x", rc);
    int net_pool = sceNetPoolCreate("bsd_net", NET_POOL_SIZE, 0);
    if (net_pool < 0) {
        LOG("https: sceNetPoolCreate failed: 0x%x", net_pool);
        return net_pool;
    }
    int ssl = sceSslInit(SSL_POOL_SIZE);
    if (ssl < 0) {
        LOG("https: sceSslInit failed: 0x%x", ssl);
        return ssl;
    }
    int http = sceHttpInit(net_pool, ssl, HTTP_POOL_SIZE);
    if (http < 0) {
        LOG("https: sceHttpInit failed: 0x%x", http);
        return http;
    }
    load_roots(http); // failures are logged; the console's own store still applies
    int tmpl = sceHttpCreateTemplate(http, user_agent, ORBIS_HTTP_VERSION_1_1, 1);
    if (tmpl < 0) {
        LOG("https: sceHttpCreateTemplate failed: 0x%x", tmpl);
        return tmpl;
    }
    sceHttpSetConnectTimeOut(tmpl, TIMEOUT_US);
    sceHttpSetSendTimeOut(tmpl, TIMEOUT_US);
    sceHttpSetResolveTimeOut(tmpl, TIMEOUT_US);
    ((http_set_recv_timeout_fn)sceHttpSetRecvTimeOut)(tmpl, TIMEOUT_US);
    int opt = sceHttpsEnableOption(tmpl, HTTPS_FLAGS_ALL);
    if (opt < 0) {
        LOG("https: sceHttpsEnableOption failed: 0x%x", opt);
        return opt;
    }
    LOG("https: net pool %d, ssl ctx %d, http ctx %d, template %d", net_pool, ssl, http, tmpl);
    g_template = tmpl;
    return 0;
}

static int fail(HttpsResult *res, const char *what, int rc)
{
    if (res->rc == 0) {
        res->rc = rc < 0 ? rc : -1;
        res->failed = what;
    }
    return res->rc;
}

int https_get(const char *url, https_sink sink, void *ctx, HttpsResult *res)
{
    static char buf[32 * 1024];
    memset(res, 0, sizeof(*res));
    uint64_t start = sceKernelGetProcessTime();
    if (g_template < 0)
        return fail(res, "https_init", -1);

    int conn = sceHttpCreateConnectionWithURL(g_template, url, true);
    if (conn < 0)
        return fail(res, "sceHttpCreateConnectionWithURL", conn);
    int req = sceHttpCreateRequestWithURL(conn, ORBIS_METHOD_GET, url, 0);
    if (req < 0) {
        fail(res, "sceHttpCreateRequestWithURL", req);
        goto out_conn;
    }
    int rc = sceHttpSendRequest(req, NULL, 0);
    if (rc < 0) {
        fail(res, "sceHttpSendRequest", rc);
        int32_t err = 0;
        uint32_t detail = 0;
        if (((https_get_ssl_error_fn)sceHttpsGetSslError)(req, &err, &detail) == 0) {
            res->ssl_err = err;
            res->ssl_detail = detail;
        }
        goto out_req;
    }
    rc = sceHttpGetStatusCode(req, &res->status);
    if (rc < 0) {
        fail(res, "sceHttpGetStatusCode", rc);
        goto out_req;
    }
    int len_kind = 0;
    size_t len = 0;
    if (sceHttpGetResponseContentLength(req, &len_kind, &len) == 0 && len_kind == ORBIS_HTTP_CONTENTLEN_EXIST) {
        res->has_length = 1;
        res->length = len;
    }
    for (;;) {
        int n = sceHttpReadData(req, buf, sizeof(buf));
        if (n < 0) {
            fail(res, "sceHttpReadData", n);
            break;
        }
        if (n == 0)
            break;
        res->received += (uint64_t)n;
        if (sink && sink(ctx, buf, (size_t)n) != 0) {
            fail(res, "sink", -1);
            break;
        }
    }

out_req:
    sceHttpDeleteRequest(req);
out_conn:
    sceHttpDeleteConnection(conn);
    res->ms = (sceKernelGetProcessTime() - start) / 1000;
    return res->rc;
}
