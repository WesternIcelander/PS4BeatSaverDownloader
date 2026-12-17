// BeatSaverDownloader: searches BeatSaver and downloads maps into /data/beatsaber/CustomLevels for CustomMaps
// (GoldHEN plugin). Needs CustomMaps; without it, it logs that and stays idle. Never depends on FPFC.

#include <stdint.h>
#include <string.h>

#include <GoldHEN.h>
#include <orbis/libkernel.h>

#include "bridge/il2cpp_bridge.h"
#include "beatsaver.h"
#include "cmapi.h"
#include "https.h"
#include "install.h"
#include "log.h"
#include "queue.h"
#include "selftest.h"
#include "ui.h"

#define attr_public __attribute__((visibility("default")))
// GoldHEN calls the plugin entry points with a misaligned stack; realign so -O2 SSE stores do not fault.
#define attr_entry __attribute__((force_align_arg_pointer))
#define attr_module_hidden __attribute__((weak)) __attribute__((visibility("hidden")))

attr_public const char *g_pluginName = "beatsaverdownloader";
attr_public const char *g_pluginDesc = "BeatSaver downloader for Beat Saber (CUSA12878)";
attr_public const char *g_pluginAuth = "Siggi";
attr_public uint32_t g_pluginVersion = BSD_VERSION;

#define GAME_TITLE_ID "CUSA12878"
#define DATA_DIR "/data/beatsaber/beatsaverdownloader"

static volatile int g_hooks_failed = -1;

// Runs on the game's main thread right after il2cpp_init returns, before any managed code.
static void on_runtime_ready(void) { g_hooks_failed = ui_install_hooks(); }

static void *attr_entry main_thread(void *arg)
{
    // First, so the bridge hooks il2cpp_init before it runs.
    int have_bridge = bridge_start(120 * 1000, on_runtime_ready);
    // Plugins load in plugins.ini order: give CustomMaps time to load before looking for it.
    int have_cm = cmapi_load(30 * 1000);
    int have_https = https_init(BSD_USER_AGENT) == 0;
    bs_hosts_init(); // debug builds: test hosts
    if (!have_https)
        LOG("HTTPS unavailable");

    selftest_run_if_requested(); // step 2: the HTTPS check, only on request; runs with or without CustomMaps
    if (have_cm) {
        install_cleanup();
        selftest_api_if_requested();     // step 3: the API client, only on request
        selftest_install_if_requested(); // step 4: download and install, only on request
        if (have_https)
            queue_start(); // step 5: requests from other plugins, the screen and the queue file
        selftest_requests_if_requested(); // step 5: the exported interface, only on request
        if (have_bridge && bridge_wait_ready(120 * 1000)) {
            LOG("game hooks: %d failed", g_hooks_failed);
            if (g_hooks_failed == 0)
                ui_start();
        } else {
            LOG("IL2CPP bridge not ready: no BeatSaver screen");
        }
    }

    if (!have_cm)
        LOG("CustomMaps (API version 2 or later) is required: staying idle");
    LOG("main thread done");
    scePthreadExit(NULL);
    return NULL;
}

int32_t attr_public attr_entry plugin_load(int32_t argc, const char *argv[])
{
    struct proc_info info;
    memset(&info, 0, sizeof(info));
    int have_info = sys_sdk_proc_info(&info) == 0;
    // Only touch the log file inside the game, so other titles never truncate it.
    if (!have_info || strcmp(info.titleid, GAME_TITLE_ID) == 0)
        log_open();
    if (have_info) {
        LOG("loaded v%x (%s) into %s %s pid=%d", BSD_VERSION, BSD_GIT_REV, info.titleid, info.version, info.pid);
        if (strcmp(info.titleid, GAME_TITLE_ID) != 0) {
            LOG("not %s, staying idle", GAME_TITLE_ID);
            return 0;
        }
    } else {
        LOG("loaded v%x (%s), sys_sdk_proc_info failed", BSD_VERSION, BSD_GIT_REV);
    }
    sceKernelMkdir(DATA_DIR, 0777);

    OrbisPthread thread;
    int rc = scePthreadCreate(&thread, NULL, main_thread, NULL, "bsd_main");
    if (rc != 0)
        LOG("scePthreadCreate failed: 0x%x", rc);
    return 0;
}

int32_t attr_public attr_entry plugin_unload(int32_t argc, const char *argv[])
{
    LOG("unloaded");
    return 0;
}

int32_t attr_module_hidden module_start(int64_t argc, const void *args) { return 0; }
int32_t attr_module_hidden module_stop(int64_t argc, const void *args) { return 0; }
