# WiiU4Wii

WiiU4Wii runs Wii U software and games natively on the original Nintendo Wii. The Wii U's main CPU is from the same PowerPC family as
the Wii's, so game code is ran natively instead of being interpreted; the operating system, the
other two CPU cores and the graphics chip are emulated.

Current version: **alpha 0.002**. Download: [Releases](https://github.com/geoticraft-cyber/WiiU4Wii/releases)

| | |
|---|---|
| ![World map](screenshots/nsmbu-map.png) | ![Acorn Plains-1](screenshots/nsmbu-level-1.png) |
| ![Minecraft](screenshots/minecraft-1.png) | ![Minecraft](screenshots/minecraft-2.png) |
| ![Dynamismal](screenshots/dynamismal-2-level1.png) | ![Space Game](screenshots/spacegame-2-play.png) |

## FPS

| Game | FPS | State |
|---|---|---|
| Dynamismal (homebrew) | **60** | playable |
| Space Game (homebrew) | **30** | playable |
| New Super Mario Bros. U, first level | **12** | runs, slow |
| New Super Mario Bros. U, world map | **1.5** | runs, too slow to play |
| Minecraft: Wii U Edition, menus | **19** | usable |
| Minecraft: Wii U Edition, tutorial world | **2 to 3** | runs, too slow to play |

These statistics were measured in a custom build of the Dolphin emulator that combined **Ironic**, a Starlet emulator. WiiU4Wii currently does not work on a real Wii; this will be fixed in the next update.

## New in 0.002

- Minecraft: Wii U Edition starts: menus, inventory and the tutorial world work.
- New Super Mario Bros. U: the first level is drawn at 12 FPS instead of 1.8, the world map at 1.5 instead of 0.5.
- Scenery is kept on the Wii's GPU and only moved, instead of being worked out again for every picture.
- Minecraft's terrain goes to the Wii's GPU straight from the game's memory, up to 950,000 corners a picture.
- 12 MB more RAM for games: game code can be swapped too, and unused memory of the emulator goes to the game.
- Swapping reads less than half as much from USB and reads ahead, so loading waits about a quarter less.
- Fixed: a loading thread could be locked out for good, games could run 10% too fast, and the swap could damage
  its own list of free memory when RAM was full.

## What you need

- A Wii with [BootMii](https://bootmii.org/) installed to an SD card
- A GameCube controller (Wii Remotes do not work in this version)
- The latest version of WiiU4Wii
- For retail games: a USB 2.0 drive with more than 1 GB free, and a decrypted copy you made of a game
  you own. Provide your own game files.
  
## Installation

1. **Back up** `armboot.bin` and `ppcboot.elf` from `sd:/bootmii/`, if they are there.
2. Copy the two files from the release to `sd:/bootmii/`. Always use both from the same version.
3. Put titles in `sd:/wiiu/apps/<name>/`: a `.wuhb` or `.rpx`, or for retail games the folders `code`,
   `content` and `meta`. `tools/wua.py game.wua -x out` unpacks a `.wua`.
4. Create `sd:/wiiu/save/` for saves.
5. Start BootMii. For retail games press **Y** in the menu to make the swap file (1024 MB, on USB).

To get BootMii's own menu back, restore your two files. Use this at your own risk: if BootMii is only
installed as an IOS, keep the Homebrew Channel as your way back. Swapping wears flash drives.

## Controls

| | GameCube pad |
|---|---|
| A, B, X, Y, D-pad, stick | the same |
| + | Start |
| ZL, ZR | L, R |
| L, R | Z + L, Z + R |
| Right stick | C stick |
| Switch TV / GamePad picture | Z |
| Quit | Start + Z |

In the menu: D-pad and A to choose, B to go back, X for SD / USB, Y for the swap file, L + R to exit.

## Options

Kept for each title. The defaults are fine for most.

| Option | |
|---|---|
| DRAW | how often a picture is drawn; the game goes on in between |
| RESOLUTION | of shadows and reflections |
| SWAP | off, auto or force |
| CATCH UP | a title that is late does not also wait for the TV |
| SHOW FPS | game frames per second, including those that are not drawn |

## How it works

| Wii U part | Here |
|---|---|
| Main CPU core | Runs natively on the Wii's CPU |
| Other two cores | Take turns on the same CPU (`sched.c`) |
| Operating system | About 300 calls rewritten (`hle_*.c`) |
| Graphics, homebrew | Mapped straight to the Wii's GPU (`hle_gx2.c`) |
| Graphics, retail games | Vertices and lighting on the CPU, with shaders compiled to PowerPC code (`latte.c`, `latte_jit.inc`); triangles and textures on the Wii's GPU (`latte_gx.inc`) |
| Memory | `armboot.bin` replaces Nintendo's IOS, which leaves 87 of the Wii's 88 MB free. The rest is compressed in RAM and swapped to USB (`vm.c`, `cpage.c`) |

## Limits

- Lighting in retail games is worked out at the corners of triangles, so fine light effects are missing.
- Only two retail games are tested: New Super Mario Bros. U (EU), whose first level has not been finished, and
  Minecraft: Wii U Edition without updates, in the tutorial world only.
- Entering a level takes about 15 s, and the screen can be grey for a moment.
- No networking, no GamePad picture in retail games, hardly any audio there.

## Build

Needs devkitPPC, devkitARM, libogc 3, libfat, ppc-zlib and the wut headers.

    make bootmii    # ppcboot.elf + starlet/armboot.bin
    make            # boot.dol: for the Homebrew Channel, with Wii Remotes, homebrew only
    make bootmii SOFTDRAW=1    # development: adds software drawing, a slow reference picture (make clean first)

### Overclock to 945 MHz (optional, at your own risk)

    make -C starlet OC=1    # starlet/armboot-945.bin: use it as armboot.bin, with a ppcboot.elf built from the same source

Raises the Wii's system clock from 243 to 315 MHz, so the CPU runs at 945 MHz instead of 729. **It can damage
your Wii, and it has never been run on a real one from this project**, only imitated in the emulator. It is for
newer Wiis (RVL-CPU-40 and later); on others the clock is left alone. To undo it, put the normal `armboot.bin` back.

Tests are in `tests/`, the emulator setup in `tools/pair`.

## Credits

- The menu follows [nullDC4Wii](https://github.com/BenoitAdam94/nullDC4Wii) (MIT, (c) BenoitAdam94).
- `starlet/` contains code from [mini](https://github.com/fail0verflow/mini), GPL v2 (`starlet/COPYING`).
- The overclock in `starlet/oc/` is from [WiiOverclock](https://github.com/Wack0/WiiOverclock) by Wack0, GPL v2.
