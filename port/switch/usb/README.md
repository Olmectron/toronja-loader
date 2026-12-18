# usb/: a USB drive's files, read only

From nx2-flow (github.com/Olmectron/nx2-flow, `menu/source/usb/`), GPL-2.0-or-later, used by the Switch 2's build:

- `usbms_hs.c`: the console's `usb:hs` service, for one mass-storage drive.
- `usbms.c`: SCSI over Bulk-Only Transport, the drive's partition (whole disk, MBR or GPT), FatFs, and a small file API. The only
  change here: the names of files in parts (`Game.3ds.001`, ...) are a 3DS game's.
- `fatfs/`: FatFs R0.16 by ChaN (its LICENSE.txt), unchanged; `ffconf.h` sets it read-only (FAT32 and exFAT). No write command is
  ever sent to the drive.

The Switch 1's build uses libusbhsfs instead (`third_party/libusbhsfs`, its ISC part). `../usb_switch.cpp` puts either under the name
`usb:`, so the rest of the program opens `usb:/folder/Game.3ds` as it opens a file of the card.
