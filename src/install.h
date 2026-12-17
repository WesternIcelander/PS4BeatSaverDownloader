#pragma once
// Downloads a map and installs it into /data/beatsaber/CustomLevels/<PC folder name>, then asks CustomMaps to
// reload. Steps: download the zip to tmp/, unzip into tmp/<hash>/ (src/unzip.c), check that the folder's SongCore
// hash is BeatSaver's, rename it into CustomLevels (same file system: CustomMaps never sees half a map), write
// CustomMaps' reload request. Blocking; plugin threads only; one install at a time.

#include <stddef.h>
#include <stdint.h>

#include "beatsaver.h"

#define BSD_DATA_DIR      "/data/beatsaber/beatsaverdownloader"
#define BSD_TMP_DIR       BSD_DATA_DIR "/tmp"
#define CUSTOM_LEVELS_DIR "/data/beatsaber/CustomLevels"
#define CM_RELOAD_REQUEST "/data/beatsaber/custommaps/reload"

typedef enum { INSTALL_DOWNLOADING, INSTALL_UNZIPPING, INSTALL_CHECKING, INSTALL_DONE } InstallPhase;

// Progress for a UI: bytes done / total (total 0 if unknown). Called on the installing thread.
typedef void (*install_progress_fn)(void *ctx, InstallPhase phase, uint64_t done, uint64_t total);

typedef enum {
    INSTALL_OK = 0,
    INSTALL_ALREADY = 1, // a map with this hash is installed already (nothing done)
    INSTALL_FAILED = -1, // err says why
} InstallStatus;

// Removes leftovers of an install that didn't finish (game quit mid-download). Call once at start.
void install_cleanup(void);

// 1 if the map's hash is in CustomMaps' library or was installed by this plugin since the game started.
int install_is_installed(const char *hash);

// Installs one map. On success, folder (if not NULL) gets the folder name it was installed as.
InstallStatus install_map(const BsMap *map, install_progress_fn progress, void *ctx, char *folder, size_t folder_cap,
                          char *err, size_t errcap);
