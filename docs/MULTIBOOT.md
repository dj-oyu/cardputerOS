# CardputerOS + Slim Linux Multiboot (M6)

CardputerOS can share a single microSD card with an existing Raspberry Pi OS (slim Linux) installation without risking a bricked device. Switching between OSes uses the Raspberry Pi GPU firmware's one-shot `tryboot` mechanism, formally verified against arbitrary power loss in `formal/ab_boot.qnt`.

## Partition & Boot Layout

| Partition | Filesystem | Contents |
|---|---|---|
| Partition 1 | FAT32 | `/` = CardputerOS (`bootcode.bin`, `start_x.elf`, `fixup_x.dat`, `config.txt`, `os.txt`, `kernel8.img`, `kernel8b.img`, `linux.txt`); `/linux/` = complete original Linux boot partition (`kernel8.img`, `initramfs8`, DTBs, `overlays/`, `cmdline.txt`) |
| Partition 2 | ext4 | Unmodified Linux rootfs (all existing user data, packages, and `PARTUUID` preserved) |

Because `linux.txt` sets `os_prefix=linux/`, the Raspberry Pi firmware loads the Linux kernel, initramfs, device tree, overlays, and `cmdline.txt` entirely from `/linux/` with zero filename collisions against CardputerOS.

## Anti-Bricking Guarantees (`formal/ab_boot.qnt`)

1. **`os.txt` and `config.txt` are never modified** when switching to Linux. CardputerOS always remains the power-on default.
2. **`boot linux` refuses to run** if a CardputerOS A/B trial update is pending (`!trialPending`) or if `/sd/linux.txt` / `/sd/linux/kernel8.img` is missing (`linuxOk`).
3. **`boot linux` copies `/sd/linux.txt` -> `/sd/tryboot.txt`**, syncs FAT32, sets the firmware's one-shot `MBOX_SET_REBOOT_FLAGS` (`tryboot`) flag, and reboots.
4. **Any power cycle, hang, or normal Linux `sudo reboot`** clears the one-shot `tryboot` flag and returns cleanly to CardputerOS.

## Switching Commands

- **Check readiness (CardputerOS shell)**:
  ```
  boot status
  ```
- **Boot into Linux once (CardputerOS shell)**:
  ```
  boot linux
  ```
- **Return to CardputerOS (from Linux)**:
  ```bash
  sudo reboot
  ```
- **Stay in Linux across a reboot (from Linux)**:
  ```bash
  sudo reboot "0 tryboot"
  ```

## Linux updates and `/linux/`

Linux must not mount the root of partition 1 as `/boot/firmware`: a kernel update would then overwrite CardputerOS's `kernel8.img` and `config.txt`, and leave the kernel that really
boots, in `/linux/`, old. Mount the partition elsewhere and bind its `linux/` folder (`/etc/fstab`, with the PARTUUID of the card):

```
PARTUUID=xxxxxxxx-01   /boot/cardputer  vfat  defaults,nofail  0  2
/boot/cardputer/linux  /boot/firmware   none  bind,nofail,x-systemd.requires-mounts-for=/boot/cardputer  0  0
```

The files of CardputerOS are then under `/boot/cardputer` in Linux. The GPU firmware (`start*.elf`, `fixup*.dat`, `bootcode.bin`) in the root serves both systems; updates of it land in
`/linux/`, where nothing reads them. The firmware reads Linux's settings from `/linux.txt`: after a change of `/boot/firmware/config.txt`, write it again, `os_prefix=linux/` first.

A card can also be converted in place from the running Linux (run 90 in [HW_BRINGUP.md](HW_BRINGUP.md)): copy the boot files to `/linux/`, add those of the release folder below, change
`/etc/fstab`, and put `kernel8.img` and `config.txt` in place last. Make an image of the whole card first.

## Files of CardputerOS

Make the release folder with `examples/zclaw/image.py`. It calls `tools/mkimage.py` and adds what that leaves out: the avatars' pictures and models (`/layers`), their scripts with
compiled copies, and the chat (`/zclaw`). With `mkimage.py` alone the home screen has no avatar.

```bash
python3 examples/zclaw/image.py --release --no-img -B build/<task> -o build/<task>/release     # needs QEMU and mtools; --no-precompile without
```

A card that is already in use gets them over USB: [examples/zclaw/README.md](../examples/zclaw/README.md), "起動と設定". Restart afterwards: the home screen reads them only when it starts. An update package (`.czu`) does not contain them.

## Building a Multiboot Image

On Linux or WSL2 (as root):

```bash
sudo tools/mkmultiboot.sh \
    --linux-img /path/to/existing-linux.img \
    --cz-files  build/<task>/release/sdcard \
    --out       /path/to/cardputer-multiboot.img
```

The script copies the source Linux image (preserving the MBR Disk Signature / `PARTUUID` and Partition 2 ext4 byte-for-byte), moves the Linux boot files into `/linux/`, generates `/linux.txt`, installs CardputerOS with all files of the release folder into the FAT32 root, and verifies both partitions with `fsck.vfat -n` and `e2fsck -fn`.
