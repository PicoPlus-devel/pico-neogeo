# History of changes

## v0.1.2

- **Volume.** *Fruit Jam Volume Control* in the settings menu is now called *Volume* and also sets the level of the audio jack of the Olimex RP2040-PICO-PC. A short tune plays while it is selected, so you can hear the level.
- **ngoTool: carousel pictures.** The buttons are now called *Install carousel pictures...* and *Pick carousel picture...*, and every button shows a short explanation when the mouse pointer rests on it. *Install carousel pictures...* can be used as soon as an SD card or a folder is chosen, also while ngoTool is still looking for games. With *Copies to a folder*, the pictures go to a `Metadata` folder there, which is then copied to the root of the SD card. An SD card chosen with *Browse...* is now read right away.
- **ngoTool: picking a picture.** In *Pick carousel picture...*, the frame you click is shown larger beside the others, and resting the mouse pointer on a frame shows it larger still.
- **ngoTool: BIOS.** When an SD card that lacks the BIOS files is chosen, ngoTool now offers right away to download them, as it does at startup.
- **pico-bootLoader.** On a board without PSRAM, [pico-bootLoader](https://github.com/PicoPlus-devel/pico-bootLoader) leaves the emulator out of its menu.

## v0.1.1

- **PCB for the Waveshare RP2350-PiZero.** The emulator now runs on a PCB for the Waveshare RP2350-PiZero, designed by Liu Szuping: HDMI, sound through HDMI or the audio jack, a USB controller on the PIO-USB port, NES and SNES controller ports, and a socket for an ESP32 module that connects Bluetooth controllers through [BlueRetro](https://github.com/darthcloud/blueretro). An 8 MB PSRAM chip must be soldered onto the RP2350-PiZero. The PCB design is not yet available. See [Supported hardware](https://github.com/PicoPlus-devel/pico-neogeo#supported-hardware). **Known issue:** on this board, some TVs and monitors lose the picture for a few seconds at a time during play; others show it without interruption. This is a limitation of the RP2350-PiZero at 384 MHz, the clock this emulator needs.

## v0.1

- First release. The games run with sound, with one or two players. Lighter games run at or near full speed; heavier games, such as Metal Slug 2, drop frames in busy scenes.
- **Game formats:** Darksoft and MiSTer folders, NeoSD `.neo` files and MAME sets (zips or unpacked folders). Files named by title only, such as those of the Geolith pack, are renamed on a PC with a tool included in the repository. MAME sets that are stored encrypted are not supported yet; their Darksoft or `.neo` versions are.
- **First start:** the first time a game is started, the board makes an optimized copy of it on the SD card, which takes up to about two minutes for the largest games. Later starts take a few seconds.
- **ngoTool, a converter for a PC:** makes these optimized copies for all games at once on a PC and writes them to the SD card, so that every game starts in seconds on the board. [ngoTool.exe](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/ngoTool.exe) is for Windows; [ngotool.pyz](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/ngotool.pyz) runs on any computer with Python 3.8 or later. Both also install and update the carousel pictures, and ngoTool.exe can choose a game's picture from its demo. When the SD card lacks the BIOS files (the UniBIOS, and the MVS files for arcade mode), ngoTool offers to download them. See [PC converter (ngoTool)](https://github.com/PicoPlus-devel/pico-neogeo#pc-converter-ngotool) in the readme.
- **Large games**, such as Metal Slug 2, Blazing Star and The King of Fighters '98, read part of their graphics from the SD card while they play.
- **Copy protection:** the protection chips of Fatal Fury 2, Super Sidekicks, The King of Fighters '98, '99, 2000 and 2003, Garou - Mark of the Wolves, Metal Slug X, 3 and 5 and SNK vs. Capcom - SVC Chaos are emulated.
- **Memory card:** each game has its own memory card on the SD card, ready for saving from the start.
- **Region and mode:** the settings menu sets the region (Europe, USA or Japan) and the mode: home console, or arcade. In arcade mode, with MAME's `neogeo.zip` on the card, the arcade hardware is emulated, with its test menu, the soft DIP settings, bookkeeping and a high score memory for each game. Select inserts a coin.
- **Game list:** a carousel shows the games with their title screens. The pictures, for 306 sets, are a download of this release, [NeoGeoMetadata.zip](https://github.com/PicoPlus-devel/pico-neogeo/releases/latest/download/NeoGeoMetadata.zip): unpack it to the root of the SD card. Without them the carousel shows the titles only. Holding the d-pad for 1.5 seconds scrolls quickly through the games. While the board makes its list of games, which takes longer the first time and after an update, a progress bar is shown.
- **Overclock:** a setting raises the clock from 384 MHz to 504 MHz, with which the heaviest games, such as Metal Slug 2, drop fewer frames in busy scenes. It raises the chip's voltage far above its rating, which can shorten its life or damage it; use it at your own risk.
- **Known issues:** on the title screen of Super Sidekicks, dark or torn lines appear now and then at 384 MHz. Jockey Grand Prix and V-Liner are not supported yet.
