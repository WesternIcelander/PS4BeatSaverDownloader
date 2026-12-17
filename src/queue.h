#pragma once
// The download queue (PLAN.md step 5): one thread installs requested maps one at a time, in order. Requests come from
// other plugins (src/beatsaverdownloader.h, exported by api.c), the BeatSaver screen, and the queue file
// /data/beatsaber/beatsaverdownloader/queue (one BeatSaver key, http(s):// URL [hash], or "playlist <http(s):// URL>"
// per line; read and deleted).

#include "beatsaverdownloader.h"

// Starts the worker. Call once, after CustomMaps and HTTPS are ready; requests are refused until then.
void queue_start(void);

int queue_request_key(const char *key);
int queue_request_url(const char *url, const char *hash);
int queue_status(int id, BeatSaverDownloaderStatus *status);
int queue_cancel(int id);
