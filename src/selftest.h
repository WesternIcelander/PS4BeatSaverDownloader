#pragma once

// Step 2 HTTPS check: runs only when /data/beatsaber/beatsaverdownloader/https-test exists. Blocking.
void selftest_run_if_requested(void);

// Step 3 API check: runs only when /data/beatsaber/beatsaverdownloader/api-test exists (needs CustomMaps). Blocking.
void selftest_api_if_requested(void);

// Step 4 install check: installs the BeatSaver keys listed in /data/beatsaber/beatsaverdownloader/install-test.
void selftest_install_if_requested(void);

// Step 5 check: requests through the exported interface, listed in /data/beatsaber/beatsaverdownloader/request-test.
void selftest_requests_if_requested(void);
