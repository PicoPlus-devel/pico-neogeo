#!/usr/bin/env bash
# Builds ngt_host, ngoTool's converter on Linux (the command line of
# ngoTool.exe on the same code), with ASan and UBSan:
#
#   tools/ngotool/hosttest/build.sh   ->  tools/ngotool/hosttest/build/ngt_host
#
# OPT="-O2" for timings. The core's files are those hosttest/build.sh builds
# into ng_host (the converter packs with ng_c_pack()/ng_s_pack() and asks
# ng_protection() which games have prom1).
set -euo pipefail
cd "$(dirname "$0")/../../.."

OPT=${OPT:--O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer}
OUT=tools/ngotool/hosttest/build
FLAGS=($OPT -std=c11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-format-truncation -D_DEFAULT_SOURCE
       -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -I . -I neogeo -I neogeo/musashi -I third_party/miniz -I third_party/cJSON
       -I tools/ngotool)
MUSASHI_FLAGS=(-Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-implicit-fallthrough)
CORE=(neogeo/ng.c neogeo/ng_rtc.c neogeo/ng_prot.c neogeo/ng_video.c neogeo/ng_fetch.c neogeo/ng_vcache.c
      neogeo/ng_cpager.c neogeo/ng_ym.c neogeo/ng_synth.c neogeo/ng_fm.c neogeo/ym_ssg.c neogeo/z80.c neogeo/ng_cd.c)
TOOL=(ngo.c ngmame.c ngcd_disc.c third_party/miniz/miniz.c tools/ngotool/ngt_convert.c tools/ngotool/ngt_job.c tools/ngotool/ngt_cli.c
      tools/ngotool/ngt_pictures.c tools/ngotool/ngt_picker.c tools/ngotool/ngt_png.c tools/ngotool/ngt_online.c tools/ngotool/ngt_discs.c
      third_party/cJSON/cJSON.c tools/ngotool/ngt_posix.c tools/ngotool/hosttest/ngt_host.c)

OBJ=$OUT/obj$(echo "$OPT" | md5sum | cut -c1-6)
mkdir -p "$OBJ"
OBJS=()
PIDS=() # the files are compiled at the same time
for f in "${CORE[@]}" "${TOOL[@]}"; do
  o="$OBJ/$(basename "$f" .c).o"
  gcc "${FLAGS[@]}" -c "$f" -o "$o" &
  PIDS+=($!)
  OBJS+=("$o")
done
for f in neogeo/musashi/m68kcpu.c neogeo/musashi/m68kops.c; do
  o="$OBJ/$(basename "$f" .c).o"
  gcc "${FLAGS[@]}" "${MUSASHI_FLAGS[@]}" -c "$f" -o "$o" &
  PIDS+=($!)
  OBJS+=("$o")
done
for p in "${PIDS[@]}"; do wait "$p"; done
gcc "${FLAGS[@]}" "${OBJS[@]}" -lm -o "$OUT/ngt_host"
echo "built $OUT/ngt_host"
