#pragma once
// The BeatSaver screen (PLAN.md steps 7-9; docs/recon.md "The BeatSaver screen"). Opened from CustomMaps' mod menu.

// Game hooks; call from the bridge's ready callback (main thread, before managed code). Returns the number that failed.
int ui_install_hooks(void);

// Adds the "BeatSaver" button to CustomMaps' mod menu and loads the first page. Plugin thread, after cmapi_load.
void ui_start(void);
