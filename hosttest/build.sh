#!/usr/bin/env bash
# Build the host harness:
#   hosttest/ng_host   - the Neo-Geo core (CPUs, YM2610 flags and synthesis, LSPC),
#                        with ymfm (hosttest/ng_ymfm.cpp) as the sound's reference
#
# The core in neogeo/ has no Pico dependencies; this compiles it for Linux
# with ASan and UBSan. For timings drop the sanitizers:
#   OPT="-O2" hosttest/build.sh
# DEFS="-DNG_NO_SPIN=1" builds the reference without the polling loop
# detectors (the spin skip's exactness check).
set -euo pipefail
cd "$(dirname "$0")/.."

OPT=${OPT:--O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer}
OUT=${OUT:-hosttest/ng_host}
COMMON=(
  $OPT -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
  -D_DEFAULT_SOURCE -DNG_M68K_PROFILE=1 -DNG_TRACE=1 ${DEFS:-}
  -I neogeo -I neogeo/musashi -I hosttest -I third_party/miniz -I third_party/ymfm/src -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES
)
CFLAGS=("${COMMON[@]}" -std=c11)
CXXFLAGS=("${COMMON[@]}" -std=c++17)
# Musashi's generated code is not warning-free
MUSASHI_FLAGS=(-Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-implicit-fallthrough)

C_SRC=(neogeo/ng.c neogeo/ng_video.c neogeo/ng_fetch.c neogeo/ng_vcache.c neogeo/ng_ym.c neogeo/ng_synth.c neogeo/ng_fm.c neogeo/ym_ssg.c
       neogeo/z80.c third_party/miniz/miniz.c)
MUSASHI=(neogeo/musashi/m68kcpu.c neogeo/musashi/m68kops.c)
CXX_SRC=(hosttest/ng_ymfm.cpp third_party/ymfm/src/ymfm_opn.cpp third_party/ymfm/src/ymfm_adpcm.cpp
         third_party/ymfm/src/ymfm_ssg.cpp)

OBJ=hosttest/obj$(echo "$OPT ${DEFS:-}" | md5sum | cut -c1-6)
mkdir -p "$OBJ"
OBJS=()
for f in "${C_SRC[@]}"; do
  o="$OBJ/$(basename "$f" .c).o"
  gcc "${CFLAGS[@]}" -c "$f" -o "$o"
  OBJS+=("$o")
done
for f in "${MUSASHI[@]}"; do
  o="$OBJ/$(basename "$f" .c).o"
  gcc "${CFLAGS[@]}" "${MUSASHI_FLAGS[@]}" -c "$f" -o "$o"
  OBJS+=("$o")
done
for f in "${CXX_SRC[@]}"; do
  o="$OBJ/$(basename "$f" .cpp).o"
  g++ "${CXXFLAGS[@]}" -c "$f" -o "$o"
  OBJS+=("$o")
done
gcc "${CFLAGS[@]}" -c hosttest/ng_host.c -o "$OBJ/ng_host.o"
g++ "${COMMON[@]}" "$OBJ/ng_host.o" "${OBJS[@]}" -lm -o "$OUT"
echo "built $OUT"
