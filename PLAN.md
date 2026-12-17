# PLAN: BeatSaver downloader for Beat Saber on PS4

## Goal

A GoldHEN plugin (`beatsaverdownloader.prx`) that searches BeatSaver from inside the game and downloads maps into
`/data/beatsaber/CustomLevels/<key> (<song name> - <mapper>)/`, like BeatSaverDownloader on PC. After a download it
writes `/data/beatsaber/custommaps/reload`, and CustomMaps shows the new map without a restart.

It is separate from CustomMaps (decision of Siggi, 2026-12-17; `../CustomMaps/PLAN.md` step 15): the network code,
unzip and UI can't break map loading, and CustomMaps never touches the network.

**CustomMaps is a dependency** (Siggi, 2026-12-17): anyone modding Beat Saber on PS4 has it. The downloader uses its
mod menu (CustomMaps step 13, left of the main menu), its reload request and its shared code (JSON, SHA1, map hash).
Without CustomMaps the plugin logs that and stays idle.

## Status (2026-12-17)

| Area | State |
|---|---|
| Repository | ✅ Submodules (bridge, CustomMaps), CLAUDE.md |
| Plan | ✅ Agreed with Siggi 2026-12-17 |
| HTTPS | ✅ Steps 2/2b: the console's own libSceHttp/libSceSsl reaches every BeatSaver host, certificates validated; the plugin adds its own roots for older firmware |
| Plugin code | ✅ Step 3: BeatSaver API client (map by key, latest, search) on the console, parser host-tested. Step 1 partly done (UI recon still open). Next: step 4 |

## Environment

Same as CustomMaps (see `../CustomMaps/PLAN.md`, "Environment"): PS4 at 172.23.54.11 (FW 9.00, GoldHEN v2.4b18.10, `ps4`
MCP), CUSA12878 patch 2.04, `../GameDump/CUSA12878-patch0` only, dump and `tools/disasm.js` in `../CustomMaps`, the
`ps4-goldhen-build` image and the shared bridge (`external/goldhen-il2cpp-bridge`, working copy `../Shared`).

- **Test loop:** `docker/build.sh` → `ftp_upload bin/beatsaverdownloader.prx` → `plugins.ini` `[CUSA12878]` lists
  `fpfc.prx`, `custommaps.prx`, `beatsaverdownloader.prx` → launch → read `/data/beatsaber/beatsaverdownloader.log`.
- **Testing without the headset:** FPFC's command socket (port 9888) drives the UI, as for CustomMaps. Only a test aid:
  nothing in this plugin calls FPFC.

## Certificates BeatSaver uses (checked from the PC, 2026-12-17)

| Host | Used for | Chain sent by the server |
|---|---|---|
| `api.beatsaver.com`, `beatsaver.com`, `cdn.beatsaver.com` | API, avatars | Let's Encrypt YE1/YE2 (ECDSA) → ISRG Root YE → ISRG Root X2 → cross-signed by **ISRG Root X1** |
| `r2cdn.beatsaver.com` | map zips (`downloadURL`) | Google Trust Services WE1 → GTS Root R4 → cross-signed by **GlobalSign Root CA** |
| `cfcdn.beatsaver.com` | covers, previews | same as r2cdn |

So the console needs ISRG Root X1 (2015) and GlobalSign Root CA (1998) in its store, and its TLS must handle ECDSA
P-256/P-384 signatures and the cross-signed chains. **Step 2 result: both chains validate on the console** (FW 9.00) with its built-in CA certificates.

## What the dump already tells us (quick look, 2026-12-17)

- **Network stacks in the game:** `eboot.bin` imports `libSceHttp`, `libSceSsl` and `libSceSsl2`; the game ships
  `Media/Plugins/libssl.prx` + `libcrypto.prx` (OpenSSL) and `libenet.prx`. Managed: `UnityWebRequest`,
  `CertificateHandler`, `HttpClient`, `SslStream`.
- **No zip in managed code:** no `ZipArchive`; `DeflateStream` / `GZipStream` exist. Unzip will be native C (a small
  inflate, e.g. tinf or miniz, MIT/zlib licence).
- **UI pieces the game has:** `InputFieldView`, `UIKeyboard`, `LevelSearchViewController`, `TextPageScrollView`.

## Approach

```
GoldHEN plugin (beatsaverdownloader.prx, OpenOrbis C)
 ├─ bridge (submodule): il2cpp_init hook, lookups, detour (only the UI needs IL2CPP)
 ├─ http:     HTTPS GET on a plugin thread, certificates validated (stack chosen in step 2)
 ├─ api:      BeatSaver API v1 client: search, latest, map by key / hash; JSON → C structs
 ├─ download: zip to /data/beatsaber/beatsaverdownloader/tmp, size limit, cancel
 ├─ unzip:    native inflate into CustomLevels/.<key>.partial/, path checks, then rename to the PC folder name
 ├─ verify:   SongCore hash of the unzipped map == BeatSaver's version hash
 ├─ reload:   write /data/beatsaber/custommaps/reload (CM_RELOAD_REQUEST); harmless without CustomMaps
 ├─ queue:    /data/beatsaber/beatsaverdownloader/queue (one key per line): headless downloads, tests, PC scripts
 ├─ ui:       a "BeatSaver" entry in CustomMaps' mod menu → list (latest / search), detail, Download with progress
 └─ log:      /data/beatsaber/beatsaverdownloader.log (truncated per start)
```

Rules carried over from CustomMaps / FPFCMode: resolve game methods by name, log to a file, `MethodInfo*` trailing arg,
GC handles for objects only C holds, no Tasks built in C, network and disk work never on the main thread.

## Steps

1. **Recon.** Write `docs/recon.md`:
   - Which HTTPS stack a plugin can use (see step 2 options): how the game itself calls `libSceHttp` / `libSceSsl`
     (init order, pool sizes, whether it already initialised them), and whether `UnityWebRequest` survived with its
     TLS backend.
   - How a screen opened from CustomMaps' mod menu is built: a view controller with a list, a text input and the
     `UIKeyboard` (PC BeatSaverDownloader and the game's
     `LevelSearchViewController` as references in `../Analysis/PC-1.40.6`).
   - Folder naming of PC BeatSaverDownloader (exact format and invalid-character handling) and the BeatSaver API
     fields we need (`/maps/id/{key}`, `/search/text/{page}`, `/maps/latest`, version `hash`, `downloadURL`,
     `coverURL`, `previewURL`).
2. ✅ **Skeleton + HTTPS check** (the first open question of CLAUDE.md). Plugin that loads, logs, starts a thread and does
   `GET https://api.beatsaver.com/maps/id/1021b` and a `cdn.beatsaver.com` zip download, logging status, size and the
   TLS result, for every host in "Certificates BeatSaver uses" (r2cdn with an older map's zip; brand-new uploads 404
   there for a while). Certificate validation stays on. Tried in this order, stopping at the first that works:
   1. `libSceHttp` + `libSceSsl` with the console's built-in CA certificates (native, no IL2CPP, smallest).
   2. The game's `UnityWebRequest` through the bridge (Unity's TLS on PS4).
   3. A TLS library compiled into the plugin (mbedTLS or BearSSL) with a bundled Mozilla CA list.
   Done 2026-12-17 with option 1. `src/https.c` (blocking GET into a sink, on a plugin thread) and `src/selftest.c`
   (runs at game start only if `/data/beatsaber/beatsaverdownloader/https-test` exists). On the console, 10 of 10:
   - API (api.beatsaver.com, Let's Encrypt → ISRG Root X1) 5,968 B in 360 ms; avatar (cdn, Let's Encrypt); map zip
     (r2cdn, Google → GlobalSign) 4,083,744 B in 1.6 s, **byte-identical** to the PC download; cover (cfcdn);
     google.com and badssl.com as controls.
   - Refused: expired, wrong host, untrusted root, self-signed (badssl.com). `sceHttpsGetSslError` detail says why:
     0x04 host name, 0x08 expired, 0x20 unknown CA.
   - **The library does not check certificate dates by default**: the expired certificate was accepted until
     `sceHttpsEnableOption(template, 0x3d)` turned on the not-after / not-before checks (flags as on Vita). The PS4
     clock runs ~15 min fast, harmless for not-before (CAs backdate certificates).
   - `sceHttpsSetSslCallback` on a request id fails (0x80431100); not needed, so not used.
   - CustomMaps is found with `custommaps_find` from a plugin thread 1 s after load. Not checked yet: running without
     CustomMaps and without network (step 10).
2b. ✅ **Own root certificates** (Siggi, 2026-12-17: firmware older than 9.00, e.g. 5.05, may lack the Let's Encrypt
    roots; no such console here). The plugin adds ISRG Root X1/X2, GlobalSign Root CA and GTS Root R1/R4
    (`assets/roots/`, embedded by `tools/make-roots.js`) plus any `*.pem` in
    `/data/beatsaber/beatsaverdownloader/certs/` to its own HTTP context with `sceHttpsLoadCert` (not the system's
    or the game's). Tested with a self-signed stand-in: `tools/make-test-ca.sh` makes an RSA and an ECDSA chain (root
    → intermediate → leaf for the PC's IP), `tools/test-https-server.js` serves them on 8443 / 8444. Checks:
    without the test roots in `certs/` the test server is refused; with them it loads; amazon.com (DigiCert, not a
    bundled root) still loads, so the console's own store still applies. Can't test here: whether an old firmware's
    TLS stack handles BeatSaver's ECDSA certificates and current cipher suites at all.
    Done 2026-12-17. On the console: `sceHttpsLoadCert` takes the PEM text (4 bundled roots, 6 with the test file:
    0x0). Without the test roots both test chains are refused (0x20, unknown CA); with them in one `.pem` file both
    load, RSA and ECDSA (P-384 root → P-256 leaf, shaped like Let's Encrypt's), and amazon.com still loads; all
    BeatSaver hosts and the "must fail" checks as in step 2 (13 of 13). The first run found a bug: the PEM splitter
    only read the first certificate of a file; each certificate is now copied on its own.
3. ✅ **API client.** Done 2026-12-17. `src/cmapi.c` loads CustomMaps' API v1 (`custommaps_find`, waits up to 30 s,
   checks every function). `src/beatsaver.c` parses maps and pages through CustomMaps' JSON into `BsMap` / `BsPage`
   (published version; strings cut on UTF-8 boundaries) and builds the PC folder name; `src/beatsaver_net.c` does
   `/maps/id/{key}`, `/maps/latest` (paging with `before` = last `uploaded`) and `/search/text/{page}` (20 per
   page, query percent-encoded), with readable errors (not found, HTTP 429, TLS failure with its check).
   - **Host test** (`tests/host/run.sh`): 83 maps from saved responses (`tests/data/`: latest, searches incl.
     Japanese, a colon and no results) parse field for field as `tools/bs-expect.js` reads them. `--folders`
     compares `bs_folder_name` with the PC library: of 1,352 maps still on BeatSaver, 1,256 match exactly; the rest
     are all explained: 67 cut to 50 characters and 13 with mangled UTF-8 (both by another download tool),
     15 `(1)` duplicates (BeatSaverDownloader's own), 2 renamed on BeatSaver since.
   - **On the console** (`api-test` trigger file): map by key 350 ms, unknown key "not found", latest + next
     page, searches (plain, Japanese, `re:zero`, none) 0.4–0.9 s each. `custommaps_has_hash` says 1 for an
     installed map (1021b; 459d5 showed up installed in a search too) and 0 for others, **but only once CustomMaps
     has built its level pack** (~15 s after start; reported to the CustomMaps agent). Fine for the UI, which opens
     from the main menu later.
4. **Download, unzip, install.** Folder names over 255 bytes (the file system's limit) must be cut, on a UTF-8
   boundary, keeping the closing `)`. Download to a temp file; native inflate; reject absolute paths, `..`, and files outside
   the map folder; cap total size; unzip into a hidden `.partial` folder and rename to the PC name when complete, so
   CustomMaps never sees half a map. Verify the SongCore hash (CustomMaps' export)
   against BeatSaver's. Then write the reload request. Host test: unzip and hash a set of real BeatSaver zips and
   compare with the PC library.
5. **Headless queue.** A plugin thread watches `/data/beatsaber/beatsaverdownloader/queue`; each key is downloaded
   and installed (already-installed maps skipped by hash), results logged. Checked on the console: a queued key shows up
   in Custom Levels without a restart and plays. This is also the base the UI calls.
6. **"Already have it" index.** Know which BeatSaver hashes are installed (from CustomMaps'
   `/data/beatsaber/custommaps/hash-cache.tsv` if present, else hash ourselves), so lists can mark them and Download
   is skipped.
7. **In-game UI: list.** A "BeatSaver" entry in CustomMaps' mod menu opens a screen with the latest maps: cover, name, mapper, BPM, rating,
   difficulties, installed mark. Paging. Built from the game's own view controllers and cells.
8. **In-game UI: detail and download.** Selecting a map shows its details and a Download button with progress and
   Cancel; errors (no network, BeatSaver down, disk full, unsupported map: 360-only, Noodle/Mapping Extensions) as
   text. Optional: preview audio from `previewURL`.
9. **In-game UI: search.** Text search with the game's `UIKeyboard`; sort (relevance, latest, rating).
10. **Robustness.** Without CustomMaps (logs, stays idle) and without network, game quit mid-download (temp files cleaned at next start), BeatSaver rate limits, slow or dropped
    connections, a map that already exists under another folder name, many downloads in a row, RAM use.

Later / maybe: curated and ranked lists, playlists (`.bplist`), updating a map to its latest version, deleting maps,
a "more by this mapper" link, one-click from BeatSaver's site (no: needs a PC-side helper).

## Risks

1. ~~**HTTPS may not work from a plugin.**~~ Resolved in step 2: the console's own HTTPS works.
2. **UI is the bulk of the work**, as `CustomLevelLoader` was for CustomMaps: building screens from IL2CPP in C. Keep
   the first UI small (step 7) and get the headless path (step 5) working first.
3. **Plugin heap.** Zips can be tens of MB: stream download and inflate to files, never hold a whole zip in memory.
4. **Writing while CustomMaps scans.** Mitigated by the `.partial` folder + rename.
5. **Older firmware.** 5.05 most likely lacks ISRG Root X1 (Let's Encrypt lists PS4 support from 8.00), which the
   bundled roots fix. Whether its TLS stack does ECDSA is unknown, and api.beatsaver.com offers *only* ECDSA P-384
   (no RSA fallback; r2cdn zips do have one). If an old-firmware user reports handshake failures, the fix is a
   TLS library in the plugin (Decision 6). Details: `docs/recon.md`, "Older firmware".
6. **Licences.** Any inflate / TLS code we bundle must be MIT/BSD/zlib/Apache-compatible with this repo's licence.

## Decisions

1. **Separate plugin**, talks to CustomMaps only through `external/CustomMaps/src/custommaps.h` and files under
   `/data/beatsaber/custommaps/` (Siggi, 2026-12-17).
2. **Folder names as on PC:** `<key> (<song name> - <mapper>)`.
3. **No FPFC dependency.** Without CustomMaps the plugin loads, logs and stays idle.
4. **Certificates are always validated.** No "accept any certificate" mode, also not for testing.
5. **The UI lives in CustomMaps' mod menu** (left of the main menu, CustomMaps step 13, in progress 2026-12-17).
6. **Bundled TLS is acceptable** as the fallback (step 2, option 3), but first test the console's own HTTPS against the
   current Let's Encrypt and Google chains.
7. **First lists: latest + text search.** Curated / ranked later.
8. **User-Agent `BeatSaverDownloader-PS4/<version>`**, no personal details.
9. **CustomMaps is a dependency.** Its JSON parser, SHA1 and SongCore map hash are used through `custommaps.h`
   exports (asked of the CustomMaps agent), not copied or moved into `../Shared`.

## Open questions

None right now.
