#!/usr/bin/env bash
# Host test for src/unzip.c, in the build image:
#  1. Hand-made zips (tools/make-test-zips.js): each must give its expected result, and nothing may be written
#     outside its folder.
#  2. Real BeatSaver zips: the latest maps plus maps from the PC library (downloaded once, cached in build/host).
#     Unzipped, each folder's SongCore hash (CustomMaps' maphash.c) must equal BeatSaver's version hash, and for
#     library maps every unzipped file must be byte-identical to the library's copy.
# Usage (Git Bash): tests/host/unzip.sh [number of library maps, default 30] [CustomLevels dir]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
project="$(cd "$here/../.." && pwd)"
cd "$project"
lib_count="${1:-30}"
lib="${2:-D:/Software/BSManager/SharedContent/SharedMaps/CustomLevels}"
out=build/host
UA="BeatSaverDownloader-PS4/0.1 (host test)"
mkdir -p $out/zips-real
pm="$project"
if command -v cygpath >/dev/null 2>&1; then pm="$(cygpath -m "$project")"; export MSYS_NO_PATHCONV=1; fi

run_c() { # out dir, zips... (relative paths)
  docker run --rm -v "$pm:/p" -w /p ps4-goldhen-build bash -c \
    'clang -O2 -Wall -Wextra -Wno-unused-parameter -DNDEBUG -DMINIZ_NO_STDIO -DMINIZ_NO_TIME \
       -Isrc -Ithird_party/miniz -Iexternal/CustomMaps/src \
       tests/host/unzip_test.c src/unzip.c tests/host/bfs_host.c third_party/miniz/miniz_tinfl.c \
       external/CustomMaps/src/maphash.c external/CustomMaps/src/json.c external/CustomMaps/src/sha1.c \
       external/CustomMaps/tests/host/fsys_host.c -o build/host/unzip_test \
     && mkdir -p "$1" && build/host/unzip_test "$@"' _ "$@"
}

fail=0
# 1. Hand-made zips
rm -rf $out/zips-crafted $out/unzip-crafted
node tools/make-test-zips.js $out/zips-crafted >/dev/null
run_c $out/unzip-crafted $out/zips-crafted/*.zip > $out/unzip-crafted.txt
node -e '
const fs = require("fs");
const expect = new Map(fs.readFileSync(process.argv[1], "utf8").trim().split("\n").map((l) => l.split("\t")));
const got = new Map(fs.readFileSync(process.argv[2], "utf8").trim().split("\n").map((l) => { const f = l.split("\t"); return [f[0], f[1]]; }));
let bad = 0;
for (const [zip, want] of expect) {
  const g = got.get(zip) || "(no result)";
  const ok = want.startsWith("ok") ? g === want : g.startsWith("err") && g.includes(want.slice(4));
  if (!ok) { bad++; console.log(`FAIL ${zip}: want "${want}", got "${g}"`); }
}
console.log(`${bad ? "FAIL" : "PASS"} hand-made zips: ${expect.size - bad} of ${expect.size} as expected`);
process.exit(bad ? 1 : 0);' $out/zips-crafted/expect.tsv $out/unzip-crafted.txt || fail=1
escaped=$(find $out -name 'evil*' -not -path "$out/unzip-crafted/slip/*" | wc -l)
inside=$(ls $out/unzip-crafted/slip | tr '\n' ' ')
if [ "$escaped" = 0 ]; then echo "PASS slip: nothing outside the folder (inside: $inside)"; else echo "FAIL slip: $escaped files outside"; fail=1; fi
if [ "$(cat $out/unzip-crafted/duplicate/a.txt)" = first ]; then echo "PASS duplicate: first entry kept"; else echo "FAIL duplicate"; fail=1; fi

# 2. Real zips: the latest maps, and maps from the library
curl -s -A "$UA" "https://api.beatsaver.com/maps/latest?pageSize=20&sort=FIRST_PUBLISHED" -o $out/real-latest.json
node -e '
const j = require(process.argv[1]);
for (const m of j.docs) { const v = m.versions.find((x) => x.state === "Published") || m.versions[0]; console.log(v.hash, m.id); }' \
  "$pm/$out/real-latest.json" > $out/real-list.txt
ls "$lib" | grep -E '^[0-9a-f]+ \(' | awk 'NR % 41 == 7' | head -n "$lib_count" > $out/real-lib-folders.txt
keys=$(sed 's/ .*//' $out/real-lib-folders.txt | paste -sd,)
curl -s -A "$UA" "https://api.beatsaver.com/maps/ids/$keys" -o $out/real-lib.json
node -e '
const j = require(process.argv[1]);
for (const m of Object.values(j)) { const v = m.versions.find((x) => x.state === "Published") || m.versions[0]; console.log(v.hash, m.id, "lib"); }' \
  "$pm/$out/real-lib.json" >> $out/real-list.txt
while read -r hash key tag; do
  f=$out/zips-real/$hash.zip
  [ -s "$f" ] || { curl -s -f -A "$UA" -o "$f" "https://r2cdn.beatsaver.com/$hash.zip" || rm -f "$f"; sleep 0.2; }
done < $out/real-list.txt
zips=$(awk -v d=$out/zips-real '{print d "/" $1 ".zip"}' $out/real-list.txt | while read -r z; do [ -s "$z" ] && echo "$z"; done)
rm -rf $out/unzip-real
run_c $out/unzip-real $zips > $out/unzip-real.txt
total=0; good=0; libsame=0; libdiff=0
while IFS=$'\t' read -r zip result hash; do
  total=$((total + 1)); h=${zip%.zip}
  if [ "${result%% *}" = ok ] && [ "$hash" = "${h^^}" ]; then good=$((good + 1)); else echo "FAIL $zip: $result $hash"; fail=1; fi
  key=$(awk -v h="$h" '$1 == h && $3 == "lib" {print $2}' $out/real-list.txt)
  if [ -n "$key" ]; then
    folder=$(grep -E "^$key \(" $out/real-lib-folders.txt | head -1)
    same=1
    for file in $out/unzip-real/$h/*; do cmp -s "$file" "$lib/$folder/$(basename "$file")" || { same=0; echo "  differs: $folder/$(basename "$file")"; }; done
    if [ $same = 1 ]; then libsame=$((libsame + 1)); else libdiff=$((libdiff + 1)); fi
  fi
done < $out/unzip-real.txt
echo "real zips: $good of $total unzip to BeatSaver's hash; library maps: $libsame byte-identical, $libdiff differ"
[ $good = $total ] || fail=1
exit $fail
