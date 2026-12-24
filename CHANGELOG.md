# pico-neogeo

**v0.2** adds the Neo Geo CD, whose discs are played from the SD card, and a list of games with genres, ratings, descriptions and a choice of pictures.

An emulator of the SNK Neo-Geo, as the AES home console, the MVS arcade system or the Neo Geo CD, for RP2350 boards with HDMI output, and for LCD screens, starting with the Fruit Jam Touch Deck.

# General Info

[Binaries for each configuration are at the end of this page](#downloads___).

[See the readme for the supported boards, the game data, the BIOS, the controls and the settings](https://github.com/PicoPlus-devel/pico-neogeo#readme)

> [!IMPORTANT]
> An **RP2350** board with HSTX video output **and 8 MB of PSRAM** is required: the Adafruit Fruit Jam (also with the Fruit Jam Touch Deck), a Pimoroni Pico Plus 2, the Murmulator M2, the Olimex RP2040-PICO-PC with a Pico Plus 2, the Pico Computer 3 or the PCB for the Waveshare RP2350-PiZero (with an 8 MB PSRAM chip soldered on). The larger games also need **16 MB of flash**, which the Fruit Jam, the Pico Plus 2 and the RP2350-PiZero have; the Murmulator M2 and the Pico Computer 3 can be fitted with it. The original RP2040 (Pico 1) and boards without PSRAM, such as the Raspberry Pi Pico 2, are not supported.
>
> No game or BIOS data is included. The games need the UniBIOS (`uni-bios.rom`, or the zip that contains it) in `/bios/` on the SD card. Neo Geo CD discs need a Neo Geo CD BIOS there, such as the UniBIOS CD (`uni-bioscd.rom`).

# Changelog

## v0.2

- **Neo Geo CD.** Discs in `/roms/neogeocd`, as a `.cue` sheet with its `.bin` or `.wav` files (Redump's sets, for example), are listed together with the cartridge games and played from the SD card. They need a Neo Geo CD BIOS in `/bios`: the UniBIOS CD, or the BIOS of the CDZ, the top loader or the front loader. The games load at the speed of the console's drive, play their music from the disc's audio tracks, and keep their saves in `/SAVES/NEOCD`, in the format of RetroArch's Geolith core. The settings menu has a new *CD BIOS* entry; the *Region* entry applies to the discs as well. The discs tested play at full speed, except The King of Fighters '98, which drops some frames in its fights. Tested on the Fruit Jam, also with the Touch Deck, and on the Murmulator M2. See [Neo Geo CD](https://github.com/PicoPlus-devel/pico-neogeo#neo-geo-cd) in the readme.
- **Game list.** The list now shows the year, maker, genres and rating of each game. Select opens its options: show all games, the cartridge games or the discs, show one genre only, sort by title or by rating, and show the title screen, a picture of the game being played or the box art. B opens a screen with the description of the game and its other pictures.
- **Carousel pictures.** The list needs the new `NeoGeoMetadata.zip`, with three pictures of most games and 151 Neo Geo CD discs, and the game info. Unpack it to the root of the SD card, or use ngoTool's *Install carousel pictures...*, which now also replaces the pictures of an earlier version that were unpacked by hand, and keeps your own. The pictures are from [libretro-thumbnails](https://github.com/libretro-thumbnails), the game info is from [IGDB](https://www.igdb.com/).
- **Picture.** After the HDMI output had dropped out for a moment, thin black lines could appear across the picture and stay for many minutes. They no longer do, and such drop-outs have become less likely.
- **ngoTool: Neo Geo CD discs.** The window has a second tab for Neo Geo CD discs, which copies them to the SD card as they are; Redump's zips are unpacked on the way. On the command line, the new `discs` command does the same.
- **ngoTool: picking a picture.** *Pick carousel picture...* now also works for Neo Geo CD discs, and the frame can be used as the title screen, the in-game picture or the box art.
- **ngoTool: online pictures.** *Pick carousel picture...* can also fetch a game's title screen, a picture of it being played and its box art from libretro-thumbnails. *Install carousel pictures...* can fetch such a picture for every game and disc on the SD card at once, by default for those without a picture; on the command line, the new `online` command does the same.
- **ngoTool: free space.** ngoTool now checks before it starts whether everything you selected fits on the SD card, and copies nothing when it does not. The window shows the size of the selection and the free space.
- **ngoTool: new versions.** When it starts, `ngoTool.exe` now looks for a newer version of itself, and asks whether to update.
- **ngoTool: CD BIOS.** On an SD card with `/roms/neogeocd`, ngoTool also checks for a Neo Geo CD BIOS and offers to download the UniBIOS CD.
- **pico-bootLoader.** updateAll also downloads the UniBIOS CD when BIOS files are selected.

## v0.1.2

- **Volume.** *Fruit Jam Volume Control* in the settings menu is now called *Volume* and also sets the level of the audio jack of the Olimex RP2040-PICO-PC. A short tune plays while it is selected, so you can hear the level.
- **ngoTool: carousel pictures.** The buttons are now called *Install carousel pictures...* and *Pick carousel picture...*, and every button shows a short explanation when the mouse pointer rests on it. *Install carousel pictures...* can be used as soon as an SD card or a folder is chosen, also while ngoTool is still looking for games. With *Copies to a folder*, the pictures go to a `Metadata` folder there, which is then copied to the root of the SD card. An SD card chosen with *Browse...* is now read right away.
- **ngoTool: picking a picture.** In *Pick carousel picture...*, the frame you click is shown larger beside the others, and resting the mouse pointer on a frame shows it larger still.
- **ngoTool: BIOS.** When an SD card that lacks the BIOS files is chosen, ngoTool now offers right away to download them, as it does at startup.
- **pico-bootLoader.** On a board without PSRAM, [pico-bootLoader](https://github.com/PicoPlus-devel/pico-bootLoader) leaves the emulator out of its menu.

## previous changes

See [HISTORY.md](https://github.com/PicoPlus-devel/pico-neogeo/blob/main/HISTORY.md)

<a name="downloads___"></a>
## Downloads by configuration

The carousel pictures: [NeoGeoMetadata.zip](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/NeoGeoMetadata.zip). Unpack it to the root of the SD card; it holds the folders `Metadata/neogeo` and `Metadata/neogeocd`.

The PC converter: [ngoTool.exe](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/ngoTool.exe) for Windows, [ngotool.pyz](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/ngotool.pyz) for Python 3.8 or later.

Binaries for each configuration are listed below. Only RP2350-based boards with HSTX video output and PSRAM are supported.

Wiring and assembly are the same as for the NES emulator; see the [pico-infonesPlus documentation](https://github.com/PicoPlus-devel/pico-infonesPlus#setup) for the RP2350 boards listed below.

### Standalone boards

| Board | Binary |
|:--|:--|
| Adafruit Fruit Jam | [picoNeoGeo_AdafruitFruitJam_arm_piousb.uf2](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/picoNeoGeo_AdafruitFruitJam_arm_piousb.uf2) |
| Adafruit Fruit Jam with the Fruit Jam Touch Deck | [picoNeoGeo_AdafruitFruitJamTouchDeck_arm_piousb.uf2](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/picoNeoGeo_AdafruitFruitJamTouchDeck_arm_piousb.uf2) |

### Breadboard

| Board | Binary |
|:--|:--|
| Pimoroni Pico Plus 2 (a Raspberry Pi Pico 2 has no PSRAM) | [picoNeoGeo_AdafruitDVISD_pico2_arm.uf2](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/picoNeoGeo_AdafruitDVISD_pico2_arm.uf2) |

### PicoNES PCB (PCB required)

| Board | Binary |
|:--|:--|
| Pimoroni Pico Plus 2 (a Raspberry Pi Pico 2 has no PSRAM) | [picoNeoGeo_AdafruitDVISD_pico2_arm.uf2](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/picoNeoGeo_AdafruitDVISD_pico2_arm.uf2) |

PCB: [pico_nesPCB_v2.6.zip](https://github.com/PicoPlus-devel/pico-infonesPlus/releases/latest/download/pico_nesPCB_v2.6.zip). [Readme](https://github.com/PicoPlus-devel/pico-infonesPlus#pcb-with-raspberry-pi-pico-or-pico-2-and-pimoroni-pico-plus-2)

### Murmulator M2

| Board | Binary |
|:--|:--|
| Murmulator M2 (16 MB of flash for the larger games) | [picoNeoGeo_MurmulatorM2_arm.uf2](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/picoNeoGeo_MurmulatorM2_arm.uf2) |

### Olimex RP2040-PICO-PC

| Board | Binary |
|:--|:--|
| Olimex RP2040-PICO-PC with a Pimoroni Pico Plus 2 | [picoNeoGeo_OlimexPicoPC_arm.uf2](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/picoNeoGeo_OlimexPicoPC_arm.uf2) |

### Pico Computer 3

For more info about the Pico Computer 3 see https://github.com/UKTailwind/Pico-Computer-3

| Board | Binary |
|:--|:--|
| Pico Computer 3 (PC3) (16 MB of flash for the larger games) | [picoNeoGeo_PicoComputer3_arm.uf2](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/picoNeoGeo_PicoComputer3_arm.uf2) |

### PCB for the Waveshare RP2350-PiZero

A PCB designed by Liu Szuping; the PCB design is not yet available. [Readme](https://github.com/PicoPlus-devel/pico-infonesPlus#pcb-with-waveshare-rp2350-pizero)

| Board | Binary |
|:--|:--|
| Waveshare RP2350-PiZero, with an 8 MB PSRAM chip soldered on | [picoNeoGeo_WaveShareRP2350PiZeroLiuPCB_arm_piousb.uf2](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/picoNeoGeo_WaveShareRP2350PiZeroLiuPCB_arm_piousb.uf2) |
