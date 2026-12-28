# Installing CardputerOS on the Cardputer Zero

The Cardputer Zero boots from its micro-SD card (Raspberry Pi CM0: the GPU boot ROM reads
`bootcode.bin` from the first FAT partition). CardputerOS needs nothing but a FAT32 partition with the
files of `build/release/sdcard/`.

> ⚠️ Writing an image erases the card. Back up the card first (e.g. the stock Linux system).
> CardputerOS does not touch other partitions when you use method B.

Build the release first:

```sh
make release          # -> build/release/  (downloads the firmware on first use)
```

Or download the same files: GitHub Actions builds them for every push to `main` (Actions > build, the
run's artifact `cardputeros-<date>-<commit>`), and a tag `v*` publishes them as a release. There the
image is compressed (`cardputeros-<ver>-<date>-sd.img.xz`); `SHA256SUMS` lists the image before and
after compression. Raspberry Pi Imager and balenaEtcher write the `.img.xz` as it is; for `dd`, unpack
it first with `xz -d`. The run also keeps `kernel8.img` and `kernel8.elf` (for `tools/symbolize.py`).

## Method A — flash the image (simplest)

`build/release/cardputeros-<ver>-<date>-sd.img` is a complete 256 MiB card image (MBR + FAT32).
The rest of the card stays unused (use method B to get the full capacity for music).

* **Raspberry Pi Imager**: *Choose OS → Use custom* → select the `.img` → choose the card → *Write*.
* **balenaEtcher**: *Flash from file* → the `.img` → card → *Flash*.
* **macOS (command line)**:
  ```sh
  diskutil list                         # find the card, e.g. /dev/disk4 (check the size!)
  diskutil unmountDisk /dev/disk4
  sudo dd if=build/release/cardputeros-*-sd.img of=/dev/rdisk4 bs=4m status=progress
  diskutil eject /dev/disk4
  ```
* **Linux**: `sudo dd if=build/release/cardputeros-*-sd.img of=/dev/sdX bs=4M conv=fsync status=progress`

## Method B — copy files onto a FAT32 card (full capacity)

1. Format the card as **FAT32 with an MBR partition table** (macOS Disk Utility: *MS-DOS (FAT)*,
   scheme *Master Boot Record*; Windows: cards > 32 GB need a FAT32 tool such as Rufus or
   `guiformat`; Linux: `mkfs.vfat -F 32`).
2. Copy **the contents** of `build/release/sdcard/` (or unzip `cardputeros-*-sdcard.zip`) to the root
   of the card, so that `config.txt` and `kernel8.img` are at the top level.
3. Eject the card safely.

## First boot

Insert the card and switch the Cardputer Zero on. The Raspberry Pi firmware needs about 2 s, then
CardputerOS shows the launcher. If the screen stays dark:

* Connect a 3.3 V USB-serial adapter to GPIO14 (TX) / GPIO15 (RX), 115200 8N1: CardputerOS prints its
  boot log there (`enable_uart=1`). Set `uart_2ndstage=1` in `config.txt` to also see the firmware's log.
* Check that the card is FAT32 (not exFAT) and that `bootcode.bin`, `start_x.elf`, `fixup_x.dat`,
  `config.txt` and `kernel8.img` are in the root directory.

Before the first boot you may want to edit `system/settings.ini` on the card from your PC: the
defaults are SSH on with password `cardputer` (**change `ssh.password`**, or set `ssh.enabled=0`),
WiFi on, Bluetooth off and the Japan time zone (`time.tz_offset_min=540` and `time.tz_min=540`,
minutes east of UTC — change both, e.g. 0 for UTC, 60 for CET, -300 for US Eastern; the Settings app
changes both for you). For SSH key login put your public key into `system/ssh/authorized_keys`.

## Updating

`make release` also writes `build/release/cardputeros-<ver>-update.czu`. Install it **over USB, no
card reader needed** — fail-safe: the new version is written next to the old one and tried once; if it
crashes or hangs, the old version comes back by itself ([modules/update.md](modules/update.md)).

1. Cardputer Zero: USB switch → **Slave**, connect the **right USB-C port** to the PC.
2. Launcher → **USB** → *Connect to PC* (or `usb drive` in the Terminal). The card appears on the PC
   as the drive `CARDPUTER`.
3. PC: `python3 tools/usbupdate.py build/release/cardputeros-<ver>-update.czu` (finds the drive,
   copies, verifies, ejects) — or copy the `.czu` file to the drive by hand and eject it.
4. The device mounts its card again and asks *Update CardputerOS 0.1 → 0.2?* → **Yes**. It writes,
   verifies and restarts; ~10 s after the new version is up it is kept ("Updated to …").

The same works with a card reader: put the `.czu` file into the card's root (or `update/`); the device
offers it at the next boot. Shell: `update status | check | apply [FILE] | rollback`.

Card layout: slot A = `kernel8.img`, slot B = `kernel8b.img`; `os.txt` (included at the end of
`config.txt`) selects the slot. **Recovery from a PC**: open `os.txt` and set
`kernel=kernel8.img` (or `kernel=kernel8b.img`) — or delete `os.txt` to boot `kernel8.img`.

Copying a new `kernel8.img` by hand still works (also set `os.txt` to `kernel=kernel8.img`); keep
`system/` — it holds your settings and the SSH host key. Firmware files only need updating when
`tools/fetch_firmware.py` pins new versions.

**The Japanese reading model** is not in the published images, only on cards you build yourself. To add it to any card, run
`python3 tools/fetch_firmware.py --only models` in a checkout and copy the files of `tools/cache/firmware/models/` to
`apps/data/chimera/` on the card. Without it CHIMERA reads kana only.

## Going back to Linux

Re-flash the stock M5Stack image, or keep the Linux card and use a second card for CardputerOS.

## Licences of the firmware on the card

The boot firmware (Broadcom/Raspberry Pi licence) and the WiFi/Bluetooth firmware (Synaptics / Cypress
licences) are redistributable binaries; their licence texts are copied to the card root
(`LICENCE.broadcom`) and to `firmware/licenses/`. They are downloaded by `tools/fetch_firmware.py` and are
not part of the CardputerOS source tree. On a card you build, the Japanese reading model chibi-yomi (Apache-2.0) comes the
same way, with its licence next to it in `apps/data/chimera/`.
