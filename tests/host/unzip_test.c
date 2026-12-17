// Host test for src/unzip.c. For each zip: unzip into <out>/<zip name without .zip>/ and print one line:
//   <zip>\tok <files> <skipped>\t<SongCore hash of the folder, or "-">   or   <zip>\terr <message>
// The hash comes from CustomMaps' maphash.c, the code behind custommaps_map_hash.
// Usage: unzip_test <out dir> <zip>...

#include <stdio.h>
#include <string.h>

#include "bfs.h"
#include "maphash.h"
#include "unzip.h"

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <out dir> <zip>...\n", argv[0]);
        return 2;
    }
    UnzipLimits limits = UNZIP_DEFAULT_LIMITS;
    for (int i = 2; i < argc; i++) {
        const char *zip = argv[i];
        const char *base = strrchr(zip, '/') ? strrchr(zip, '/') + 1 : zip;
        char dest[1024];
        snprintf(dest, sizeof(dest), "%s/%.*s", argv[1], (int)(strlen(base) - 4), base);
        bfs_remove_tree(dest);
        bfs_mkdir(dest);
        UnzipResult res;
        if (unzip_flat(zip, dest, &limits, &res) != 0) {
            printf("%s\terr %s\n", base, res.error);
            continue;
        }
        MapInfo info;
        const char *hash = "-";
        if (map_read(dest, NULL, &info) == 0)
            hash = info.hash;
        printf("%s\tok %d %d\t%s\n", base, res.files, res.skipped, hash);
        map_info_free(&info);
    }
    return 0;
}
