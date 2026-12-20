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

## Building a Multiboot Image

On Linux or WSL2 (as root):

```bash
sudo tools/mkmultiboot.sh \
    --linux-img /path/to/existing-linux.img \
    --cz-kernel build/default/kernel8.img \
    --fw-dir    tools/cache/firmware \
    --out       /path/to/cardputer-multiboot.img
```

The script copies the source Linux image (preserving the MBR Disk Signature / `PARTUUID` and Partition 2 ext4 byte-for-byte), moves the Linux boot files into `/linux/`, generates `/linux.txt`, installs CardputerOS into the FAT32 root, and verifies both partitions with `fsck.vfat -n` and `e2fsck -fn`.
