#pragma once
// Playlist requests (beatsaverdownloader_request_playlist): fetch a .bplist, save it into /data/beatsaber/Playlists
// for CustomMaps, then install its missing maps one at a time. The queue's worker thread runs them (playlist_step)
// whenever no single-map request is waiting, so those never wait behind a playlist of thousands of maps.

#include "beatsaverdownloader.h"

#define PLAYLISTS_DIR "/data/beatsaber/Playlists"

int playlist_init(void); // 0 on success; before the worker starts
// url: http(s) URL of a .bplist, or the path of a playlist file already under PLAYLISTS_DIR (only its missing maps
// are downloaded; the file is left as it is).
int playlist_request(const char *url);
int playlist_status(int id, BeatSaverDownloaderPlaylistStatus *status);
int playlist_cancel(int id);

// Worker thread: does the next piece of work of the oldest unfinished playlist (fetch it, or one of its maps).
// Returns 1 if it did something, 0 if no playlist is waiting.
int playlist_step(void);

// Where a playlist from this URL with this title is saved (the same name the worker gives it).
void playlist_path(const char *url, const char *title, char *out, size_t cap);

// A playlist file on the console.
typedef struct {
    char path[256];
    char title[128];  // its playlistTitle, or the file name
    char author[64];
    int maps;         // songs
    int missing;      // custom maps not installed (by hash; songs with only a key count as missing)
    int builtin;      // songs that aren't custom maps (no hash, no key)
} PlaylistLocal;

// The playlist files CustomMaps reads (.bplist/.json in PLAYLISTS_DIR and its folders, one level deep), sorted by
// path. Reads and parses each: plugin threads only. Returns how many it put in out (at most max).
int playlist_scan(PlaylistLocal *out, int max);
// Reads one playlist file into *pl. 0 on success.
int playlist_read_local(const char *path, PlaylistLocal *pl);
