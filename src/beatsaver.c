#include "beatsaver.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cmapi.h"

// Copies at most cap-1 bytes, cut on a UTF-8 character boundary.
static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if (!cap)
        return;
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)src[n] & 0xC0) == 0x80) // don't end inside a multi-byte character
            n--;
    }
    if (n)
        memcpy(dst, src, n);
    dst[n] = 0;
}

static const CmJsonNode *get(const CmJsonNode *obj, const char *key)
{
    return obj && obj->type == CM_JSON_OBJECT ? g_cm.json_get(obj, key) : NULL;
}

static void get_str(const CmJsonNode *obj, const char *key, char *dst, size_t cap)
{
    const CmJsonNode *n = get(obj, key);
    copy_utf8(dst, cap, n && n->type == CM_JSON_STRING ? n->str : "");
}

static double get_num(const CmJsonNode *obj, const char *key)
{
    const CmJsonNode *n = get(obj, key);
    return n && (n->type == CM_JSON_NUMBER || n->type == CM_JSON_BOOL) ? n->num : 0;
}

static const CmJsonNode *pick_version(const CmJsonNode *versions)
{
    if (!versions || versions->type != CM_JSON_ARRAY)
        return NULL;
    for (const CmJsonNode *v = versions->child; v; v = v->next) {
        const CmJsonNode *state = get(v, "state");
        if (state && state->type == CM_JSON_STRING && strcmp(state->str, "Published") == 0)
            return v;
    }
    return versions->child;
}

int bs_parse_map(const CmJsonNode *obj, BsMap *map)
{
    memset(map, 0, sizeof(*map));
    if (!obj || obj->type != CM_JSON_OBJECT)
        return -1;
    get_str(obj, "id", map->key, sizeof(map->key));
    get_str(obj, "name", map->name, sizeof(map->name));
    get_str(obj, "uploaded", map->uploaded, sizeof(map->uploaded));
    get_str(get(obj, "uploader"), "name", map->uploader, sizeof(map->uploader));
    const CmJsonNode *meta = get(obj, "metadata");
    get_str(meta, "songName", map->song_name, sizeof(map->song_name));
    get_str(meta, "songSubName", map->song_sub_name, sizeof(map->song_sub_name));
    get_str(meta, "songAuthorName", map->song_author, sizeof(map->song_author));
    get_str(meta, "levelAuthorName", map->mapper, sizeof(map->mapper));
    map->bpm = get_num(meta, "bpm");
    map->duration = (int)get_num(meta, "duration");
    const CmJsonNode *stats = get(obj, "stats");
    map->upvotes = (int)get_num(stats, "upvotes");
    map->downvotes = (int)get_num(stats, "downvotes");
    map->score = get_num(stats, "score");
    map->ranked = get_num(obj, "ranked") != 0;
    map->automapper = get_num(obj, "automapper") != 0;

    const CmJsonNode *ver = pick_version(get(obj, "versions"));
    get_str(ver, "hash", map->hash, sizeof(map->hash));
    get_str(ver, "downloadURL", map->download_url, sizeof(map->download_url));
    get_str(ver, "coverURL", map->cover_url, sizeof(map->cover_url));
    get_str(ver, "previewURL", map->preview_url, sizeof(map->preview_url));
    const CmJsonNode *diffs = get(ver, "diffs");
    if (diffs && diffs->type == CM_JSON_ARRAY) {
        for (const CmJsonNode *d = diffs->child; d && map->diff_count < BS_MAX_DIFFS; d = d->next) {
            BsDiff *out = &map->diffs[map->diff_count++];
            get_str(d, "characteristic", out->characteristic, sizeof(out->characteristic));
            get_str(d, "difficulty", out->difficulty, sizeof(out->difficulty));
            out->nps = get_num(d, "nps");
            out->notes = (int)get_num(d, "notes");
            out->chroma = get_num(d, "chroma") != 0;
            out->ne = get_num(d, "ne") != 0;
            out->me = get_num(d, "me") != 0;
            out->cinema = get_num(d, "cinema") != 0;
        }
    }
    return map->key[0] && strlen(map->hash) == 40 ? 0 : -1;
}

static CmJson *parse(const char *text, size_t len, char *err, size_t errcap)
{
    CmJson *json = g_cm.json_parse(text, len, err, errcap);
    if (!json && err && errcap && !err[0])
        snprintf(err, errcap, "bad JSON");
    return json;
}

int bs_parse_map_json(const char *text, size_t len, BsMap *map, char *err, size_t errcap)
{
    CmJson *json = parse(text, len, err, errcap);
    if (!json)
        return -1;
    int rc = bs_parse_map(g_cm.json_root(json), map);
    if (rc != 0)
        snprintf(err, errcap, "no map in the response");
    g_cm.json_free(json);
    return rc;
}

int bs_parse_page_json(const char *text, size_t len, BsPage *page, char *err, size_t errcap)
{
    page->count = 0;
    page->total = page->pages = -1;
    CmJson *json = parse(text, len, err, errcap);
    if (!json)
        return -1;
    const CmJsonNode *root = g_cm.json_root(json);
    const CmJsonNode *docs = get(root, "docs");
    int rc = 0;
    if (!docs || docs->type != CM_JSON_ARRAY) {
        snprintf(err, errcap, "no docs in the response");
        rc = -1;
    } else {
        for (const CmJsonNode *d = docs->child; d && page->count < BS_PAGE_SIZE; d = d->next)
            if (bs_parse_map(d, &page->maps[page->count]) == 0) // maps without a usable version are left out
                page->count++;
        const CmJsonNode *info = get(root, "info");
        if (info) {
            page->total = (int)get_num(info, "total");
            page->pages = (int)get_num(info, "pages");
        }
    }
    g_cm.json_free(json);
    return rc;
}

int bs_parse_playlist(const CmJsonNode *obj, BsPlaylist *pl)
{
    memset(pl, 0, sizeof(*pl));
    if (!obj || obj->type != CM_JSON_OBJECT)
        return -1;
    pl->id = (int)get_num(obj, "playlistId");
    get_str(obj, "name", pl->name, sizeof(pl->name));
    get_str(obj, "description", pl->description, sizeof(pl->description));
    get_str(obj, "playlistImage", pl->image_url, sizeof(pl->image_url));
    get_str(obj, "downloadURL", pl->download_url, sizeof(pl->download_url));
    get_str(get(obj, "owner"), "name", pl->owner, sizeof(pl->owner));
    const CmJsonNode *stats = get(obj, "stats");
    pl->maps = (int)get_num(stats, "totalMaps");
    pl->mappers = (int)get_num(stats, "mapperCount");
    pl->duration = (int)get_num(stats, "totalDuration");
    pl->upvotes = (int)get_num(stats, "upVotes");
    pl->downvotes = (int)get_num(stats, "downVotes");
    pl->score = get_num(stats, "avgScore");
    const CmJsonNode *curated = get(obj, "curatedAt");
    pl->curated = curated && curated->type == CM_JSON_STRING;
    return pl->id > 0 && pl->download_url[0] ? 0 : -1;
}

int bs_parse_playlist_page_json(const char *text, size_t len, BsPlaylistPage *page, char *err, size_t errcap)
{
    page->count = 0;
    page->total = page->pages = -1;
    CmJson *json = parse(text, len, err, errcap);
    if (!json)
        return -1;
    const CmJsonNode *root = g_cm.json_root(json);
    const CmJsonNode *docs = get(root, "docs");
    int rc = 0;
    if (!docs || docs->type != CM_JSON_ARRAY) {
        snprintf(err, errcap, "no docs in the response");
        rc = -1;
    } else {
        for (const CmJsonNode *d = docs->child; d && page->count < BS_PAGE_SIZE; d = d->next)
            if (bs_parse_playlist(d, &page->lists[page->count]) == 0)
                page->count++;
        const CmJsonNode *info = get(root, "info");
        if (info) {
            page->total = (int)get_num(info, "total");
            page->pages = (int)get_num(info, "pages");
        }
    }
    g_cm.json_free(json);
    return rc;
}

static int hex40(const char *s)
{
    if (strlen(s) != 40)
        return 0;
    for (int i = 0; i < 40; i++)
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

int bs_parse_bplist(const char *text, size_t len, char *title, size_t title_cap, char *author, size_t author_cap,
                    BsPlaylistSong **songs, int *count,
                    char *err, size_t errcap)
{
    *songs = NULL;
    *count = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        text += 3; // a UTF-8 BOM (Windows tools write one)
        len -= 3;
    }
    CmJson *json = parse(text, len, err, errcap);
    if (!json)
        return -1;
    const CmJsonNode *root = g_cm.json_root(json);
    const CmJsonNode *list = get(root, "songs");
    get_str(root, "playlistTitle", title, title_cap);
    if (author)
        get_str(root, "playlistAuthor", author, author_cap);
    int rc = -1;
    if (!list || list->type != CM_JSON_ARRAY) {
        snprintf(err, errcap, "not a playlist (no songs)");
    } else {
        int n = 0;
        for (const CmJsonNode *s = list->child; s; s = s->next)
            n++;
        *songs = calloc(n ? (size_t)n : 1, sizeof(BsPlaylistSong));
        if (!*songs) {
            snprintf(err, errcap, "out of memory");
        } else {
            for (const CmJsonNode *s = list->child; s; s = s->next) {
                BsPlaylistSong *o = &(*songs)[*count];
                char levelid[128];
                get_str(s, "hash", o->hash, sizeof(o->hash));
                get_str(s, "levelid", levelid, sizeof(levelid));
                if (!hex40(o->hash))
                    snprintf(o->hash, sizeof(o->hash), "%s",
                             strncmp(levelid, "custom_level_", 13) == 0 && hex40(levelid + 13) ? levelid + 13 : "");
                get_str(s, "key", o->key, sizeof(o->key));
                get_str(s, "songName", o->name, sizeof(o->name));
                lower(o->hash);
                lower(o->key);
                (*count)++;
            }
            rc = 0;
        }
    }
    g_cm.json_free(json);
    return rc;
}

size_t bs_sanitize_name(const char *raw, char *out, size_t cap)
{
    // .NET Path.GetInvalidFileNameChars() + GetInvalidPathChars() on Windows: removed, not replaced.
    char tmp[1024];
    size_t n = 0;
    for (const char *p = raw; *p && n + 1 < sizeof(tmp); p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || strchr("\"<>|:*?\\/", c))
            continue;
        tmp[n++] = (char)c;
    }
    tmp[n] = 0;
    copy_utf8(out, cap, tmp);
    return strlen(out);
}

size_t bs_folder_name(const BsMap *map, char *out, size_t cap)
{
    char raw[sizeof(map->key) + sizeof(map->song_name) + sizeof(map->mapper) + 8];
    snprintf(raw, sizeof(raw), "%s (%s - %s)", map->key, map->song_name, map->mapper);
    return bs_sanitize_name(raw, out, cap);
}
