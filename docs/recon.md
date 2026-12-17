# Recon (step 1)

## PC BeatSaverDownloader: folder name and extraction

Source: `BeatSaverDownloader.dll` from `D:\Software\BSManager\BSInstances\1.40.8\Plugins`, decompiled to
`../Analysis/PC-1.40.8-mods/BeatSaverDownloader` (`BeatSaverDownloader.Misc/SongDownloader.cs`, `ExtractZipAsync`).

- **Name:** `<map id> (<metadata.songName> - <metadata.levelAuthorName>)`. The id is BeatSaver's key (`"id"` in
  the API, e.g. `2144`). Not `songSubName`, not `songAuthorName`.
- **Characters removed** (not replaced): .NET `Path.GetInvalidFileNameChars()` + `GetInvalidPathChars()` on Windows:
  `"` `<` `>` `|` `:` `*` `?` `\` `/` and code points 0–31. Everything else (non-ASCII, `'`, `&`, trailing dots or
  spaces) stays.
- **Existing folder:** a new download gets ` (1)`, ` (2)`, … appended (the first free one). It never overwrites.
- **Zip entries are flattened:** each entry goes to `<folder>/<entry.Name>` (the file name only, directories
  dropped). That also means no path in a zip can escape the folder. Entries whose file already exists are skipped.
- The whole zip is held in memory (`byte[]`). On PS4 we stream to a temp file instead (plugin heap).
- "Already downloaded" is a set of upper-case hashes, filled from SongCore's loaded levels.

## BeatSaver API (checked 2026-12-17)

- `GET https://api.beatsaver.com/maps/id/{key}`, `/maps/latest?pageSize=N`, `/search/text/{page}?q=...`.
- Per map: `id`, `name`, `metadata` (`bpm`, `duration`, `songName`, `songSubName`, `songAuthorName`,
  `levelAuthorName`), `stats`, `uploaded`, `versions[]` (`hash` lower-case hex, `state`, `diffs[]`, `downloadURL`,
  `coverURL`, `previewURL`). Use the version with `state: "Published"` (the latest).
- `downloadURL` is `https://r2cdn.beatsaver.com/<hash>.zip`; covers and previews on `cfcdn.beatsaver.com`.
  A version uploaded minutes ago can 404 on r2cdn for a while.
- Responses are pretty-printed JSON (~6 KB for one map, more per search page).

## Certificates

See PLAN.md, "Certificates BeatSaver uses". Let's Encrypt's own test sites (`valid-isrgrootx1.letsencrypt.org`) no
longer resolve; the check uses the BeatSaver hosts themselves plus badssl.com for "must fail" cases.

## Console HTTPS API (OpenOrbis headers)

`libSceNet` / `libSceSsl` / `libSceHttp` (linked as `-lSceNet -lSceSsl -lSceHttp`; the game imports all three, so
they are loaded in its process). Sequence: `sceNetInit` → `sceNetPoolCreate` → `sceSslInit(pool)` →
`sceHttpInit(netPool, sslCtx, pool)` → `sceHttpCreateTemplate(ctx, userAgent, 1.1, autoProxy)` → per request
`sceHttpCreateConnectionWithURL` / `sceHttpCreateRequestWithURL` / `sceHttpSendRequest` / `sceHttpGetStatusCode` /
`sceHttpReadData`. `sceHttpsSetSslCallback(id, cb, arg)` gets `verifyErr` flags and the server's certificates.
Several functions are declared without prototypes in OpenOrbis (`sceHttpsGetSslError`, `sceHttpSetRecvTimeOut`):
`src/https.c` casts them to their real signatures.

**Result on the console (step 2):** the sequence above works from a plugin thread at game start; details in PLAN.md
step 2. Default checks are server verify, host name (CN) and known CA, but **not** the certificate dates:
`sceHttpsEnableOption(template, 0x3d)` adds them. Failure detail from `sceHttpsGetSslError`: 0x04 host name,
0x08 expired, 0x10 not yet valid, 0x20 unknown CA.

**Extra roots (step 2b):** `sceHttpsLoadCert(httpCtx, count, const SslPem *list[], NULL, NULL)` with PEM text
(`ptr`, `size` without the NUL) adds trust anchors to that HTTP context only; the console's own store still applies.
