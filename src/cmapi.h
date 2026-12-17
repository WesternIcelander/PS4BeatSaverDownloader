#pragma once
// CustomMaps' interface (external/CustomMaps/src/custommaps.h), looked up once with custommaps_find.
// Everything here is NULL until cmapi_load() succeeds; the plugin stays idle without it.

#include "custommaps.h"

typedef struct CmApi {
    int version;
    custommaps_add_menu_button_fn add_menu_button;
    custommaps_menu_flow_coordinator_fn menu_flow_coordinator;
    custommaps_map_hash_fn map_hash;
    custommaps_has_hash_fn has_hash;
    custommaps_sha1_hex_fn sha1_hex;
    custommaps_json_parse_fn json_parse;
    custommaps_json_free_fn json_free;
    custommaps_json_root_fn json_root;
    custommaps_json_get_fn json_get;
    custommaps_request_reload_fn request_reload;
} CmApi;

extern CmApi g_cm;

// Looks CustomMaps up, retrying for up to `wait_ms` (plugins load in plugins.ini order). Returns 1 when every
// function this plugin needs was found and the API version is at least 2; logs what is missing otherwise.
int cmapi_load(int wait_ms);
