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
# With SDL2 installed (libsdl2-dev), ng_host also gets live mode (--live,
# hosttest/host_sdl.c): a window, sound, the keyboard and game controllers.
set -euo pipefail
cd "$(dirname "$0")/.."

SDL=()
SDL_LIBS=""
if pkg-config --exists sdl2 2>/dev/null; then
  SDL=(-DHOST_SDL=1 $(pkg-config --cflags sdl2))
  SDL_LIBS=$(pkg-config --libs sdl2)
  echo "SDL2 $(pkg-config --modversion sdl2) found: ng_host with live mode (--live)"
else
  echo "SDL2 not found: ng_host without live mode (install libsdl2-dev for --live)"
fi

OPT=${OPT:--O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer}
OUT=${OUT:-hosttest/ng_host}
COMMON=(
  $OPT -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
  -D_DEFAULT_SOURCE -DNG_M68K_PROFILE=1 -DNG_TRACE=1 ${DEFS:-}
  -I . -I neogeo -I neogeo/musashi -I hosttest -I third_party/miniz -I third_party/ymfm/src -I tools/ngotool
  -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES
)
CFLAGS=("${COMMON[@]}" -std=c11)
CXXFLAGS=("${COMMON[@]}" -std=c++17)
# Musashi's generated code is not warning-free
MUSASHI_FLAGS=(-Wno-unused-variable -Wno-unused-function -Wno-unused-but-set-variable -Wno-implicit-fallthrough)

C_SRC=(neogeo/ng.c neogeo/ng_cd.c ngcd_disc.c neogeo/ng_rtc.c neogeo/ng_prot.c neogeo/ng_video.c neogeo/ng_fetch.c neogeo/ng_vcache.c neogeo/ng_cpager.c neogeo/ng_ym.c neogeo/ng_synth.c neogeo/ng_fm.c neogeo/ym_ssg.c
       neogeo/z80.c third_party/miniz/miniz.c ngo.c ngmame.c tools/ngotool/ngt_convert.c tools/ngotool/ngt_posix.c)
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
gcc "${CFLAGS[@]}" "${SDL[@]}" -c hosttest/ng_host.c -o "$OBJ/ng_host.o"
HOSTOBJ=("$OBJ/ng_host.o")
if [ ${#SDL[@]} -gt 0 ]; then
  gcc "${CFLAGS[@]}" "${SDL[@]}" -c hosttest/host_sdl.c -o "$OBJ/host_sdl.o"
  HOSTOBJ+=("$OBJ/host_sdl.o")
fi
g++ "${COMMON[@]}" "${HOSTOBJ[@]}" "${OBJS[@]}" -lm $SDL_LIBS -o "$OUT"
echo "built $OUT"
