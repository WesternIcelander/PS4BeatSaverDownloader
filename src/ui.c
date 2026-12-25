// The BeatSaver screen (steps 7-8): the latest maps, a details panel with Download, progress from the queue.
//
// - Flow coordinator: a TestFlowCoordinator on a new GameObject, presented by the main flow coordinator. Its back
//   button is caught in FlowCoordinator.HandleScreenSystemBackButtonWasPressed.
// - Main view: a copy of the Options view (as CustomMaps' mod menu) with its tiles hidden, holding a copy of the
//   level list's LevelCollectionTableView (rows from BeatSaver through detours that only act on our copy) and a copy
//   of the search tab's InputFieldView (the game's keyboard opens for it).
//
// Unity is only called on the main thread (the mod-menu callback and the detours). The plugin thread fetches the
// page and the cover images beforehand.

#include "ui.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <orbis/libkernel.h>

#include "beatsaver.h"
#include "bridge/hook.h"
#include "bridge/il2cpp_bridge.h"
#include "cmapi.h"
#include "https.h"
#include "install.h"
#include "bfs.h"
#include "log.h"
#include "playlist.h"
#include "queue.h"

#define AT(obj, off, type) (*(type *)((uint8_t *)(obj) + (off)))

// Fields (2.04 dump).
#define TESTFLOW_MAIN_VC        0xB0  // TestFlowCoordinator._viewController
#define TESTFLOW_RIGHT_VC       0xC0  // TestFlowCoordinator._rightViewController
#define FLOW_IS_ACTIVATED       0xA2  // FlowCoordinator._isActivated
#define MAINFLOW_OPTIONS_VC     0x108 // MainFlowCoordinator._optionsViewController
#define MAINFLOW_SOLO           0xB8  // MainFlowCoordinator._soloFreePlayFlowCoordinator
#define MAINFLOW_MAIN_MENU_VC   0xF8  // MainFlowCoordinator._mainMenuViewController
#define MAINFLOW_LEVELS_MODEL   0x128 // MainFlowCoordinator._beatmapLevelsModel
#define STATE_CATEGORY_HAS      0x10  // LevelSelectionFlowCoordinator.State.levelCategory (Nullable: hasValue)
#define STATE_CATEGORY_VALUE    0x14  //   (value)
#define STATE_PACK              0x18  // State.beatmapLevelPack
#define STATE_LEVEL             0x38  // State.beatmapLevel (beatmapKey at 0x20 left empty: the player picks)
#define LEVEL_CATEGORY_CUSTOM   2     // SelectLevelCategoryViewController.LevelCategory.CustomSongs
#define LCTV_TABLE_VIEW         0x20  // LevelCollectionTableView._tableView
#define LCTV_ALPHABET           0x28  // LevelCollectionTableView._alphabetScrollbar
#define LCTV_CELL_PREFAB        0x30  // LevelCollectionTableView._levelCellPrefab
#define LCTV_CELL_REUSE_ID      0x38  // LevelCollectionTableView._levelCellsReuseIdentifier
#define LCTV_CELL_HEIGHT        0x50  // LevelCollectionTableView._cellHeight
#define CELL_COVER              0x88  // LevelListTableCell._coverImage
#define CELL_NAME               0x90  // LevelListTableCell._songNameText
#define CELL_AUTHOR             0x98  // LevelListTableCell._songAuthorText
#define CELL_FAVORITE           0xA0  // LevelListTableCell._favoritesBadgeImage
#define CELL_DURATION           0xA8  // LevelListTableCell._songDurationText
#define CELL_BPM                0xB0  // LevelListTableCell._songBpmText
#define CELL_PROMO_GO           0xF0  // LevelListTableCell._promoBadgeGo
#define CELL_UPDATED_GO         0xF8  // LevelListTableCell._updatedBadgeGo
#define CELL_DEFAULT_COVER      0x100 // LevelListTableCell._defaultCoverImage
#define SEARCH_INPUT            0x98  // LevelSearchViewController._searchTextInputFieldView
#define GSVC_SELECTION          0x78  // GameplaySetupViewController._selectionSegmentedControl (the sort's template)
#define SEGMENTED_SELECTED      0x60  // SegmentedControl._selectedCellNumber
#define PACK_COVER              0x28  // BeatmapLevelPack.coverImage
#define DETAIL_ACTION_BUTTON    0x20  // StandardLevelDetailView._actionButton (the filled Play button)
#define LCVC_CONTAINER          0x90  // LevelCollectionViewController._container ([Inject] DiContainer)

// Methods with same-arity overloads, by 2.04 dump address.
#define RVA_OBJECT_INSTANTIATE        0x02E6A3D0 // Instantiate(Object)
#define RVA_OBJECT_INSTANTIATE_PARENT 0x02E6A9C0 // Instantiate(Object, Transform)
#define RVA_OBJECT_DESTROY_IMMEDIATE  0x02E6AF30
#define RVA_OBJECT_SET_NAME           0x02E69920
#define RVA_OBJECT_SET_HIDE_FLAGS     0x02E6B2B0
#define RVA_GO_CTOR_NAME              0x02E641E0 // GameObject(string)
#define RVA_GO_GET_COMPONENT          0x02E5D5C0 // GetComponent(Type)
#define RVA_GO_GET_COMPONENT_CHILD    0x02E62F20 // GetComponentInChildren(Type)
#define RVA_GO_ADD_COMPONENT          0x02E63850
#define RVA_GO_SET_ACTIVE             0x02E63C60
#define RVA_GO_GET_TRANSFORM          0x02E63AB0
#define RVA_COMP_GET_GAMEOBJECT       0x02E5D4E0
#define RVA_TRANSFORM_FIND            0x02E79FB0
#define RVA_RESOURCES_FIND_ALL        0x02E5AED0 // Resources.FindObjectsOfTypeAll(Type)
#define RVA_TEXTURE2D_CTOR            0x02E3DD20 // Texture2D(int, int)
#define RVA_SPRITE_CREATE             0x02E7E020 // Sprite.Create(Texture2D, Rect, Vector2)
#define RVA_FLOW_SET_TITLE            0x003AFC20
#define RVA_FLOW_SET_SHOW_BACK        0x003B0150
#define RVA_FLOW_PRESENT              0x003B1330
#define RVA_FLOW_DISMISS              0x003B1EC0
#define RVA_FLOW_BACK_HANDLER         0x003B4C50 // FlowCoordinator.HandleScreenSystemBackButtonWasPressed
#define RVA_LCTV_INIT                 0x01B95220 // LevelCollectionTableView.Init()
#define RVA_LCTV_CELL_SIZE            0x01B95B80
#define RVA_LCTV_NUMBER_OF_CELLS      0x01B95C30
#define RVA_LCTV_CELL_FOR_IDX         0x01B95D40
#define RVA_LCTV_DID_SELECT           0x01B96490 // HandleDidSelectCellWithIndex
#define RVA_LCTV_REFRESH_AVAILABILITY 0x01B96AC0
#define RVA_TABLE_RELOAD              0x019DBC60
#define RVA_TABLE_RELOAD_KEEP         0x019E0A40 // ReloadDataKeepingPosition
#define RVA_VRINPUT_PROCESS           0x031F5A40 // VRUIControls.VRInputModule.Process
#define RVA_TABLE_DEQUEUE             0x019DA830
#define RVA_CELL_SET_REUSE_ID         0x019DD3A0
#define RVA_INPUT_GET_TEXT            0x019D0310
#define RVA_KEYBOARD_MANAGER_KEYBOARD 0x0035C570
#define RVA_KEYBOARD_MANAGER_CLOSE    0x01D3BDE0
#define RVA_DI_INJECT_GAME_OBJECT     0x0324D200 // Zenject.DiContainer.InjectGameObject(GameObject)
#define RVA_KEYBOARD_ADD_OK           0x019BB1D0 // HMUI.UIKeyboard.add_okButtonWasPressedEvent
#define RVA_SEGMENTED_SET_TEXTS       0x021FFDE0 // TextSegmentedControl.SetTexts(IReadOnlyList<string>, HashSet<int>)
#define RVA_SEGMENTED_SELECT          0x021FFC90 // SegmentedControl.SelectCellWithNumber(int)
#define RVA_LEVELS_GET_LEVEL          0x00987780 // BeatmapLevelsModel.GetBeatmapLevel(string)
#define RVA_LEVELS_GET_PACK_FOR_LEVEL 0x00987620 // BeatmapLevelsModel.GetLevelPackForLevelId(string)
#define RVA_LEVELS_GET_PACK           0x00987700 // BeatmapLevelsModel.GetLevelPack(string packId)
#define RVA_LEVEL_SELECTION_SETUP     0x01BFCA30 // LevelSelectionFlowCoordinator.Setup(State)
#define RVA_MAINFLOW_MENU_DID_FINISH  0x01BFF750 // MainFlowCoordinator.HandleMainMenuViewControllerDidFinish (Solo button)
#define RVA_TABLE_SELECT              0x019E0AB0 // TableView.SelectCellWithIdx(int, bool)
#define RVA_TABLE_SCROLL_TO           0x019DD010 // TableView.ScrollToCellWithIdx(int, ScrollPositionType, bool)

// --- The list (loaded by the plugin's loader thread) -------------------------------------------------------------
//
// The loader thread fetches pages (latest, or a text search) and then covers, one request at a time; a page always
// goes before covers. It only appends to g_items past g_count and bumps g_count under the lock; the main thread
// starts a new list (g_count = 0, g_list_gen++) and turns cover bytes into sprites. Old results arriving for an older
// list (another generation) are dropped.

#define LIST_MAX 100 // 5 pages; covers are 256x256, ~0.3 MB of texture each

enum { COVER_NONE, COVER_FETCHING, COVER_BYTES, COVER_DONE };

typedef struct {
    BsMap map;         // a playlist row: only key ("pl<id>"), name and cover_url are set
    int is_pl;
    BsPlaylist pl;     // is_pl
    int saved;         // is_pl: its .bplist is on the console
    int local;         // is_pl: a playlist file on the console ("On console"; pl.id is made from its path)
    char path[256];    // local: the file
    int missing;       // local: its custom maps that aren't installed
    int builtin;       // local: its songs that aren't custom maps
    int cover_state;
    unsigned char *cover; // COVER_BYTES: from the loader, freed once made into a sprite
    size_t cover_len;
    void *sprite;         // main thread
    uint32_t sprite_handle;
} Item;

static Item g_items[LIST_MAX];
static int g_count;          // filled items (written under the lock; read atomically)
static int g_list_gen;
enum { SORT_NEWEST, SORT_RELEVANCE, SORT_RATING, SORT_PLAYLISTS, SORT_LOCAL, SORT_COUNT };
static const char *const k_sort_label[SORT_COUNT] = {"Newest", "Best match", "Top rated", "Playlists", "On console"};
static const char *const k_sort_api[SORT_COUNT] = {"Latest", "Relevance", "Rating", "", ""};
static int g_list_sort;      // SORT_*
static int g_list_search;    // 0: /maps/latest (newest, no text), 1: /search/text with g_list_query and g_list_sort
static char g_list_query[128];
static int g_list_next_page; // search page index of the next page
static int g_list_more;      // another page exists
static int g_list_loading;   // a page is wanted or being fetched
static int g_job_pending;
static char g_list_err[160];
static int g_rows_dirty, g_covers_dirty, g_scroll_top;
static OrbisPthreadMutex g_list_lock;
static int g_list_lock_ok;
static BsPage g_stage; // the loader's page
static BsPlaylistPage g_stage_pl;

#define LIST_LOCK() scePthreadMutexLock(&g_list_lock)
#define LIST_UNLOCK() scePthreadMutexUnlock(&g_list_lock)

static int list_count(void) { return __atomic_load_n(&g_count, __ATOMIC_ACQUIRE); }

// --- Managed helpers ---------------------------------------------------------------------------------------------

static char g_err[1024];

static Il2CppObject *call(const char *what, const MethodInfo *m, void *obj, void **params)
{
    g_err[0] = 0;
    if (!m) {
        LOG("ui: %s: method not found", what);
        snprintf(g_err, sizeof(g_err), "method not found");
        return NULL;
    }
    Il2CppObject *r = bridge_invoke(m, obj, params, g_err, sizeof(g_err));
    if (g_err[0])
        LOG("ui: %s threw: %.500s", what, g_err);
    return r;
}

static void set_ref(void *obj, int off, void *value)
{
    void **field = (void **)((uint8_t *)obj + off);
    if (il2cpp.gc_wbarrier_set_field)
        il2cpp.gc_wbarrier_set_field(obj, field, value);
    else
        *field = value;
}

static const MethodInfo *M(const char *ns, const char *klass, uint32_t rva)
{
    const MethodInfo *m = bridge_find_method_rva(NULL, ns, klass, rva);
    if (!m)
        LOG("ui: %s.%s @0x%x not found", ns, klass, rva);
    return m;
}

static const MethodInfo *N(const char *ns, const char *klass, const char *name, int argc)
{
    const MethodInfo *m = bridge_find_method(NULL, ns, klass, name, argc);
    if (!m)
        LOG("ui: %s.%s::%s/%d not found", ns, klass, name, argc);
    return m;
}

static Il2CppObject *type_of(const char *ns, const char *klass)
{
    Il2CppClass *k = bridge_find_class(NULL, ns, klass);
    if (!k)
        LOG("ui: class %s.%s not found", ns, klass);
    return k ? bridge_type_object(k) : NULL;
}

static void *game_object(void *component)
{
    return call("Component.gameObject", M("UnityEngine", "Component", RVA_COMP_GET_GAMEOBJECT), component, NULL);
}

static void *transform_of(void *go)
{
    return call("GameObject.transform", M("UnityEngine", "GameObject", RVA_GO_GET_TRANSFORM), go, NULL);
}

static void *get_component(void *go, Il2CppObject *type)
{
    void *args[1] = {type};
    return type ? call("GameObject.GetComponent", M("UnityEngine", "GameObject", RVA_GO_GET_COMPONENT), go, args) : NULL;
}

static void set_active(void *go, int active)
{
    uint8_t v = active ? 1 : 0;
    void *args[1] = {&v};
    call("GameObject.SetActive", M("UnityEngine", "GameObject", RVA_GO_SET_ACTIVE), go, args);
}

static void set_name(void *obj, const char *name)
{
    void *args[1] = {il2cpp.string_new(name)};
    call("Object.name", M("UnityEngine", "Object", RVA_OBJECT_SET_NAME), obj, args);
}

static void *instantiate(void *obj, void *parent)
{
    if (!parent) {
        void *args[1] = {obj};
        return call("Object.Instantiate", M("UnityEngine", "Object", RVA_OBJECT_INSTANTIATE), NULL, args);
    }
    void *args[2] = {obj, parent};
    return call("Object.Instantiate", M("UnityEngine", "Object", RVA_OBJECT_INSTANTIATE_PARENT), NULL, args);
}

static void set_text(void *tmp_text, const char *text)
{
    if (!tmp_text)
        return;
    void *args[1] = {il2cpp.string_new(text)};
    call("TMP_Text.text", N("TMPro", "TMP_Text", "set_text", 1), tmp_text, args);
}

static void set_enabled(void *behaviour, int on)
{
    if (!behaviour)
        return;
    uint8_t v = on ? 1 : 0;
    void *args[1] = {&v};
    call("Behaviour.enabled", N("UnityEngine", "Behaviour", "set_enabled", 1), behaviour, args);
}

typedef struct {
    float x, y;
} Vec2;

static void set_vec2(void *rect_transform, const char *setter, float x, float y)
{
    Vec2 v = {x, y};
    void *args[1] = {&v};
    call(setter, N("UnityEngine", "RectTransform", setter, 1), rect_transform, args);
}

static void *find_first(const char *ns, const char *klass, void *except)
{
    void *args[1] = {type_of(ns, klass)};
    if (!args[0])
        return NULL;
    Il2CppArray *all = (Il2CppArray *)call("Resources.FindObjectsOfTypeAll",
                                           M("UnityEngine", "Resources", RVA_RESOURCES_FIND_ALL), NULL, args);
    uintptr_t n = all ? il2cpp.array_length(all) : 0;
    for (uintptr_t i = 0; i < n; i++)
        if (bridge_array_data(all)[i] != except)
            return bridge_array_data(all)[i];
    return NULL;
}

// Copies (Object.Instantiate) lose what Zenject injected (e.g. HMUI.ScrollView._platformHelper, used every frame: a
// copy without it crashes the game). The menu's container injects them again, as BSML does on PC.
static void *g_container;

static int inject(void *go)
{
    void *args[1] = {go};
    call("DiContainer.InjectGameObject", M("Zenject", "DiContainer", RVA_DI_INJECT_GAME_OBJECT), g_container, args);
    return !g_err[0];
}

static void dont_unload(void *unity_object)
{
    int32_t flags = 32; // HideFlags.DontUnloadUnusedAsset
    void *args[1] = {&flags};
    if (unity_object)
        call("Object.hideFlags", M("UnityEngine", "Object", RVA_OBJECT_SET_HIDE_FLAGS), unity_object, args);
}

// A Sprite from JPG/PNG bytes: Texture2D + ImageConversion.LoadImage + Sprite.Create (as CustomMaps' covers).
static void *sprite_from_image(const unsigned char *bytes, size_t len)
{
    Il2CppClass *tex_k = bridge_find_class(NULL, "UnityEngine", "Texture2D");
    void *tex = tex_k ? il2cpp.object_new(tex_k) : NULL;
    int32_t w = 2, h = 2;
    void *ctor_args[2] = {&w, &h};
    if (!tex || (call("Texture2D..ctor", M("UnityEngine", "Texture2D", RVA_TEXTURE2D_CTOR), tex, ctor_args), g_err[0]))
        return NULL;
    uint32_t root = il2cpp.gchandle_new(tex, false);
    Il2CppArray *arr = il2cpp.array_new(bridge_find_class(NULL, "System", "Byte"), (uintptr_t)len);
    memcpy(bridge_array_data(arr), bytes, len);
    uint8_t no_readable = 1; // markNonReadable: the pixels live on the GPU only (no second copy in RAM)
    void *load_args[3] = {tex, arr, &no_readable};
    Il2CppObject *ok = call("ImageConversion.LoadImage", N("UnityEngine", "ImageConversion", "LoadImage", 3), NULL, load_args);
    void *sprite = NULL;
    if (ok && *(uint8_t *)il2cpp.object_unbox(ok)) {
        Il2CppObject *bw = call("Texture.width", N("UnityEngine", "Texture", "get_width", 0), tex, NULL);
        Il2CppObject *bh = call("Texture.height", N("UnityEngine", "Texture", "get_height", 0), tex, NULL);
        int32_t tw = bw ? *(int32_t *)il2cpp.object_unbox(bw) : 0, th = bh ? *(int32_t *)il2cpp.object_unbox(bh) : 0;
        struct { float x, y, w, h; } rect = {0, 0, (float)tw, (float)th};
        Vec2 pivot = {0.5f, 0.5f};
        void *sprite_args[3] = {tex, &rect, &pivot};
        sprite = call("Sprite.Create", M("UnityEngine", "Sprite", RVA_SPRITE_CREATE), NULL, sprite_args);
        dont_unload(tex);
        dont_unload(sprite);
    }
    il2cpp.gchandle_free(root);
    return sprite;
}

// --- The screen --------------------------------------------------------------------------------------------------

static void *g_flow, *g_view, *g_table, *g_input, *g_keyboard_manager, *g_sort_ctl;
static uint32_t g_flow_handle, g_view_handle;
static int g_ok_listener_added;

// The map's mapper, or its uploader when the map's metadata leaves it empty.
static const char *mapper_of(const BsMap *m) { return m->mapper[0] ? m->mapper : m->uploader; }

static int is_ours(void *table) { return table && table == g_table; }

// A sprite for item i's cover once its bytes are here (main thread).
// The cover CustomMaps gave the pack of a playlist file (its own sprite: never destroyed here), or NULL.
static void *pack_of(const char *path);
static void *pack_cover(const char *path)
{
    void *pack = pack_of(path);
    return pack ? AT(pack, PACK_COVER, void *) : NULL;
}

static void *cover_sprite(int i)
{
    if (i < 0 || i >= list_count())
        return NULL;
    Item *it = &g_items[i];
    if (it->local)
        return pack_cover(it->path);
    if (it->sprite)
        return it->sprite;
    unsigned char *bytes = NULL;
    size_t len = 0;
    LIST_LOCK();
    if (it->cover_state == COVER_BYTES) {
        bytes = it->cover;
        len = it->cover_len;
        it->cover = NULL;
        it->cover_state = COVER_DONE; // tried once
    }
    LIST_UNLOCK();
    if (!bytes)
        return NULL;
    it->sprite = sprite_from_image(bytes, len);
    free(bytes);
    if (it->sprite)
        it->sprite_handle = il2cpp.gchandle_new(it->sprite, false);
    else
        LOG("ui: cover of %s: not an image the game can read", it->map.key);
    return it->sprite;
}

static void destroy_object(void *obj)
{
    if (!obj)
        return;
    void *args[1] = {obj};
    call("Object.Destroy", N("UnityEngine", "Object", "Destroy", 1), NULL, args);
}

static void detail_clear(void);

// Starts a new list: the latest maps, or a search (text and/or sort) (main thread, or the plugin thread before any
// sprite exists).
static void list_start(const char *query, int sort)
{
    char q[sizeof(g_list_query)]; // query may be g_list_query itself
    snprintf(q, sizeof(q), "%s", query ? query : "");
    query = q;
    int search = query[0] || sort != SORT_NEWEST;
    if (!g_list_lock_ok)
        return;
    LIST_LOCK();
    int n = g_count;
    __atomic_store_n(&g_count, 0, __ATOMIC_RELEASE);
    g_list_gen++;
    g_list_search = search;
    g_list_sort = sort;
    snprintf(g_list_query, sizeof(g_list_query), "%s", query);
    g_list_next_page = 0;
    g_list_more = 0;
    g_list_err[0] = 0;
    g_job_pending = 1;
    g_list_loading = 1;
    g_rows_dirty = 1;
    g_scroll_top = 1;
    for (int i = 0; i < n; i++) {
        free(g_items[i].cover);
        g_items[i].cover = NULL;
        g_items[i].cover_state = COVER_NONE;
    }
    LIST_UNLOCK();
    for (int i = 0; i < n; i++) {
        Item *it = &g_items[i];
        if (it->sprite) {
            void *tex = call("Sprite.texture", N("UnityEngine", "Sprite", "get_texture", 0), it->sprite, NULL);
            destroy_object(it->sprite);
            destroy_object(tex);
            il2cpp.gchandle_free(it->sprite_handle);
            it->sprite = NULL;
            it->sprite_handle = 0;
        }
    }
    detail_clear();
    LOG("ui: list: \"%s\", %s", g_list_query, k_sort_label[sort]);
}

// The table shows the last rows: fetch the next page if there is one.
static void list_want_more(void)
{
    LIST_LOCK();
    if (g_list_more && !g_list_loading && !g_job_pending) {
        g_job_pending = 1;
        g_list_loading = 1;
        LOGD("ui: list: next page");
    }
    LIST_UNLOCK();
}

static void list_title(char *out, size_t cap)
{
    LIST_LOCK();
    int n = g_count, loading = g_list_loading;
    char err[160], query[128];
    snprintf(err, sizeof(err), "%s", g_list_err);
    snprintf(query, sizeof(query), "%s", g_list_query);
    int search = g_list_search, sort = g_list_sort;
    LIST_UNLOCK();
    if (sort == SORT_LOCAL) {
        snprintf(out, cap, "Playlists on this console%s%s", query[0] ? ": " : "", query);
        if (n == 0 && !loading && !err[0]) {
            size_t len = strlen(out);
            snprintf(out + len, cap - len, query[0] ? " (nothing found)" : " (none yet)");
            return;
        }
    } else if (sort == SORT_PLAYLISTS && query[0])
        snprintf(out, cap, "Playlists: %s", query);
    else if (sort == SORT_PLAYLISTS)
        snprintf(out, cap, "BeatSaver: curated playlists");
    else if (query[0])
        snprintf(out, cap, "Search: %s", query);
    else
        snprintf(out, cap, "BeatSaver: %s", sort == SORT_RATING ? "top rated" : "newest");
    size_t len = strlen(out);
    if (err[0] && n == 0)
        snprintf(out + len, cap - len, " (%s)", err);
    else if (loading && n == 0)
        snprintf(out + len, cap - len, " (loading)");
    else if (search && n == 0)
        snprintf(out + len, cap - len, " (nothing found)");
}

static void set_title(const char *title)
{
    int32_t anim = 0;
    void *args[2] = {il2cpp.string_new(title), &anim};
    call("FlowCoordinator.SetTitle", M("HMUI", "FlowCoordinator", RVA_FLOW_SET_TITLE), g_flow, args);
}

// --- The details panel (right screen) ----------------------------------------------------------------------------

static void *g_detail;  // its ViewController
static uint32_t g_detail_handle;
static void *g_default_cover; // the level cell's default cover (a game asset)
static void *g_d_cover, *g_d_title, *g_d_info, *g_d_status, *g_d_button, *g_d_button_text;
static void *g_d_button2, *g_d_button2_text; // "Update", next to "Play" for a saved playlist
static int g_two_buttons = -1;               // the layout shown
static int g_selected = -1; // row in the list, -1: none
static BsMap g_sel_map;      // the map shown (a copy: the list may be replaced)
static int g_have_sel;
static int g_sel_is_pl;      // a playlist is shown (g_sel_pl)
static BsPlaylist g_sel_pl;
static int g_sel_pl_saved;
static int g_sel_local;      // a playlist file on the console: g_sel_path, g_sel_missing, g_sel_builtin
static char g_sel_path[256];
static int g_sel_missing, g_sel_builtin;
static int g_pl_armed;       // the playlist whose big download was asked about (press again), or 0
#define PL_ASK_ABOVE 50      // more maps than this: the first press asks (Siggi, 2026-12-17)
static char g_last_status[200], g_last_label[32], g_last_label2[32];

// What a playlist request is made with: the .bplist's URL, or the file on the console.
static const char *sel_pl_url(void) { return g_sel_local ? g_sel_path : g_sel_pl.download_url; }

typedef struct {
    char key[16];
    int id;
    int last_state;
} UiRequest;
static UiRequest g_ui_req[64];
static int g_ui_req_count, g_ui_req_next;

typedef struct {
    int pl_id; // BeatSaver playlist id
    int id;    // playlist request
    int last_state;
} UiPlRequest;
static UiPlRequest g_ui_pl[8];
static int g_ui_pl_count, g_ui_pl_next;

static UiPlRequest *pl_request_for(int pl_id)
{
    for (int i = 0; i < g_ui_pl_count; i++)
        if (g_ui_pl[i].pl_id == pl_id)
            return &g_ui_pl[i];
    return NULL;
}

static UiRequest *request_for(const char *key)
{
    for (int i = 0; i < g_ui_req_count; i++)
        if (strcmp(g_ui_req[i].key, key) == 0)
            return &g_ui_req[i];
    return NULL;
}

static void place(void *go, float x0, float y0, float x1, float y1)
{
    void *rt = transform_of(go);
    set_vec2(rt, "set_anchorMin", x0, y0);
    set_vec2(rt, "set_anchorMax", x1, y1);
    set_vec2(rt, "set_pivot", 0.5f, 0.5f);
    set_vec2(rt, "set_sizeDelta", 0, 0);
    set_vec2(rt, "set_anchoredPosition", 0, 0);
}

static void set_float(void *obj, const char *klass_ns, const char *klass, const char *setter, float v)
{
    void *args[1] = {&v};
    call(setter, N(klass_ns, klass, setter, 1), obj, args);
}

static void set_int(void *obj, const char *klass_ns, const char *klass, const char *setter, int32_t v)
{
    void *args[1] = {&v};
    call(setter, N(klass_ns, klass, setter, 1), obj, args);
}

static void set_bool_prop(void *obj, const char *klass_ns, const char *klass, const char *setter, int v)
{
    uint8_t b = v ? 1 : 0;
    void *args[1] = {&b};
    call(setter, N(klass_ns, klass, setter, 1), obj, args);
}

#define TMP_ALIGN_TOP     258 // TextAlignmentOptions.Top
#define TMP_ALIGN_TOPLEFT 257
#define TMP_ALIGN_CENTER  514

// A text from the song list's row style (a copy of its song-name text).
static void *make_text(void *parent_t, void *template_text, const char *name, float size, int32_t align, float x0,
                       float y0, float x1, float y1)
{
    void *go = instantiate(game_object(template_text), parent_t);
    if (!go)
        return NULL;
    set_name(go, name);
    place(go, x0, y0, x1, y1);
    void *t = get_component(go, type_of("TMPro", "TMP_Text"));
    if (t) {
        set_bool_prop(t, "TMPro", "TMP_Text", "set_enableAutoSizing", 0);
        set_float(t, "TMPro", "TMP_Text", "set_fontSize", size);
        set_int(t, "TMPro", "TMP_Text", "set_alignment", align);
        set_bool_prop(t, "TMPro", "TMP_Text", "set_enableWordWrapping", 1);
        set_int(t, "TMPro", "TMP_Text", "set_overflowMode", 1); // Ellipsis
        set_bool_prop(t, "TMPro", "TMP_Text", "set_richText", 1);
        set_text(t, "");
    }
    set_active(go, 1);
    return t;
}

static void destroy_in_children(void *go, Il2CppObject *type)
{
    if (!type)
        return;
    for (int guard = 0; guard < 8; guard++) {
        void *args[1] = {type};
        void *c = call("GetComponentInChildren", M("UnityEngine", "GameObject", RVA_GO_GET_COMPONENT_CHILD), go, args);
        if (!c)
            return;
        void *dargs[1] = {c};
        call("Object.DestroyImmediate", M("UnityEngine", "Object", RVA_OBJECT_DESTROY_IMMEDIATE), NULL, dargs);
        if (g_err[0])
            return;
    }
}

// The level detail view's Practice button, as CustomMaps' mod menu uses it.
static void *find_button(const char *wanted)
{
    void *args[1] = {type_of("UnityEngine.UI", "Button")};
    Il2CppArray *all = (Il2CppArray *)call("Resources.FindObjectsOfTypeAll",
                                           M("UnityEngine", "Resources", RVA_RESOURCES_FIND_ALL), NULL, args);
    uintptr_t n = all ? il2cpp.array_length(all) : 0;
    for (uintptr_t i = 0; i < n; i++) {
        void *b = bridge_array_data(all)[i];
        char name[64];
        Il2CppString *s = (Il2CppString *)call("Object.name", N("UnityEngine", "Object", "get_name", 0), b, NULL);
        if (strcmp(bridge_string_utf8(s, name, sizeof(name)), wanted) == 0)
            return b;
    }
    return NULL;
}

static void update_status(void);

// After our screen is dismissed: open Solo as its menu button does; Setup has given it the level to select.
static void on_dismissed_for_play(void *context, const MethodInfo *method)
{
    (void)context;
    (void)method;
    void *main_flow = g_cm.menu_flow_coordinator();
    if (!main_flow)
        return;
    int32_t solo = 0; // MainMenuViewController.MenuButton.SoloFreePlay
    void *args[2] = {AT(main_flow, MAINFLOW_MAIN_MENU_VC, void *), &solo};
    call("MainFlowCoordinator.HandleMainMenuViewControllerDidFinish",
         M("", "MainFlowCoordinator", RVA_MAINFLOW_MENU_DID_FINISH), main_flow, args);
    LOG("ui: play: Solo opened%s", g_err[0] ? " (failed)" : "");
}

// "Play" on an installed map: Solo with the map selected in Custom Levels (not started: the player picks the
// characteristic and difficulty), as the level's own list would show it.
static void open_solo(void *main_flow, void *pack, void *level);

static void play_selected(void)
{
    void *main_flow = g_cm.menu_flow_coordinator();
    if (!main_flow || !g_have_sel)
        return;
    char level_id[64];
    int n = snprintf(level_id, sizeof(level_id), "custom_level_%s", g_sel_map.hash);
    for (int i = 13; i < n; i++) // SongCore's ids use the upper-case hash
        if (level_id[i] >= 'a' && level_id[i] <= 'z')
            level_id[i] = (char)(level_id[i] - 32);
    void *model = AT(main_flow, MAINFLOW_LEVELS_MODEL, void *);
    void *idargs[1] = {il2cpp.string_new(level_id)};
    void *level = model ? call("BeatmapLevelsModel.GetBeatmapLevel", M("", "BeatmapLevelsModel", RVA_LEVELS_GET_LEVEL),
                               model, idargs) : NULL;
    void *pack = model ? call("BeatmapLevelsModel.GetLevelPackForLevelId",
                              M("", "BeatmapLevelsModel", RVA_LEVELS_GET_PACK_FOR_LEVEL), model, idargs) : NULL;
    if (!level || !pack) {
        LOG("ui: play %s: not in the song list (level %p, pack %p)", level_id, level, pack);
        set_text(g_d_status, "Not in the song list yet: try again in a moment");
        snprintf(g_last_status, sizeof(g_last_status), "-");
        return;
    }
    LOG("ui: play %s (%s)", g_sel_map.key, level_id);
    open_solo(main_flow, pack, level);
}

// Closes our screen and opens Solo on the Custom Levels tab with this pack, and this level selected (or none).
static void open_solo(void *main_flow, void *pack, void *level)
{
    // LevelSelectionFlowCoordinator.State is nested: its class comes from the field Setup stores it in.
    static Il2CppClass *state_k;
    if (!state_k) {
        FieldInfo *f = il2cpp.class_get_field_from_name(bridge_find_class(NULL, "", "LevelSelectionFlowCoordinator"),
                                                        "_startState");
        state_k = f ? il2cpp.class_from_type(il2cpp.field_get_type(f)) : NULL;
    }
    void *state = state_k ? il2cpp.object_new(state_k) : NULL;
    if (!state) {
        LOG("ui: play: no LevelSelectionFlowCoordinator.State class");
        return;
    }
    AT(state, STATE_CATEGORY_HAS, uint8_t) = 1;
    AT(state, STATE_CATEGORY_VALUE, int32_t) = LEVEL_CATEGORY_CUSTOM;
    set_ref(state, STATE_PACK, pack);
    if (level)
        set_ref(state, STATE_LEVEL, level);
    void *sargs[1] = {state};
    call("LevelSelectionFlowCoordinator.Setup", M("", "LevelSelectionFlowCoordinator", RVA_LEVEL_SELECTION_SETUP),
         AT(main_flow, MAINFLOW_SOLO, void *), sargs);
    if (g_keyboard_manager)
        call("UIKeyboardManager.CloseKeyboard", M("", "UIKeyboardManager", RVA_KEYBOARD_MANAGER_CLOSE), g_keyboard_manager, NULL);
    int32_t direction = 0;
    uint8_t no = 0;
    Il2CppObject *done = bridge_new_delegate(bridge_find_class(NULL, "System", "Action"), (void *)on_dismissed_for_play, NULL);
    void *dargs[4] = {g_flow, &direction, done, &no};
    call("FlowCoordinator.DismissFlowCoordinator", M("HMUI", "FlowCoordinator", RVA_FLOW_DISMISS), main_flow, dargs);
}

// The pack CustomMaps made for a playlist file ("custom_levelpack_Playlist_" + its path under Playlists), or NULL.
static void *pack_of(const char *path)
{
    void *main_flow = g_cm.menu_flow_coordinator();
    void *model = main_flow ? AT(main_flow, MAINFLOW_LEVELS_MODEL, void *) : NULL;
    if (!model)
        return NULL;
    char pack_id[340];
    const char *rel = strncmp(path, PLAYLISTS_DIR "/", sizeof(PLAYLISTS_DIR)) == 0 ? path + sizeof(PLAYLISTS_DIR) : path;
    snprintf(pack_id, sizeof(pack_id), "custom_levelpack_Playlist_%s", rel);
    void *args[1] = {il2cpp.string_new(pack_id)};
    return call("BeatmapLevelsModel.GetLevelPack", M("", "BeatmapLevelsModel", RVA_LEVELS_GET_PACK), model, args);
}

// The saved playlist's pack in Custom Levels.
static void play_playlist(void)
{
    void *main_flow = g_cm.menu_flow_coordinator();
    if (!main_flow)
        return;
    const BsPlaylist *p = &g_sel_pl;
    char path[300];
    UiPlRequest *r = pl_request_for(p->id);
    BeatSaverDownloaderPlaylistStatus st;
    st.size = sizeof(st);
    if (g_sel_local)
        snprintf(path, sizeof(path), "%s", g_sel_path);
    else if (r && playlist_status(r->id, &st) == 0 && st.file[0]) // the name it was saved under (its own title)
        snprintf(path, sizeof(path), "%s", st.file);
    else
        playlist_path(p->download_url, p->name, path, sizeof(path));
    void *pack = pack_of(path);
    if (!pack) {
        LOG("ui: play playlist: no pack for %s", path);
        set_text(g_d_status, "Not in Custom Levels yet: try again in a moment");
        snprintf(g_last_status, sizeof(g_last_status), "-");
        return;
    }
    LOG("ui: play playlist %d (%s)", p->id, path);
    open_solo(main_flow, pack, NULL);
}

static int pl_running(void)
{
    UiPlRequest *r = pl_request_for(g_sel_pl.id);
    BeatSaverDownloaderPlaylistStatus st;
    st.size = sizeof(st);
    return r && playlist_status(r->id, &st) == 0 && st.state < BEATSAVERDOWNLOADER_INSTALLED;
}

static void pl_download(void)
{
    const BsPlaylist *p = &g_sel_pl;
    UiPlRequest *r = pl_request_for(p->id);
    g_pl_armed = 0;
    int id = playlist_request(sel_pl_url());
    LOG("ui: download playlist %d (%s) -> request %d", p->id, p->name, id);
    if (id > 0) {
        if (!r)
            r = g_ui_pl_count < 8 ? &g_ui_pl[g_ui_pl_count++] : &g_ui_pl[g_ui_pl_next++ % 8];
        r->pl_id = p->id;
        r->id = id;
        r->last_state = -1;
    }
    update_status();
}

// The second button: a saved playlist from BeatSaver is fetched again, then gets the maps it is missing; a playlist
// file on the console only gets its missing maps (more than PL_ASK_ABOVE: the first press asks).
static void on_update(void *context, const MethodInfo *method)
{
    (void)context;
    (void)method;
    if (!g_have_sel || !g_sel_is_pl || pl_running())
        return;
    if (g_sel_local && g_sel_missing > PL_ASK_ABOVE && g_pl_armed != g_sel_pl.id) {
        g_pl_armed = g_sel_pl.id;
        update_status();
        return;
    }
    pl_download();
}

static void pl_button(void)
{
    const BsPlaylist *p = &g_sel_pl;
    UiPlRequest *r = pl_request_for(p->id);
    BeatSaverDownloaderPlaylistStatus st;
    st.size = sizeof(st);
    if (r && playlist_status(r->id, &st) == 0 && st.state < BEATSAVERDOWNLOADER_INSTALLED) {
        LOG("ui: cancel playlist %d (request %d) -> %d", p->id, r->id, playlist_cancel(r->id));
        update_status();
        return;
    }
    if (g_sel_pl_saved) {
        play_playlist();
        return;
    }
    if (p->maps > PL_ASK_ABOVE && g_pl_armed != p->id) {
        g_pl_armed = p->id; // a big one: the status line asks, the next press starts it
        update_status();
        return;
    }
    pl_download();
}

static void on_download(void *context, const MethodInfo *method)
{
    (void)context;
    (void)method;
    if (!g_have_sel)
        return;
    if (g_sel_is_pl) {
        pl_button();
        return;
    }
    const BsMap *m = &g_sel_map;
    if (install_is_installed(m->hash)) {
        play_selected();
        return;
    }
    UiRequest *r = request_for(m->key);
    BeatSaverDownloaderStatus st;
    st.size = sizeof(st);
    if (r && queue_status(r->id, &st) == 0 && st.state < BEATSAVERDOWNLOADER_INSTALLED) { // running: the button cancels
        LOG("ui: cancel %s (request %d) -> %d", m->key, r->id, queue_cancel(r->id));
        update_status();
        return;
    }
    int id = queue_request_key(m->key);
    LOG("ui: download %s -> request %d", m->key, id);
    if (id > 0) {
        if (!r) {
            if (g_ui_req_count < 64)
                r = &g_ui_req[g_ui_req_count++];
            else
                r = &g_ui_req[g_ui_req_next++ % 64]; // the oldest; its status is only kept for 64 requests anyway
        }
        if (r) {
            snprintf(r->key, sizeof(r->key), "%s", m->key);
            r->id = id;
            r->last_state = -1;
        }
    }
    update_status();
}

// A copy of the Practice button (inactive until a selection).
static void make_button(void *parent_t, void *practice, const char *name, void *on_click, void **button, void **text)
{
    void *bgo = instantiate(game_object(practice), parent_t);
    set_name(bgo, name);
    destroy_in_children(bgo, type_of("BGLib.Polyglot", "LocalizedTextMeshProUGUI"));
    destroy_in_children(bgo, type_of("", "LocalizedHoverHint"));
    destroy_in_children(bgo, type_of("HMUI", "HoverHint"));
    place(bgo, 0.30f, 0.00f, 0.70f, 0.10f);
    *button = get_component(bgo, type_of("UnityEngine.UI", "Button"));
    void *targs[1] = {type_of("TMPro", "TMP_Text")};
    *text = call("GetComponentInChildren", M("UnityEngine", "GameObject", RVA_GO_GET_COMPONENT_CHILD), bgo, targs);
    void *event = *button ? call("Button.onClick", N("UnityEngine.UI", "Button", "get_onClick", 0), *button, NULL) : NULL;
    Il2CppObject *action = bridge_new_delegate(bridge_find_class(NULL, "UnityEngine.Events", "UnityAction"), on_click, NULL);
    if (event && action) {
        void *largs[1] = {action};
        call("UnityEvent.AddListener", N("UnityEngine.Events", "UnityEvent", "AddListener", 1), event, largs);
    }
    set_active(bgo, 0);
}

static int build_detail(void *options, void *level_table)
{
    void *args[1] = {game_object(options)};
    void *go = call("Object.Instantiate", M("UnityEngine", "Object", RVA_OBJECT_INSTANTIATE), NULL, args);
    if (!go)
        return 0;
    set_name(go, "BeatSaverDetail");
    set_active(go, 0);
    g_detail = get_component(go, type_of("HMUI", "ViewController"));
    g_detail_handle = il2cpp.gchandle_new(g_detail, false);
    void *fargs[1] = {il2cpp.string_new("Wrapper")};
    void *wrapper = call("Transform.Find", M("UnityEngine", "Transform", RVA_TRANSFORM_FIND), transform_of(go), fargs);
    if (wrapper)
        set_active(game_object(wrapper), 0);
    void *t = transform_of(go);

    void *prefab = AT(level_table, LCTV_CELL_PREFAB, void *);
    void *text_template = prefab ? AT(prefab, CELL_NAME, void *) : NULL;
    void *cover_template = prefab ? AT(prefab, CELL_COVER, void *) : NULL;
    g_default_cover = prefab ? AT(prefab, CELL_DEFAULT_COVER, void *) : NULL;
    if (!text_template || !cover_template) {
        LOG("ui: detail: no text or cover template");
        return 0;
    }
    void *cover_go = instantiate(game_object(cover_template), t);
    set_name(cover_go, "Cover");
    place(cover_go, 0.34f, 0.66f, 0.66f, 0.98f);
    // The row's cover holds its badges ("UPDATED", promo): hide them.
    void *cover_t = transform_of(cover_go);
    Il2CppObject *nchild = call("Transform.childCount", N("UnityEngine", "Transform", "get_childCount", 0), cover_t, NULL);
    int32_t children = nchild ? *(int32_t *)il2cpp.object_unbox(nchild) : 0;
    for (int32_t i = 0; i < children; i++) {
        void *cargs[1] = {&i};
        void *child = call("Transform.GetChild", N("UnityEngine", "Transform", "GetChild", 1), cover_t, cargs);
        if (child)
            set_active(game_object(child), 0);
    }
    g_d_cover = get_component(cover_go, type_of("UnityEngine.UI", "Image"));
    set_active(cover_go, 0); // shown once a map is selected
    g_d_title = make_text(t, text_template, "Title", 4.6f, TMP_ALIGN_CENTER, 0.02f, 0.555f, 0.98f, 0.665f);
    if (g_d_title)
        set_bool_prop(g_d_title, "TMPro", "TMP_Text", "set_enableWordWrapping", 0); // one line, cut with "..."
    g_d_info = make_text(t, text_template, "Info", 3.0f, TMP_ALIGN_TOPLEFT, 0.04f, 0.17f, 0.96f, 0.58f);
    g_d_status = make_text(t, text_template, "Status", 3.4f, TMP_ALIGN_CENTER, 0.02f, 0.10f, 0.98f, 0.18f);
    if (g_d_status) // a box shorter than a line shows nothing at all: never cut it
        set_int(g_d_status, "TMPro", "TMP_Text", "set_overflowMode", 0);
    if (g_d_info) {
        set_int(g_d_info, "TMPro", "TMP_Text", "set_overflowMode", 0); // Overflow: never cut the details
        set_int(g_d_info, "TMPro", "TMP_Text", "set_maxVisibleLines", 99);
    }

    // As the game shows a level: the filled Play button (Download/Play/Cancel), the Practice look for the second one.
    void *practice = find_button("PracticeButton");
    void *detail_view = find_first("", "StandardLevelDetailView", NULL);
    void *action = detail_view ? AT(detail_view, DETAIL_ACTION_BUTTON, void *) : NULL;
    if (!action)
        LOG("ui: detail: no Play button to copy, using the Practice look");
    if (practice) {
        make_button(t, action ? action : practice, "DownloadButton", (void *)on_download, &g_d_button, &g_d_button_text);
        make_button(t, practice, "UpdateButton", (void *)on_update, &g_d_button2, &g_d_button2_text);
        set_text(g_d_button2_text, "Update");
        snprintf(g_last_label2, sizeof(g_last_label2), "Update");
    } else {
        LOG("ui: detail: no PracticeButton to copy");
    }
    if (!inject(go))
        return 0;
    set_text(g_d_title, "Select a map");
    LOG("ui: detail built (view %p, button %p)", g_detail, g_d_button);
    return 1;
}

static const char *char_name(const char *c)
{
    if (strcmp(c, "OneSaber") == 0)
        return "One Saber";
    if (strcmp(c, "NoArrows") == 0)
        return "No Arrows";
    if (strcmp(c, "90Degree") == 0)
        return "90\xC2\xB0";
    if (strcmp(c, "360Degree") == 0)
        return "360\xC2\xB0";
    return c;
}

// Appends text that may hold anything (rich text shown as typed), cut to max bytes and lines.
static size_t add_plain(char *out, size_t n, size_t cap, const char *text, size_t max, int max_lines)
{
    n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "<noparse>");
    size_t used = 0;
    int lines = 0;
    for (const char *p = text; *p && n + 16 < cap; p++) {
        if (*p == '\r')
            continue;
        if (*p == '\n' && ++lines >= max_lines)
            break;
        if (used >= max && ((unsigned char)*p & 0xC0) != 0x80) { // cut on a character boundary
            n += (size_t)snprintf(out + n, cap - n, "...");
            break;
        }
        out[n++] = *p;
        used++;
    }
    out[n] = 0;
    n += (size_t)snprintf(out + n, n < cap ? cap - n : 0, "</noparse>");
    return n;
}

static void show_playlist(int idx)
{
    g_sel_pl = g_items[idx].pl;
    g_sel_pl_saved = g_items[idx].saved;
    g_sel_local = g_items[idx].local;
    snprintf(g_sel_path, sizeof(g_sel_path), "%s", g_items[idx].path);
    g_sel_missing = g_items[idx].missing;
    g_sel_builtin = g_items[idx].builtin;
    const BsPlaylist *p = &g_sel_pl;
    set_text(g_d_title, p->name);
    char info[1600];
    size_t n = 0;
#define ADD(...) n += (size_t)snprintf(info + n, n < sizeof(info) ? sizeof(info) - n : 0, __VA_ARGS__)
    if (g_sel_local) {
        if (p->owner[0]) {
            ADD("playlist by <color=#89ff89>");
            n = add_plain(info, n, sizeof(info), p->owner, 60, 1);
            ADD("</color>\n");
        }
        int custom = p->maps - g_sel_builtin;
        ADD("%d map%s", p->maps, p->maps == 1 ? "" : "s");
        if (g_sel_builtin)
            ADD(" (%d of them the game's own)", g_sel_builtin);
        ADD("\n");
        if (custom > 0)
            ADD("%d on this console, %s%d missing%s\n", custom - g_sel_missing,
                g_sel_missing ? "<color=#ffd35a>" : "", g_sel_missing, g_sel_missing ? "</color>" : "");
        const char *rel = strncmp(g_sel_path, PLAYLISTS_DIR "/", sizeof(PLAYLISTS_DIR)) == 0
                              ? g_sel_path + sizeof(PLAYLISTS_DIR) : g_sel_path;
        ADD("\n<color=#aaaaaa>Playlists/");
        n = add_plain(info, n, sizeof(info), rel, 200, 1);
        ADD("</color>");
        set_text(g_d_info, info);
        return;
    }
    ADD("playlist by <color=#89ff89>%s</color>%s\n", p->owner, p->curated ? "   <color=#ffd35a>Curated</color>" : "");
    ADD("%d map%s by %d mapper%s, ", p->maps, p->maps == 1 ? "" : "s", p->mappers, p->mappers == 1 ? "" : "s");
    if (p->duration >= 3600)
        ADD("%dh %02dm of music\n", p->duration / 3600, p->duration / 60 % 60);
    else
        ADD("%d:%02d of music\n", p->duration / 60, p->duration % 60);
    if (p->upvotes + p->downvotes)
        ADD("%d%% (%d up, %d down)\n", (int)(p->score * 100 + 0.5), p->upvotes, p->downvotes);
    if (p->description[0]) {
        ADD("\n<color=#cccccc>");
        n = add_plain(info, n, sizeof(info), p->description, 420, 7);
        ADD("</color>");
    }
#undef ADD
    set_text(g_d_info, info);
}

static void show_details(int idx)
{
    if (!g_detail || idx < 0 || idx >= list_count())
        return;
    g_selected = idx;
    g_sel_map = g_items[idx].map;
    g_have_sel = 1;
    g_sel_is_pl = g_items[idx].is_pl;
    if (g_pl_armed && (!g_sel_is_pl || g_items[idx].pl.id != g_pl_armed))
        g_pl_armed = 0;
    if (g_sel_is_pl) {
        void *sprite = cover_sprite(idx);
        if (!sprite && g_items[idx].local) // a playlist without an image: the default cover, as its row
            sprite = g_default_cover;
        if (g_d_cover)
            set_active(game_object(g_d_cover), 1);
        if (g_d_cover) {
            void *sargs[1] = {sprite ? sprite : NULL};
            if (sprite)
                call("Image.sprite", N("UnityEngine.UI", "Image", "set_sprite", 1), g_d_cover, sargs);
        }
        show_playlist(idx);
        if (g_d_button)
            set_active(game_object(g_d_button), 1);
        update_status();
        return;
    }
    const BsMap *m = &g_sel_map;
    if (g_d_cover)
        set_active(game_object(g_d_cover), 1);
    set_text(g_d_title, m->song_name);
    void *sprite = cover_sprite(idx);
    if (sprite && g_d_cover) {
        void *sargs[1] = {sprite};
        call("Image.sprite", N("UnityEngine.UI", "Image", "set_sprite", 1), g_d_cover, sargs);
    }
    char info[1600];
    size_t n = 0;
#define ADD(...) n += (size_t)snprintf(info + n, n < sizeof(info) ? sizeof(info) - n : 0, __VA_ARGS__)
    if (m->song_sub_name[0])
        ADD("%s\n", m->song_sub_name);
    ADD("by %s\nmapped by <color=#89ff89>%s</color>   <color=#aaaaaa>!bsr %s</color>\n", m->song_author, mapper_of(m), m->key);
    ADD("%d:%02d   %.0f BPM   ", m->duration / 60, m->duration % 60, m->bpm);
    if (m->upvotes + m->downvotes)
        ADD("%d%% (%d up, %d down)", (int)(m->score * 100 + 0.5), m->upvotes, m->downvotes);
    else
        ADD("no votes yet");
    ADD("%s\n", m->ranked ? "   <color=#ffd35a>Ranked</color>" : "");
    int ne = 0, me = 0, chroma = 0, rot360 = 0;
    for (int i = 0; i < m->diff_count; i++) {
        const BsDiff *d = &m->diffs[i];
        ne |= d->ne;
        me |= d->me;
        chroma |= d->chroma;
        rot360 |= strcmp(d->characteristic, "360Degree") == 0;
        if (i == 0 || strcmp(d->characteristic, m->diffs[i - 1].characteristic) != 0)
            ADD("%s%s: ", i ? "\n" : "", char_name(d->characteristic));
        else
            ADD(", ");
        ADD("%s", strcmp(d->difficulty, "ExpertPlus") == 0 ? "Expert+" : d->difficulty);
    }
    ADD("\n");
    if (ne || me)
        ADD("<color=#ff8a5a>Uses %s: those difficulties won't play on PS4</color>\n",
            ne && me ? "Noodle and Mapping Extensions" : ne ? "Noodle Extensions" : "Mapping Extensions");
    if (rot360)
        ADD("<color=#ff8a5a>360\xC2\xB0 difficulties aren't available on PS4</color>\n");
    if (chroma)
        ADD("<color=#aaaaaa>Chroma lights</color>\n");
#undef ADD
    set_text(g_d_info, info);
    if (g_d_button)
        set_active(game_object(g_d_button), 1);
    update_status();
}

// Nothing selected (a new list): the panel's cover would otherwise show a destroyed sprite.
static void detail_clear(void)
{
    g_selected = -1;
    g_have_sel = 0;
    g_sel_is_pl = 0;
    g_sel_local = 0;
    g_pl_armed = 0;
    if (!g_detail)
        return;
    if (g_d_cover)
        set_active(game_object(g_d_cover), 0);
    set_text(g_d_title, "Select a map");
    set_text(g_d_info, "");
    set_text(g_d_status, "");
    g_last_status[0] = 0;
    if (g_d_button)
        set_active(game_object(g_d_button), 0);
    if (g_d_button2)
        set_active(game_object(g_d_button2), 0);
    g_two_buttons = -1;
}

// Button and status line for the selected map (main thread; also from the frame hook).
static int g_last_interactable = -1;

static void pl_status(char *status, size_t scap, char *label, size_t lcap, char *label2, size_t l2cap)
{
    const BsPlaylist *p = &g_sel_pl;
    UiPlRequest *r = pl_request_for(p->id);
    BeatSaverDownloaderPlaylistStatus st;
    st.size = sizeof(st);
    int have = r && playlist_status(r->id, &st) == 0;
    snprintf(label, lcap, "%s", g_sel_pl_saved ? "Play" : "Download");
    if (have && st.state < BEATSAVERDOWNLOADER_INSTALLED) {
        snprintf(label, lcap, "Cancel");
        if (st.state == BEATSAVERDOWNLOADER_QUEUED)
            snprintf(status, scap, "Waiting for the downloads before it");
        else if (st.state == BEATSAVERDOWNLOADER_LOOKING_UP)
            snprintf(status, scap, "Asking BeatSaver");
        else if (g_sel_local) { // the maps already here go by in no time: count the missing ones
            int k = st.installed + st.failed + 1, of = g_sel_missing > 0 ? g_sel_missing : 1;
            if (st.map_total && st.current[0])
                snprintf(status, scap, "Missing map %d of %d: %.60s (%d%%)", k > of ? of : k, of, st.current,
                         (int)(st.map_done * 100 / st.map_total));
            else
                snprintf(status, scap, "Missing map %d of %d", k > of ? of : k, of);
        } else if (st.map_total && st.current[0])
            snprintf(status, scap, "Map %d of %d: %.60s (%d%%)", st.done + 1, st.maps, st.current,
                     (int)(st.map_done * 100 / st.map_total));
        else
            snprintf(status, scap, "Map %d of %d%s%.60s", st.done + 1 > st.maps ? st.maps : st.done + 1, st.maps,
                     st.current[0] ? ": " : "", st.current);
    } else if (have && st.state == BEATSAVERDOWNLOADER_INSTALLED) {
        size_t n = (size_t)snprintf(status, scap, "Done: %d new, %d already here", st.installed, st.already);
        if (st.failed && n < scap)
            n += (size_t)snprintf(status + n, scap - n, ", <color=#ff8a5a>%d failed</color>", st.failed);
        if (st.skipped && n < scap)
            snprintf(status + n, scap - n, ", %d not custom maps", st.skipped);
    } else if (have && st.state == BEATSAVERDOWNLOADER_FAILED) {
        snprintf(status, scap, "<color=#ff8a5a>%s</color>", st.error);
        if (!g_sel_pl_saved)
            snprintf(label, lcap, "Retry");
    } else if (have && st.state == BEATSAVERDOWNLOADER_CANCELLED) {
        if (g_sel_local)
            snprintf(status, scap, "Cancelled: %d new", st.installed);
        else
            snprintf(status, scap, "Cancelled after %d of %d maps", st.done, st.maps);
    } else if (g_sel_local && g_pl_armed == p->id) {
        snprintf(status, scap, "%d maps missing: press again to get them all", g_sel_missing);
    } else if (g_sel_local) {
        int custom = p->maps - g_sel_builtin;
        if (g_sel_missing)
            snprintf(status, scap, "%d of %d map%s missing", g_sel_missing, custom, custom == 1 ? "" : "s");
        else if (custom > 0)
            snprintf(status, scap, "All maps on this console");
        else
            snprintf(status, scap, "Only the game's own levels");
    } else if (g_pl_armed == p->id) {
        snprintf(label, lcap, "Download all");
        if (p->duration >= 3600)
            snprintf(status, scap, "%d maps, %dh %02dm of music: press again to get them all", p->maps,
                     p->duration / 3600, p->duration / 60 % 60);
        else
            snprintf(status, scap, "%d maps: press again to get them all", p->maps);
    } else if (g_sel_pl_saved) {
        snprintf(status, scap, "On this console: a pack in Custom Levels");
    }
    // The second button (next to Play): Update, or for a playlist file, its missing maps.
    if (!g_sel_local)
        snprintf(label2, l2cap, "Update");
    else if (g_pl_armed == p->id)
        snprintf(label2, l2cap, "Get all %d", g_sel_missing);
    else
        snprintf(label2, l2cap, "Get %d missing", g_sel_missing);
}

static void update_status(void)
{
    if (!g_have_sel || !g_d_button)
        return;
    const BsMap *m = &g_sel_map;
    char status[200] = "", label[32] = "Download", label2[32] = "";
    int interactable = 1;
    if (g_sel_is_pl) {
        pl_status(status, sizeof(status), label, sizeof(label), label2, sizeof(label2));
    } else {
        UiRequest *r = request_for(m->key);
        BeatSaverDownloaderStatus st;
        st.size = sizeof(st);
        int have = r && queue_status(r->id, &st) == 0;
        // Installed: whatever a request said, CustomMaps decides (a map deleted since is not installed).
        if (install_is_installed(m->hash)) {
            snprintf(label, sizeof(label), "Play");
            snprintf(status, sizeof(status), "Installed");
        } else if (have && st.state == BEATSAVERDOWNLOADER_FAILED) {
            snprintf(status, sizeof(status), "<color=#ff8a5a>%s</color>", st.error);
            snprintf(label, sizeof(label), "Retry");
        } else if (have && (st.state == BEATSAVERDOWNLOADER_INSTALLED || st.state == BEATSAVERDOWNLOADER_ALREADY_INSTALLED)) {
            // Finished but not installed any more (deleted since): offer it again.
        } else if (have && st.state == BEATSAVERDOWNLOADER_CANCELLED) {
            snprintf(status, sizeof(status), "Cancelled");
        } else if (have) {
            // Running: the button cancels; the status line says how far it got.
            snprintf(label, sizeof(label), "Cancel");
            switch (st.state) {
            case BEATSAVERDOWNLOADER_QUEUED:
                snprintf(status, sizeof(status), "Waiting for the downloads before it");
                break;
            case BEATSAVERDOWNLOADER_DOWNLOADING:
                if (st.total)
                    snprintf(status, sizeof(status), "Downloading: %d%% of %.1f MB", (int)(st.done * 100 / st.total),
                             st.total / 1048576.0);
                else
                    snprintf(status, sizeof(status), "Downloading: %.1f MB", st.done / 1048576.0);
                break;
            case BEATSAVERDOWNLOADER_UNZIPPING:
            case BEATSAVERDOWNLOADER_CHECKING:
                snprintf(status, sizeof(status), "Installing");
                break;
            default:
                snprintf(status, sizeof(status), "Asking BeatSaver");
            }
        }
    }
    // Play + Update (a playlist file: Play + its missing maps, while it has some)
    int two = g_sel_is_pl && g_sel_pl_saved && !pl_running() && (!g_sel_local || g_sel_missing > 0);
    if (g_d_button2 && two != g_two_buttons) {
        place(game_object(g_d_button), two ? 0.52f : 0.30f, 0.00f, two ? 0.90f : 0.70f, 0.10f);
        place(game_object(g_d_button2), 0.10f, 0.00f, 0.48f, 0.10f);
        set_active(game_object(g_d_button2), two);
        g_two_buttons = two;
    }
    if (strcmp(status, g_last_status) != 0) {
        set_text(g_d_status, status);
        snprintf(g_last_status, sizeof(g_last_status), "%s", status);
    }
    if (strcmp(label, g_last_label) != 0) {
        set_text(g_d_button_text, label);
        snprintf(g_last_label, sizeof(g_last_label), "%s", label);
    }
    if (two && g_d_button2_text && strcmp(label2, g_last_label2) != 0) {
        set_text(g_d_button2_text, label2);
        snprintf(g_last_label2, sizeof(g_last_label2), "%s", label2);
    }
    if (interactable != g_last_interactable) {
        set_bool_prop(g_d_button, "UnityEngine.UI", "Selectable", "set_interactable", interactable);
        g_last_interactable = interactable;
    }
}

// Every frame while the menu's pointers are active (VRInputModule.Process): progress, and the list's installed marks
// once a download finished. Cheap unless our screen is up.
static char g_last_title[300];

static void ui_tick(void)
{
    if (!g_flow || !AT(g_flow, FLOW_IS_ACTIVATED, uint8_t))
        return;
    static uint64_t last;
    uint64_t now = sceKernelGetProcessTime();
    if (now - last < 200 * 1000)
        return;
    last = now;
    update_status();
    if (g_sort_ctl) {
        int sort = AT(g_sort_ctl, SEGMENTED_SELECTED, int32_t);
        if (sort >= 0 && sort < SORT_COUNT && sort != g_list_sort) {
            LOG("ui: sort: %s", k_sort_label[sort]);
            list_start(g_list_query, sort);
        }
    }
    void *table_view = g_table ? AT(g_table, LCTV_TABLE_VIEW, void *) : NULL;
    LIST_LOCK();
    int rows = g_rows_dirty, covers = g_covers_dirty, top = g_scroll_top && g_count > 0;
    g_rows_dirty = g_covers_dirty = 0;
    if (top)
        g_scroll_top = 0;
    LIST_UNLOCK();
    char title[300];
    list_title(title, sizeof(title));
    if (strcmp(title, g_last_title) != 0) {
        set_title(title);
        snprintf(g_last_title, sizeof(g_last_title), "%s", title);
    }
    if (table_view && (rows || covers)) {
        if (rows && top) {
            call("TableView.ReloadData", M("HMUI", "TableView", RVA_TABLE_RELOAD), table_view, NULL);
            int32_t zero = 0;
            uint8_t no = 0;
            void *sargs[3] = {&zero, &zero, &no}; // ScrollPositionType.Beginning
            call("TableView.ScrollToCellWithIdx", M("HMUI", "TableView", RVA_TABLE_SCROLL_TO), table_view, sargs);
        } else {
            call("TableView.ReloadDataKeepingPosition", M("HMUI", "TableView", RVA_TABLE_RELOAD_KEEP), table_view, NULL);
            if (g_selected >= 0 && g_selected < list_count()) {
                int32_t idx = g_selected;
                uint8_t no = 0;
                void *sargs[2] = {&idx, &no};
                call("TableView.SelectCellWithIdx", M("HMUI", "TableView", RVA_TABLE_SELECT), table_view, sargs);
            }
        }
    }
    int finished_one = 0;
    for (int i = 0; i < g_ui_req_count; i++) {
        BeatSaverDownloaderStatus st;
        st.size = sizeof(st);
        if (queue_status(g_ui_req[i].id, &st) != 0)
            continue;
        if (st.state != g_ui_req[i].last_state && st.state == BEATSAVERDOWNLOADER_INSTALLED)
            finished_one = 1;
        g_ui_req[i].last_state = st.state;
    }
    for (int i = 0; i < g_ui_pl_count; i++) {
        BeatSaverDownloaderPlaylistStatus st;
        st.size = sizeof(st);
        if (playlist_status(g_ui_pl[i].id, &st) != 0 || st.state == g_ui_pl[i].last_state)
            continue;
        g_ui_pl[i].last_state = st.state;
        if (!st.file[0])
            continue;
        if (st.state >= BEATSAVERDOWNLOADER_INSTALLED) // finished: the maps it got aren't missing any more
            for (int k = 0; k < list_count(); k++)
                if (g_items[k].local && g_items[k].pl.id == g_ui_pl[i].pl_id) {
                    int left = g_items[k].missing - st.installed;
                    g_items[k].missing = left > 0 ? left : 0;
                    if (g_sel_is_pl && g_sel_local && g_sel_pl.id == g_ui_pl[i].pl_id && g_selected == k) {
                        g_sel_missing = g_items[k].missing;
                        show_playlist(k); // the counts in the details
                    }
                    finished_one = 1;
                }
        // Saved (it is once maps download): the row's heart, and "Update" from now on.
        for (int k = 0; k < list_count(); k++)
            if (g_items[k].is_pl && g_items[k].pl.id == g_ui_pl[i].pl_id && !g_items[k].saved) {
                g_items[k].saved = 1;
                finished_one = 1;
            }
        if (g_sel_is_pl && g_sel_pl.id == g_ui_pl[i].pl_id)
            g_sel_pl_saved = 1;
    }
    if (finished_one && g_table) {
        void *table_view = AT(g_table, LCTV_TABLE_VIEW, void *);
        if (table_view)
            call("TableView.ReloadDataKeepingPosition", M("HMUI", "TableView", RVA_TABLE_RELOAD_KEEP), table_view, NULL);
    }
}

// Shows sort as chosen in the sort control (SelectCellWithNumber doesn't report a change: polled in ui_tick).
static void sort_select(int sort)
{
    if (!g_sort_ctl)
        return;
    int32_t n = sort;
    void *args[1] = {&n};
    call("SegmentedControl.SelectCellWithNumber", M("HMUI", "SegmentedControl", RVA_SEGMENTED_SELECT), g_sort_ctl, args);
}

// Builds the sort control: a copy of the gameplay setup's tabs, with our texts.
static void build_sort(void *view_t)
{
    void *setup = find_first("", "GameplaySetupViewController", NULL);
    void *tmpl = setup ? AT(setup, GSVC_SELECTION, void *) : NULL;
    if (!tmpl) {
        LOG("ui: no segmented control to copy for the sort");
        return;
    }
    void *go = instantiate(game_object(tmpl), view_t);
    if (!go)
        return;
    set_name(go, "BeatSaverSort");
    // The copy brings the template's cells along as plain children; the control makes its own.
    void *t = transform_of(go);
    Il2CppObject *nchild = call("Transform.childCount", N("UnityEngine", "Transform", "get_childCount", 0), t, NULL);
    for (int32_t i = (nchild ? *(int32_t *)il2cpp.object_unbox(nchild) : 0) - 1; i >= 0; i--) {
        void *cargs[1] = {&i};
        void *child = call("Transform.GetChild", N("UnityEngine", "Transform", "GetChild", 1), t, cargs);
        if (child) {
            void *dargs[1] = {game_object(child)};
            call("Object.DestroyImmediate", M("UnityEngine", "Object", RVA_OBJECT_DESTROY_IMMEDIATE), NULL, dargs);
        }
    }
    g_sort_ctl = get_component(go, type_of("HMUI", "TextSegmentedControl"));
    set_vec2(t, "set_anchorMin", 0.5f, 1);
    set_vec2(t, "set_anchorMax", 0.5f, 1);
    set_vec2(t, "set_pivot", 0.5f, 1);
    set_vec2(t, "set_sizeDelta", 100, 5.5f);
    set_vec2(t, "set_anchoredPosition", 0, -6.5f);
    set_active(go, 1);
}

// After injection: the texts (they make the cells) and the current sort.
static void fill_sort(void)
{
    if (!g_sort_ctl)
        return;
    Il2CppArray *texts = il2cpp.array_new(bridge_find_class(NULL, "System", "String"), SORT_COUNT);
    for (int i = 0; i < SORT_COUNT; i++)
        bridge_array_data(texts)[i] = il2cpp.string_new(k_sort_label[i]);
    void *args[2] = {texts, NULL};
    call("TextSegmentedControl.SetTexts", M("HMUI", "TextSegmentedControl", RVA_SEGMENTED_SET_TEXTS), g_sort_ctl, args);
    if (g_err[0]) {
        g_sort_ctl = NULL;
        return;
    }
    sort_select(g_list_sort);
}

static void on_keyboard_ok(void *context, const MethodInfo *method)
{
    (void)context;
    (void)method;
    if (!g_input || !g_flow || !AT(g_flow, FLOW_IS_ACTIVATED, uint8_t))
        return; // the OK of another screen's input field
    Il2CppString *s = (Il2CppString *)call("InputFieldView.text", M("HMUI", "InputFieldView", RVA_INPUT_GET_TEXT), g_input, NULL);
    char text[256];
    bridge_string_utf8(s, text, sizeof(text));
    char *t = text;
    while (*t == ' ')
        t++;
    for (size_t n = strlen(t); n && t[n - 1] == ' ';)
        t[--n] = 0;
    LOG("ui: keyboard OK, search text \"%s\"", t);
    // Text: best match first, unless "Top rated" is chosen; no text: back to the newest maps (or top rated).
    // Playlists: the text searches playlists; On console: it filters them by title.
    int sort = g_list_sort == SORT_RATING || g_list_sort == SORT_PLAYLISTS || g_list_sort == SORT_LOCAL ? g_list_sort
               : *t                                                       ? SORT_RELEVANCE
                                                                          : SORT_NEWEST;
    sort_select(sort);
    list_start(t, sort);
}

// Builds the flow coordinator and its view once (they live as long as the menu scene; rooted with GC handles).
static int build(void *main_flow)
{
    void *options = AT(main_flow, MAINFLOW_OPTIONS_VC, void *);
    void *level_table = find_first("", "LevelCollectionTableView", NULL);
    void *search = find_first("", "LevelSearchViewController", NULL);
    void *search_input = search ? AT(search, SEARCH_INPUT, void *) : NULL;
    g_keyboard_manager = find_first("", "UIKeyboardManager", NULL);
    void *level_vc = find_first("", "LevelCollectionViewController", NULL);
    g_container = level_vc ? AT(level_vc, LCVC_CONTAINER, void *) : NULL;
    if (!g_container) {
        LOG("ui: no DiContainer (LevelCollectionViewController %p)", level_vc);
        return 0;
    }
    LOG("ui: templates: options %p, level table %p, search input %p, keyboard manager %p", options, level_table,
        search_input, g_keyboard_manager);
    if (!options || !level_table)
        return 0;

    // The view: a copy of the Options view without its tiles.
    LOGD("ui: build: view");
    void *args[1] = {game_object(options)};
    void *view_go = call("Object.Instantiate", M("UnityEngine", "Object", RVA_OBJECT_INSTANTIATE), NULL, args);
    if (!view_go)
        return 0;
    set_name(view_go, "BeatSaverView");
    set_active(view_go, 0); // children copied in below must not run OnEnable before their fields are set
    g_view = get_component(view_go, type_of("HMUI", "ViewController"));
    g_view_handle = il2cpp.gchandle_new(g_view, false);
    void *fargs[1] = {il2cpp.string_new("Wrapper")};
    void *wrapper = call("Transform.Find", M("UnityEngine", "Transform", RVA_TRANSFORM_FIND), transform_of(view_go), fargs);
    if (wrapper)
        set_active(game_object(wrapper), 0);
    void *view_t = transform_of(view_go);

    // The list: a copy of the level list's table view.
    LOGD("ui: build: list");
    void *table_go = instantiate(game_object(level_table), view_t);
    set_name(table_go, "BeatSaverTable");
    g_table = get_component(table_go, type_of("", "LevelCollectionTableView"));
    if (!g_table)
        return 0;
    void *alphabet = AT(g_table, LCTV_ALPHABET, void *);
    if (alphabet)
        set_active(game_object(alphabet), 0);
    void *table_rt = transform_of(table_go);
    set_vec2(table_rt, "set_anchorMin", 0, 0);
    set_vec2(table_rt, "set_anchorMax", 1, 1);
    set_vec2(table_rt, "set_pivot", 0.5f, 0.5f);
    set_vec2(table_rt, "set_sizeDelta", -20, -13.5f); // below the search field and the sort
    set_vec2(table_rt, "set_anchoredPosition", 0, -6.75f);
    set_active(table_go, 1);

    // The search field: a copy of the search tab's.
    LOGD("ui: build: search field");
    if (search_input) {
        void *input_go = instantiate(game_object(search_input), view_t);
        set_name(input_go, "BeatSaverSearch");
        g_input = get_component(input_go, type_of("HMUI", "InputFieldView"));
        void *input_rt = transform_of(input_go);
        set_vec2(input_rt, "set_anchorMin", 0.5f, 1);
        set_vec2(input_rt, "set_anchorMax", 0.5f, 1);
        set_vec2(input_rt, "set_pivot", 0.5f, 1);
        set_vec2(input_rt, "set_anchoredPosition", 0, 0);
        set_active(input_go, 1);
    }

    build_sort(view_t);

    // Everything in the view gets what Zenject would have given it, before it is first enabled.
    if (!inject(view_go))
        return 0;
    fill_sort();

    // The flow coordinator.
    LOGD("ui: build: flow coordinator");
    void *ctor_args[1] = {il2cpp.string_new("BeatSaverFlowCoordinator")};
    Il2CppClass *go_k = bridge_find_class(NULL, "UnityEngine", "GameObject");
    void *flow_go = il2cpp.object_new(go_k);
    call("GameObject..ctor", M("UnityEngine", "GameObject", RVA_GO_CTOR_NAME), flow_go, ctor_args);
    void *aargs[1] = {type_of("", "TestFlowCoordinator")};
    g_flow = call("GameObject.AddComponent", M("UnityEngine", "GameObject", RVA_GO_ADD_COMPONENT), flow_go, aargs);
    if (!g_flow)
        return 0;
    g_flow_handle = il2cpp.gchandle_new(g_flow, false);
    if (!inject(flow_go))
        return 0;
    set_ref(g_flow, TESTFLOW_MAIN_VC, g_view);
    if (build_detail(options, level_table))
        set_ref(g_flow, TESTFLOW_RIGHT_VC, g_detail);
    uint8_t yes = 1;
    void *bargs[1] = {&yes};
    call("FlowCoordinator.showBackButton", M("HMUI", "FlowCoordinator", RVA_FLOW_SET_SHOW_BACK), g_flow, bargs);

    // The table's data source is itself; our detours answer for it.
    LOGD("ui: build: table's data source");
    call("LevelCollectionTableView.Init", M("", "LevelCollectionTableView", RVA_LCTV_INIT), g_table, NULL);

    if (g_keyboard_manager && !g_ok_listener_added) {
        void *keyboard = call("UIKeyboardManager.keyboard", M("", "UIKeyboardManager", RVA_KEYBOARD_MANAGER_KEYBOARD),
                              g_keyboard_manager, NULL);
        Il2CppObject *action = bridge_new_delegate(bridge_find_class(NULL, "System", "Action"), (void *)on_keyboard_ok, NULL);
        if (keyboard && action) {
            void *kargs[1] = {action};
            call("UIKeyboard.okButtonWasPressedEvent", M("HMUI", "UIKeyboard", RVA_KEYBOARD_ADD_OK), keyboard, kargs);
            g_ok_listener_added = !g_err[0];
        }
    }
    LOG("ui: screen built (flow %p, view %p, table %p, input %p)", g_flow, g_view, g_table, g_input);
    return 1;
}

static int alive(void *unity_object)
{
    if (!unity_object)
        return 0;
    void *args[1] = {unity_object};
    Il2CppObject *r = call("Object.op_Implicit", N("UnityEngine", "Object", "op_Implicit", 1), NULL, args);
    return r && *(uint8_t *)il2cpp.object_unbox(r);
}

static void forget_screen(void)
{
    if (g_flow_handle)
        il2cpp.gchandle_free(g_flow_handle);
    if (g_view_handle)
        il2cpp.gchandle_free(g_view_handle);
    if (g_detail_handle)
        il2cpp.gchandle_free(g_detail_handle);
    g_detail = g_d_cover = g_d_title = g_d_info = g_d_status = g_d_button = g_d_button_text = NULL;
    g_d_button2 = g_d_button2_text = NULL;
    g_two_buttons = -1;
    g_detail_handle = 0;
    g_selected = -1;
    g_last_status[0] = g_last_label[0] = g_last_label2[0] = 0;
    g_last_interactable = -1;
    g_flow = g_view = g_table = g_input = g_sort_ctl = NULL;
    g_flow_handle = g_view_handle = 0;
    g_ok_listener_added = 0;
}

static void reload_table(void)
{
    void *table_view = g_table ? AT(g_table, LCTV_TABLE_VIEW, void *) : NULL;
    if (table_view)
        call("TableView.ReloadData", M("HMUI", "TableView", RVA_TABLE_RELOAD), table_view, NULL);
}

// The table lays out rows for its visible size, which is zero until the view is on screen: reload once presented.
static void on_presented(void *context, const MethodInfo *method)
{
    (void)context;
    (void)method;
    LOGD("ui: presented");
    reload_table();
}

// Mod-menu button (main thread).
static void open_screen(void *context)
{
    (void)context;
    void *main_flow = g_cm.menu_flow_coordinator();
    if (!main_flow)
        return;
    if (g_flow && !alive(g_flow))
        forget_screen(); // the menu scene was reloaded
    if (!g_flow && !build(main_flow)) {
        LOG("ui: can't build the screen");
        return;
    }
    LOGD("ui: SetTitle");
    LIST_LOCK();
    int retry = g_count == 0 && !g_list_loading; // the last load failed
    LIST_UNLOCK();
    if (retry)
        list_start(g_list_query, g_list_sort);
    list_title(g_last_title, sizeof(g_last_title));
    set_title(g_last_title);
    int32_t direction = 0; // Horizontal
    uint8_t no = 0;
    LOGD("ui: PresentFlowCoordinator");
    // The delegate is stored by the flow coordinator before the next allocation that could collect it.
    Il2CppObject *done = bridge_new_delegate(bridge_find_class(NULL, "System", "Action"), (void *)on_presented, NULL);
    void *args[5] = {g_flow, done, &direction, &no, &no};
    call("FlowCoordinator.PresentFlowCoordinator", M("HMUI", "FlowCoordinator", RVA_FLOW_PRESENT), main_flow, args);
    LOG("ui: opened (%d maps)", list_count());
}

// --- Detours -----------------------------------------------------------------------------------------------------

typedef int32_t (*number_of_cells_fn)(void *self, const MethodInfo *mi);
typedef float (*cell_size_fn)(void *self, int32_t idx, const MethodInfo *mi);
typedef void *(*cell_for_idx_fn)(void *self, void *table_view, int32_t idx, const MethodInfo *mi);
typedef void (*did_select_fn)(void *self, void *table_view, int32_t idx, const MethodInfo *mi);
typedef void (*refresh_availability_fn)(void *self, const MethodInfo *mi);
typedef void (*back_fn)(void *self, const MethodInfo *mi);
static number_of_cells_fn orig_number_of_cells;
static cell_size_fn orig_cell_size;
static cell_for_idx_fn orig_cell_for_idx;
static did_select_fn orig_did_select;
static refresh_availability_fn orig_refresh_availability;
static back_fn orig_back;
typedef void (*process_fn)(void *self, const MethodInfo *mi);
static process_fn orig_process;

static void hook_process(void *self, const MethodInfo *mi)
{
    orig_process(self, mi);
    ui_tick();
}

static int32_t hook_number_of_cells(void *self, const MethodInfo *mi)
{
    if (!is_ours(self))
        return orig_number_of_cells(self, mi);
    LOGD("ui: NumberOfCells");
    return list_count();
}

static float hook_cell_size(void *self, int32_t idx, const MethodInfo *mi)
{
    if (!is_ours(self))
        return orig_cell_size(self, idx, mi);
    return AT(self, LCTV_CELL_HEIGHT, float);
}

// The cell's BPM icon ("BpmIcon", next to the BPM text; checked on the console): a playlist row has no BPM. Cells
// are reused, so map rows switch it on again.
static void cell_bpm_icon(void *cell, int on)
{
    void *text = AT(cell, CELL_BPM, void *);
    void *parent = text ? call("Transform.parent", N("UnityEngine", "Transform", "get_parent", 0),
                               transform_of(game_object(text)), NULL)
                        : NULL;
    if (!parent)
        return;
    void *args[1] = {il2cpp.string_new("BpmIcon")};
    void *icon = call("Transform.Find", M("UnityEngine", "Transform", RVA_TRANSFORM_FIND), parent, args);
    if (icon)
        set_active(game_object(icon), on);
}

static void *hook_cell_for_idx(void *self, void *table_view, int32_t idx, const MethodInfo *mi)
{
    if (!is_ours(self))
        return orig_cell_for_idx(self, table_view, idx, mi);
    LOGD("ui: CellForIdx %d", idx);
    Il2CppString *reuse = AT(self, LCTV_CELL_REUSE_ID, Il2CppString *);
    void *dargs[1] = {reuse};
    void *cell = call("TableView.Dequeue", M("HMUI", "TableView", RVA_TABLE_DEQUEUE), table_view, dargs);
    if (!cell) {
        cell = instantiate(AT(self, LCTV_CELL_PREFAB, void *), NULL);
        if (!cell)
            return NULL;
        call("TableCell.reuseIdentifier", M("HMUI", "TableCell", RVA_CELL_SET_REUSE_ID), cell, dargs);
    }
    int count = list_count();
    if (idx < 0 || idx >= count)
        return cell;
    if (idx >= count - 4)
        list_want_more();
    if (g_items[idx].is_pl) {
        const BsPlaylist *p = &g_items[idx].pl;
        char author[200], duration[16];
        snprintf(author, sizeof(author), "%d maps, by %s", p->maps, p->owner);
        if (g_items[idx].local) {
            int custom = p->maps - g_items[idx].builtin;
            int n = snprintf(author, sizeof(author), "%d map%s, ", p->maps, p->maps == 1 ? "" : "s");
            if (custom <= 0)
                snprintf(author + n, sizeof(author) - n, "the game's own");
            else if (g_items[idx].missing)
                snprintf(author + n, sizeof(author) - n, "%d missing", g_items[idx].missing);
            else
                snprintf(author + n, sizeof(author) - n, "all here");
            if (p->owner[0] && strlen(author) + 4 < sizeof(author))
                snprintf(author + strlen(author), sizeof(author) - strlen(author), ", by %s", p->owner);
        }
        if (g_items[idx].local)
            duration[0] = 0; // a .bplist doesn't say
        else if (p->duration >= 3600)
            snprintf(duration, sizeof(duration), "%dh %02dm", p->duration / 3600, p->duration / 60 % 60);
        else
            snprintf(duration, sizeof(duration), "%d:%02d", p->duration / 60, p->duration % 60);
        set_text(AT(cell, CELL_NAME, void *), p->name);
        set_text(AT(cell, CELL_AUTHOR, void *), author);
        set_text(AT(cell, CELL_DURATION, void *), duration);
        set_text(AT(cell, CELL_BPM, void *), "");
        void *sprite = cover_sprite(idx);
        void *sargs[1] = {sprite ? sprite : AT(cell, CELL_DEFAULT_COVER, void *)};
        if (AT(cell, CELL_COVER, void *))
            call("Image.sprite", N("UnityEngine.UI", "Image", "set_sprite", 1), AT(cell, CELL_COVER, void *), sargs);
        // The heart: on the console (On console: all its maps are)
        set_enabled(AT(cell, CELL_FAVORITE, void *), g_items[idx].local ? g_items[idx].missing == 0 : g_items[idx].saved);
        cell_bpm_icon(cell, 0);
        if (AT(cell, CELL_PROMO_GO, void *))
            set_active(AT(cell, CELL_PROMO_GO, void *), 0);
        if (AT(cell, CELL_UPDATED_GO, void *))
            set_active(AT(cell, CELL_UPDATED_GO, void *), 0);
        return cell;
    }
    const BsMap *m = &g_items[idx].map;
    char author[400], duration[16], bpm[16];
    snprintf(author, sizeof(author), "%s [%s]", m->song_author, mapper_of(m)); // the cell's text has rich text off
    snprintf(duration, sizeof(duration), "%d:%02d", m->duration / 60, m->duration % 60);
    snprintf(bpm, sizeof(bpm), "%.0f", m->bpm);
    set_text(AT(cell, CELL_NAME, void *), m->song_name);
    set_text(AT(cell, CELL_AUTHOR, void *), author);
    set_text(AT(cell, CELL_DURATION, void *), duration);
    set_text(AT(cell, CELL_BPM, void *), bpm);
    cell_bpm_icon(cell, 1); // cells are reused: a playlist row may have hidden it
    void *sprite = cover_sprite(idx);
    if (!sprite)
        sprite = AT(cell, CELL_DEFAULT_COVER, void *);
    void *sargs[1] = {sprite};
    if (AT(cell, CELL_COVER, void *))
        call("Image.sprite", N("UnityEngine.UI", "Image", "set_sprite", 1), AT(cell, CELL_COVER, void *), sargs);
    set_enabled(AT(cell, CELL_FAVORITE, void *), install_is_installed(m->hash)); // installed mark, for now
    LOGD("ui: CellForIdx %d done (cell %p, sprite %p)", idx, cell, sprite);
    if (AT(cell, CELL_PROMO_GO, void *))
        set_active(AT(cell, CELL_PROMO_GO, void *), 0);
    if (AT(cell, CELL_UPDATED_GO, void *))
        set_active(AT(cell, CELL_UPDATED_GO, void *), 0);
    return cell;
}

static void hook_did_select(void *self, void *table_view, int32_t idx, const MethodInfo *mi)
{
    if (!is_ours(self)) {
        orig_did_select(self, table_view, idx, mi);
        return;
    }
    if (idx >= 0 && idx < list_count()) {
        LOG("ui: selected %d: %s (%s)", idx, g_items[idx].map.key, g_items[idx].map.name);
        show_details(idx);
    }
}

static void hook_refresh_availability(void *self, const MethodInfo *mi)
{
    if (!is_ours(self))
        orig_refresh_availability(self, mi);
}

static void hook_back(void *self, const MethodInfo *mi)
{
    if (!self || self != g_flow) {
        orig_back(self, mi);
        return;
    }
    LOG("ui: back");
    if (g_keyboard_manager)
        call("UIKeyboardManager.CloseKeyboard", M("", "UIKeyboardManager", RVA_KEYBOARD_MANAGER_CLOSE), g_keyboard_manager, NULL);
    void *main_flow = g_cm.menu_flow_coordinator();
    if (!main_flow)
        return;
    int32_t direction = 0;
    uint8_t no = 0;
    void *args[4] = {g_flow, &direction, NULL, &no};
    call("FlowCoordinator.DismissFlowCoordinator", M("HMUI", "FlowCoordinator", RVA_FLOW_DISMISS), main_flow, args);
}

static int hook_rva(const char *name, uint32_t rva, void *replacement, void **orig)
{
    return hook_install(name, il2cpp_module.base + rva, replacement, orig) ? 0 : 1;
}

int ui_install_hooks(void)
{
    return hook_rva("LevelCollectionTableView::NumberOfCells", RVA_LCTV_NUMBER_OF_CELLS, (void *)hook_number_of_cells,
                    (void **)&orig_number_of_cells) +
           hook_rva("LevelCollectionTableView::CellSize", RVA_LCTV_CELL_SIZE, (void *)hook_cell_size, (void **)&orig_cell_size) +
           hook_rva("LevelCollectionTableView::CellForIdx", RVA_LCTV_CELL_FOR_IDX, (void *)hook_cell_for_idx,
                    (void **)&orig_cell_for_idx) +
           hook_rva("LevelCollectionTableView::HandleDidSelectCellWithIndex", RVA_LCTV_DID_SELECT, (void *)hook_did_select,
                    (void **)&orig_did_select) +
           hook_rva("LevelCollectionTableView::RefreshLevelsAvailability", RVA_LCTV_REFRESH_AVAILABILITY,
                    (void *)hook_refresh_availability, (void **)&orig_refresh_availability) +
           hook_rva("FlowCoordinator::HandleScreenSystemBackButtonWasPressed", RVA_FLOW_BACK_HANDLER, (void *)hook_back,
                    (void **)&orig_back) +
           hook_rva("VRInputModule::Process", RVA_VRINPUT_PROCESS, (void *)hook_process, (void **)&orig_process);
}

// --- Plugin threads ----------------------------------------------------------------------------------------------

typedef struct {
    unsigned char *data;
    size_t len, cap;
} Buf;

static int buf_sink(void *ctx, const void *data, size_t size)
{
    Buf *b = ctx;
    if (b->len + size > 1024 * 1024)
        return 1;
    if (b->len + size > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 64 * 1024;
        while (cap < b->len + size)
            cap *= 2;
        unsigned char *p = realloc(b->data, cap);
        if (!p)
            return 1;
        b->data = p;
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, size);
    b->len += size;
    return 0;
}

// A playlist file's id in the UI (negative: BeatSaver's ids are positive), the same for its path in every scan.
static int local_id(const char *path)
{
    uint32_t h = 2166136261u;
    for (const char *p = path; *p; p++)
        h = (h ^ (uint8_t)*p) * 16777619u;
    return -(int)(h & 0x3fffffff) - 1;
}

static int contains_nocase(const char *text, const char *word)
{
    size_t n = strlen(word);
    for (; *text; text++)
        if (strncasecmp(text, word, n) == 0)
            return 1;
    return n == 0;
}

// "On console": the playlist files, read on the loader thread (file reads; the missing maps checked with CustomMaps).
static void load_local(int gen, const char *query)
{
    static PlaylistLocal found[LIST_MAX];
    int n = playlist_scan(found, LIST_MAX);
    LIST_LOCK();
    if (gen == g_list_gen) {
        int k = 0;
        for (int i = 0; i < n && g_count + k < LIST_MAX; i++) {
            const PlaylistLocal *f = &found[i];
            if (query[0] && !contains_nocase(f->title, query))
                continue;
            Item *it = &g_items[g_count + k++];
            memset(&it->map, 0, sizeof(it->map));
            memset(&it->pl, 0, sizeof(it->pl));
            it->is_pl = 1;
            it->local = 1;
            it->saved = 1;
            it->pl.id = local_id(f->path);
            snprintf(it->pl.name, sizeof(it->pl.name), "%s", f->title);
            snprintf(it->pl.owner, sizeof(it->pl.owner), "%s", f->author);
            it->pl.maps = f->maps;
            snprintf(it->path, sizeof(it->path), "%s", f->path);
            it->missing = f->missing;
            it->builtin = f->builtin;
            snprintf(it->map.key, sizeof(it->map.key), "pl%d", it->pl.id);
            snprintf(it->map.name, sizeof(it->map.name), "%s", f->title);
            it->cover_state = COVER_DONE; // the cover is the pack's (CustomMaps made it)
            it->cover = NULL;
            it->sprite = NULL;
            it->sprite_handle = 0;
        }
        __atomic_store_n(&g_count, g_count + k, __ATOMIC_RELEASE);
        g_list_more = 0;
        g_list_loading = g_job_pending;
        g_rows_dirty = 1;
        LOG("ui: list: %d playlist files%s%s", k, query[0] ? " matching " : "", query);
    }
    LIST_UNLOCK();
}

static void load_page(void)
{
    LIST_LOCK();
    int gen = g_list_gen, search = g_list_search, page = g_list_next_page, sort = g_list_sort;
    char query[128], before[32] = "";
    snprintf(query, sizeof(query), "%s", g_list_query);
    if (!search && g_count > 0)
        snprintf(before, sizeof(before), "%s", g_items[g_count - 1].map.uploaded);
    g_job_pending = 0;
    LIST_UNLOCK();

    if (sort == SORT_LOCAL) {
        load_local(gen, query);
        return;
    }
    char err[160] = "";
    int pl = sort == SORT_PLAYLISTS;
    int rc = pl       ? bs_search_playlists(query, page, &g_stage_pl, err, sizeof(err))
             : search ? bs_search(query, k_sort_api[sort], page, &g_stage, err, sizeof(err))
                      : bs_get_latest(before[0] ? before : NULL, &g_stage, err, sizeof(err));
    static int saved[BS_PAGE_SIZE]; // which playlists are on the console (file checks outside the lock)
    for (int k = 0; pl && rc == 0 && k < g_stage_pl.count; k++) {
        char path[300];
        playlist_path(g_stage_pl.lists[k].download_url, g_stage_pl.lists[k].name, path, sizeof(path));
        saved[k] = bfs_exists(path);
    }
    LIST_LOCK();
    if (gen == g_list_gen) {
        if (rc != 0) {
            snprintf(g_list_err, sizeof(g_list_err), "%s", err[0] ? err : "can't reach BeatSaver");
            g_list_more = 0;
            LOG("ui: list: page %d: %s", page, g_list_err);
        } else {
            int n = pl ? g_stage_pl.count : g_stage.count;
            if (n > LIST_MAX - g_count)
                n = LIST_MAX - g_count;
            for (int k = 0; k < n; k++) {
                Item *it = &g_items[g_count + k];
                it->is_pl = pl;
                it->local = 0;
                if (pl) {
                    memset(&it->map, 0, sizeof(it->map));
                    it->pl = g_stage_pl.lists[k];
                    it->saved = saved[k];
                    snprintf(it->map.key, sizeof(it->map.key), "pl%d", it->pl.id);
                    snprintf(it->map.name, sizeof(it->map.name), "%s", it->pl.name);
                    snprintf(it->map.cover_url, sizeof(it->map.cover_url), "%s", it->pl.image_url);
                } else {
                    it->map = g_stage.maps[k];
                }
                it->cover_state = it->map.cover_url[0] ? COVER_NONE : COVER_DONE;
                it->cover = NULL;
                it->sprite = NULL;
                it->sprite_handle = 0;
            }
            __atomic_store_n(&g_count, g_count + n, __ATOMIC_RELEASE);
            g_list_next_page = page + 1;
            int pages = pl ? g_stage_pl.pages : g_stage.pages, got = pl ? g_stage_pl.count : g_stage.count;
            int more = search ? (pages >= 0 ? page + 1 < pages : got == BS_PAGE_SIZE) : got == BS_PAGE_SIZE;
            g_list_more = more && g_count < LIST_MAX;
            LOG("ui: list: page %d: %d %s (now %d%s)", page, n, pl ? "playlists" : "maps", g_count,
                g_list_more ? ", more" : "");
        }
        g_list_loading = g_job_pending;
        g_rows_dirty = 1;
    }
    LIST_UNLOCK();
}

// Fetches one missing cover of the current list; 0 if there is none.
static int load_cover(void)
{
    LIST_LOCK();
    int gen = g_list_gen, i;
    char url[192] = "";
    for (i = 0; i < g_count; i++)
        if (g_items[i].cover_state == COVER_NONE)
            break;
    if (i < g_count) {
        g_items[i].cover_state = COVER_FETCHING;
        snprintf(url, sizeof(url), "%s", g_items[i].map.cover_url);
    }
    LIST_UNLOCK();
    if (!url[0])
        return 0;
    Buf b = {0};
    HttpsResult r;
    https_get(url, buf_sink, &b, &r);
    int ok = r.rc == 0 && r.status == 200 && b.len > 0;
    LIST_LOCK();
    if (gen == g_list_gen && i < g_count && g_items[i].cover_state == COVER_FETCHING) {
        g_items[i].cover_state = ok ? COVER_BYTES : COVER_DONE;
        g_items[i].cover = ok ? b.data : NULL;
        g_items[i].cover_len = ok ? b.len : 0;
        if (ok)
            b.data = NULL;
        g_covers_dirty = 1;
    }
    LIST_UNLOCK();
    free(b.data);
    return 1;
}

static void *loader(void *arg)
{
    (void)arg;
    for (;;) {
        LIST_LOCK();
        int pending = g_job_pending;
        LIST_UNLOCK();
        if (pending)
            load_page();
        else if (!load_cover())
            sceKernelUsleep(50 * 1000);
    }
    return NULL;
}

void ui_start(void)
{
    if (scePthreadMutexInit(&g_list_lock, NULL, "bsd_list") != 0) {
        LOG("ui: mutex init failed");
        return;
    }
    g_list_lock_ok = 1;
    OrbisPthread thread;
    int rc = scePthreadCreate(&thread, NULL, loader, NULL, "bsd_list");
    if (rc != 0) {
        LOG("ui: scePthreadCreate failed: 0x%x", rc);
        return;
    }
    list_start(NULL, SORT_NEWEST);
    if (g_cm.add_menu_button("BeatSaver", open_screen, NULL) != 0)
        LOG("ui: can't add the mod-menu button");
}
