#!/usr/bin/env bash
# Builds ngoTool.exe, pico-neogeo's converter for Windows, with mingw-w64:
#
#   tools/ngotool/win/build.sh   ->  tools/ngotool/win/build/ngoTool.exe
#
# Needs x86_64-w64-mingw32-gcc and x86_64-w64-mingw32-windres (Debian/Ubuntu:
# apt install mingw-w64). The program links only Windows' own DLLs, so the
# exe is all a user needs. NGT_VERSION gives its version (the release's tag;
# "dev" when not given).
#
# It links the emulator's core: the converter packs the graphics with
# ng_c_pack()/ng_s_pack(), which live in neogeo/ng_video.c.
set -euo pipefail
cd "$(dirname "$0")"
ROOT=../../..

CROSS=${CROSS:-x86_64-w64-mingw32-}
CC="${CROSS}gcc"
WINDRES="${CROSS}windres"
for tool in "$CC" "$WINDRES"; do
    command -v "$tool" >/dev/null || { echo "ERROR: $tool not found (apt install mingw-w64)" >&2; exit 1; }
done

VERSION=${NGT_VERSION:-dev}
if [[ $VERSION =~ ^v?([0-9]+)\.([0-9]+)(\.([0-9]+))? ]]; then
    NUM="${BASH_REMATCH[1]},${BASH_REMATCH[2]},${BASH_REMATCH[4]:-0},0"
else
    NUM="0,0,0,0"
fi

rm -rf build
mkdir -p build/obj
cat > build/version.h <<VER
#define NGT_VERSION "$VERSION"
#define NGT_VERSION_NUM $NUM
VER

# As updateAll.exe (pico-bootLoader): no export table, no build time in the
# header (--no-insert-timestamp, so the same source gives the same file) and
# CompanyName/LegalCopyright set, which Windows Defender's machine learning
# wants to see; CJSON_HIDE_SYMBOLS, or cJSON exports its functions. Of miniz
# only inflate, crc32 and the zip reader (the picture set) are used: without
# deflate, miniz leaves out the zip writer itself.
CFLAGS=(-std=gnu11 -O2 -ffunction-sections -fdata-sections -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -DMINIZ_NO_STDIO
        -DMINIZ_NO_TIME -DMINIZ_NO_DEFLATE_APIS -DCJSON_HIDE_SYMBOLS
        -I "$ROOT" -I "$ROOT/neogeo" -I "$ROOT/neogeo/musashi" -I "$ROOT/third_party/miniz" -I "$ROOT/third_party/cJSON"
        -I .. -I .)
WARN=(-Wall -Wextra -Wno-unused-parameter -Wno-sign-compare)
CORE=(neogeo/ng.c neogeo/ng_rtc.c neogeo/ng_prot.c neogeo/ng_video.c neogeo/ng_fetch.c neogeo/ng_vcache.c
      neogeo/ng_cpager.c neogeo/ng_ym.c neogeo/ng_synth.c neogeo/ng_fm.c neogeo/ym_ssg.c neogeo/z80.c neogeo/ng_cd.c
      ngo.c ngmame.c ngcd_disc.c)
TOOL=(../ngt_convert.c ../ngt_job.c ../ngt_pictures.c ../ngt_picker.c ../ngt_png.c ../ngt_online.c ../ngt_discs.c ../ngt_cli.c ngt_win32.c
      ngt_self.c ngt_gui.c)

"$WINDRES" -I build -O coff ngoTool.rc -o build/ngoTool.res
OBJS=()
PIDS=() # the files are compiled at the same time
for f in "${CORE[@]}"; do
    o=build/obj/$(basename "$f" .c).o
    "$CC" "${CFLAGS[@]}" "${WARN[@]}" -c "$ROOT/$f" -o "$o" &
    PIDS+=($!)
    OBJS+=("$o")
done
for f in neogeo/musashi/m68kcpu.c neogeo/musashi/m68kops.c third_party/miniz/miniz.c third_party/cJSON/cJSON.c; do
    o=build/obj/$(basename "$f" .c).o
    "$CC" "${CFLAGS[@]}" -w -c "$ROOT/$f" -o "$o" &
    PIDS+=($!)
    OBJS+=("$o")
done
for f in "${TOOL[@]}"; do
    o=build/obj/$(basename "$f" .c).o
    "$CC" "${CFLAGS[@]}" "${WARN[@]}" -municode -include build/version.h -c "$f" -o "$o" &
    PIDS+=($!)
    OBJS+=("$o")
done
for p in "${PIDS[@]}"; do wait "$p"; done
"$CC" -municode -mwindows -static -s -Wl,--gc-sections -Wl,--no-insert-timestamp -o build/ngoTool.exe \
    "${OBJS[@]}" build/ngoTool.res -lwinhttp -lcomctl32 -lole32 -lshell32 -luuid

echo "built $(pwd)/build/ngoTool.exe ($VERSION, $(stat -c%s build/ngoTool.exe) bytes)"
