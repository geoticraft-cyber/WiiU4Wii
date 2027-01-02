# WiiU4Wii

WiiU4Wii runs Wii U software and games on the original Nintendo Wii. Both consoles have CPUs of the same PowerPC family, so
game code runs natively instead of being interpreted. The operating system, the other two CPU cores and the graphics chip are emulated.

Current version: **alpha 0.003.1**. Download: [Releases](https://github.com/geoticraft-cyber/WiiU4Wii/releases)

| | |
|---|---|
| ![World map](screenshots/nsmbu-map.png) | ![Acorn Plains-1](screenshots/nsmbu-level-1.png) |
| ![Minecraft](screenshots/minecraft-1.png) | ![Terraria](screenshots/terraria-world.png) |
| ![Pilotwings](screenshots/pilotwings.png) | ![Dynamismal](screenshots/dynamismal-2-level1.png) |

## FPS

| Game | FPS | State |
|---|---|---|
| Dynamismal (homebrew) | **60** | playable |
| Space Game (homebrew) | **30** | playable |
| Pilotwings (Virtual Console) | **60** | playable |
| New Super Mario Bros. U, first level | **24 to 30** | playable |
| New Super Mario Bros. U, world map | **3 to 4** | slow |
| Terraria | **14 to 24** | playable |
| Minecraft: Wii U Edition | **7** | slow |

Measured in Dolphin combined with **Ironic**, a Starlet emulator, with a USB drive of 35 MB/s. WiiU4Wii starts on a real Wii and the
Wii Remote works there, but FPS have not been measured on one and may be lower. They are lower for the first seconds after loading.

## New in 0.003.1

- **Fixed**: when started from BootMii, no Wii Remote could connect ("Bluetooth does not answer yet"). Not yet confirmed on a real Wii.
- **Fixed**: the menu could freeze while Bluetooth did not answer, so that a GameCube controller did nothing. Not yet confirmed either.
- GameCube controllers work in any port, and the menu shows whether it sees one.

## New in 0.003

- **Games start from one file**: `.wux`, `.wud` or `.wua`, from FAT32 or exFAT drives.
- **Controllers**: Wii Remote with Nunchuk, Classic Controller (Pro) and Wii U Pro Controller.
- **Faster**: New Super Mario Bros. U runs its first level at 24 to 30 FPS instead of 12, its map at 3 to 4 instead of 1.5, and Minecraft at 7 instead of 3.
- **New games**: Terraria and Pilotwings (Virtual Console).
- **Real 16:9**, pixel for pixel, in 480p and 480i.
- **Faster loading** and fewer writes to the USB drive.
- **Fixed**: crashes in games that swap, missing corners in Minecraft, slow motion on the New Super Mario Bros. U map, and the missing
  fonts that stopped Health & Safety Information.

## What you need

- A Wii with one of these:
  - [BootMii](https://bootmii.org/) installed, and an SD card
  - the Homebrew Channel and ArmbootNow (`boot.dol` and `meta.xml` from the release), with an SD card or a USB drive
- One of the controllers below
- For retail games: a USB drive with more than 1 GB free (MBR, FAT32 or exFAT) and your own game files

## Installation

1. **Back up** `armboot.bin` and `ppcboot.elf` from the folder `bootmii` on your SD card, if they are there.
2. Copy both files from the release to that folder (`sd:/bootmii/`, or `usb:/bootmii/` with ArmbootNow). Never mix versions. They must be
   called exactly `armboot.bin` and `ppcboot.elf`: a name like `armboot.1.bin` is ignored.
   With ArmbootNow, also copy `boot.dol` and `meta.xml` to `apps/ArmbootNow/`.
3. Copy your games:

   | Type | Where | Also needed |
   |---|---|---|
   | `.wua` | `usb:/wiiu/` | |
   | `.wux`, `.wud` | `usb:/wiiu/` | `usb:/wiiu/keys.txt` with your disc key and common key, one a line |
   | Folder with `code`, `content`, `meta` | `usb:/wiiu/apps/<name>/` | |
   | Homebrew (`.wuhb`, `.rpx`) | `sd:/wiiu/apps/<name>/` | |

4. Start BootMii, or ArmbootNow from the Homebrew Channel. The first line of the menu shows the version. For retail games, make the swap file once: **1** on the Wii Remote or **Y** on a GameCube controller.

To get BootMii's own menu back, restore your two files. Use this at your own risk. Swapping wears flash drives.

## Controls

A paired Wii Remote connects when you press a button. To pair a new one, press 1 + 2 on it, or SYNC on it and on the Wii, while the menu is open.

| | Most games | Minecraft (camera) |
|---|---|---|
| Nunchuk stick | walk (left stick) | look around (right stick) |
| D-pad | D-pad | walk (left stick) |
| A | A | A |
| B | B | ZR |
| Z | Y | ZL |
| C | R | X |
| 1 | X | B |
| 2 | ZR | R |
| - | - | Y |
| + | + | + |
| - and + together | TV / GamePad picture | the same |
| HOME | quit | quit |

- **Classic Controller (Pro)**: plug it into the Wii Remote. Buttons and sticks as on the GamePad.
- **Wii U Pro Controller**: press SYNC on it and on the Wii while the menu is open. Buttons and sticks as on the GamePad.
- **GameCube controller**: Start is +, L / R are ZL / ZR, Z + L / Z + R are L / R, Z switches the picture, Start + Z quits.

In Minecraft, choose "Continue playing offline" after Play Game.

The Classic and Pro Controllers have not been tested with real hardware yet.

## Options

Saved for each title.

| Option | |
|---|---|
| VIDEO | 480p or 480i (component cable; AV is always 480i) |
| TV SHAPE | 16:9 sharp, 16:9 full screen, 4:3 or full height |
| NUNCHUK STICK | walk, camera or by title |
| DRAW | how often a picture is drawn |
| RESOLUTION | of shadows and reflections |
| SWAP | off, auto or force |
| CATCH UP | do not wait for the TV when a title is late |
| SHOW FPS | speed of the game and data written to the drive |

## Limits

- Hardly any sound in retail games, no networking and no GamePad picture.
- Lighting is simpler than on a Wii U.
- Minecraft can crash with a red screen on a real Wii, most likely while it makes a new world.
- Games not listed above are untested.

## How it works

| Wii U | On the Wii |
|---|---|
| Main CPU core | runs natively |
| Other two cores | take turns on the same CPU |
| Operating system | rewritten system calls |
| Graphics | shaders compiled to PowerPC code; triangles and textures on the Wii's GPU |
| Memory | `armboot.bin` replaces IOS, which leaves 87 of 88 MB free; the rest is compressed and swapped to USB |

## Build

Needs devkitPPC, devkitARM, libogc 3, libfat, ppc-zlib, ppc-zstd and the wut headers.

    make bootmii               # ppcboot.elf + starlet/armboot.bin
    make                       # boot.dol for the Homebrew Channel, homebrew only
    make -C starlet OC=1       # starlet/armboot-945.bin: overclocks to 945 MHz

**The overclock can damage your Wii** and has never been run on a real one. Tests are in `tests/`, the emulator setup in `tools/pair`.

## Credits

- The built-in font is a renamed subset of Liberation Sans, SIL Open Font License 1.1 (`LICENSE-font.txt`).
- `source/fat/` is [FatFs](http://elm-chan.org/fsw/ff/) by ChaN and [libdvm](https://github.com/devkitPro/libdvm) by fincs, with exFAT switched on.
- The menu follows [nullDC4Wii](https://github.com/BenoitAdam94/nullDC4Wii) (MIT, (c) BenoitAdam94).
- `starlet/` contains code from [mini](https://github.com/fail0verflow/mini), GPL v2 (`starlet/COPYING`).
- Switching on the USB hardware follows [starstruck](https://github.com/DacoTaco/starstruck) by DacoTaco, GPL v2.
- The overclock in `starlet/oc/` is from [WiiOverclock](https://github.com/Wack0/WiiOverclock) by Wack0, GPL v2.
