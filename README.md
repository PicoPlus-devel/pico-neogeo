# pico-neogeo

**pico-neogeo** is an emulator of the SNK Neo-Geo in AES (home console) mode for RP2350 boards with PSRAM, with video and audio over HDMI. It is in development; there is no release yet.

It emulates the 68000 main CPU, the Z80 sound CPU with the NEO-ZMC bank switching, the YM2610 sound chip (FM, SSG, ADPCM-A and ADPCM-B), and the LSPC video chip with its sprites, shrinking, sprite chains, the 96-sprites-per-line limit and the fix layer. The emulation is based on the neogeo driver of [MAME](https://www.mamedev.org/), the 68000 core [Musashi](https://github.com/kstenerud/Musashi), and MAME's Z80 and YM2610 emulations.

## Status

- Board: the [Adafruit Fruit Jam](https://www.adafruit.com/product/6200) (`HW_CONFIG` 8), with the RP2350 at 384 MHz. Other boards are not supported yet.
- Tested games: Andro Dunos, Art of Fighting and Metal Slug, at 60 frames per second.
- A game runs when its program and graphics fit in the flash memory left by the firmware and in the 8 MB of PSRAM. The first start of a game copies its graphics into flash, which takes up to about a minute and a half; the board then restarts. ADPCM sample data that does not fit is read from the SD card while the game plays.
- Games with larger graphics, such as Metal Slug 2, Blazing Star and The King of Fighters '98, are not supported yet.
- Not yet implemented: MVS mode, the memory card, the run-time protections of some later games, and start from pico-bootLoader.

## Game data

No ROM or BIOS data is included in this repository or its releases.

- BIOS: `uni-bios.rom`, or the archive `uni-bios-40.zip` that contains it, in `/roms/neogeo/` on the SD card.
- Games: one folder per game in `/roms/neogeo/`, named after the MAME set (for example `/roms/neogeo/mslug/`), holding the game in Darksoft format: `prom`, `crom0`, `srom`, `m1rom`, `vroma0`, optionally `vromb0`, and `fpga`.

## Building

```sh
./bld.sh -c 8            # Fruit Jam -> releases/picoNeoGeo_AdafruitFruitJam_arm_piousb.uf2
```

The core can also be built and run on a Linux host, for testing:

```sh
hosttest/build.sh                                       # -> hosttest/ng_host
./hosttest/ng_host /path/to/roms/neogeo/mslug 3600      # run 3600 frames
```

## Licence

pico-neogeo is licensed under the GNU General Public License version 3; see [LICENSE](LICENSE). It contains code from MAME (BSD-3-Clause; the YM2610 emulation in `neogeo/ng_fm.c` is GPL-2.0-or-later), Musashi (MIT-style licence) and miniz (public domain, the Unlicense). The host harness also uses ymfm (BSD-3-Clause) as a reference.
