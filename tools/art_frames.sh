#!/usr/bin/env bash
# The frames the carousel's pictures are chosen from, from your own ROM sets
# (the sets are not part of this project, so neither are pictures of the
# games):
#
#   tools/art_frames.sh <romroot> <bios> <outdir> [jobs] [sets]
#
# <romroot> holds the games as the board takes them: Darksoft folders,
# NeoSD .neo files ("<title> (<set>).neo", see tools/neoname.py) and MAME
# zips; <bios> is the UniBIOS (uni-bios-40.zip or uni-bios.rom). [sets], a
# file with one set name a line, limits the run to those games. The host
# harness runs each game's attract mode for 3000 frames (50 seconds, no
# buttons pressed) and keeps a frame every 30 from frame 540, after the
# BIOS's logo, in <outdir>/<set>/ with its log in <outdir>/<set>.log. The
# title screen among them is chosen by eye and its frame number goes in
# tools/pictures.txt, from which tools/mkpictures.py makes the pictures.
set -euo pipefail
cd "$(dirname "$0")/.."

[ $# -ge 3 ] || { sed -n 2,16p "$0"; exit 1; }
roms=$1
bios=$2
out=$3
jobs=${4:-$(nproc)}
only=${5:-}

[ -x hosttest/ng_host_o2 ] || OPT="-O2" OUT=hosttest/ng_host_o2 hosttest/build.sh
mkdir -p "$out"

shoot() {
    local src=$1 set name
    name=$(basename "$src")
    case "$src" in
    *.neo) set=$(sed -E 's/.*\(([A-Za-z0-9_]+)\)\.neo$/\1/' <<< "$name") ;;
    *.zip) set=${name%.zip}
           case "$set" in neogeo|*bios*) return 0 ;; esac ;;
    *) [ -f "$src/prom" ] || return 0
       set=$name ;;
    esac
    if [ -n "$only" ] && ! grep -qx "$set" "$only"; then return 0; fi
    rm -rf "${out:?}/$set"
    mkdir -p "$out/$set"
    if ./hosttest/ng_host_o2 "$src" 3000 --bios "$bios" --no-sound --dump 30 --out "$out/$set" > "$out/$set.log" 2>&1; then
        find "$out/$set" -name 'frame_*' | while read -r f; do
            n=$(basename "$f"); n=${n%.*}; n=$((10#${n#frame_}))
            [ "$n" -ge 540 ] || rm -f "$f"
        done
        echo "$set ok"
    else
        echo "$set FAILED (see $out/$set.log)"
    fi
}
export -f shoot
export out bios only
find "$roms" -mindepth 1 -maxdepth 1 \( -type d -o -iname '*.neo' -o -iname '*.zip' \) -print0 | sort -z |
    xargs -0 -P "$jobs" -I{} bash -c 'shoot "$@"' _ {}
