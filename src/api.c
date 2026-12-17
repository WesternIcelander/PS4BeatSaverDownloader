// The exports of beatsaverdownloader.h, for other plugins.

#include "beatsaverdownloader.h"
#include "playlist.h"
#include "queue.h"

#define attr_export __attribute__((visibility("default")))

attr_export int beatsaverdownloader_api_version(void) { return BEATSAVERDOWNLOADER_API_VERSION; }

attr_export int beatsaverdownloader_request_key(const char *key) { return queue_request_key(key); }

attr_export int beatsaverdownloader_request_url(const char *url, const char *hash) { return queue_request_url(url, hash); }

attr_export int beatsaverdownloader_request_status(int id, BeatSaverDownloaderStatus *status)
{
    return queue_status(id, status);
}

attr_export int beatsaverdownloader_request_cancel(int id) { return queue_cancel(id); }

attr_export int beatsaverdownloader_request_playlist(const char *url) { return playlist_request(url); }

attr_export int beatsaverdownloader_playlist_status(int id, BeatSaverDownloaderPlaylistStatus *status)
{
    return playlist_status(id, status);
}

attr_export int beatsaverdownloader_playlist_cancel(int id) { return playlist_cancel(id); }
