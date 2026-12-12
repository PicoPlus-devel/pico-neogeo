# pico-neogeo

**pico-neogeo** is an emulator of the SNK Neo-Geo in AES (home console) mode for RP2350 boards with PSRAM, with video and audio over HDMI. It is in development; there is no release yet.

It emulates the 68000 main CPU, the Z80 sound CPU with the NEO-ZMC bank switching, the YM2610 sound chip (FM, SSG, ADPCM-A and ADPCM-B), and the LSPC video chip with its sprites, shrinking, sprite chains, the 96-sprites-per-line limit and the fix layer. The emulation is based on the neogeo driver of [MAME](https://www.mamedev.org/), the 68000 core [Musashi](https://github.com/kstenerud/Musashi), and MAME's Z80 and YM2610 emulations.

## Status

- Board: the [Adafruit Fruit Jam](https://www.adafruit.com/product/6200) (`HW_CONFIG` 8), with the RP2350 at 384 MHz, or at 504 MHz with the Overclock setting (see below). Other boards are not supported yet.
- Tested games: Andro Dunos, Art of Fighting and Metal Slug, at 60 frames per second at 384 MHz. Metal Slug 2 drops frames in busy scenes at 384 MHz and runs at nearly 60 frames per second at 504 MHz.
- A game runs when its program and graphics fit in the flash memory left by the firmware and in the 8 MB of PSRAM. The first start of a game copies its graphics into flash, which takes up to about a minute and a half; the board then restarts. ADPCM sample data that does not fit is read from the SD card while the game plays.
- Games with larger graphics, such as Metal Slug 2, Blazing Star and The King of Fighters '98, keep part of their graphics in flash and read the rest from the SD card in 2 KB pages, as the pictures need them, into a cache in PSRAM. When a picture needs a page that has not been read yet, the game waits until it has; the previous picture stays on the screen meanwhile. This needs the card to be connected over SPI, as on the Fruit Jam. It has been tested on the board with Metal Slug, Metal Slug 2 and The King of Fighters '98.
- Not yet implemented: MVS mode, the run-time protections of some later games, and start from pico-bootLoader.

## Overclock

The Overclock entry of the settings menu raises the clock from 384 MHz to 504 MHz, which the heavier games need to keep 60 frames per second in busy scenes. The board restarts to apply it.

At 504 MHz the core voltage is set to 1.70 V, far above the RP2350's rating. This can shorten the life of the chip or damage it; use it at your own risk. At lower voltages the emulator crashed in busy scenes. The menu shows a warning before the setting is applied.

## Game data

No ROM or BIOS data is included in this repository or its releases.

- BIOS: `uni-bios.rom`, or the archive `uni-bios-40.zip` that contains it, in `/roms/neogeo/` on the SD card.
- Games, in either of two formats in `/roms/neogeo/`:
  - Darksoft format: one folder per game, named after the MAME set (for example `/roms/neogeo/mslug/`), holding `prom`, `crom0`, `srom`, `m1rom`, `vroma0`, optionally `vromb0`, and `fpga`. Darksoft's shortened folder names (such as `brningfh` for `burningfh`) are recognised.
  - NeoSD format: one `.neo` file per game, with the MAME set name in parentheses at the end of the file name, as NeoSD names them (for example `/roms/neogeo/Metal Slug (mslug).neo`). Neo Geo CD `.neo` files are not supported.
  - When a game is present in both formats, the Darksoft folder is used.
- The first time a game is started, the board writes an optimized copy of it, `<set>.NGO`, and starts the game from that copy from then on. For a Darksoft folder the copy goes into the folder (for example `/roms/neogeo/mslug/mslug.NGO`), for a `.neo` file beside it (`/roms/neogeo/mslug.NGO`). This needs as much free space on the card as the game takes, and is done again when the game's files change. A folder that holds only the `.NGO` file is also accepted. The same file can be made on a Linux host with `./hosttest/ng_host /path/to/roms/neogeo/mslug 0 --make-ngo mslug.NGO`.

## Memory card

Each game has its own AES memory card, `/SAVES/NEOGEO/<set>.MC` on the SD card (2 KB, the format MAME uses). A game without one gets a new card, already formatted as SNK's cards were when sold, so it can save at once; the file is created the first time the game writes to the card. The card is saved about a second after the game last wrote to it, and again when the settings menu is opened. Holding A+B+C+D while the board starts a game opens the UniBIOS memory card manager, which can format the card, list or delete its saves, and set a user name.

## Game list

The games are listed in a carousel with the title screen of each game. The pictures are not included; they are made from your own games on a Linux host and copied to the card's metadata folder, where the other emulators keep their artwork:

```sh
OPT="-O2" OUT=hosttest/ng_host_o2 hosttest/build.sh   # once: the host test program (hosttest/README.md)
tools/mkpictures.py /path/to/roms/neogeo /path/to/roms/neogeo/uni-bios-40.zip neogeo
```

Copy the resulting `neogeo` folder to `/metadata/neogeo` on the SD card. It holds one file per game, `images/128/<first letter>/<set>.555`. `tools/mkpictures.py` runs each game's attract mode on the host up to the frame listed for it in `tools/pictures.txt`, usually its title screen, and stores that frame at 128 x 96 pixels. It takes Darksoft folders and `.neo` files; `--sheet FILE.ppm` also writes all pictures to one image for checking. A game without a picture, or whose frame shows nothing because its copy protection is not emulated yet, is shown with a placeholder. Without the `/metadata/neogeo/images/128` folder the list shows titles only.

## Building

```sh
./bld.sh -c 8            # Fruit Jam -> releases/picoNeoGeo_AdafruitFruitJam_arm_piousb.uf2
```

The core can also be built and run on a Linux host, for testing:

```sh
hosttest/build.sh                                       # -> hosttest/ng_host
./hosttest/ng_host /path/to/roms/neogeo/mslug 3600      # run 3600 frames
./hosttest/ng_host /path/to/roms/neogeo/mslug 0 --live  # play in a window (needs libsdl2-dev)
```

[hosttest/README.md](hosttest/README.md) describes the host programs, their options and examples.

## Licence

pico-neogeo is licensed under the GNU General Public License version 3; see [LICENSE](LICENSE). It contains code from MAME (BSD-3-Clause; the YM2610 emulation in `neogeo/ng_fm.c` is GPL-2.0-or-later), Musashi (MIT-style licence) and miniz (public domain, the Unlicense). The host harness also uses ymfm (BSD-3-Clause) as a reference.
