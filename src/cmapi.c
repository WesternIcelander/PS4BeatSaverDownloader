#include "cmapi.h"

#include <orbis/libkernel.h>

#include "log.h"

CmApi g_cm;

#define FIND(field, name)                                                                                              \
    do {                                                                                                               \
        api.field = (__typeof__(api.field))custommaps_find(name);                                                      \
        if (!api.field) {                                                                                              \
            LOG("CustomMaps: %s not found", name);                                                                     \
            missing++;                                                                                                 \
        }                                                                                                              \
    } while (0)

int cmapi_load(int wait_ms)
{
    custommaps_api_version_fn version = NULL;
    for (int waited = 0;; waited += 500) {
        version = (custommaps_api_version_fn)custommaps_find("custommaps_api_version");
        if (version || waited >= wait_ms)
            break;
        sceKernelUsleep(500 * 1000);
    }
    if (!version) {
        LOG("CustomMaps: not loaded");
        return 0;
    }
    CmApi api = {.version = version()};
    if (api.version < 2) {
        LOG("CustomMaps: API version %d, need 2", api.version);
        return 0;
    }
    int missing = 0;
    FIND(add_menu_button, "custommaps_add_menu_button");
    FIND(menu_flow_coordinator, "custommaps_menu_flow_coordinator");
    FIND(map_hash, "custommaps_map_hash");
    FIND(has_hash, "custommaps_has_hash");
    FIND(sha1_hex, "custommaps_sha1_hex");
    FIND(json_parse, "custommaps_json_parse");
    FIND(json_free, "custommaps_json_free");
    FIND(json_root, "custommaps_json_root");
    FIND(json_get, "custommaps_json_get");
    FIND(request_reload, "custommaps_request_reload");
    if (missing)
        return 0;
    g_cm = api;
    LOG("CustomMaps: API version %d", api.version);
    return 1;
}
