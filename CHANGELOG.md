# pico-neogeo

**v0.1.2** extends the volume setting to the audio jack of the Olimex RP2040-PICO-PC, and lets ngoTool install the carousel pictures right away.

An emulator of the SNK Neo-Geo, as the AES home console or the MVS arcade system, for RP2350 boards with HDMI output, and for LCD screens, starting with the Fruit Jam Touch Deck.

# General Info

[Binaries for each configuration are at the end of this page](#downloads___).

[See the readme for the supported boards, the game data, the BIOS, the controls and the settings](https://github.com/PicoPlus-devel/pico-neogeo#readme)

> [!IMPORTANT]
> An **RP2350** board with HSTX video output **and 8 MB of PSRAM** is required: the Adafruit Fruit Jam (also with the Fruit Jam Touch Deck), a Pimoroni Pico Plus 2, the Murmulator M2, the Olimex RP2040-PICO-PC with a Pico Plus 2, the Pico Computer 3 or the PCB for the Waveshare RP2350-PiZero (with an 8 MB PSRAM chip soldered on). The larger games also need **16 MB of flash**, which the Fruit Jam, the Pico Plus 2 and the RP2350-PiZero have; the Murmulator M2 and the Pico Computer 3 can be fitted with it. The original RP2040 (Pico 1) and boards without PSRAM, such as the Raspberry Pi Pico 2, are not supported.
>
> No game or BIOS data is included. The games need the UniBIOS (`uni-bios.rom`, or the zip that contains it) in `/bios/` on the SD card.

# Changelog

## v0.1.2

- **Volume.** *Fruit Jam Volume Control* in the settings menu is now called *Volume* and also sets the level of the audio jack of the Olimex RP2040-PICO-PC. A short tune plays while it is selected, so you can hear the level.
- **ngoTool: carousel pictures.** The buttons are now called *Install carousel pictures...* and *Pick carousel picture...*, and every button shows a short explanation when the mouse pointer rests on it. *Install carousel pictures...* can be used as soon as an SD card or a folder is chosen, also while ngoTool is still looking for games. With *Copies to a folder*, the pictures go to a `Metadata` folder there, which is then copied to the root of the SD card. An SD card chosen with *Browse...* is now read right away.
- **ngoTool: picking a picture.** In *Pick carousel picture...*, the frame you click is shown larger beside the others, and resting the mouse pointer on a frame shows it larger still.
- **ngoTool: BIOS.** When an SD card that lacks the BIOS files is chosen, ngoTool now offers right away to download them, as it does at startup.
- **pico-bootLoader.** On a board without PSRAM, [pico-bootLoader](https://github.com/PicoPlus-devel/pico-bootLoader) leaves the emulator out of its menu.

## v0.1.1

- **PCB for the Waveshare RP2350-PiZero.** The emulator now runs on a PCB for the Waveshare RP2350-PiZero, designed by Liu Szuping: HDMI, sound through HDMI or the audio jack, a USB controller on the PIO-USB port, NES and SNES controller ports, and a socket for an ESP32 module that connects Bluetooth controllers through [BlueRetro](https://github.com/darthcloud/blueretro). An 8 MB PSRAM chip must be soldered onto the RP2350-PiZero. The PCB design is not yet available. See [Supported hardware](https://github.com/PicoPlus-devel/pico-neogeo#supported-hardware). **Known issue:** on this board, some TVs and monitors lose the picture for a few seconds at a time during play; others show it without interruption. This is a limitation of the RP2350-PiZero at 384 MHz, the clock this emulator needs.

## previous changes

See [HISTORY.md](https://github.com/PicoPlus-devel/pico-neogeo/blob/main/HISTORY.md)

<a name="downloads___"></a>
## Downloads by configuration

The carousel pictures: [NeoGeoMetadata.zip](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/NeoGeoMetadata.zip). Unpack it to the root of the SD card; it holds the folder `Metadata/neogeo`.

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
