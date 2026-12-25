// Host test for src/beatsaver.c: parses saved BeatSaver API responses and prints one line per map, in the format
// tools/bs-expect.js prints from the same files. Uses CustomMaps' own json.c behind the custommaps_json_* API.
// Usage: bs_parse_test <map|page|ids> <file.json>...   (ids: an object of maps, as /maps/ids/{a,b,...} returns)

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "beatsaver.h"
#include "cmapi.h"
#include "json.h" // external/CustomMaps/src

CmApi g_cm;

// CmJsonNode and CustomMaps' JsonNode are the same layout (custommaps.h documents it as the exported view).
_Static_assert(sizeof(CmJsonNode) == sizeof(JsonNode), "node layout");
_Static_assert(offsetof(CmJsonNode, child) == offsetof(JsonNode, child), "node layout");
_Static_assert(offsetof(CmJsonNode, next) == offsetof(JsonNode, next), "node layout");

struct CmJson {
    Json json;
    JsonNode *root;
};

static CmJson *shim_parse(const char *text, size_t len, char *err, size_t errcap)
{
    CmJson *j = calloc(1, sizeof(*j));
    j->root = json_parse(&j->json, text, len);
    if (!j->root) {
        snprintf(err, errcap, "%s", j->json.error ? j->json.error : "bad JSON");
        json_free(&j->json);
        free(j);
        return NULL;
    }
    return j;
}
static void shim_free(CmJson *j)
{
    json_free(&j->json);
    free(j);
}
static const CmJsonNode *shim_root(const CmJson *j) { return (const CmJsonNode *)j->root; }
static const CmJsonNode *shim_get(const CmJsonNode *obj, const char *key)
{
    return (const CmJsonNode *)json_get((const JsonNode *)obj, key);
}

static char *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    *len = fread(buf, 1, (size_t)n, f);
    buf[*len] = 0;
    fclose(f);
    return buf;
}

static void field(const char *s)
{
    putchar('\t');
    for (; *s; s++)
        putchar(*s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s);
}

static void print_map(const BsMap *m)
{
    char folder[1024];
    bs_folder_name(m, folder, sizeof(folder));
    printf("%s", m->key);
    field(m->hash);
    field(m->name);
    field(m->song_name);
    field(m->song_sub_name);
    field(m->song_author);
    field(m->mapper);
    field(m->uploader);
    field(m->uploaded);
    printf("\t%.3f\t%d\t%d\t%d\t%.4f\t%d\t%d", m->bpm, m->duration, m->upvotes, m->downvotes, m->score, m->ranked,
           m->automapper);
    field(m->download_url);
    field(m->cover_url);
    field(m->preview_url);
    printf("\t%d", m->diff_count);
    for (int i = 0; i < m->diff_count; i++) {
        const BsDiff *d = &m->diffs[i];
        printf("\t%s/%s/%.3f/%d/%d%d%d%d", d->characteristic, d->difficulty, d->nps, d->notes, d->chroma, d->ne,
               d->me, d->cinema);
    }
    field(folder);
    putchar('\n');
}

static void print_playlist(const BsPlaylist *p)
{
    printf("%d", p->id);
    field(p->name);
    field(p->owner);
    field(p->description);
    field(p->image_url);
    field(p->download_url);
    printf("\t%d\t%d\t%d\t%d\t%d\t%.4f\t%d\n", p->maps, p->mappers, p->duration, p->upvotes, p->downvotes, p->score,
           p->curated);
}

int main(int argc, char **argv)
{
    g_cm = (CmApi){.version = 1, .json_parse = shim_parse, .json_free = shim_free, .json_root = shim_root,
                   .json_get = shim_get};
    if (argc < 3) {
        fprintf(stderr, "usage: %s <map|page|ids> <file>...\n", argv[0]);
        return 2;
    }
    int failed = 0;
    static BsPage page;
    static BsMap map;
    for (int a = 2; a < argc; a++) {
        size_t len;
        char *text = read_all(argv[a], &len);
        char err[128] = "";
        if (!text) {
            fprintf(stderr, "%s: can't read\n", argv[a]);
            failed++;
            continue;
        }
        if (strcmp(argv[1], "playlists") == 0) {
            static BsPlaylistPage pp;
            if (bs_parse_playlist_page_json(text, len, &pp, err, sizeof(err)) == 0)
                for (int i = 0; i < pp.count; i++)
                    print_playlist(&pp.lists[i]);
            else
                failed++, fprintf(stderr, "%s: %s\n", argv[a], err);
        } else if (strcmp(argv[1], "bplist") == 0) {
            char title[128];
            BsPlaylistSong *songs;
            int count;
            if (bs_parse_bplist(text, len, title, sizeof(title), NULL, 0, &songs, &count, err, sizeof(err)) == 0) {
                printf("# ");
                fputs(title, stdout); // field() starts with a tab
                printf("\t%d\n", count);
                for (int i = 0; i < count; i++) {
                    printf("%s\t%s", songs[i].hash, songs[i].key);
                    field(songs[i].name);
                    putchar('\n');
                }
                free(songs);
            } else {
                failed++, fprintf(stderr, "%s: %s\n", argv[a], err);
            }
        } else if (strcmp(argv[1], "map") == 0) {
            if (bs_parse_map_json(text, len, &map, err, sizeof(err)) == 0)
                print_map(&map);
            else
                failed++, fprintf(stderr, "%s: %s\n", argv[a], err);
        } else if (strcmp(argv[1], "page") == 0) {
            if (bs_parse_page_json(text, len, &page, err, sizeof(err)) == 0) {
                fprintf(stderr, "%s: %d maps, total %d, pages %d\n", argv[a], page.count, page.total, page.pages);
                for (int i = 0; i < page.count; i++)
                    print_map(&page.maps[i]);
            } else {
                failed++, fprintf(stderr, "%s: %s\n", argv[a], err);
            }
        } else { // ids
            CmJson *j = g_cm.json_parse(text, len, err, sizeof(err));
            if (!j) {
                failed++, fprintf(stderr, "%s: %s\n", argv[a], err);
            } else {
                for (const CmJsonNode *n = g_cm.json_root(j)->child; n; n = n->next)
                    if (bs_parse_map(n, &map) == 0)
                        print_map(&map);
                g_cm.json_free(j);
            }
        }
        free(text);
    }
    return failed ? 1 : 0;
}
