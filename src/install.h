#pragma once
// Downloads a map and installs it into /data/beatsaber/CustomLevels/<PC folder name>, then asks CustomMaps to
// reload. Steps: download the zip to tmp/, unzip into tmp/<hash>/ (src/unzip.c), check that the folder's SongCore
// hash is BeatSaver's, rename it into CustomLevels (same file system: CustomMaps never sees half a map), ask
// CustomMaps to reload (custommaps_request_reload).
// Blocking; plugin threads only; one install at a time.

#include <stddef.h>
#include <stdint.h>

#include "beatsaver.h"

#define BSD_DATA_DIR      "/data/beatsaber/beatsaverdownloader"
#define BSD_TMP_DIR       BSD_DATA_DIR "/tmp"
#define CUSTOM_LEVELS_DIR "/data/beatsaber/CustomLevels"

typedef enum { INSTALL_DOWNLOADING, INSTALL_UNZIPPING, INSTALL_CHECKING, INSTALL_DONE } InstallPhase;

// Progress for a UI: bytes done / total (total 0 if unknown). Called on the installing thread. Returning nonzero
// cancels the install (honoured until the map is moved into CustomLevels; the install then fails with "cancelled").
typedef int (*install_progress_fn)(void *ctx, InstallPhase phase, uint64_t done, uint64_t total);

typedef enum {
    INSTALL_OK = 0,
    INSTALL_ALREADY = 1, // a map with this hash is installed already (nothing done)
    INSTALL_FAILED = -1, // err says why
} InstallStatus;

// Removes leftovers of an install that didn't finish (game quit mid-download). Call once at start.
void install_cleanup(void);

// 1 if the map's hash is in CustomMaps' library or was installed by this plugin since the game started.
int install_is_installed(const char *hash);

typedef struct {
    char folder[256]; // the folder in CustomLevels it was installed as (INSTALL_OK)
    char hash[41];    // the map's hash, lower case, once known
} InstallOut;

// Installs a BeatSaver map. out may be NULL.
InstallStatus install_map(const BsMap *map, install_progress_fn progress, void *ctx, InstallOut *out, char *err,
                          size_t errcap);

// Installs the map in the zip at an http:// or https:// URL (any host; https certificates are checked; plain http
// allowed by Siggi, 2026-12-17). expected_hash (40 hex digits,
// or NULL/"") must match the unzipped map's hash if given. The folder gets the PC name when the hash is a BeatSaver
// map (looked up), else "<song name> - <mapper>" from Info.dat.
InstallStatus install_url(const char *url, const char *expected_hash, install_progress_fn progress, void *ctx,
                          InstallOut *out, char *err, size_t errcap);
