#pragma once
// Playlist requests (beatsaverdownloader_request_playlist): fetch a .bplist, save it into /data/beatsaber/Playlists
// for CustomMaps, then install its missing maps one at a time. The queue's worker thread runs them (playlist_step)
// whenever no single-map request is waiting, so those never wait behind a playlist of thousands of maps.

#include "beatsaverdownloader.h"

#define PLAYLISTS_DIR "/data/beatsaber/Playlists"

int playlist_init(void); // 0 on success; before the worker starts
int playlist_request(const char *url);
int playlist_status(int id, BeatSaverDownloaderPlaylistStatus *status);
int playlist_cancel(int id);

// Worker thread: does the next piece of work of the oldest unfinished playlist (fetch it, or one of its maps).
// Returns 1 if it did something, 0 if no playlist is waiting.
int playlist_step(void);

// Where a playlist from this URL with this title is saved (the same name the worker gives it).
void playlist_path(const char *url, const char *title, char *out, size_t cap);
