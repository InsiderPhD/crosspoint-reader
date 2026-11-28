# Onyx BOOX Picco (experimental)

The Picco (SDK name "Onyx Picco / BOOX Tiles") is an ESP32-S3 e-reader with a
3.97" 800x480 panel, touch, two side keys, a warm/cool frontlight and a slide
switch (no front or home buttons). It builds as its own binary, `[env:picco]`, and runs the X4 Pro's
Full Touch UI.

## Before you flash: back up the stock firmware

**Onyx's firmware cannot be downloaded anywhere.** Once you overwrite it, the
only way back is a dump of your own device taken *before* the first flash.

`pio run -e picco -t upload` does this for you: `scripts/flash_backup.py` reads
the whole 16 MB chip to `device-backups/picco-<mac>.bin` before the first
upload to each device, and refuses to upload if that read fails. Later uploads
see the file and skip the read. Copy the file somewhere safe. It is gitignored,
because it contains Onyx's firmware: never commit or share it.

If you flash with anything other than that pio command, take the backup by hand:

```sh
esptool.py --chip esp32s3 --baud 921600 read-flash 0 0x1000000 picco-stock.bin
```

Restore it with `esptool.py --chip esp32s3 write-flash 0 picco-stock.bin`.

`FLASH_BACKUP_SKIP=1 pio run -e picco -t upload` uploads without a backup. Only
use it if you already have one.

## Getting into download mode

esptool normally resets the Picco into the ROM bootloader over USB on its own.
GPIO0, the usual BOOT strap, is a power-rail enable on this board with no button
on it. If `esptool.py --chip esp32s3 chip-id` cannot connect, try again with
the device in a different state (awake on its home screen, or charging while
off). Check `espefuse.py --chip esp32s3 summary` before the first flash:
`SECURE_BOOT_EN` must be off and `SPI_BOOT_CRYPT_CNT` 0, or a self-built image
will not boot.

## Partition layout: two app slots

`partitions_picco.csv` is Onyx's stock partition table (read from a retail
unit, via upstream CrossPoint) with its single 14.4 MB `app` slot split into
two OTA slots of about 7.2 MB each. NVS, otadata, the `safeboot` recovery
partition, spiffs and coredump keep their stock offsets.

| Partition | Offset | Size |
| --- | --- | --- |
| `safeboot` (Onyx recovery) | `0x20000` | 768 KB |
| `app0` (ota_0) | `0xE0000` | 7.19 MB |
| `app1` (ota_1) | `0x810000` | 7.25 MB |

With two slots the Picco updates itself like the other boards: **Check for
updates**, **SD firmware update** and the Down+Power recovery boot write the
new firmware into the other slot and switch to it.

### Moving a Picco to the two-slot table (once)

A Picco on Onyx's stock table, or flashed with an earlier build of this fork,
has one app slot. It runs this firmware fine but hides the update rows, because
the only place to write an update is over the running app. Move it once with a
full flash:

```sh
pio run -e picco-relayout -t upload
```

It writes the Arduino bootloader, the two-slot partition table, otadata
selecting `ota_0` and the app. NVS keeps its offset, so settings should
survive. It cannot bring back Onyx's bootloader or `safeboot` image: only a
backup can, so take the backup first (the command does it for you on the first
upload to each device).

### Everyday USB uploads

`pio run -e picco -t upload` (through `scripts/app_only_upload.py`) writes the
app into `ota_0` at `0xE0000` and otadata selecting `ota_0`, and leaves the
bootloader, partition table, NVS and `safeboot` alone. The otadata write matters
after an OTA or SD update, when the device is booting `ota_1`.

The CrossPoint web flasher (crosspointreader.com/install) also works on either
table: for the Picco it reads the partition table from the device and writes
the app into whichever slot is booting.

## Controls

The Picco has no home button and no front keys: Power, Up and Down, the
touchscreen and the slide switch.

- **In a book, a single tap of Power opens the book menu** (its Home row leaves
  the book). This is the Picco's default for Reader Controls > Power Short Press.
- **Swipe up from the bottom edge** goes Home outside a book. Inside one it runs
  the Home Button Short Press action.
- **Slide Switch** (Reader Controls) is bound to an on/off function: Frontlight,
  Dark, Status or Disable Page-Turn Gestures. The switch's position sets it.
- Reader Controls always keeps at least one reachable control on the book menu,
  Home or File Browser. A pick that would remove the last one is refused, and a
  settings file with none (for example one copied from an X4 Pro) gets Power
  short press set back to the book menu at boot.

## Status

Built against the freeink-sdk Picco profile, with upstream CrossPoint's Picco
work ported (charger setup, stock partition offsets, slide switch, plugged-in sleep with a
charge strip, touch-controller sleep). Unverified on hardware:

- **Swipe directions.** Assumed to share the tap frame
  (`MappedInputManager::processTouchInput`).
- **GPIO5.** Not a button: it reads active whenever a magnet sits on the back
  (a magnetic stand or cover), so it is a hall sensor. It was carried as Confirm
  until 2026-11-27, when a stand made Power open the RAM investigator, blocked
  sleep and turned page presses into the long-press-Confirm action. It is now
  unassigned; a cover/dock sensor built on it is a possible follow-up.
