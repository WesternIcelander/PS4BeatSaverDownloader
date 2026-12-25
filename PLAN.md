# PLAN: BeatSaver downloader for Beat Saber on PS4

## Goal

A GoldHEN plugin (`beatsaverdownloader.prx`) that searches BeatSaver from inside the game and downloads maps into
`/data/beatsaber/CustomLevels/<key> (<song name> - <mapper>)/`, like BeatSaverDownloader on PC. After a download it
calls `custommaps_request_reload()`, and CustomMaps shows the new map without a restart.

It is separate from CustomMaps (decision of Siggi, 2026-12-17; `../CustomMaps/PLAN.md` step 15): the network code,
unzip and UI can't break map loading, and CustomMaps never touches the network.

**CustomMaps is a dependency** (Siggi, 2026-12-17): anyone modding Beat Saber on PS4 has it. The downloader uses its
mod menu (CustomMaps step 13, left of the main menu), its reload call and its shared code (JSON, SHA1, map hash).
Without CustomMaps the plugin logs that and stays idle.

## Status (2026-12-17)

| Area | State |
|---|---|
| Repository | ✅ Submodules (bridge, CustomMaps), CLAUDE.md |
| Plan | ✅ Agreed with Siggi 2026-12-17 |
| HTTPS | ✅ Steps 2/2b: the console's own libSceHttp/libSceSsl reaches every BeatSaver host, certificates validated; the plugin adds its own roots for older firmware |
| Plugin code | ✅ Steps 1–10. Later / maybe: see below |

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
 ├─ reload:   custommaps_request_reload() (CustomMaps API version 2)
 ├─ queue:    /data/beatsaber/beatsaverdownloader/queue (one key per line): headless downloads, tests, PC scripts
 ├─ ui:       a "BeatSaver" entry in CustomMaps' mod menu → list (latest / search), detail, Download with progress
 └─ log:      /data/beatsaber/beatsaverdownloader.log (truncated per start)
```

Rules carried over from CustomMaps / FPFCMode: resolve game methods by name, log to a file, `MethodInfo*` trailing arg,
GC handles for objects only C holds, no Tasks built in C, network and disk work never on the main thread.

## Steps

1. ✅ **Recon.** Done 2026-12-17, in `docs/recon.md`. The HTTPS question was settled by step 2 (the console's own
   libSceHttp/libSceSsl; how the game makes its own requests no longer matters). The screen: `TestFlowCoordinator`
   as our flow coordinator, a copied `LevelCollectionTableView` with detours for our rows, the search tab's
   `InputFieldView` (the game's keyboard opens for any such field), main-thread work from `VRInputModule.Process`.
   Not yet tried on the console: the first thing step 7 does. Original scope:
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
4. ✅ **Download, unzip, install.** Done 2026-12-17. `src/install.c`: download to
   `/data/beatsaber/beatsaverdownloader/tmp/<hash>.zip` (size checked against Content-Length, max 300 MB, progress
   reported), unzip into `tmp/<hash>/`, `custommaps_map_hash` must equal BeatSaver's hash, rename into
   `CustomLevels/<PC name>` (cut to 240 bytes keeping the `)`; ` (1)`, ` (2)` if taken, as on PC), write
   CustomMaps' reload request (since 2026-12-17 the call `custommaps_request_reload`, CustomMaps API version 2, the
   minimum: Siggi releases no CustomMaps with an older API, so there is no fallback). Already installed (CustomMaps' hashes, or installed this session) → nothing done.
   Leftovers in `tmp/` are removed at start.
   - `src/unzip.c`: entries flattened to their file name as on PC (`ZipArchiveEntry.Name`), so nothing can land
     outside the folder; an existing name isn't overwritten; stored + deflate only, CRC and sizes checked, no
     zip64 / encryption / multi-part, limits on entries and sizes. Streaming inflate with miniz's tinfl
     (`third_party/miniz`, MIT, 3.0.2) and a 32 KB window. `src/bfs.c`: file access (`tests/host/bfs_host.c` on PC).
   - **Host test** (`tests/host/unzip.sh`): 21 hand-made zips (`tools/make-test-zips.js`: path tricks `../`,
     absolute, backslash, drive letter; ".", ".."; duplicates; NUL in a name; bad CRC; encrypted; bzip2; more / less
     data than declared; too large; corrupt or cut deflate; zip64 marker; bad offsets; empty; not a zip; truncated)
     all as expected, nothing written outside. 49 real BeatSaver zips (20 latest + 29 from the library) unzip to
     exactly BeatSaver's hash, and the 29 library maps are byte-identical to the PC library's files.
   - **On the console** (`install-test` trigger file with keys): 2144 (4 MB) in 1.9 s, 56827 (`� (null)` name),
     56811 (`?` removed), 4e234 (`/` removed) in 0.4–3.2 s each; unzip 5–110 ms; 1021b "already installed";
     unknown key "not found". A taken name became `2144 (…) (1)`; a leftover in `tmp/` was removed. CustomMaps
     picked up each map within 1–2 s of the reload request (`levels: reload: … 1 maps built`), but only once its
     pack exists: a request written during startup waits until then (~16 s). Test maps removed afterwards.
5. ✅ **Download queue and interface for other plugins.** Done 2026-12-17. `src/queue.c`: one thread installs
   requests one at a time, in order (last 64 kept, a repeated unfinished request gets the same id). Requests come from
   - other plugins, through `src/beatsaverdownloader.h` (copy the header; exports found with
     `beatsaverdownloader_find`, API version 1): `beatsaverdownloader_request_key(key)` (the bsr id),
     `beatsaverdownloader_request_url(url, hash)` (a zip at any http:// or https:// URL, https certificates checked;
     optional expected hash), `beatsaverdownloader_request_status(id, &status)` (state, bytes, hash, folder, error);
   - the queue file `/data/beatsaber/beatsaverdownloader/queue` (a key, or "http(s)-URL [hash]", per line; read, then
     deleted; checked every 2 s);
   - the BeatSaver screen (steps 7-8).
   A zip from a URL is named as on PC when its hash is a BeatSaver map (`/maps/hash/{hash}`), else
   "<song name> - <mapper>" from Info.dat. http:// and https:// are accepted (Siggi, 2026-12-17: allow plain http
   too; https certificates are still always checked).
   Checked on the console (`request-test` trigger, which finds the exports with `beatsaverdownloader_find` as another
   plugin would): key, repeated key (same id), URL with and without hash (PC names through the lookup), already
   installed, wrong hash refused, HTTP 404, unknown key, bad arguments refused at once; queue file with two maps and a
   junk line. CustomMaps picked up every installed map. Plain http (second run, a zip served from the PC with its song name
   changed): named from Info.dat ("BSD http test washing machine - KyleT"); BeatSaver's http URL followed the redirect
   to https; a missing file failed with HTTP 404.
6. ✅ **"Already have it" index.** Done 2026-12-17: `install_is_installed` asks CustomMaps (`has_hash`, API version 2;
   no hash-cache file needed) and remembers what this plugin installed since the game started. The list marks
   installed maps with the row's heart badge and reloads when a download finishes; Download is skipped for them.
7. ✅ **In-game UI: list.** Done 2026-12-17 (`src/ui.c`; see docs/recon.md). A "BeatSaver" entry in CustomMaps' mod
   menu opens a screen built from the game's own view controllers and cells: the latest maps with cover, name,
   artist, mapper (the uploader when the map leaves it empty), length, BPM and the installed mark. A loader thread
   fetches pages and then covers (a page first); the next page loads when the last rows come into view, up to 100
   maps (5 pages; textures freed when a new list starts). The title says "loading", "nothing found" or the error, and
   reopening the screen retries a list that failed. Checked on the console: 3 pages of the latest maps.
8. ✅ **In-game UI: detail and download.** Done 2026-12-17. The right screen (a copy of the Options view, texts and
   cover copied from a list row, the Download button from the Practice button, all injected) shows cover, title,
   artist, mapper, !bsr key, length, BPM, votes, difficulties by characteristic, and warnings for Noodle / Mapping
   Extensions and 360°. Download sends the key to the step 5 queue; the button shows Waiting / percentage /
   Installing / Installed, and a failure shows the queue's error text with Retry. Progress is polled on the main
   thread from VRInputModule.Process (5 times a second, only while our screen is up). Checked on the console: two
   downloads (10 MB, 15 MB) with progress, installed mark, closing the screen mid-download and reopening.
   Moved to step 10: Cancel. Optional, later: preview audio from `previewURL`.
9. ✅ **In-game UI: search.** Done 2026-12-17. Text search: the search field above the list opens the game's keyboard
   (`UIKeyboard`, as the level selection's search tab); OK starts a BeatSaver text search (relevance order, paged
   like the latest list), an empty search goes back to the latest maps. Only OK while our screen is up counts: a
   search in Solo's own search tab is left alone. Checked on the console ("camellia", a search with no results,
   empty search, Solo's search). Sort: tabs below the search field (a copy of the gameplay setup's
   TextSegmentedControl, its stray cells removed, texts set after injection; the choice is polled in the frame tick):
   Newest (`/maps/latest` without text), Best match, Top rated (`/search/text` sortOrder Latest / Relevance /
   Rating; the text may be empty). Typing a search picks Best match unless Top rated is chosen; an empty search goes
   back to Newest. Checked on the console: top rated matches BeatSaver's, "camellia" under each sort.
10. ✅ **Robustness.** Done 2026-12-17.
    - Cancel: `beatsaverdownloader_request_cancel` (API version 2, state CANCELLED) and the Download button, which
      turns into Cancel while a map is queued or running (the status line says how far it got). A queued request is
      dropped at once; a running one stops at its next progress report (every 256 KB, between steps), until the map
      is moved into CustomLevels. Checked on the console: cancelled at 256 KB of 15 MB (stopped in 45 ms), cancelled
      while queued, the next request ran normally, nothing left in tmp; and from the button in the game.
    - Without CustomMaps: the game runs normally; the plugin waits 30 s for it, logs that it's required and stays
      idle (its detours only pass calls on). Checked on the console.
    - Dropped or stalled connections: every request has 20 s connect / send / receive timeouts (`src/https.c`), so a
      download fails instead of hanging the queue; the error shows in the panel with Retry. BeatSaver's HTTP 429
      shows as "BeatSaver asks to slow down". A list that failed loads again when the screen is reopened.
    - Game quit mid-download: tmp is emptied at the next start (step 4).
    - Already installed under another folder name: found by hash through CustomMaps (step 6).
    - Many downloads in a row: one at a time, in order (step 5 run of 9 requests); the screen follows any number
      of downloads (its table of requests reuses the oldest of 64 slots).
    - Memory: the list holds at most 100 maps; covers are 256x256 textures kept on the GPU only (markNonReadable),
      destroyed when a new list starts.
    - HTTP 429 (2026-12-17, with `tools/mock-429.js`: the first request of every path gets 429, later ones go on
      to BeatSaver; debug builds point the API and zip host at it with `beatsaverdownloader/test-hosts`). Single
      maps, playlists and playlist maps wait 10 s and try again, at most twice; a name lookup that gets 429 waits
      too and never falls back to an Info.dat name. Checked on the console: the start list after a 429 loads when
      the screen opens; 56823 installed on its third try (lookup, then zip, each refused once); a key that always
      gets 429 gave up with "BeatSaver asks to slow down (HTTP 429)"; a playlist (its file and both maps refused
      once) installed. That run found the Info.dat naming after a 429 lookup; fixed, and checked: zip and lookup
      each refused once, the map installed as "56823 (Full Of Danger - Rashed)".
    - No internet (2026-12-17, Siggi blocked the console's TCP at the router): with REJECT the list, a map and a
      playlist fail at once; with DROP each gives up after the 20 s timeout (0x80431068); the game stays responsive
      either way. Messages for players: "Can't reach BeatSaver: check the internet connection (0x…)" and
      "BeatSaver didn't answer: check the internet connection (0x…)" instead of the raw "network error". With
      the network back the list loads again.


After the plan (Siggi, 2026-12-17):

- **Play button.** An installed map's button says "Play" (no more greyed-out "Installed"): it closes the BeatSaver
  screen and opens Solo with the map selected in Custom Levels, not started, so the player picks characteristic and
  difficulty. As the main menu's Solo button: `LevelSelectionFlowCoordinator.Setup(State)` on the Solo flow
  (State: category CustomSongs, the level's pack and level from `BeatmapLevelsModel`, no beatmap key), then
  `MainFlowCoordinator.HandleMainMenuViewControllerDidFinish(…, SoloFreePlay)` once our screen is dismissed.
  Checked on the console: download, Play (Solo opened on the map), deleted with CustomMaps' delete button, the
  BeatSaver screen offered Download again.
- **Delete button** in the level detail view: CustomMaps adds it (08bd86c), as BetterSongList on PC. A map counts as
  installed for this plugin only as long as CustomMaps lists it, once it has.


## Playlists (Siggi, 2026-12-17)

Siggi decided: each playlist shows as its own pack in Custom Levels (CustomMaps' part, asked for 2026-12-17), and a
download of more than 50 maps asks first (the button's first press says how many; the second starts it).

| # | Step | Status |
|---|------|--------|
| P1 | Parser: BeatSaver's playlist search pages and .bplist files (hash, or levelid custom_level_<hash>; key; built-in levels have neither). Host test against Node, also on Siggi's 28 PC playlists (2389 songs) | ✅ |
| P2 | Playlist requests (`src/playlist.c`, API version 3: request/status/cancel, queue file `playlist <url>`): fetch the .bplist, save it into `/data/beatsaber/Playlists/BeatSaver/BeatSaver - <title>.bplist` (as on PC; other hosts `Playlists/<title>.bplist`), reload, then install the missing maps by exact hash (`r2cdn.beatsaver.com/<hash>.zip`), one per worker turn so single maps go first. 429: wait 10 s, retry once | ✅ (console: Curator's Picks November 2026 saved, all 10 maps installed; Cancel on a 29-map playlist stopped mid-map) |
| P3 | Screen: a "Playlists" tab (curated playlists; with search text, playlist search), playlist rows (maps, owner, total time, heart = on the console), details (owner, curated, maps/mappers, time, votes, description), Download / Update / Cancel with "map 3 of 20" progress, the >50 question | ✅ (console: curated list, details, the 102-map question, progress, Update) |
| P4 | CustomMaps shows the packs (848f00b; pack id `custom_levelpack_Playlist_<path under Playlists>`). A saved playlist gets "Play" (Solo on its pack, via `BeatmapLevelsModel.GetLevelPack`) and "Update" (fetch again, get missing maps) | ✅ (console) |
| P5 | **Get missing maps** (Siggi, 2026-12-25): an "On console" tab lists the playlist files CustomMaps reads (`Playlists/` and its folders, one level deep; search text filters by title), rows with "N maps, M missing" or "all here" and the pack's cover. Details: on the console / missing / the game's own levels, the file. "Play" + "Get M missing" (a playlist request with the file's path: only its missing maps, the file is left as it is; >50 asks), "Missing map 2 of 5" progress, Cancel | ✅ (console: 33 playlists scanned in 50 ms; a test playlist's 3 missing maps installed and the built-in song skipped, then Play opened its pack; a 60-map one asked first, Cancel stopped it after 2) |

Polish (2026-12-25): the main button (Download / Play / Cancel) is a copy of the game's filled Play button
(`StandardLevelDetailView._actionButton`), the second one keeps the Practice look; playlist rows hide the cell's
`BpmIcon`. Checked on the console.

Later / maybe: curated and ranked map lists, updating a map to its latest version, a "more by this mapper" link,
preview audio, one-click from BeatSaver's site (no: needs a PC-side helper). Done since: playlists, deleting maps
(CustomMaps), curated playlists.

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
