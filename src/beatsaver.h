#pragma once
// BeatSaver API: map data as C structs, the PC folder name, and the requests (beatsaver_net.c).
// The parser (beatsaver.c) only needs CustomMaps' JSON functions from g_cm, so it also runs in the host test.

#include <stddef.h>
#include <stdint.h>

#include "custommaps.h"

#define BS_MAX_DIFFS 40
#define BS_PAGE_SIZE 20

typedef struct BsDiff {
    char characteristic[24]; // Standard, OneSaber, NoArrows, 90Degree, 360Degree, Lightshow, Lawless, Legacy
    char difficulty[12];     // Easy, Normal, Hard, Expert, ExpertPlus
    double nps;
    int notes;
    uint8_t chroma, ne, me, cinema; // requirements / suggestions BeatSaver detected
} BsDiff;

typedef struct BsMap {
    char key[16];            // BeatSaver id, e.g. "2144"
    char name[256];          // map title on BeatSaver
    char song_name[256];
    char song_sub_name[256];
    char song_author[256];
    char mapper[128];        // metadata.levelAuthorName
    char uploader[64];
    char uploaded[32];       // ISO time, also the cursor for the next "latest" page
    double bpm;
    int duration;            // seconds
    int upvotes, downvotes;
    double score;            // 0..1
    uint8_t ranked, automapper;
    // The published version (or the first one if none is published):
    char hash[41];           // lower-case hex, as BeatSaver sends it
    char download_url[192];
    char cover_url[192];
    char preview_url[192];
    int diff_count;
    BsDiff diffs[BS_MAX_DIFFS];
} BsMap;

typedef struct BsPage {
    int count;
    int total;    // search: info.total, else -1
    int pages;    // search: info.pages, else -1
    BsMap maps[BS_PAGE_SIZE];
} BsPage;

// A playlist on BeatSaver (/playlists/search).
typedef struct BsPlaylist {
    int id;
    char name[256];
    char owner[64];
    char description[1024];
    char image_url[192];
    char download_url[192]; // the .bplist
    int maps, mappers;
    int duration;           // seconds, all maps together
    int upvotes, downvotes;
    double score;           // 0..1 (avgScore)
    uint8_t curated;
} BsPlaylist;

typedef struct BsPlaylistPage {
    int count;
    int total, pages; // -1 if not sent
    BsPlaylist lists[BS_PAGE_SIZE];
} BsPlaylistPage;

// A song of a .bplist: a custom level has a hash (from "hash" or "levelid": custom_level_<hash>) and maybe a key;
// a built-in level has neither.
typedef struct BsPlaylistSong {
    char hash[41]; // lower case, or ""
    char key[16];  // lower case, or ""
    char name[96]; // songName, for progress
} BsPlaylistSong;

// Fills *map from one map object of the API. Returns 0, or -1 if it lacks an id or a version with a hash.
int bs_parse_map(const CmJsonNode *obj, BsMap *map);
// A response from /maps/id (one map) or a page (docs[] + optional info). Returns 0 on success.
int bs_parse_map_json(const char *text, size_t len, BsMap *map, char *err, size_t errcap);
int bs_parse_page_json(const char *text, size_t len, BsPage *page, char *err, size_t errcap);
int bs_parse_playlist(const CmJsonNode *obj, BsPlaylist *pl);
int bs_parse_playlist_page_json(const char *text, size_t len, BsPlaylistPage *page, char *err, size_t errcap);
// A .bplist: its title, author (may be NULL) and songs (malloc'd array in *songs, the caller frees it). 0 on success.
int bs_parse_bplist(const char *text, size_t len, char *title, size_t title_cap, char *author, size_t author_cap,
                    BsPlaylistSong **songs, int *count,
                    char *err, size_t errcap);

// The folder name BeatSaverDownloader on PC uses: "<key> (<songName> - <levelAuthorName>)" with the characters
// Windows forbids in file names removed. Returns the length (truncated to fit `cap`, on a UTF-8 boundary).
size_t bs_folder_name(const BsMap *map, char *out, size_t cap);
// Removes the characters Windows forbids in file names (as PC BeatSaverDownloader); cut on a UTF-8 boundary.
size_t bs_sanitize_name(const char *raw, char *out, size_t cap);

// BeatSaver's API ("https://api.beatsaver.com") and map zip server ("https://r2cdn.beatsaver.com"). Debug builds
// only: bs_hosts_init reads replacements from /data/beatsaber/beatsaverdownloader/test-hosts ("api <base URL>" and
// "cdn <base URL>" lines), for tests against a mock server (e.g. HTTP 429). Call it once before the threads start.
void bs_hosts_init(void);
const char *bs_api_base(void);
const char *bs_cdn_base(void);

// Requests (beatsaver_net.c). Blocking, plugin threads only. 0 on success; *err says why not.
int bs_get_map(const char *key, BsMap *map, char *err, size_t errcap);
// The map that has a version with this hash (40 hex digits), e.g. to name a zip that came from elsewhere.
int bs_get_map_by_hash(const char *hash, BsMap *map, char *err, size_t errcap);
int bs_get_latest(const char *before, BsPage *page, char *err, size_t errcap); // before: NULL or an `uploaded`
// sort_order: BeatSaver's sortOrder (Relevance, Latest, Rating); the query may be empty.
int bs_search(const char *query, const char *sort_order, int page_index, BsPage *page, char *err, size_t errcap);
// Playlists: with a query, best match first; without one, the curated playlists, newest first.
int bs_search_playlists(const char *query, int page_index, BsPlaylistPage *page, char *err, size_t errcap);
// GET any http(s) URL into a malloc'd, NUL-terminated buffer (at most 2 MB). 0 on success; the caller frees *data.
int bs_get_raw(const char *url, char **data, size_t *len, char *err, size_t errcap);
