# CLAUDE.md

BeatSaver downloader for Beat Saber on PS4 (CUSA12878, patch 2.04): a GoldHEN plugin, like BeatSaverDownloader on PC, that searches BeatSaver and downloads maps into `/data/beatsaber/CustomLevels/<folder>/`, where the CustomMaps plugin (`../CustomMaps`, submodule `external/CustomMaps`) loads them. It is separate from CustomMaps so its network code, unzip and UI can't break map loading, and CustomMaps never touches the network (decision of Siggi, 2026-12-17; see step 15 in `../CustomMaps/PLAN.md`).

- After a download, ask CustomMaps to reload by calling `custommaps_request_reload()` (CustomMaps API version 2, the minimum this plugin accepts; Siggi, 2026-12-17: no CustomMaps with an older API is released, so there is no fallback). CustomMaps rescans and updates the Custom Levels list without restarting the game. The reload file under `/data/beatsaber/custommaps/` is only for tools outside the console.
- Name folders as on PC (`<key> (<song name> - <mapper>)`) so a library copied from a PC matches.
- HTTPS: the console's own libSceHttp/libSceSsl (`src/https.c`) reaches every BeatSaver host with its built-in certificates (step 2). Keep `sceHttpsEnableOption` with the date checks: without it, expired certificates are accepted.

## Rules

- Python is not installed on this machine. Write helper scripts in Node (or PowerShell).
- In Git Bash, prefix `docker` commands with `MSYS_NO_PATHCONV=1`, or bind-mount paths get mangled.
- The IL2CPP bridge, the detour and the Dockerfile live in the shared repo `goldhen-il2cpp-bridge`: submodule `external/goldhen-il2cpp-bridge`, working copy `../Shared` (also used by CustomMaps and FPFCMode; see its README.md and how `../CustomMaps` builds with `docker/build.sh SHARED=../Shared`). Edit and commit in `../Shared`, then move the submodule (`git submodule update --remote`) and commit that here. Keep it free of project-specific code, and run its host test (`tests/host/run.sh`) after changing `hook.c`.
- Use only the `CUSA12878-patch0` files from `../GameDump/` for analysis. The `app0` files are the v1.00 base game. Decompiled PC sources (1.40.6) are in `../Analysis/`.
- **The plugin must not depend on FPFCMode** (`../FPFCMode`, a first-person testing aid). It may depend on CustomMaps (the mod menu of CustomMaps step 13, capabilities, reload): anyone modding Beat Saber on PS4 has it. Without CustomMaps it must still load and do nothing harmful (log and stay idle).
- Talk to CustomMaps only through `external/CustomMaps/src/custommaps.h` (prx exports found with `custommaps_find`, and files under `/data/beatsaber/custommaps/`). If CustomMaps needs a new interface, add it in `../CustomMaps` (its own repo, plan and rules), then move the submodule here.
- Commit when a step of the plan is complete, with a message naming the step, then push (push `../Shared` first if the submodule moved). Create a `PLAN.md` with the steps first and agree it with Siggi.
- On the console (PS4 MCP tools): after a crash, follow the "Crashes" section of `../CLAUDE.md` (don't `app_quit`; empty `/data/GoldHEN/plugins.ini`, read the klog, find and fix the cause, restore it and retest without asking; report the crash). Quit test levels once checked; do not play them to the end.
- Custom scores must never be uploaded to PSN.
