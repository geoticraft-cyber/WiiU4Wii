# Dolphin + ironic, one Wii

Dolphin has no Starlet and [ironic](https://github.com/eigenform/ironic) has no
Broadway. With these patches they run as one console: RAM and the IPC mailbox
are shared files, and ironic's reset line starts and stops Dolphin's CPU.

    dolphin.patch   on dolphin-emu 66e461847b41
    ironic.patch    on eigenform/ironic b07fdfbbf731
    park.dol        parks Broadway until the Starlet side releases it (park.S)
    run.py          starts both, presses buttons, takes screenshots (needs Xvfb, xdotool, ImageMagick, mtools)

ironic gained a full ARMv5TE interpreter, SD and USB 2.0 (EHCI mass storage)
device models with fault injection, and a fix for MEM1 above 8 MB, which was
aliased onto the first 8 MB.

Disks have a speed, on the Wii's own clock: `WII_USB="MB/s,microseconds per command"`, `WII_SD` the same.
`WII_USB=40,230 WII_SD=10,500` is a USB SSD that reads 35 MB/s in 64 KB pieces. With `WII_DIRECT=1` Dolphin
reads and writes the disk images itself, which saves the time ironic's interpreter takes; the speed stays the same.

`WII_PAD=file` plugs a PS3 controller into ironic's USB 1.1 controller (OHCI) while that file exists: 16 bytes of
its report in hex, 128 = centre of a stick. The model stops the way Hollywood's does when work is added to a
finished control list, and drops 8 and 16-bit writes to uncached MEM2.

`WII_COLD=1` starts as from BootMii: the Bluetooth adapter stays away until the USB hardware has been switched on the way IOS does it.
