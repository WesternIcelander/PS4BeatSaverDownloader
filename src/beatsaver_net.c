// BeatSaver API requests: HTTPS GET into a buffer, then the parser in beatsaver.c.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "beatsaver.h"
#include "https.h"
#include "log.h"

#include "bfs.h"

static char g_api_base[160] = "https://api.beatsaver.com";
static char g_cdn_base[160] = "https://r2cdn.beatsaver.com";

const char *bs_api_base(void) { return g_api_base; }
const char *bs_cdn_base(void) { return g_cdn_base; }

void bs_hosts_init(void)
{
#if BSD_DEBUG
    int fd = bfs_open_read("/data/beatsaber/beatsaverdownloader/test-hosts");
    if (fd < 0)
        return;
    char text[512];
    int64_t n = bfs_read(fd, text, sizeof(text) - 1);
    bfs_close(fd);
    text[n > 0 ? n : 0] = 0;
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *dst = strncmp(line, "api ", 4) == 0 ? g_api_base : strncmp(line, "cdn ", 4) == 0 ? g_cdn_base : NULL;
        if (dst && (strncmp(line + 4, "http://", 7) == 0 || strncmp(line + 4, "https://", 8) == 0))
            snprintf(dst, sizeof(g_api_base), "%s", line + 4);
    }
    LOG("TEST HOSTS: api %s, cdn %s", g_api_base, g_cdn_base);
#endif
}
#define MAX_RESPONSE  (2 * 1024 * 1024)

typedef struct Buffer {
    char *data;
    size_t len, cap;
} Buffer;

static int buffer_sink(void *ctx, const void *data, size_t size)
{
    Buffer *b = ctx;
    if (b->len + size + 1 > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 64 * 1024;
        while (cap < b->len + size + 1)
            cap *= 2;
        if (cap > MAX_RESPONSE)
            return 1; // too big for an API response: abort
        char *grown = realloc(b->data, cap);
        if (!grown)
            return 1;
        b->data = grown;
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, size);
    b->len += size;
    b->data[b->len] = 0;
    return 0;
}

// GET an API URL into *out (NUL-terminated). The caller frees out->data.
static int api_get(const char *url, Buffer *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    HttpsResult r;
    https_get(url, buffer_sink, out, &r);
    if (r.rc != 0) {
        if (r.failed && strcmp(r.failed, "sink") == 0)
            snprintf(err, errcap, "response too large");
        else if (r.ssl_err)
            snprintf(err, errcap, "secure connection failed (0x%x, check 0x%x)", (unsigned)r.rc, r.ssl_detail);
        else
            https_describe((unsigned)r.rc, 0, err, errcap);
        LOGD("GET %s: 0x%x in %s", url, (unsigned)r.rc, r.failed ? r.failed : "?");
    } else if (r.status == 404) {
        snprintf(err, errcap, "not found");
    } else if (r.status == 429) {
        snprintf(err, errcap, "BeatSaver asks to slow down (HTTP 429)");
    } else if (r.status != 200) {
        snprintf(err, errcap, "BeatSaver answered HTTP %d", r.status);
    } else if (!out->data) {
        snprintf(err, errcap, "empty response");
    } else {
        LOGD("GET %s: %zu bytes in %llu ms", url, out->len, (unsigned long long)r.ms);
        return 0;
    }
    LOG("GET %s: %s", url, err);
    free(out->data);
    out->data = NULL;
    return -1;
}

// Percent-encodes everything but RFC 3986 unreserved characters (UTF-8 bytes included).
static void url_encode(const char *in, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && n + 4 < cap; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-._~", *p)) {
            out[n++] = (char)*p;
        } else {
            out[n++] = '%';
            out[n++] = hex[*p >> 4];
            out[n++] = hex[*p & 15];
        }
    }
    out[n] = 0;
}

int bs_get_map(const char *key, BsMap *map, char *err, size_t errcap)
{
    char enc[64], url[160];
    url_encode(key, enc, sizeof(enc));
    snprintf(url, sizeof(url), "%s/maps/id/%s", g_api_base, enc);
    Buffer b;
    if (api_get(url, &b, err, errcap) != 0)
        return -1;
    int rc = bs_parse_map_json(b.data, b.len, map, err, errcap);
    free(b.data);
    return rc;
}

int bs_get_map_by_hash(const char *hash, BsMap *map, char *err, size_t errcap)
{
    char enc[64], url[160];
    url_encode(hash, enc, sizeof(enc));
    snprintf(url, sizeof(url), "%s/maps/hash/%s", g_api_base, enc);
    Buffer b;
    if (api_get(url, &b, err, errcap) != 0)
        return -1;
    int rc = bs_parse_map_json(b.data, b.len, map, err, errcap);
    free(b.data);
    return rc;
}

static int get_page(const char *url, BsPage *page, char *err, size_t errcap)
{
    Buffer b;
    if (api_get(url, &b, err, errcap) != 0)
        return -1;
    int rc = bs_parse_page_json(b.data, b.len, page, err, errcap);
    if (rc != 0) { // e.g. an HTML error page while BeatSaver has trouble
        LOG("BeatSaver page unreadable: %s", err);
        snprintf(err, errcap, "BeatSaver sent an unreadable answer: try again later");
    }
    free(b.data);
    return rc;
}

int bs_search_playlists(const char *query, int page_index, BsPlaylistPage *page, char *err, size_t errcap)
{
    char enc[512], url[700];
    url_encode(query, enc, sizeof(enc));
    if (query[0])
        snprintf(url, sizeof(url), "%s/playlists/search/%d?q=%s&sortOrder=Relevance&includeEmpty=false&pageSize=%d",
                 g_api_base, page_index, enc, BS_PAGE_SIZE);
    else // the newest playlists are mostly spam: the curated ones
        snprintf(url, sizeof(url), "%s/playlists/search/%d?curated=true&sortOrder=Curated&pageSize=%d", g_api_base, page_index,
                 BS_PAGE_SIZE);
    Buffer b;
    if (api_get(url, &b, err, errcap) != 0)
        return -1;
    int rc = bs_parse_playlist_page_json(b.data, b.len, page, err, errcap);
    if (rc != 0) {
        LOG("BeatSaver playlist page unreadable: %s", err);
        snprintf(err, errcap, "BeatSaver sent an unreadable answer: try again later");
    }
    free(b.data);
    return rc;
}

int bs_get_raw(const char *url, char **data, size_t *len, char *err, size_t errcap)
{
    Buffer b;
    *data = NULL;
    *len = 0;
    if (api_get(url, &b, err, errcap) != 0)
        return -1;
    *data = b.data;
    *len = b.len;
    return 0;
}

int bs_get_latest(const char *before, BsPage *page, char *err, size_t errcap)
{
    char enc[96] = "", url[256];
    if (before && *before)
        url_encode(before, enc, sizeof(enc));
    snprintf(url, sizeof(url), "%s/maps/latest?pageSize=%d&sort=FIRST_PUBLISHED%s%s", g_api_base, BS_PAGE_SIZE,
             enc[0] ? "&before=" : "", enc);
    return get_page(url, page, err, errcap);
}

int bs_search(const char *query, const char *sort_order, int page_index, BsPage *page, char *err, size_t errcap)
{
    char enc[512], url[700];
    url_encode(query, enc, sizeof(enc));
    snprintf(url, sizeof(url), "%s/search/text/%d?q=%s&sortOrder=%s&pageSize=%d", g_api_base, page_index, enc, sort_order,
             BS_PAGE_SIZE);
    return get_page(url, page, err, errcap);
}
