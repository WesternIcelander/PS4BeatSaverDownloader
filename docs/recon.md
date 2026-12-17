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

## Older firmware (researched 2026-12-17, Siggi's question about 5.05)

- **Roots:** Let's Encrypt's compatibility page lists PS4 as trusting ISRG Root X1 from system software **8.00**.
  Older reports (2017, 5.00 beta) say the PS4 trusted Let's Encrypt only through DST Root CA X3, whose cross-sign
  expired in September 2021. So **5.05 most likely lacks ISRG Root X1**: the bundled roots (step 2b) are needed there.
- **ECDSA:** no source says what 5.05's libSceSsl (Mocana NanoSSL, judging by its `CA_MGMT_` / `CERT_STORE_`
  exports) negotiates. Sony's current Web Content Guidelines (12.00) list ECDHE-ECDSA suites for the browser; a 2015
  capture of PS4 traffic showed TLS 1.0 with RSA key exchange, but that was the server's choice and says nothing
  about client support. FW 9.00 handles ECDSA P-384 (step 2: api.beatsaver.com works).
- **What BeatSaver offers a client without ECDSA** (openssl offering only RSA signatures / RSA suites):

  | Host | Use | RSA fallback |
  |---|---|---|
  | api.beatsaver.com | API | **none**: ECDSA P-384 only (Let's Encrypt YE2), handshake failure |
  | cdn.beatsaver.com | avatars | **none**: ECDSA P-384 only |
  | r2cdn.beatsaver.com | map zips | yes: RSA 2048, Google WR1 → GTS Root R1 → GlobalSign Root CA; even TLS 1.2 + RSA key exchange |
  | cfcdn.beatsaver.com | covers, previews | **none**: ECDSA P-256 only |

  So on a firmware without ECDSA (or without P-384) the API can't be reached however many roots we add; only a TLS
  library in the plugin would help (Decision 6 allows it). Zip downloads would still work.
- GlobalSign Root CA expires 2028-01-28; after that the Google chains need GTS Root R1/R4 directly, so both are
  bundled.

## The BeatSaver screen (step 1, checked 2026-12-17 in the 2.04 dump and the PC 1.40.6 sources)

PC BeatSaverDownloader subclasses `FlowCoordinator` and builds its views with BSML (managed code). A C plugin can't
define managed classes, so the screen is put together from game classes that already do what we need, copied with
`Object.Instantiate` (as CustomMaps' mod menu copies `OptionsViewController`), plus detours on a few game methods that
check `self` against our own objects and fall through to the original otherwise. Nothing here is tested on the
console yet; the step 7 spike checks it first.

**Flow coordinator: `TestFlowCoordinator`** (TypeDefIndex 5310). Concrete, and its whole `DidActivate` is
`if (addedToHierarchy) ProvideInitialViewControllers(_viewController, _leftViewController, _rightViewController,
_bottomScreenViewController, _topScreenViewController)`; the five fields are serialized (+0xB0..+0xD0), so we set them.
- Create: new `GameObject` + `AddComponent(TestFlowCoordinator)`. Copy the injected `FlowCoordinator._baseInputModule`
  (+0x20) from the `MainFlowCoordinator` (`custommaps_menu_flow_coordinator`), as the mod menu copies the raycaster's.
- Open from the mod-menu button (main thread): `MainFlowCoordinator.PresentFlowCoordinator(ours, null, Horizontal,
  false, false)` (0x003B1330). Title: `SetTitle` (0x003AFC20); back button: `showBackButton` setter (0x003B0150).
- Back: `FlowCoordinator.BackButtonWasPressed` is a 16-byte empty virtual, too short to detour. Detour
  `HandleScreenSystemBackButtonWasPressed` (0x003B4C50, 0x90 bytes) instead: for our coordinator, close the keyboard
  and `DismissFlowCoordinator(ours, …)` (0x003B1EC0) on the main flow coordinator.

**List: a copy of the level list's `LevelCollectionTableView`** (4989), so rows look like the game's song list.
`LevelListTableCell` (4760) has `_coverImage` (+0x88), `_songNameText` (+0x90), `_songAuthorText` (+0x98),
`_songDurationText` (+0xA8), `_songBpmText` (+0xB0), `_favoritesBadgeImage`, `_promoBadgeGo`, `_updatedBadgeGo`.
- Detours, ours only: `NumberOfCells` (0x01B95C30), `CellForIdx` (0x01B95D40: dequeue with
  `TableView.DequeueReusableCellForIdentifier` or instantiate `_levelCellPrefab`, then set the texts and the cover
  sprite directly instead of `SetDataFromLevelAsync`), `HandleDidSelectCellWithIndex` (0x01B96490: our selection).
  `CellSize` works unchanged (`_cellHeight`). Reload with `TableView.ReloadData` / `ReloadDataKeepingPosition`.
- The copy loses `[Inject]` fields; `OnEnable`/`OnDisable` use `_additionalContentModel` (+0x58): copy it from the
  original (the real song list's table view, found with `Resources.FindObjectsOfTypeAll`).
- Cell reuse calls `CancelAsyncOperations`, which is null-safe (`?.Cancel()`). The "installed" mark: the favourites
  badge or the "updated" badge, or a text prefix.
- Alternative considered: make real `BeatmapLevel`s and call `SetData`, so cells and even the level detail view fill
  themselves. Rejected for now: a `BeatmapLevel` needs preview media and per-difficulty data we don't have for maps
  that aren't on the console, and the detail view would offer Play.

**Text input and keyboard: the game's own.** The search tab (`LevelSearchViewController`, 5357) has
`_searchTextInputFieldView` (+0x98, an `HMUI.InputFieldView`). The keyboard is global: `UIKeyboardManager` (4774)
listens to every pointer press (`IVRInputModule.onProcessMousePressEvent`); a press on any `InputFieldView` with
`useGlobalKeyboard` opens `HMUI.UIKeyboard` under it, and OK moves to the next field or closes it. So a copy of the
search field placed on our screen should get the keyboard with no code of ours.
- Read the text: `InputFieldView.text` getter (0x019D0310). Search when the keyboard's OK is pressed: add a
  `System.Action` to `HMUI.UIKeyboard.okButtonWasPressedEvent` (add 0x019BB1D0; the keyboard is
  `UIKeyboardManager.keyboard`, 0x0035C570) with `bridge_new_delegate`, and check that our field was the one being
  edited; or a Search button next to the field. `onValueChanged` is a `UnityEvent<InputFieldView>`, whose generic
  delegate type is more work to make from C, so it isn't used.
- Close the keyboard when leaving: `UIKeyboardManager.CloseKeyboard` (0x01D3BDE0).

**Details and buttons.** A right-screen view: a copy of the mod menu's base (`OptionsViewController` with its tiles
hidden), with `TMP_Text` labels and buttons copied from `PracticeButton` with a `UnityAction` from
`bridge_new_delegate` (both already working in CustomMaps' mod menu). Download, progress text, Cancel, and Previous /
Next page (or load more at the end of the list).

**Covers.** Download the cover (cdn.beatsaver.com) on the plugin thread, then on the main thread `new Texture2D(2,2)`
+ `ImageConversion.LoadImage` + `Sprite.Create`, as CustomMaps does for covers (`levels.c`). Keep a small cache and
destroy textures that are no longer shown.

**Threads.** Network, unzip and install run on plugin threads; every Unity call on the main thread. Main-thread
work is queued and run from a detour on `VRUIControls.VRInputModule.Process` (0x031F5A40, every frame while the menu's
pointers are active), which also refreshes progress. Mod-menu button callbacks already run on the main thread.

**Tried on the console (2026-12-17, `src/ui.c`):** all of it works. The flow coordinator opens from the mod menu,
back returns to the main menu (the mod menu comes back); the copied list shows the latest maps with covers and reports
selection; Solo's real list is unaffected; the copied search field opens the game's keyboard and OK hands over its
text; opening the screen again works. Two lessons:
- **Copies must be injected.** Without it the game crashed (SIGSEGV, no managed exception) on the first frame after
  presenting: `HMUI.ScrollView._platformHelper` and other `[Inject]` fields were null. On this console a null
  access in game code is a crash, not a `NullReferenceException`. Fix: `DiContainer.InjectGameObject` (0x0324D200)
  on each copy before it is first enabled, with the menu's container from `LevelCollectionViewController._container`
  (+0x90), as BSML does on PC.
- **Reload the table once presented**, through `PresentFlowCoordinator`'s finished callback: before that its visible
  size is zero and it asks for no rows.
- The author text of `LevelListTableCell` has rich text off: plain text only.
- The keyboard's OK event fires for every input field; check that ours was the one being edited.

**What the step 7 spike had to show on the console:** our flow coordinator opens and the back button closes it; a copied
`LevelCollectionTableView` shows our rows with covers and reports selection, without disturbing the real song list;
a copied search field opens the keyboard and its text can be read.

## The trash icon (delete button), 2026-12-17

BetterSongList's delete button on PC (left of Practice, `BetterSongList.HarmonyPatches.UI.SongDeleteButton`) shows
`#DeleteIcon`: in BSML a `#` name is a sprite the game already has, found by name. It is Beat Saber's own sprite
"DeleteIcon" (next to "EditIcon" in `resources.assets`), present in the PS4 game too (CUSA12878-patch0
`Media/resources.assets`). Nothing to copy or license: find it at runtime with
`Resources.FindObjectsOfTypeAll(typeof(Sprite))` and the name "DeleteIcon", as BSML does. BetterSongList builds its
button as a copy of the Practice button, with the text replaced by an ImageView (scale 0.69, skew 0.2, the text's
color, material "UINoGlow"), minWidth 12, placed first among the buttons.
