#!/usr/bin/env bash
# Host test for the BeatSaver parser (src/beatsaver.c with CustomMaps' json.c), in the build image:
#  1. tests/data/*.json (saved API responses): every parsed field must equal tools/bs-expect.js's output.
#  2. With --folders: fetches the library's maps from BeatSaver (/maps/ids, 50 per request) and compares
#     bs_folder_name with the folder names PC BeatSaverDownloader gave them.
# Usage (Git Bash): tests/host/run.sh [--folders [CustomLevels dir]]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
project="$(cd "$here/../.." && pwd)"
out="$project/build/host"
mkdir -p "$out"
pm="$project"
if command -v cygpath >/dev/null 2>&1; then pm="$(cygpath -m "$project")"; export MSYS_NO_PATHCONV=1; fi

run_c() { # mode files... (paths relative to the project)
  docker run --rm -v "$pm:/p" -w /p ps4-goldhen-build bash -c \
    'clang -O2 -Wall -Wextra -Wno-unused-parameter -Isrc -Iexternal/CustomMaps/src -Itests/host/stub \
       tests/host/bs_parse_test.c src/beatsaver.c external/CustomMaps/src/json.c -o build/host/bs_parse_test \
     && build/host/bs_parse_test "$@"' _ "$@"
}

cd "$project"
fail=0
for mode in map page playlists bplist; do
  files=$(ls tests/data/$mode-*.json 2>/dev/null || true)
  [ "$mode" = page ] && files="tests/data/latest.json $(ls tests/data/search-*.json)"
  [ "$mode" = bplist ] && files="$(ls tests/data/bplist-*.bplist) ${BPLISTS:-}"
  run_c $mode $files > "$out/$mode-c.txt"
  node tools/bs-expect.js $mode $files > "$out/$mode-js.txt"
  if diff "$out/$mode-js.txt" "$out/$mode-c.txt" > "$out/$mode-diff.txt"; then
    echo "PASS $mode: $(wc -l < "$out/$mode-c.txt") lines identical"
  else
    echo "FAIL $mode:"; head -6 "$out/$mode-diff.txt"; fail=1
  fi
done

if [ "${1:-}" = "--folders" ]; then
  lib="${2:-D:/Software/BSManager/SharedContent/SharedMaps/CustomLevels}"
  ls "$lib" | grep -E '^[0-9a-f]+ \(' | sort > "$out/folders.txt"
  sed 's/ .*//' "$out/folders.txt" | sort -u > "$out/keys.txt"
  rm -f "$out"/ids-*.json "$out"/keys-*
  split -l 50 "$out/keys.txt" "$out/keys-"
  for k in "$out"/keys-*; do
    curl -s -A "BeatSaverDownloader-PS4/0.1 (host test)" -o "build/host/ids-$(basename "$k").json" \
      "https://api.beatsaver.com/maps/ids/$(paste -sd, "$k")"
    rm "$k"
    sleep 0.5
  done
  run_c ids build/host/ids-*.json | awk -F'\t' '{print $NF}' | sort > "$out/folders-c.txt"
  total=$(wc -l < "$out/folders.txt"); found=$(wc -l < "$out/folders-c.txt")
  same=$(comm -12 "$out/folders.txt" "$out/folders-c.txt" | wc -l)
  echo "folders: $total in the library, $found still on BeatSaver, $same named exactly as bs_folder_name"
  comm -23 "$out/folders.txt" "$out/folders-c.txt" > "$out/folders-only-library.txt"
  comm -13 "$out/folders.txt" "$out/folders-c.txt" > "$out/folders-only-c.txt"
fi
exit $fail
