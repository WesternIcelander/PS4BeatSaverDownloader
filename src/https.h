#pragma once

#define HTTPS_ERR_TIMEOUT 0x80431068u // no answer within the 20 s timeouts (seen with the network dropped)

// A sentence for a player about a failed connection (no HTTP status): what went wrong, the code at the end.
void https_describe(unsigned rc, int ssl_err, char *out, unsigned long cap);
// HTTPS GET through the console's own libSceHttp / libSceSsl, with the console's CA certificates.
// Blocking: call from a plugin thread, never the game's main thread. Certificates are always validated.

#include <stddef.h>
#include <stdint.h>

typedef struct HttpsResult {
    int rc;               // 0 = transfer complete; else the first failing sce* result (negative)
    const char *failed;   // name of the call that failed, or NULL
    int status;           // HTTP status code, 0 if none
    int has_length;       // the response had a Content-Length
    uint64_t length;      // Content-Length
    uint64_t received;    // body bytes handed to the sink
    int ssl_err;          // sceHttpsGetSslError after a failure
    uint32_t ssl_detail;  // which check failed: 0x04 host name, 0x08 expired, 0x10 not yet valid, 0x20 unknown CA
    uint64_t ms;          // wall time
} HttpsResult;

// Receives body bytes in order. Return 0 to continue, non-zero to abort the transfer.
typedef int (*https_sink)(void *ctx, const void *data, size_t size);

#define BSD_USER_AGENT "BeatSaverDownloader-PS4/0.1"

// Once per process. Returns 0 on success.
int https_init(const char *user_agent);

// GET url into sink (may be NULL to discard). Fills *res and returns res->rc. status, has_length and length are set
// before the first sink call, so a sink holding a pointer to *res can report progress.
int https_get(const char *url, https_sink sink, void *ctx, HttpsResult *res);
