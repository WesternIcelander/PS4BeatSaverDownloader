#pragma once
// BeatSaverDownloader's interface for other GoldHEN plugins: ask for a map to be downloaded and installed into
// /data/beatsaber/CustomLevels, and follow the request. Copy this header into your plugin.
//
// The functions are exports of beatsaverdownloader.prx. Find them by name with beatsaverdownloader_find below
// (sceKernelDlsym on the loaded module); it returns NULL if the plugin isn't loaded. Plugins load in plugins.ini
// order, so look them up once the game runs (or retry later), not in plugin_load. All functions are safe to call from
// any thread and return at once: the work happens on BeatSaverDownloader's own thread, one map at a time, in the
// order requested. A request for a map that is already installed (same hash) ends as ..._ALREADY_INSTALLED.
// BeatSaverDownloader needs CustomMaps; without it, requests are refused (BEATSAVERDOWNLOADER_ERR_NOT_RUNNING).

#include <stdint.h>
#include <string.h>
#include <orbis/libkernel.h>

// The version of this interface the installed plugin offers (beatsaverdownloader_api_version). Version 1: everything
// below except what is marked with a later version. Version 2: beatsaverdownloader_request_cancel and
// BEATSAVERDOWNLOADER_CANCELLED.
#define BEATSAVERDOWNLOADER_API_VERSION 2
int beatsaverdownloader_api_version(void);
typedef int (*beatsaverdownloader_api_version_fn)(void);

// Errors returned instead of a request id.
#define BEATSAVERDOWNLOADER_ERR_ARGUMENT    (-1) // not a BeatSaver key / not an http(s):// URL / bad hash
#define BEATSAVERDOWNLOADER_ERR_FULL        (-2) // too many requests waiting (64); try again later
#define BEATSAVERDOWNLOADER_ERR_NOT_RUNNING (-3) // the plugin is idle (no CustomMaps, or no network stack)

// Queues the BeatSaver map with this key (the "bsr" id, e.g. "2144", hex digits, any case). Its latest published
// version is installed, in a folder named as on PC: "<key> (<song name> - <mapper>)". Returns a request id (> 0) or
// an error above. Asking again for a map whose request hasn't finished returns the same id.
int beatsaverdownloader_request_key(const char *key);
typedef int (*beatsaverdownloader_request_key_fn)(const char *key);

// Queues the map in the zip at an http:// or https:// URL (any host; at most 1023 bytes; for https the certificate is
// checked, and a plain http download can't be trusted: pass the hash when you know it). hash: NULL
// or "", or the map's expected hash (40 hex digits, its SongCore hash / BeatSaver version hash): if given, a zip
// whose unzipped map has another hash is refused, and nothing is downloaded when it is already installed. The folder
// is named as on PC if the hash is a map on BeatSaver, else "<song name> - <mapper>" from the map's Info.dat.
// Returns a request id (> 0) or an error above.
int beatsaverdownloader_request_url(const char *url, const char *hash);
typedef int (*beatsaverdownloader_request_url_fn)(const char *url, const char *hash);

// Where a request is.
enum {
    BEATSAVERDOWNLOADER_QUEUED = 0,
    BEATSAVERDOWNLOADER_LOOKING_UP = 1, // asking BeatSaver for the map (key requests)
    BEATSAVERDOWNLOADER_DOWNLOADING = 2,
    BEATSAVERDOWNLOADER_UNZIPPING = 3,
    BEATSAVERDOWNLOADER_CHECKING = 4,
    BEATSAVERDOWNLOADER_INSTALLED = 5,         // done; CustomMaps has been asked to reload
    BEATSAVERDOWNLOADER_ALREADY_INSTALLED = 6, // done; a map with this hash was installed already
    BEATSAVERDOWNLOADER_FAILED = 7,            // done; error says why
    BEATSAVERDOWNLOADER_CANCELLED = 8,         // done; cancelled (API version 2), nothing installed
};

typedef struct {
    uint32_t size;      // set to sizeof(BeatSaverDownloaderStatus) before calling
    int32_t state;      // BEATSAVERDOWNLOADER_*
    uint64_t done;      // bytes downloaded so far (DOWNLOADING)
    uint64_t total;     // bytes to download, 0 if not known yet
    char hash[41];      // the map's hash (lower case) once known, else ""
    char folder[256];   // INSTALLED: the folder's name in /data/beatsaber/CustomLevels
    char error[160];    // FAILED: what went wrong, in English
} BeatSaverDownloaderStatus;

// Fills *status for a request id. Returns 0, or -1 if the id is unknown (the last 64 requests are kept).
int beatsaverdownloader_request_status(int id, BeatSaverDownloaderStatus *status);
typedef int (*beatsaverdownloader_request_status_fn)(int id, BeatSaverDownloaderStatus *status);

// API version 2. Cancels a request that hasn't finished: a queued one at once, a running one within a moment (it ends
// as ..._CANCELLED, unless it was already moving the map into place: then it ends as ..._INSTALLED). Returns 0, or -1
// if the id is unknown or the request has finished. A request for the same map made by someone else is the same
// request (same id): cancelling it cancels it for both.
int beatsaverdownloader_request_cancel(int id);
typedef int (*beatsaverdownloader_request_cancel_fn)(int id);

// A raw 3-argument PS4 syscall: the result, or -1 if the kernel reported an error.
static inline long beatsaverdownloader_syscall3(long number, long a, long b, long c)
{
    long result;
    unsigned char failed;
    __asm__ volatile("syscall; setc %1" : "=a"(result), "=q"(failed) : "a"(number), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r8", "r9", "r10", "r11", "memory", "cc");
    return failed ? -1 : result;
}

// Address of an export (e.g. "beatsaverdownloader_request_key"), or NULL if beatsaverdownloader.prx isn't loaded.
// sceKernelGetModuleList only lists the game's own modules, so this asks the kernel for all of them
// (dynlib_get_list, syscall 592), which includes the plugins GoldHEN loaded.
static inline void *beatsaverdownloader_find(const char *symbol)
{
    OrbisKernelModule modules[512];
    size_t count = 0;
    if (beatsaverdownloader_syscall3(592, (long)modules, (long)(sizeof(modules) / sizeof(modules[0])), (long)&count) != 0)
        return NULL;
    for (size_t i = 0; i < count && i < sizeof(modules) / sizeof(modules[0]); i++) {
        OrbisKernelModuleInfo info;
        memset(&info, 0, sizeof(info));
        info.size = sizeof(info);
        if (sceKernelGetModuleInfo(modules[i], &info) != 0 || strcmp(info.name, "beatsaverdownloader.prx") != 0)
            continue;
        void *address = NULL;
        return sceKernelDlsym((int32_t)modules[i], symbol, &address) == 0 ? address : NULL;
    }
    return NULL;
}
