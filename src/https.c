#include "https.h"

#include <stdbool.h>
#include <string.h>

#include <orbis/Http.h>
#include <orbis/Net.h>
#include <orbis/Ssl.h>
#include <orbis/libkernel.h>

#include "log.h"

// OpenOrbis declares these without a prototype; the real signatures (from the Vita/PS4 SDK docs) are:
typedef int32_t (*https_get_ssl_error_fn)(int32_t id, int32_t *err_num, uint32_t *detail);
typedef int32_t (*http_set_recv_timeout_fn)(int32_t id, uint32_t usec);

#define NET_POOL_SIZE  (64 * 1024)
#define SSL_POOL_SIZE  (256 * 1024)
#define HTTP_POOL_SIZE (256 * 1024)
#define TIMEOUT_US     (20 * 1000 * 1000)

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
