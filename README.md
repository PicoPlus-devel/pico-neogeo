# pico-neogeo

**pico-neogeo** is an emulator of the SNK Neo-Geo, as the AES home console, the MVS arcade system or the Neo Geo CD, for RP2350 boards with PSRAM, with video and audio over HDMI. LCD screens are supported as well, starting with the 2.8" display of the [Adafruit Fruit Jam Touch Deck](#fruit-jam-touch-deck). See [Supported hardware](#supported-hardware).

**Neo Geo CD games start much faster than large cartridge games:** within a few seconds, against up to about a minute and a half. A cartridge game can use any of its graphics at any moment. In the larger games these do not fit in the board's 8 MB of PSRAM, so they are first copied into flash memory, which is slow to write; the copy stays there until another large game replaces it. A game on disc was made for a console with about 7 MB of memory, into which it loads one part at a time. That memory fits in PSRAM, so the game starts directly from the SD card, without being copied into flash. While it runs, a disc loads at the speed of the console's own CD drive, so its loading screens take as long as on the console. See [Neo Geo CD](#neo-geo-cd).

pico-neogeo emulates the 68000 main CPU, the Z80 sound CPU with the NEO-ZMC bank switching, the YM2610 sound chip (FM, SSG, ADPCM-A and ADPCM-B), and the LSPC video chip with its sprites, shrinking, sprite chains, the 96-sprites-per-line limit and the fix layer, and the protection chips some cartridges use while the game runs (see Protection chips below). The emulation is based on the neogeo driver of [MAME](https://www.mamedev.org/), the 68000 core [Musashi](https://github.com/kstenerud/Musashi), and MAME's Z80 and YM2610 emulations. For the Neo Geo CD it also emulates the CD-ROM drive, its decoder, the DMA and the disc's audio tracks, after [Geolith](https://github.com/libretro/geolith-libretro); see [Neo Geo CD](#neo-geo-cd).

The PC converter [ngoTool](#pc-converter-ngotool), for Windows, Linux and macOS, prepares the SD card on a computer: it makes the optimized copies of the games, installs the carousel pictures, and downloads the BIOS files the card lacks.

The emulator can also be started from [pico-bootLoader](https://github.com/PicoPlus-devel/pico-bootLoader), which keeps several emulators, arcade games and ports on one SD card and starts the one chosen from an on-screen menu; pico-neogeo appears there in the Arcade category. The SD card archive on its [Releases](https://github.com/PicoPlus-devel/pico-bootLoader/releases) page contains this emulator, and its *updateAll* program installs the BIOS files, the carousel pictures and the game info. Cartridge games and Neo Geo CD discs go in the same folders as with the standalone version.

## Quick start

1. **Flash the emulator.** Download the `.uf2` for your board from the [Releases](https://github.com/PicoPlus-devel/pico-neogeo/releases) page; the possible configurations are listed under [Supported hardware](#supported-hardware), with the file name for each board and a link to the wiring instructions. Hold BOOTSEL, connect the board over USB, and copy the `.uf2` onto the `RP2350` drive that appears.
2. **Prepare the SD card.** Format a microSD card as FAT32, insert it into the computer, and use [ngoTool](#pc-converter-ngotool), from the same Releases page, to put the games on it. It creates the folders and offers to download the BIOS files the card lacks: cartridge games need the UniBIOS, and Neo Geo CD discs a CD BIOS.
   - **Windows:** download and start [`ngoTool.exe`](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/ngoTool.exe) and select the card. Choose the folder with your games in the *Cartridges* tab and click *Convert*; for Neo Geo CD discs, use the *Neo Geo CD discs* tab and *Copy*. Then click *Install carousel pictures...* for the pictures and game info shown in the game list.
   - **Linux and macOS:** download [`ngotool.pyz`](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/ngotool.pyz), which needs Python 3.8 or later, and run these commands, with the folders of your own games, discs and card:

     ```sh
     python3 ngotool.pyz convert ~/neogeo --card /media/sdcard --get-bios    # cartridge games
     python3 ngotool.pyz discs ~/neogeocd --card /media/sdcard --get-bios    # Neo Geo CD discs
     python3 ngotool.pyz pictures /media/sdcard                              # pictures and game info
     ```

   The card can also be prepared by hand: see [Game data](#game-data), [Neo Geo CD](#neo-geo-cd) and [Game list](#game-list). Games and BIOS files are not part of this project, and holding the rights to them is the user's responsibility.
3. **Play.** Insert the card, connect a controller and power on the board. In the game list, UP and DOWN choose a game, and A starts it. Start shows information about the game, Select opens the settings menu, and B opens the filter of the list. A large cartridge game takes up to about a minute and a half to start when its graphics must first be copied into flash memory; Neo Geo CD games start within a few seconds. During a game, Select+Start opens the settings menu; see [Controls](#controls).

## Screenshots

The pictures were captured on a PC with the [host test programs](hosttest/README.md), which run the same emulation and draw the same game list as the firmware.

**The game list:** the carousel with title screens and with box art, its filter, and the info screen of a game (see [Game list](#game-list)).

<table>
  <tr>
    <td><img width="320" alt="The game list: the title screen of Metal Slug with its title, year, maker, genres and rating, between two other games in grey" src="docs/screenshots/carousel-list.png" /></td>
    <td><img width="320" alt="The game list with box art: the box of Metal Slug, between the boxes of two other games in grey" src="docs/screenshots/carousel-boxart.png" /></td>
  </tr>
  <tr>
    <td><img width="320" alt="The filter of the game list: Show, Genre, Sort and Picture, with Picture set to In-game" src="docs/screenshots/carousel-options.png" /></td>
    <td><img width="320" alt="The info screen of Metal Slug: a picture of the game being played, the year, maker, genres and rating, and the description" src="docs/screenshots/carousel-info.png" /></td>
  </tr>
  <tr>
    <td><img width="320" alt="The splash screen: the title and the credits, beside a drawing of an arcade cabinet" src="docs/screenshots/splash.png" /></td>
    <td></td>
  </tr>
</table>

**Cartridge games:** Metal Slug, Metal Slug X, Blazing Star and The King of Fighters '98.

<table>
  <tr>
    <td><img width="320" alt="Metal Slug: the first mission, the soldier on a wooden bridge in front of overgrown ruins" src="docs/screenshots/mslug.png" /></td>
    <td><img width="320" alt="Metal Slug X: the first mission, a truck under fire in a desert town at night" src="docs/screenshots/mslugx.png" /></td>
  </tr>
  <tr>
    <td><img width="320" alt="Blazing Star: the player's ship and pink enemy craft in front of a dark forest" src="docs/screenshots/blazstar.png" /></td>
    <td><img width="320" alt="The King of Fighters '98: Andy in mid-air in front of his team mates in a market street, Kyo on the right" src="docs/screenshots/kof98.png" /></td>
  </tr>
</table>

**Neo Geo CD games:** Windjammers, Top Hunter, Galaxy Fight and Pulstar.

<table>
  <tr>
    <td><img width="320" alt="Windjammers: two players on the beach court, one of them hit by a burst of blue light" src="docs/screenshots/cd-windjammers.png" /></td>
    <td><img width="320" alt="Top Hunter: a hunter in a mine with wooden beams, in front of a loaded cart" src="docs/screenshots/cd-tophunter.png" /></td>
  </tr>
  <tr>
    <td><img width="320" alt="Galaxy Fight: Rolf jumps at Roomi in a forest" src="docs/screenshots/cd-galaxyfight.png" /></td>
    <td><img width="320" alt="Pulstar: a burning space station above a blue planet, with enemy craft in front" src="docs/screenshots/cd-pulstar.png" /></td>
  </tr>
</table>

## Status

- Boards: those listed under [Supported hardware](#supported-hardware), with the RP2350 at 384 MHz, or at 504 MHz with the Overclock setting (see below).
- Speed: not every game has been tested. Lighter games, such as Andro Dunos, Art of Fighting and Metal Slug, run at or near full speed at 384 MHz. Heavier games, such as Metal Slug 2 and The King of Fighters '98, drop frames in busy scenes; at 504 MHz (Overclock) they drop fewer.
- A game runs when its program and graphics fit in the flash memory left by the firmware and in the 8 MB of PSRAM. The first start of a game copies its graphics into flash, which takes up to about a minute and a half; the board then restarts. ADPCM sample data that does not fit is read from the SD card while the game plays.
- Games with larger graphics, such as Metal Slug 2, Blazing Star and The King of Fighters '98, keep part of their graphics in flash and read the rest from the SD card in 2 KB pages, as the pictures need them, into a cache in PSRAM. When a picture needs a page that has not been read yet, the game waits until it has; the previous picture stays on the screen meanwhile. This needs the card to be connected over SPI, as on the Fruit Jam. It has been tested on the board with Metal Slug, Metal Slug 2 and The King of Fighters '98.
- Known issue: on the title screen of Super Sidekicks, dark or torn lines appear now and then at 384 MHz. The screen shows many sprites on each line and changes the video memory while the picture is drawn, and the drawing does not always finish a line in time. At 504 MHz (Overclock) the lines do not appear.
- Neo Geo CD discs load at the speed of the console's drive and play at full speed, except The King of Fighters '98, which draws about 95% of the frames in its fights. They have been tested on the Fruit Jam, also with the Touch Deck, on the Pimoroni Pico Plus 2 (configuration 2) and on the Murmulator M2. See [Neo Geo CD](#neo-geo-cd).
- Not supported yet: Jockey Grand Prix, whose cartridge has 8 KB of battery-backed RAM that is not emulated (the screen stays black), and V-Liner, whose MAME set has no sound ROMs.

## Supported hardware

An RP2350 board with 8 MB of PSRAM is required, and video must run over HSTX or go to the display of the [Fruit Jam Touch Deck](#fruit-jam-touch-deck). The games' data is kept in flash memory: the larger games need 16 MB of flash and do not start on a board with less ("It is too large for this board yet."). The seven hardware configurations below are built; the build stops with an error for RP2040 boards and for the configurations that use the bit-banged PicoDVI driver.

| HW_CONFIG | Hardware | Binary |
| --- | --- | --- |
| 2 | [Pimoroni Pico Plus 2](https://shop.pimoroni.com/products/pimoroni-pico-plus-2?variant=42092668289107) with the [Adafruit DVI Breakout](https://www.adafruit.com/product/4984) and a microSD breakout, on a breadboard or on the [PicoNES PCB](https://github.com/PicoPlus-devel/pico_shared/blob/main/PCB/README.md). A Raspberry Pi Pico 2 has no PSRAM and cannot run the games. | `picoNeoGeo_AdafruitDVISD_pico2_arm.uf2` |
| 8 | [Adafruit Fruit Jam](https://www.adafruit.com/product/6200) | `picoNeoGeo_AdafruitFruitJam_arm_piousb.uf2` |
| 13 | [Murmulator M2](https://murmulator.ru) | `picoNeoGeo_MurmulatorM2_arm.uf2` |
| 15 | [Olimex RP2040-PICO-PC](https://www.olimex.com/Products/MicroPython/PICO/RP2040-PICO-PC/) with a Pimoroni Pico Plus 2 | `picoNeoGeo_OlimexPicoPC_arm.uf2` |
| 17 | [Pico Computer 3](https://github.com/UKTailwind/Pico-Computer-3) | `picoNeoGeo_PicoComputer3_arm.uf2` |
| 18 | [PCB for the Waveshare RP2350-PiZero](https://github.com/PicoPlus-devel/pico-infonesPlus#pcb-with-waveshare-rp2350-pizero), designed by Liu Szuping, with an 8 MB PSRAM chip soldered onto the RP2350-PiZero | `picoNeoGeo_WaveShareRP2350PiZeroLiuPCB_arm_piousb.uf2` |
| 19 | [Adafruit Fruit Jam](https://www.adafruit.com/product/6200) with the [Fruit Jam Touch Deck 2.8"](https://www.adafruit.com/product/6562) | `picoNeoGeo_AdafruitFruitJamTouchDeck_arm_piousb.uf2` |

Notes per configuration:

- **Flash memory**: the Fruit Jam, the Pimoroni Pico Plus 2 and the Waveshare RP2350-PiZero (configurations 2, 8, 15, 18 and 19) have 16 MB of flash. The Murmulator M2 and the Pico Computer 3 can be fitted with 16 MB of flash; with a smaller chip only the smaller games run.
- **HW_CONFIG 8**: no additional hardware is required apart from one or two USB game controllers.
- **HW_CONFIG 15**: a board with 8 MB of PSRAM is required, with its chip select on GPIO 8 or GPIO 47. A NES or SNES controller can be connected to the UEXT connector: clock on GPIO 5, latch on GPIO 9 and data on GPIO 20.
- **HW_CONFIG 17**: the Pico Computer 3 has 8 MB of PSRAM on the board. Up to two NES or SNES controllers and a Wii Classic controller connect to its I/O header H4; see [Pico Computer 3](https://github.com/PicoPlus-devel/pico-infonesPlus#pico-computer-3) in the pico-infonesPlus readme.
- **HW_CONFIG 18**: a PCB for the [Waveshare RP2350-PiZero](https://www.waveshare.com/rp2350-pizero.htm), designed by Liu Szuping; the PCB design is not yet available. The RP2350-PiZero comes without PSRAM, so an 8 MB PSRAM chip must be soldered onto it. If its flash chip is not a Winbond chip, apply the [flash_config fix](https://github.com/PicoPlus-devel/pico-infonesPlus#psram-with-a-non-winbond-flash-chip) before flashing the emulator. Video goes through the HDMI port of the PCB, not the mini HDMI port of the RP2350-PiZero. A USB controller connects to the PIO-USB port of the RP2350-PiZero, and up to two NES or SNES controllers to the controller ports of the PCB. With an ESP32 module running [BlueRetro](https://github.com/darthcloud/blueretro) in the socket of the PCB, Bluetooth controllers are used instead of the controller ports; remove the module to use the ports. During play, some TVs and monitors lose the picture for a few seconds at a time, while others show it without interruption. This is a limitation of the RP2350-PiZero at 384 MHz, the clock this emulator requires. See [PCB with Waveshare RP2350-PiZero](https://github.com/PicoPlus-devel/pico-infonesPlus#pcb-with-waveshare-rp2350-pizero) in the pico-infonesPlus readme.
- **HW_CONFIG 19**: the Adafruit Fruit Jam with the [Fruit Jam Touch Deck 2.8"](https://www.adafruit.com/product/6562) display in place of a monitor; see [Fruit Jam Touch Deck](#fruit-jam-touch-deck).
- **Audio** is sent over HDMI by default. Configurations 8, 13, 17 and 18 also have an I2S audio output, selected with *External Audio* in the settings menu; on the Fruit Jam, plugging in headphones selects it automatically. Configuration 2 has HDMI audio only. Configuration 15 plays the sound through HDMI and the board's audio jack at the same time. Configuration 19 has no HDMI output and always plays the sound through the speaker or the headphone jack of the Fruit Jam. On configurations 8, 15 and 19, *Volume* in the settings menu sets the level of the speaker or audio jack; a short tune plays while it is selected.

For wiring and assembly instructions, see the setup sections of the [pico-infonesPlus README](https://github.com/PicoPlus-devel/pico-infonesPlus#setup). Flashing works the same for every board: hold BOOTSEL while connecting the board over USB, then copy the `.uf2` file onto the USB drive that appears.

## Fruit Jam Touch Deck

<img src="docs/images/TouchDeck.jpg" width="400" alt="The Fruit Jam Touch Deck 2.8-inch display (Rev A) on a Fruit Jam">

The [Adafruit Fruit Jam Touch Deck 2.8"](https://www.adafruit.com/product/6562) is a 320 x 240 display that plugs onto the Fruit Jam and is used instead of a monitor. There is no HDMI output. Flash `picoNeoGeo_AdafruitFruitJamTouchDeck_arm_piousb.uf2` instead of the Fruit Jam binary.

- The games' 320 x 224 picture is shown pixel for pixel, with black lines above and below.
- The settings menu does not offer the screen mode, the scanline type or *External Audio*: the display has no scanlines, and the sound always comes from the speaker or the headphone jack of the Fruit Jam.
- The touch screen and the buttons of the Touch Deck are not used.
- The USB-C port of the Fruit Jam appears on a computer as a serial port that carries the emulator's log messages.

## Overclock

The Overclock entry of the settings menu raises the clock from 384 MHz to 504 MHz, with which the heavier games drop fewer frames in busy scenes. The board restarts to apply it.

At 504 MHz the core voltage is set to 1.70 V, far above the RP2350's rating. This can shorten the life of the chip or damage it; use it at your own risk. At lower voltages the emulator crashed in busy scenes. The menu shows a warning before the setting is applied.

## Controls

- A controller with four face buttons (a USB controller, a SNES controller or the Wii Classic Controller) has the Neo Geo controller's layout: A is the left button, B the bottom one, C the top one and D the right one.
- On a NES controller, B is the Neo Geo's A and A is its B.
- Start is Start. Select is the console's select button; in arcade mode it inserts a coin. Select+Start opens the settings menu; in the game list, Select alone does (see [Game list](#game-list)).

## Game data

No ROM or BIOS data is included in this repository or its releases.

- BIOS files go in `/bios/` on the SD card, the folder the other emulators of this family use for theirs. They are also accepted in `/roms/neogeo/`, which is searched when `/bios/` does not have them.
  - `uni-bios.rom`, or the archive that contains it, such as `uni-bios-40.zip` (in `/bios/` its name must contain "uni" and "bios").
  - For arcade mode on the MVS hardware only (see below): `sfix.sfix` and `sm1.sm1` (128 KB each), as loose files or in MAME's `neogeo.zip`. Each is taken from the first place that has it: a loose file in `/bios/`, `neogeo.zip` in `/bios/`, a loose file in `/roms/neogeo/`, `neogeo.zip` in `/roms/neogeo/`. The other files of `neogeo.zip` are not used.
  - The PC converter [ngoTool](#pc-converter-ngotool) checks the card for these files and offers to download the missing ones into `/bios/`.
- Games, in any of these formats in `/roms/neogeo/`:
  - Darksoft format: one folder per game, named after the MAME set (for example `/roms/neogeo/mslug/`), holding `prom`, `crom0`, `srom`, `m1rom`, `vroma0`, optionally `vromb0`, and `fpga`. Darksoft's shortened folder names (such as `brningfh` for `burningfh`) are recognised.
    - **Both sample ROMs in `vroma0`:** in Darksoft's pack, 14 early games (among them NAM-1975, Magician Lord, Ninja Combat, Riding Hero and Blues Journey) and their clones keep both sample ROMs in `vroma0`, the second (ADPCM-B) from a fixed offset on. The offsets are built in, taken from MiSTer's `romsets.xml`.
    - **Blues Journey:** its offset is 1 MB instead of MiSTer's 2 MB, so that its ADPCM-B samples play from the addresses the game uses, as in MAME.
  - MiSTer format: a Darksoft folder, as above, that may also hold a `romset.xml`, as homebrew releases for MiSTer do (for example the MiSTer release of Xeno Crisis).
    - **`romset.xml`:** gives the offset of the ADPCM-B samples in `vroma0`, and, for a game MAME's list lacks, its title, publisher and year.
    - **MiSTer's full list:** a `romsets.xml` placed in `/roms/neogeo/` is used in the same way, for folders that are not in the built-in list and have no `romset.xml` of their own.
  - NeoSD format: one `.neo` file per game, with the MAME set name in parentheses at the end of the file name, as NeoSD names them (for example `/roms/neogeo/Metal Slug (mslug).neo`). Neo Geo CD `.neo` files are not supported.
    - **Files named by title only,** such as those of the Geolith pack (each in a zip, for example `Aero Fighters 2 ~ Sonic Wings 2.zip`), are named this way on a PC by `tools/neoname.py <folder> <new folder>`. It unpacks the zips, finds each game's MAME set by its title (from MAME's titles in `tools/neo_titles.txt`, and a table of the pack's other titles), and writes the files under the new name, at most 79 characters long, the longest the board takes. Files whose set it cannot tell are listed and left out, among them the pack's JAMMA PCB versions of SNK vs. Capcom and its file named "Shougi No Tatsujin", which holds the JAMMA PCB version of Metal Slug 5.
    - **The King of Fighters '98 and Metal Slug X:** a `.neo` file holds their program as MAME has it, without the patches for their protection checks that Darksoft's files have. The board applies these patches while it makes the game's optimized copy, as it does for MAME's sets; without them Metal Slug X stops at its warning screen.
  - MAME format: the set's zip, named after the set (for example `/roms/neogeo/mslug.zip`), or its files unpacked into a folder named after the set (`/roms/neogeo/mslug/`).
    - **Supported sets:** non-merged, split and merged. A split clone's zip needs its parent's zip, or its parent's unpacked folder, in the same folder. The clones in a merged zip are listed as games of their own.
    - **How the files are found:** in a zip by their CRC, so older MAME file names work too. In a folder by their name.
    - **Checks:** each file's CRC is checked while the copy is made. A missing or damaged file is named on the screen.
    - **Sets MAME's list lacks,** such as new homebrew releases, are read from the `neogeo.xml` file their zip carries, or else from their files' usual names (`.p1`, `.s1`, `.m1`, `.v1`, `.c1` and so on). Without a `neogeo.xml` the zip's name is taken as the set's name, which then must consist of letters, digits and underscores, at most 15 (for example `neopong.zip`); the list shows that name as the title. Files in a subfolder of such a zip belong to another version of the game and are not used.
    - **The BIOS:** `neogeo.zip` and zips with "bios" in their name are not games.
    - **Not supported yet:** sets that MAME stores encrypted, such as the later KOF and Metal Slug games. Use their Darksoft or NeoSD version.
  - When a game is present in more than one format, the first of these is used: Darksoft or MiSTer folder, unpacked MAME folder, `.neo` file, MAME zip.
- The first time a game is started, the board writes an optimized copy of it, `<set>.NGO`, and starts the game from that copy from then on. For a folder the copy goes into the folder (for example `/roms/neogeo/mslug/mslug.NGO`), for a `.neo` file or a zip beside it (`/roms/neogeo/mslug.NGO`). Over the Fruit Jam's SD card interface this takes about 0.75 MB a second from Darksoft's files, and about 20% longer from MAME's: Metal Slug from its MAME zip about 42 seconds, The King of Fighters '98 about 2 minutes 20 seconds. This needs as much free space on the card as the game takes, and is done again when the game's files change. A folder that holds only the `.NGO` file is also accepted. The same file can be made on a Linux host with `./hosttest/ng_host /path/to/roms/neogeo/mslug 0 --make-ngo mslug.NGO`. [ngoTool](#pc-converter-ngotool) makes these copies on a PC, for all games at once.

## Neo Geo CD

Neo Geo CD discs are listed together with the cartridge games, with "Neo Geo CD" below their title.

- **Discs** go in `/roms/neogeocd/` on the SD card, each as a `.cue` sheet with the files it names. The sheet is either in `/roms/neogeocd/` itself or in a folder of its own there, for example `/roms/neogeocd/Metal Slug (Japan) (En,Ja)/Metal Slug (Japan) (En,Ja).cue`; in a folder the first `.cue` sheet is used. [ngoTool](#pc-converter-ngotool) can copy them there, also from Redump's zips.
  - The data track may have 2048-byte or 2352-byte sectors (`MODE1/2048`, `MODE1/2352` or `MODE2/2352`). The audio tracks may be `.bin` or `.wav` files. Redump's sets, with one file per track, are of this kind.
  - Compressed formats, such as CHD, are not supported.
- **BIOS:** a Neo Geo CD BIOS in `/bios/`, or in `/roms/neogeocd/`. Any of these is accepted:
  - the UniBIOS CD, `uni-bioscd.rom`, or its zip `uni-bioscd-33.zip`;
  - the BIOS of the CDZ, `neocd.bin`, or MAME's `neocdz.zip`;
  - the BIOS of the top loader, `top-sp1.bin`, or of the front loader, `front-sp1.bin`, or MAME's `neocd.zip`, which holds both.

  The *CD BIOS* entry of the settings menu chooses which kind is used. With *Auto*, the default, the first one found in the order above is used. updateAll and [ngoTool](#pc-converter-ngotool) download the UniBIOS CD. BIOS files are copyright of their manufacturers; holding the rights to them is the user's responsibility.
- **First start:** the first time a disc is started, the board copies the CD BIOS into flash and restarts. A cartridge game's copy into flash can use that part of the flash again; the BIOS is then copied again at the next start of a disc.
- **Loading:** the board reads the disc from the SD card at the speed of the console's single-speed drive, so a game takes as long to load as on the console. A disc starts in two to four seconds.
- **Saves:** each disc has its own backup RAM, `/SAVES/NEOCD/<name of its .cue sheet>.SRM` (8 KB). It is the format of the `.srm` files of RetroArch's Geolith core, so saves can be copied between the two. It is saved about a second after the game last wrote to it, when the settings menu is opened, and when another game is started. Some games create their save only when they first start a game, or after asking whether they may.
- **Region:** the Region entry of the settings menu applies to the discs as well. The UniBIOS CD keeps its region in the disc's backup RAM, where the board writes it when the disc starts; a region chosen in the UniBIOS CD's own menu becomes that of the settings menu. Changing Region or CD BIOS while a disc runs starts the disc again.
- **Speed:** the discs tested play at full speed, except The King of Fighters '98, which draws about 95% of the frames in its fights, against 99.5% for the cartridge version. The disc's music is read from the SD card while the game plays, and in the fights' busiest frames this leaves too little time.
- **Tested** on the Fruit Jam with Metal Slug, The King of Fighters '98, Art of Fighting, Andro Dunos, Pulstar, Galaxy Fight, League Bowling and Puzzle Bobble, Andro Dunos also started from pico-bootLoader; on the Fruit Jam with the Touch Deck with Metal Slug and The King of Fighters '98; on the Pimoroni Pico Plus 2 (configuration 2); on the Murmulator M2 with Metal Slug, standalone and from pico-bootLoader; and on a PC with these and Crossed Swords II, Double Dragon, Fighter's History Dynamite, Windjammers, Last Resort, Samurai Spirits RPG, Super Sidekicks and Top Hunter.

## PC converter (ngoTool)

ngoTool makes the optimized copies of the games on a PC, so that the board does not have to make them when a game is first started, and copies Neo Geo CD discs to the SD card. Each release has two versions:

- [`ngoTool.exe`](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/ngoTool.exe), for 64-bit Windows. Started without arguments it opens a window; with a command it runs in a command window. It needs nothing else installed. Its Help button, or F1, explains its use.
- [`ngotool.pyz`](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/ngotool.pyz), for Linux, macOS and Windows: a command-line program that needs Python 3.8 or later and nothing else. It is run with `python3 ngotool.pyz`.

When its window opens, `ngoTool.exe` looks for a newer version of itself among the releases of this repository, and asks whether to update when there is one. With *Yes*, it downloads the new version, replaces itself with it and starts it; if anything goes wrong, the program stays as it was. With *No*, nothing changes, and it asks again at the next start. The command line and `ngotool.pyz` do not look for new versions.

ngoTool reads a folder of games in the formats the board takes (see [Game data](#game-data)): Darksoft and MiSTer folders, `.neo` files, and MAME zips and folders, including homebrew zips with their own `neogeo.xml`. The encrypted MAME sets are not taken; their Darksoft, MiSTer or NeoSD versions are. It writes each game's copy to the SD card as `/roms/neogeo/<set>/<set>.NGO`, in a folder that holds only the copy. The board lists such a folder ahead of a `.neo` file or a zip of the same game and starts the game from the copy; the game's own files need not be on the card.

- A copy that is current is left as it is, so ngoTool can be run again after games are added.
- A game whose folder on the card holds its Darksoft files is left out: the board makes the copy in that folder itself.
- For a game that MAME's list lacks, such as Xeno Crisis, a `romset.xml` with the title, publisher and year is written beside the copy, so that the list shows the title.
- An SD card can become fragmented over time: after files have been added and deleted many times, its free space is scattered in small parts, and a new file is split over them. The larger games read part of their graphics from the card while they play, which the board can do only when the game's copy is not split into too many parts. ngoTool writes each copy in one piece when the card has room for it, and reports a copy that is split into too many parts. In that case, copy the files off the card, format it as FAT32, put the files back and convert the games again.

Neo Geo CD discs need no conversion. The window's second tab, *Neo Geo CD discs*, has its own source folder and copies the discs ticked as they are, each to `/roms/neogeocd/<name of its .cue sheet>/` on the card, or to `<folder>/<name>/` with *Copies to a folder*; copy those folders to `/roms/neogeocd` on the card afterwards. Ctrl+Tab switches between the two tabs.

- It takes Redump's zips, which it unpacks while copying, and `.cue` sheets with their tracks, loose or each in a folder of its own. CHD images are not taken: `chdman extractcd` makes a `.cue` sheet and its tracks from one.
- A disc the board cannot play, because a track its `.cue` sheet names is missing or is of a kind the board does not read (MP3, for example), is left out, and the log says why.
- A disc whose copy is whole is left as it is; one whose copy is not whole is copied again. A copy that is stopped or fails is removed, or left incomplete so that the next run copies it again.
- Before the first copy to a card, ngoTool checks the card for a CD BIOS (see below).

On the command line:

```sh
ngoTool.exe convert D:\neogeo --card F:\                    # Windows: every game in D:\neogeo onto the card in F:
python3 ngotool.pyz convert ~/neogeo --card /media/sdcard    # Linux or macOS
python3 ngotool.pyz convert ~/neogeo --out ~/copies          # into ~/copies/<set>/; copy its folders to /roms/neogeo
python3 ngotool.pyz list ~/neogeo                            # the games found and their sets, without converting
python3 ngotool.pyz discs ~/neogeocd --card /media/sdcard     # the Neo Geo CD discs in ~/neogeocd onto the card
python3 ngotool.pyz discs ~/neogeocd --list                   # the discs found, without copying
python3 ngotool.pyz pictures /media/sdcard                   # the carousel pictures, see below
python3 ngotool.pyz online --card /media/sdcard              # a title screen for each game without a picture
```

`--sets kof98,mslug` converts only the sets named, and `--force` makes current copies again (with `discs`: copies current discs again). `help` lists all commands and options.

Before it converts or copies, ngoTool checks whether everything selected fits in the free space of the card or disk; when it does not, it reports the space needed and the space free, and writes no games or discs. The window shows both above the list while games or discs are being selected. The carousel pictures are checked in the same way.

The board also needs the BIOS files on the card (see [Game data](#game-data)): the UniBIOS, `uni-bios.rom`, to start a game, and `sfix.sfix` and `sm1.sm1` for arcade mode on the MVS hardware. ngoTool looks for them where the board does, in `/bios` and `/roms/neogeo`. A card with Neo Geo CD discs, in `/roms/neogeocd`, also needs a CD BIOS, which ngoTool looks for in `/bios` and `/roms/neogeocd`; the one it downloads is the UniBIOS CD, `uni-bioscd.rom`. When the card lacks any of them, the window asks whether to download them: when it starts, if the card it has chosen holds `/roms/neogeo` or `/roms/neogeocd`, as soon as a card is chosen from the list or with *Browse...*, and otherwise before it first converts to a card or installs pictures on it. On the command line `--get-bios` downloads them, and without it ngoTool only names the missing files. They are downloaded from the sites that updateAll uses, the UniBIOS and the UniBIOS CD from their author's site, checked against their CRC and written to `/bios`. BIOS files are copyright of their manufacturers; holding the rights to them is the user's responsibility.

```sh
python3 ngotool.pyz convert ~/neogeo --card /media/sdcard --get-bios    # the copies, and the BIOS files the card lacks
```

ngoTool also takes care of the carousel pictures (see [Game list](#game-list)):

- `pictures` (*Install carousel pictures...* in the window) copies the pictures and the game info of the newest release, `NeoGeoMetadata.zip`, to the card, or brings them up to date: the title screens, in-game pictures and box art, those of the cartridges to `/metadata/neogeo`, those of the Neo Geo CD discs to `/metadata/neogeocd`. `--zip FILE` takes a downloaded zip instead. In the window, with *Copies to a folder* chosen, they go to the `Metadata` folder in that folder instead; copy that `Metadata` folder to the root of the card. Pictures picked with ngoTool or made otherwise are kept, unless `--replace-mine` is given. The pictures of an earlier release are brought up to date also when they were unpacked to the card by hand or by updateAll. What was installed is recorded in `release.txt`, `installed.txt` and `picked.txt` in each of the two folders.
- `online` (*Online pictures* in the same window) gives each game and disc on the card a picture from [libretro-thumbnails](https://github.com/libretro-thumbnails), without an account: `--kind title` (the title screen, the default), `ingame` or `boxart`. Only games and discs without a picture of that kind get one; with `--all` (*Replace all pictures*), every game and disc gets one, whatever picture it has. A game libretro-thumbnails has no such picture of keeps the one it has. These pictures are recorded in `online.txt`; the standard pictures, installed later, leave them alone. With *Copies to a folder* chosen in the window, they go to the `Metadata` folder in that folder, for the games and discs in it.
- In `ngoTool.exe`, *Pick carousel picture...* runs the selected game or Neo Geo CD disc from power on, as the board would, a game for two minutes and a disc for three, and shows a frame from every half second; the frame selected is shown larger beside them, and resting the mouse pointer on a frame shows it larger still. *Use as* says which picture of the game the chosen frame becomes: its title screen, in-game picture or box art. It is also used for the game's other versions that have no picture of their own, and a later *Install carousel pictures...* keeps it. This needs the UniBIOS, which ngoTool takes from the card's `/bios` or `/roms/neogeo` folder or from beside the games; when there is none, it offers to download it from its author's site onto the card as `/bios/uni-bios.rom`, together with `sfix.sfix` and `sm1.sm1` when the card lacks them, or to choose the file. A disc needs a Neo Geo CD BIOS in the same way, from the card's `/bios` or `/roms/neogeocd` folder or from beside the discs. A disc that is still in a zip is unpacked to a temporary folder first. The `picture` command does the same for a frame given by number, with `--kind` for the kind of picture.
- In the same window, *Get online pictures* adds the game's title screen, a picture of it being played and its box art from [libretro-thumbnails](https://github.com/libretro-thumbnails), in a section of their own above the frames; it needs no account. One of them is chosen the same way as a frame, and is used as the kind of picture it is. A title screen or in-game picture is shown as the monitor shows it, box art whole on black.

## Protection chips

Some cartridges carry a chip that the game uses while it runs. The encryption of the later games is not one of these: Darksoft's files are already decrypted. The following chips are emulated, after MAME:

- **PRO-CT0** (Fatal Fury 2, Super Sidekicks): a shift register that the game loads and reads back as a check.
- **SMA** (The King of Fighters '99 and 2000, Garou - Mark of the Wolves, Metal Slug 3): its own bank switching of the program, a random number generator and a fixed value. The last megabyte of these games' program is in Darksoft's `prom1` file, which is read after `prom`.
- **PVC** (Metal Slug 5, SNK vs. Capcom - SVC Chaos, The King of Fighters 2003): 8 KB of RAM on the cartridge, which also converts colours and switches the program's bank.

The NEO-CMC cartridges with more than 128 KB of fix layer tiles, such as The King of Fighters 2000 and 2003, Garou, Metal Slug 3 to 5 and SNK vs. Capcom, switch the fix layer between 128 KB banks for each row of the screen, or for groups of columns in each row. This banking is emulated as well, after MAME.

Not emulated: the protections of bootleg sets, and the cartridge RAM of V-Liner and Jockey Grand Prix.

## Memory card

Each game has its own AES memory card, `/SAVES/NEOGEO/<set>.MC` on the SD card (2 KB, the format MAME uses). A game without one gets a new card, already formatted as SNK's cards were when sold, so it can save at once; the file is created the first time the game writes to the card. The card is saved about a second after the game last wrote to it, and again when the settings menu is opened. Holding A+B+C+D while the board starts a game opens the UniBIOS memory card manager, which can format the card, list or delete its saves, and set a user name.

## Region and mode

The games run with the UniBIOS. The Region entry of the settings menu sets its region (Europe, the default, USA or Japan), and the Mode entry its mode: Console, as on the AES home console (the default), or Arcade. Both apply to all games and are kept in `/SAVES/NEOGEO/NEOGEO.CFG`. Changing either while a game runs starts the game again. They can also be changed in the UniBIOS menu (A+B+C at its splash screen); the settings menu then takes over the new values, which apply to every game from its next start.

The UniBIOS keeps region and mode on the memory card, and on the MVS in the backup RAM. The board writes them there when a game starts. A memory card that is not formatted keeps the UniBIOS defaults (Europe, Console).

In arcade mode the board emulates the MVS arcade hardware when `sfix.sfix` and `sm1.sm1` are present (see Game data); otherwise the game runs on the AES with the UniBIOS in arcade mode, without the backup RAM and the calendar described below. In both cases Select inserts a coin: player 1's controller for coin slot 1, player 2's for slot 2.

On the MVS hardware:

- The Test menu entry of the settings menu presses the system's test button, which opens the BIOS menu: hardware tests, the hard and soft DIP settings (such as free play), bookkeeping and the calendar. The DIP switches on the system board itself are all off.
- Each game has its own backup RAM, `/SAVES/NEOGEO/<set>.SRM` (64 KB, the format of MAME's saveram file). It holds the high scores, the soft DIP settings and the bookkeeping. It is saved about a second after the game changes it, and again when the settings menu is opened. A save writes only the parts that changed. The counters that the BIOS updates every frame are saved only along with other changes.
- A new backup RAM is set up by the UniBIOS the first time the game starts. For a region other than Europe, the board then sets the region and restarts the game once.
- The board has no clock of its own. The calendar continues from the time stored in `NEOGEO.CFG` when the backup RAM was last saved, and runs only while a game runs; the first time, it starts from the date the firmware was built. It can be set in the BIOS menu.
- With a new backup RAM, some games, such as The King of Fighters '98, Blazing Star and Metal Slug 2, restart once during their first start. They do the same on the arcade hardware.

## Game list

The games are listed in a carousel: a picture of each game, and beside it its title, year and maker, genres and rating, as one to five stars. "Neo Geo CD" is added for a disc, and the name of the set for another version of a game. The list holds up to 512 games, of which up to 256 discs.

With **Pictures in list** turned off in the settings menu, the list shows only the titles, 17 on the screen, with "CD" or the name of the set at the right. LEFT and RIGHT then move ten games at a time, and a direction held for half a second scrolls on quickly. The info screen keeps its pictures.

In the list, UP and DOWN move to the previous or next game, and LEFT and RIGHT three games at a time; held for 1.5 seconds, they scroll on quickly until they are released. A starts the selected game, and Select opens the settings menu. The buttons are the same as in the file browser of the other emulators, and the bottom line of the screen shows them with the names they have on the connected controller, such as O and X on a DualShock 4.

**B opens the filter of the list**, which also sets the order and the picture shown. UP and DOWN choose a row, LEFT and RIGHT change it; the list behind it follows at once. B, A, Start or Select closes the filter. The choices are kept in `/SAVES/NEOGEO/NEOGEO.CFG`.

- *Show*: all games, the cartridge games or the Neo Geo CD discs. This row is there only when the card holds both.
- *Genre*: all, or one of the genres of the games on the card, with its number of games.
- *Sort*: by title, from A to Z, or by rating, the highest first. Games with the same rating are in the order of their titles, and games without a rating come last. Changing the order selects its first game. This row is there only when the card holds the game info.
- *Picture*: the title screen, a picture of the game being played (*In-game*), or the box art. A game without the picture chosen shows its title screen, and a game without any picture a placeholder. This row is there only when the list shows pictures.

**Start opens the game's info screen**, with its year, maker, genres, rating and description. UP and DOWN scroll the description, LEFT and RIGHT show the other pictures of the game, A or Start starts it, and B returns to the list.

The pictures and the game info are a download of each release: [NeoGeoMetadata.zip](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/NeoGeoMetadata.zip) (also in this repository, `metadata/NeoGeoMetadata.zip`). Unpack it to the root of the SD card; it holds the folders `Metadata/neogeo` and `Metadata/neogeocd`, where the other emulators keep their artwork as well. [ngoTool](#pc-converter-ngotool) can install and update them too. Without them the list shows titles, the year and maker of the cartridge games, and a QR code with the download link of the zip.

| In each of the two folders | Contents |
|:--|:--|
| `images/128/<c>/<name>.555` | the title screens, for 312 sets and 151 discs |
| `images/ingame/<c>/<name>.555` | the pictures of the games being played |
| `images/boxart/<c>/<name>.555` | the box art |
| `info.tsv` | a line for each game: year, maker, rating, genres and description |

`<name>` is the name of the set, or of the disc's `.cue` sheet, and `<c>` its first character. A picture is 128 x 96 pixels. Discs are found when they are named as Redump names them. Another version of a game uses the info of its parent set, and its pictures when it has none of its own.

The pictures come from [libretro-thumbnails](https://github.com/libretro-thumbnails), except the title screens of a few sets it lacks, which were made from the games. The game info comes from [IGDB](https://www.igdb.com/), except the genres and descriptions of a few games it has none of, which are in `tools/info_texts.txt`. The zip is made with `tools/mkmetadata.py`, and `info.tsv` with `tools/mkinfo.py`, which needs an IGDB account; the board and ngoTool need none.

On Windows, [ngoTool](#pc-converter-ngotool) picks a game's picture from its demo. The pictures can also be made from your own games on a Linux host, for example for a game the set lacks:

```sh
OPT="-O2" OUT=hosttest/ng_host_o2 hosttest/build.sh   # once: the host test program (hosttest/README.md)
tools/mkpictures.py /path/to/roms/neogeo /path/to/roms/neogeo/uni-bios-40.zip neogeo
```

Copy the resulting `neogeo` folder to `/metadata/neogeo` on the SD card. For Neo Geo CD discs, `tools/mkpictures.py --cd /path/to/roms/neogeocd /path/to/uni-bioscd-33.zip neogeocd` does the same with the frames listed in `tools/pictures_cd.txt`; the resulting `neogeocd` folder goes to `/metadata/neogeocd` on the card. A disc's picture is named after its `.cue` sheet. `tools/mkpictures.py` runs each game's attract mode on the host up to the frame listed for it in `tools/pictures.txt`, usually its title screen, and stores that frame at 128 x 96 pixels. It takes Darksoft folders, `.neo` files and MAME zips; `--sheet FILE.ppm` also writes all pictures to one image for checking. A game whose frame shows nothing, because part of its cartridge is not emulated yet, gets no picture. `tools/art_frames.sh` keeps a game's frames of its first 50 seconds, from which the frame for `tools/pictures.txt` is chosen.

The board keeps what it found in `/roms/neogeo` in `/SAVES/NEOGEO/GAMES.IDX`: for each file and folder there, by its name, size and date, the games it holds. At the next start, entries that are unchanged are taken from this index instead of being read again, so a card with many games is listed quickly. A folder's date does not change when the files in it do, so a game listed from the index is checked again when it is started; if its files have changed, the new ones are used and the index is made anew at the next start. The index is also made anew after a firmware update. Deleting the file makes the board read every entry again. While it reads the entries, which on a card with many games can take half a minute, the board shows a progress bar.

## Graphical menu

- The game list, the settings and the messages have the same look, with the colors selected with **Theme** in the settings menu: *Dark*, *Light* or *NES grey*. The settings open in a panel; during a game, the game remains visible around and through it.
- Changed settings are saved when the settings are closed, also when that is done with an entry such as *Reset Game*. **UNDO** takes back the changes made since the settings were opened, and **DEFAULT** restores the default values; SELECT goes to these two buttons. A change that restarts the board or the game asks for confirmation first.
- The picture of the splash screen shows a game playing on the arcade cabinet: a title screen and a few seconds of the game, repeated for as long as the splash screen is shown.
- A short tune is played with the splash screen, and the line under the title ends in a firework on its last chord. The game list then opens as a circle from the firework. The tune starts 4 seconds after the video signal, because a monitor needs a few seconds before it shows a picture. Any button closes the splash screen and ends the tune. The tune can be turned off with **Startup tune** in the settings menu. The splash screen is not shown when the emulator is started from pico-bootLoader.
- With **Pictures in list** in the settings menu, opened from the game list, the pictures in the list are turned on or off.
- With **Button clicks** in the settings menu, a short click is heard when a button is pressed in the game list or the settings. It is off by default.
- **System info** in the settings menu shows the version, the board the program was built for, a QR code that links to this repository, and the available space and size of the SD card, the flash memory, the internal SRAM and PSRAM.

## Building

```sh
./bld.sh -c 8 -2         # Fruit Jam -> releases/picoNeoGeo_AdafruitFruitJam_arm_piousb.uf2
./bld.sh -c 19 -2        # Fruit Jam with the Touch Deck
./bld.sh -b -c 8 -2      # Fruit Jam, built for pico-bootLoader (releases_bl/)
./buildAll.sh            # every released configuration (2, 8, 13, 15, 17, 18 and 19)
```

The core can also be built and run on a Linux host, for testing:

```sh
hosttest/build.sh                                       # -> hosttest/ng_host
./hosttest/ng_host /path/to/roms/neogeo/mslug 3600      # run 3600 frames
./hosttest/ng_host /path/to/roms/neogeo/mslug 0 --live  # play in a window (needs libsdl2-dev)
```

[hosttest/README.md](hosttest/README.md) describes the host programs, their options and examples.

[ngoTool](#pc-converter-ngotool) is built apart from the firmware:

```sh
tools/ngotool/win/build.sh            # -> tools/ngotool/win/build/ngoTool.exe (needs mingw-w64)
python3 tools/ngotool/py/build.py     # -> tools/ngotool/py/build/ngotool.pyz
tools/ngotool/hosttest/build.sh       # -> ngt_host: the converter of ngoTool.exe on Linux, for testing
```

`NGT_VERSION=v0.2` before the first two sets the version the programs report; the release workflow sets it from the tag.

## Licence

pico-neogeo is licensed under the GNU General Public License version 3; see [LICENSE](LICENSE). It contains code from MAME (BSD-3-Clause; the YM2610 emulation in `neogeo/ng_fm.c` is GPL-2.0-or-later), Musashi (MIT-style licence), Geolith (BSD-3-Clause; the Neo Geo CD's chips in `neogeo/ng_cd.c`), ymfm (BSD-3-Clause; the SSG sound in `neogeo/ym_ssg.c`) and miniz (public domain, the Unlicense). `neogeo/ng_mame.h` is generated from MAME's software list `hash/neogeo.xml` (CC0-1.0). [ngoTool](#pc-converter-ngotool) also uses cJSON (MIT, `third_party/cJSON`). The host harness also uses ymfm (BSD-3-Clause) as a reference. The game info in `NeoGeoMetadata.zip` (`info.tsv`) comes from IGDB.com, and most of its pictures from [libretro-thumbnails](https://github.com/libretro-thumbnails); the games' artwork is copyright of its owners.

## Credits

- pico-neogeo, and the [pico_shared](https://github.com/PicoPlus-devel/pico_shared) framework it is built on: [Frank Hoedemakers](https://github.com/fhoedemakers). The project started from [pico-cps1](https://github.com/PicoPlus-devel/pico-cps1), from which the 68000 bus and the fetching of the graphics come.
- neogeo driver and video: the [MAME](https://www.mamedev.org/) project, by Bryan McPhail, Ernesto Corvi, Andrew Prime and Zsolt Vasvari. Cartridge protection: S. Smith, David Haywood and Fabio Priuli, with Razoola and Mr. K for the SMA chip and cam900 for the PRO-CT0. Calendar clock: Curt Coder and hap. Memory card: Miodrag Milanovic.
- 68000 CPU core: [Musashi](https://github.com/kstenerud/Musashi), by Karl Stenerud.
- Z80 CPU core: MAME, by Juergen Buchmueller, with the generator by Andre I. Holub.
- YM2610 emulation: MAME 0.229, by Jarek Burczynski and Tatsuyuki Satoh. The SSG part and the behaviour of the timers and status flags: [ymfm](https://github.com/aaronsgiles/ymfm), by Aaron Giles.
- Neo Geo CD: [Geolith](https://github.com/libretro/geolith-libretro), by Rupert Carmichael, with the CD emulation by Romain Tisserand.
- Vertical shrink table: generated in the same way as in [ares](https://github.com/ares-emulator/ares), by Near and the ares team.
- The program patches for The King of Fighters '98 and Metal Slug X follow Darksoft's versions of these games and MAME.
- UniBIOS and UniBIOS CD: Razoola. They are not part of this project.
- miniz: Rich Geldreich and others. cJSON: Dave Gamble and contributors.
- Carousel pictures: [libretro-thumbnails](https://github.com/libretro-thumbnails). Game info: [IGDB](https://www.igdb.com/).
- HSTX video driver and I2S audio in pico_shared: [@fliperama86](https://github.com/fliperama86) and [@frenskefrens](https://github.com/fhoedemakers). NES, SNES and Wii controller support: [@PaintYourDragon](https://github.com/PaintYourDragon) and [Adafruit](https://www.adafruit.com).
- Olimex RP2040-PICO-PC support: [DnCraptor](https://github.com/DnCraptor). Pico Computer 3 support: [javavi](https://github.com/javavi). PCB for the Waveshare RP2350-PiZero: Liu Szuping ([szuping](https://github.com/szuping)). PicoNES PCB: [John Edgar Park](https://twitter.com/johnedgarpark).

See [Licence](#licence) for the licences of the code included.

### Use of AI

The emulation core (the memory maps of the AES, the MVS and the Neo Geo CD, the protection chips, the video and the sound), the reading of graphics and samples from the SD card during play, the game list and the graphical menu with its splash picture and tune, the board glue, ngoTool, the host programs and the documentation were developed by Frank Hoedemakers with the help of [Anthropic Claude](https://www.anthropic.com/claude) (Opus 5.5 and Opus 5.6).
