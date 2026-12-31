# Host test programs

The emulator core in `neogeo/` has no dependencies on the Pico SDK. The programs in this folder build it for Linux, so that a game can be run, checked and measured on a PC before a board is involved.

- `ng_host`: runs a game for a number of frames. It writes pictures, sound, checksums and statistics, or plays the game in a window in real time.
- `pagesim`: the paging simulator. It estimates how a game whose graphics do not fit the board would play with them read from the SD card, using tile traces written by `ng_host`.
- `listsim`: the list of games (`nglist.cpp`: the carousel, its options and the info screen), drawn to picture files.
- `ppm2png.py`, `wavcompare.py`, `pcprof.py`: helper scripts, described at the end.

No ROM or BIOS data is included. The examples below assume the games and the BIOS are in one folder:

```sh
ROMS=/path/to/roms/neogeo        # holds uni-bios-40.zip and one folder per game
```

## Building

```sh
hosttest/build.sh                                   # -> hosttest/ng_host
OPT="-O2" OUT=hosttest/ng_host_o2 hosttest/build.sh  # -> hosttest/ng_host_o2
gcc -O2 -o hosttest/pagesim hosttest/pagesim.c      # -> hosttest/pagesim
g++ -O1 -g -fsanitize=address,undefined -Wno-narrowing -std=c++17 -DNGLIST_HOST -DMENU_GFX_HOST -DFRENS_GFX_MENU=1 -DHSTX=1 \
    -I . -I hosttest -I neogeo -I pico_shared -I pico_shared/tools/menusim nglist.cpp hosttest/listsim.cpp \
    pico_shared/FrensFonts.cpp pico_shared/menu_gfx.cpp -o hosttest/listsim          # -> hosttest/listsim
```

- **`ng_host`:** built with AddressSanitizer and UndefinedBehaviorSanitizer. It reports memory errors and undefined behaviour, and runs about four times slower.
- **`ng_host_o2`:** built without the sanitizers. Use it for timings and long runs.
- **Live mode:** when SDL2 is installed (`sudo apt install libsdl2-dev`), both builds can also play a game in a window (`--live`, below). The build script reports whether it found SDL2.
- **`ng_host_nospin`:** `DEFS="-DNG_NO_SPIN=1" OUT=hosttest/ng_host_nospin hosttest/build.sh` builds the core without the detection of polling loops. Its output must be identical to the normal build's, which checks that skipping those loops changes nothing.

## Game data

The first argument is the game:

- **A Darksoft folder**, such as `$ROMS/mslug`, holding `prom`, `crom0`, `srom`, `m1rom`, `vroma0` and, for some games, `vromb0`. The folder name must be the MAME set name. Darksoft's `prom1`, the last megabyte of the program of the SMA and PVC games, is read after `prom`; the game's protection chip is chosen by its set name and printed (`protection: SMA (KOF '99)`). A MiSTer folder is a Darksoft folder with a `romset.xml`. For the games whose `vroma0` holds both sample ROMs, the ADPCM-B samples are taken from their offset in it, as on the board (built-in table, the folder's `romset.xml`, or MiSTer's `romsets.xml` beside the folder).
- **A NeoSD `.neo` file**, such as `"$ROMS/Metal Slug (mslug).neo"`. The set name is taken from the parentheses at the end of the file name (`tools/neoname.py` names files that carry only a title). The programs of The King of Fighters '98 and Metal Slug X get Darksoft's patches for their protection checks, as on the board.
- **An optimized copy**, `<set>.NGO`, as the board writes it (see below).
- **A MAME set**: its zip, such as `$ROMS/mslug.zip`, or its files unpacked into a folder named after the set. `ng_host` first makes the game's optimized copy from it (`ngmame.c`, as the board does), in the `--out` folder as `mame.NGO`, and then runs that copy.
  - **How the files are read:** `neogeo/ng_mame.h`, generated from MAME's software list, says how each set's files load. A set the list lacks is read from the `neogeo.xml` its zip carries, or else from the files' usual names (`.p1`, `.s1`, `.m1`, `.v1`, `.c1`, and so on).
  - **Where they are looked for:** files are found in a zip by their CRC, and in a folder by their name. A clone's missing files are looked for in its parent's zip or folder beside it.
  - **Patches:** kof98 and mslugx receive the patches that Darksoft's sets carry.
  - **Encrypted sets** are not read yet.

The BIOS is UniBIOS. By default `ng_host` looks for `uni-bios-40.zip` or `uni-bios.rom` in the folder above the game's folder, or for a MAME zip in the zip's folder. `--bios FILE` gives it explicitly.

## Example: one minute of Metal Slug

```sh
./hosttest/ng_host $ROMS/mslug 3600 \
    --start 1800 --play 1900 \
    --dump 600 --out hosttest/out/mslug \
    --wav hosttest/out/mslug/mslug.wav
```

- **`3600`:** the number of frames to emulate, 60 seconds of game time. On a PC this takes a few seconds.
- **`--start 1800`:** presses Start at frame 1800, after the introduction.
- **`--play 1900`:** from frame 1900, moves the joystick and presses the buttons in a fixed pattern.
- **`--dump 600 --out DIR`:** writes every 600th frame as a picture, `DIR/frame_00000.ppm` to `DIR/frame_03000.ppm` (320x224).
- **`--wav FILE`:** writes the sound as a stereo 16-bit WAV file at 44.1 kHz.

The program ends with a summary of the run, including the time per frame on the PC:

```
3600 frames: core 0.865 ms/frame, synthesis 0.197 ms/frame (0.264 us/sample)
```

## Playing in a window

```sh
./hosttest/ng_host_o2 $ROMS/mslug 0 --live
```

`--live` shows the game in a window at its real speed of 59.185 frames per second, with sound. With `0` frames it runs until the window is closed; with a number it stops after that many frames. All other options still apply, so a live run can also write a WAV file or checksums, and `--start` or `--keys` can press buttons for you. Playing in a window does not change the emulation: a live run gives the same checksums as the same inputs without a window.

| Keyboard | Neo-Geo |
|---|---|
| Arrow keys | Joystick |
| Z, X, C, V | Buttons A, B, C, D |
| Enter or 1 | Start |
| Backspace or 5 | Select |

| Key | Function |
|---|---|
| Space | Pause and resume |
| N | While paused: run one frame (held: keep running frame by frame) |
| Tab (held) | Run as fast as possible, without sound |
| F3 | The console's reset button |
| F12 | Save the picture on screen as `DIR/frame_NNNNN.ppm` (`--out DIR`) |
| Esc | Quit |

Game controllers work as on the board: the d-pad or the left stick is the joystick; the left, bottom, top and right face buttons are A, B, C and D; Start is Start and Back (or Select) is Select. The first controller connected is player 1, together with the keyboard; the second is player 2. Under WSL, a USB controller must first be attached to WSL with `usbipd`; the keyboard needs nothing.

The window is three times the picture's size; `--scale N` changes that, and the window can also be resized. The sound paces the game: if no sound output is available, or with `--no-sound`, a timer does.

## Viewing the output

Pictures to PNG:

```sh
python3 hosttest/ppm2png.py hosttest/out/mslug/frame_03000.ppm          # -> frame_03000.png
python3 hosttest/ppm2png.py --board hosttest/out/mslug/*.ppm            # scaled as the board shows them
```

Every frame as a video (MP4, H.264):

```sh
./hosttest/ng_host_o2 $ROMS/mslug 3600 --start 1800 --play 1900 --no-sound --video mslug.rgb
ffmpeg -f rawvideo -pix_fmt rgb24 -s 320x224 -r 59.185 -i mslug.rgb -c:v libx264 -pix_fmt yuv420p mslug.mp4
```

## Inputs

`--keys` and `--hold` take a mask of inputs in hexadecimal, from `neogeo/ng.h`:

| Input | Mask | Input | Mask |
|---|---|---|---|
| Up | `01` | A | `10` |
| Down | `02` | B | `20` |
| Left | `04` | C | `40` |
| Right | `08` | D | `80` |
| Start (player 1) | `10000` | Select (player 1) | `20000` |
| Start (player 2) | `40000` | Select (player 2) | `80000` |

Player 2's joystick and buttons are player 1's masks shifted left by 8 bits (for example, A is `1000`). Masks can be combined: `18` is Right and A.

```sh
# Start at frame 1800, A at frame 2000, Right held from frame 2100 to 2300
./hosttest/ng_host $ROMS/mslug 2400 --start 1800 --keys 2000:10 --hold 08 2100 2300 --dump 600
```

## Options

### Output

| Option | Effect |
|---|---|
| `--out DIR` | Folder for pictures and RAM dumps (default `hosttest/out`). Created when needed. |
| `--dump N` | Every Nth frame as `DIR/frame_NNNNN.ppm`. |
| `--wav FILE` | The sound as WAV. |
| `--video FILE` | Every frame as raw RGB24 (320x224), for `ffmpeg` as above. |
| `--no-sound` | No sound synthesis. The sound CPU and the sound chip's timers still run, so the game behaves the same. |
| `--live` | Plays the game in a window in real time, with sound and input (see above). Needs SDL2 at build time. |
| `--scale N` | With `--live`: the window's size as a multiple of the picture (default 3). |

### Inputs

| Option | Effect |
|---|---|
| `--start F` | Presses Start (player 1) at frame F, for 6 frames. |
| `--keys F:MASK` | Holds the inputs MASK from frame F, for 6 frames. Up to 64. |
| `--hold MASK F G` | Holds the inputs MASK from frame F to frame G. Up to 8. |
| `--play F` | From frame F, joystick and buttons in a fixed pattern. |
| `--right` | With `--play`: moves right three times out of four, so side-scrolling games advance. |
| `--continue N` | With `--play`: also presses Start every N frames, to continue after a game over. |
| `--poke A=V` | From the `--play` frame on, sets the RAM byte at 68000 address A to V before every frame (for example, to keep a credit counter from running out). Up to 8. |
| `--reset F` | Presses the reset button at frame F. |
| `--power-cycle F` | Turns the machine off and on before frame F: work RAM, video RAM and palette cleared, then a reset (the UniBIOS reads its settings at power on only). |

### Sound

| Option | Effect |
|---|---|
| `--synth fm\|ymfm` | The sound synthesis: `fm` is the board's (the default); `ymfm` is the reference, at the chip's own rate of 55,556 Hz. |
| `--rate R` | The output rate of the `fm` synthesis (default 44100). |
| `--mask M` | The parts of the sound chip that play, in hexadecimal: 1 FM, 2 SSG, 4 ADPCM-A, 8 ADPCM-B (default `f`). |
| `--board-audio` | The board's sound timing: exactly 735 samples per frame at 44.1 kHz. |
| `--ymlog F G` | Prints the sound chip's register writes in frames F to G. |

### Checks and measurements

| Option | Effect |
|---|---|
| `--hash FILE` | Per frame, a CRC32 of the main CPU's RAM, the video RAM, the palette, the sound CPU's RAM and the picture. |
| `--state-hash FILE` | Per frame, the checksum of the machine state that a board's statistics build prints every 60 frames. |
| `--stats` | Once per second (60 frames): polling loops skipped, interrupts, sound commands, sound chip writes, video writes during the picture, sprites per line. A summary at the end. |
| `--profile FILE` | The main CPU's instructions counted per 4 KB page of its program and per instruction handler. |
| `--pcs F` | Prints both CPUs' program counters at the end of frames F to F+59. |
| `--dumpram F` | Writes the main CPU's RAM and the video RAM at the end of frame F as `DIR/ram_F.bin` and `DIR/vram_F.bin`. |
| `--ramlog FILE N` | Appends the main CPU's RAM (64 KB) to FILE every N frames. |
| `--trace FILE` | Per frame, the sprite tiles drawn and the tiles foreseen at the start of the picture, for `pagesim`. |

### Running as the board does

The board divides the work differently from a plain run on the PC. The following options reproduce that division. Each of them must give exactly the same pictures and sound as a plain run, which is how the board's arrangement is checked on the PC.

| Option | Effect |
|---|---|
| `--paced` | Draws in step with the display; counts rows drawn out of order (must be 0). |
| `--async-draw` | Hands rows over as to the board's second core, and draws them only when the main CPU has to wait for them. Prints the number of waits. |
| `--tick N` | With `--async-draw`: draws 0 to N-1 rows as they are handed over, at random, as the other core would. |
| `--fetch` | Fetches the sprites' rows ahead, as the board does. |
| `--c-split N` | Keeps the graphics from byte N in a second buffer, as when they are split between flash and PSRAM. |
| `--z80-hot N` | Keeps N of the sound CPU's program pages as the board's fast pages (0 for none). |

The following options reproduce a board's limits, and do change the output:

| Option | Effect |
|---|---|
| `--vstream CACHE_KB,KB_A_FRAME` | Plays the ADPCM samples through a cache of CACHE_KB, reading KB_A_FRAME into it per frame, with the sound made one frame after the machine, as the board does when the samples do not fit. The machine runs the same; the sound file differs. |
| `--va-limit N` | Keeps only the first N bytes of the ADPCM-A samples; the rest plays as silence. |
| `--draw-every N` | Draws only every Nth frame, as a board that is running late. |
| `--cpager CACHE_KB,PAGE_KB[,STATIC_KB]` | Reads the sprites' graphics through the board's pager (`neogeo/ng_cpager.c`): the first STATIC_KB stay in memory, the rest is read in pages of PAGE_KB into a cache of CACHE_KB, from a model of the SD card. See [The graphics pager](#the-graphics-pager). The machine runs the same; pictures differ in the frames with pop-in. |
| `--card spi\|sdio12\|sdio20` | With `--cpager`: the card's model, as `pagesim`'s (default `spi`). |
| `--slack MS` | With `--cpager`: the time per frame a hold may take without showing a picture twice (default 6). |
| `--popins FILE` | With `--cpager`: one line per frame with pop-in: the frame, the rows left out, and the video RAM writes made while the picture was drawn. |

### Optimized copy

| Option | Effect |
|---|---|
| `--make-ngo FILE` | Writes the game's optimized copy to FILE and stops. |
| `--mame-set NAME` | A MAME set's name, when the zip's or folder's name is not the set's. |
| `--mame-parent PATH` | One more zip or folder to look for a MAME set's files in (up to two). |
| `--bios FILE` | The BIOS: `uni-bios.rom`, or a zip that contains it. |
| `--memcard FILE` | Puts an AES memory card (2 KB) in the slot: FILE if it exists, else a new, formatted card. The card is saved to FILE at the end if it is new or the game changed it. Holding A+B+C+D during the boot opens the UniBIOS memory card manager. |
| `--mvs NAME` | Runs the game on the MVS, the arcade board, instead of the AES. NAME is the BIOS in `neogeo.zip` (MAME's set: `sp-s2.sp1` Europe, `sp-u2.sp1` USA, `vs-bios.rom` Japan, and others), or `uni` for the UniBIOS on the MVS. `sfix.sfix` and `sm1.sm1` come from the same zip. The emulated board is MAME's for the game sets: an MV-1 with one slot and a memory card. Coins are inputs `100000` (player 1) and `200000` (player 2) for `--keys`; in `--live` the Select key (5) inserts a coin, F2 is the test button and 9 the service coin. |
| `--neogeo-zip FILE` | With `--mvs`: the zip with the MVS BIOS (default `neogeo.zip` in the game folder's parent). |
| `--backup FILE` | With `--mvs`: the backup RAM (64 KB, the same bytes as MAME's `saveram` file). FILE if it exists, else a cleared one; saved to FILE at the end if it is new or the game changed it. The summary line also checks the 512-byte sectors the core marks as changed (the board writes only those): once a second, every sector that changed must have been marked. |
| `--backup-poke F:OFS=V` | With `--mvs`: byte OFS of the backup RAM (as its file holds it) set to V before frame F; up to 8. The board sets the UniBIOS's region this way (byte 2; byte 3 is 0x80 in arcade mode). |
| `--dips HEX` | With `--mvs`: the DIP switches that are on, bit n for switch n+1 (1 the BIOS's setting mode, 7 free play, 8 freeze). Default 0, all off. |
| `--rtc T` | With `--mvs`: the time the calendar starts from, as `YYYYMMDDhhmmss`, or `now`. The default, 2026-01-01 12:00:00, keeps the frames the same on every run. |

## Comparing two builds

A change to the core that is not meant to change the game is checked by running the same frames before and after and comparing the checksum files. They must be identical, as must the WAV files.

```sh
./hosttest/ng_host_o2 $ROMS/mslug 6000 --start 1800 --play 1900 --hash before.h --wav before.wav
# ... change and rebuild ...
./hosttest/ng_host_o2 $ROMS/mslug 6000 --start 1800 --play 1900 --hash after.h --wav after.wav
cmp before.h after.h && cmp before.wav after.wav && echo identical
```

Each line of a checksum file holds the frame number and its CRC, so the first line that differs shows the first frame that changed.

To compare the board's synthesis with the reference, `wavcompare.py` reports how well two WAV files of the same run match in level, pitch and spectrum:

```sh
./hosttest/ng_host_o2 $ROMS/mslug 1200 --wav fm.wav
./hosttest/ng_host_o2 $ROMS/mslug 1200 --synth ymfm --wav ymfm.wav
python3 hosttest/wavcompare.py fm.wav ymfm.wav
```

## The optimized copy

The board starts each game from an optimized copy, `<set>.NGO`, which it writes into the game's folder the first time the game is started. The same file can be made on the PC:

```sh
./hosttest/ng_host $ROMS/mslug 0 --make-ngo mslug.NGO
#   mslug.NGO: mslug, 26884 KB, data CRC 13005600, 0.11 s

./hosttest/ng_host mslug.NGO 3600 --bios $ROMS/uni-bios-40.zip --start 1800 --play 1900
#   mslug.NGO: mslug, data CRC 13005600 (as written)
```

From MAME's zip the copy holds the same data; only the source files' dates in its header differ:

```sh
./hosttest/ng_host $ROMS/mslug.zip 0 --make-ngo mslug.NGO
#   mslug.NGO: mslug, 26884 KB, data CRC 13005600, 0.35 s
```

The data CRC printed by both is the one the board logs when it makes the copy, so the board's file and the PC's can be compared. `--make-ngo` uses the converter of ngoTool (`tools/ngotool/ngt_convert.c`), which finds a game's files by the board's rules; the set's name in the copy's header is MAME's, also for a Darksoft folder that carries a short form of it. A game started from its copy gives the same pictures and sound as from its Darksoft folder. The file format is described in `ngo.h`.

## The paging simulator

`pagesim` estimates, from a trace, how often a game would have to pause while missing graphics are read from the SD card.

```sh
# 15 minutes of scripted play, with a tile trace
./hosttest/ng_host_o2 $ROMS/kof98 54000 --no-sound --start 1800 --play 1900 --continue 600 --trace kof98_play.ngt

./hosttest/pagesim kof98_play.ngt --page 2 --card sdio12
```

It prints the share of time held, the number and length of the holds, and how many are long enough to show a picture twice (stalls).

| Option | Effect |
|---|---|
| `--page KB` | Page size on the card (default 4). |
| `--cache KB` | PSRAM cache for the pages (default 6656). |
| `--flash KB` | Graphics kept in flash for the whole game (default 12288; 0 for none). |
| `--card spi\|sdio12\|sdio20` | The card's model: SPI at 2 MB/s with 0.5 ms per read command (the default), or 4-bit SDIO at 12 or 20 MB/s. |
| `--fill MBps` | The rate pages are copied into PSRAM (default 16). |
| `--slack MS` | The time per frame a hold may take without delaying the picture (default 6). |
| `--layout orig\|hotpages\|hot\|dedup\|deduphot` | The order of the tiles on the card. `--train FILE` gives the trace the reordered layouts are learned from; `--crom FILE` gives the graphics file the deduplicated layouts are made from. |
| `--no-margin` | No reading ahead of the sprites about to come into view. |
| `--csv` | One CSV line instead of the report. |
| `--sweep` | Runs the full grid of page sizes, caches, cards and layouts, one CSV line each. |

## The graphics pager

`--cpager` runs the pager the board will use for games whose graphics do not fit in memory. The card is a model with `pagesim`'s timing, so the two can be compared on the same run.

```sh
# KOF '98, 15 minutes of scripted play: 8.8 MB of the graphics in memory, the rest in 2 KB pages
# through a 6.5 MB cache, over SPI
./hosttest/ng_host_o2 $ROMS/kof98 55800 --no-sound --start 1800 --play 1900 --continue 600 \
    --cpager 6656,2,9020 --card spi
#   cpager (from frame 600, 15.3 minutes): held 0.29% of the time, 1092 holds (...), longest 9 ms
#   cpager: stalls (holds over 6.0 ms) 13, 0.78 a minute with fewer than 8 pages, 13 frames shown twice (0.024%)
```

How it works:

- At the first line of each picture, the pager looks at the sprites in video RAM and lists the pages the picture will show. It also lists the pages of sprites up to 32 lines and 32 pixels outside the picture, to be read ahead.
- If a page the picture shows is missing, the machine holds until it has been read. On the board, the last picture stays on the screen meanwhile.
- In the rest of each frame, 60% of the frame's time is given to the card for pages read ahead.
- A page that is missing when its row is drawn is left out (pop-in) and read for the next frame. This happens only when the game changes sprites while the picture is drawn.

The summary counts from frame 600 on, so the game's start is reported apart:

- **held:** the share of the time the machine was held.
- **holds:** the number of holds, split into holds of fewer than 8 pages and of more (roughly, scene changes).
- **stalls:** holds longer than `--slack`, each of which shows a picture twice or more.
- **pop-in:** frames a minute with rows left out.
- **card:** the data read, in MB a minute.

Paging must never change the machine. A paged run's `--state-hash` file equals a plain run's, and its pictures differ only in the frames `--popins` lists:

```sh
./hosttest/ng_host_o2 $ROMS/mslug 6000 --no-sound --start 1800 --play 1900 --state-hash a.s --hash a.h
./hosttest/ng_host_o2 $ROMS/mslug 6000 --no-sound --start 1800 --play 1900 --state-hash b.s --hash b.h \
    --cpager 512,2 --popins b.pop
cmp a.s b.s && echo "machine identical"
```

With `NG_DRYCHECK=1` in the environment, a paged run also checks each frame's page list, made sprite by sprite, against a walk over every line of the picture, and prints the tiles the list missed (must be 0).

## Helper scripts

| Script | Use |
|---|---|
| `ppm2png.py [--x2 \| --board] FILE.ppm...` | Converts pictures to PNG; `--x2` doubles them, `--board` scales them as the board's display output does. |
| `wavcompare.py A.wav B.wav [window_ms]` | Compares two WAV files of the same run (stereo is mixed to mono; differing rates are resampled). |
| `pcprof.py LOG ELF` | Maps the program-counter samples that a board build with `NG_PC_PROFILE` prints on its serial port to function names, most frequent first. |

## The list of games

`listsim` runs the board's list of games on a folder that holds `metadata/`, the unpacked `NeoGeoMetadata.zip` renamed to lower case, and writes the screen to PPM files. The last argument is the keys to press; they are listed at the top of `hosttest/listsim.cpp`.

```sh
# three games: the list, its filter, and the info screen of the second game
./hosttest/listsim card out 'mslug|kof98|garou' '-=list;b-=filter;b-d-t-=info;'
# every cartridge game of the table, without the pictures
LIST_NAMES=1 ./hosttest/listsim card out all '-=names;D=scrolling;'
```
