# pico-neogeo

**v1.0** adds a graphical menu, with a new look for the game list, settings that open over the running game, three color themes and a splash screen with a tune.

An emulator of the SNK Neo-Geo, as the AES home console, the MVS arcade system or the Neo Geo CD, for RP2350 boards with HDMI output, and for LCD screens, starting with the Fruit Jam Touch Deck.

# General Info

[Binaries for each configuration are at the end of this page](#downloads___).

[See the readme for the supported boards, the game data, the BIOS, the controls and the settings](https://github.com/PicoPlus-devel/pico-neogeo#readme)

> [!IMPORTANT]
> An **RP2350** board with HSTX video output **and 8 MB of PSRAM** is required: the Adafruit Fruit Jam (also with the Fruit Jam Touch Deck), a Pimoroni Pico Plus 2, the Murmulator M2, the Olimex RP2040-PICO-PC with a Pico Plus 2, the Pico Computer 3 or the PCB for the Waveshare RP2350-PiZero (with an 8 MB PSRAM chip soldered on). The larger games also need **16 MB of flash**, which the Fruit Jam, the Pico Plus 2 and the RP2350-PiZero have; the Murmulator M2 and the Pico Computer 3 can be fitted with it. The original RP2040 (Pico 1) and boards without PSRAM, such as the Raspberry Pi Pico 2, are not supported.
>
> No game or BIOS data is included. The games need the UniBIOS (`uni-bios.rom`, or the zip that contains it) in `/bios/` on the SD card. Neo Geo CD discs need a Neo Geo CD BIOS there, such as the UniBIOS CD (`uni-bioscd.rom`).

# Changelog

## v1.0

<table>
  <tr>
    <td><img width="320" alt="The game list: the title screen of Metal Slug with its title, year, maker, genres and rating, between two other games in grey" src="https://github.com/PicoPlus-devel/pico-neogeo/raw/main/docs/screenshots/carousel-list.png" /></td>
    <td><img width="320" alt="The info screen of Metal Slug: a picture of the game being played, the year, maker, genres and rating, and the description" src="https://github.com/PicoPlus-devel/pico-neogeo/raw/main/docs/screenshots/carousel-info.png" /></td>
  </tr>
  <tr>
    <td><img width="320" alt="The filter of the game list: Show, Genre, Sort and Picture, with Picture set to In-game" src="https://github.com/PicoPlus-devel/pico-neogeo/raw/main/docs/screenshots/carousel-options.png" /></td>
    <td><img width="320" alt="The splash screen: the title and the credits, beside a drawing of an arcade cabinet" src="https://github.com/PicoPlus-devel/pico-neogeo/raw/main/docs/screenshots/splash.png" /></td>
  </tr>
</table>

- **Game list.** The list has a new look, with larger titles, the rating as stars and the number of the selected game.
- **Buttons in the game list.** They are now the same as in the other emulators: A plays, Start shows the game info and Select opens the settings. B opens the filter (Show, Genre, Sort and Picture). During a game, Select+Start still opens the settings. The screen shows the buttons with the names on your controller, such as O and X on a DualShock 4.
- **Settings.** The settings open in a panel; during a game, the game stays visible behind it. The controller test and USB drive mode have a new look as well, and *System info* shows the version, the board and the free space. Changes are saved when the settings are closed, and the menu asks first when a change restarts the game.
- **Themes.** Choose Dark, Light or NES grey with *Theme* in the settings menu.
- **Compact game list.** Turn off *Pictures in list* in the settings menu to see only the names.
- **Splash screen.** A new splash screen, with a game playing on the arcade cabinet, a short 8-bit tune and a small firework. *Startup tune* in the settings menu turns it off.
- **Button clicks.** With *Button clicks* in the settings menu, a short click is heard when a button is pressed in the menu. It is off by default.
- **Loading.** The screens shown while a game is loaded, prepared or copied into flash have a new look.
- **Carousel pictures.** Without `NeoGeoMetadata.zip` on the SD card, the list shows a QR code with its download link. The zip now has a description of every game in it.
- **SD card.** When the board was reset while it read the SD card, the card was sometimes not found until the next reset.

See [Graphical menu](https://github.com/PicoPlus-devel/pico-neogeo/blob/main/README.md#graphical-menu).

## v0.2.1

- **Game list.** The list now holds up to 512 games, of which up to 256 Neo Geo CD discs. It held 256 games together, with the cartridge games first, so on an SD card with many cartridge games most discs were missing.
- **Large games.** After a Neo Geo CD disc had been played, a large cartridge game could be copied into flash twice in a row before it started. It is now copied once.
- **ngoTool.** After copying discs, ngoTool now reports correctly how many of them the board can list.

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
