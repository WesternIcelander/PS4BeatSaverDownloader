#pragma once

// Step 2 HTTPS check: runs only when /data/beatsaber/beatsaverdownloader/https-test exists. Blocking.
void selftest_run_if_requested(void);

// Step 3 API check: runs only when /data/beatsaber/beatsaverdownloader/api-test exists (needs CustomMaps). Blocking.
void selftest_api_if_requested(void);
