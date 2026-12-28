# image — SD image, firmware, config.txt, integration tests, QA

Owner: image agent. Paths: `tools/` (except `build.py`, `emu/`), `config/`, `tests/integration/`,
`Makefile`, `README.md`, `docs/{BUILD,FLASHING,USAGE,STATUS}.md`.

## What it provides

| file | purpose |
|---|---|
| `tools/fetch_firmware.py` | downloads pinned (commit + size + SHA-256) Raspberry Pi boot firmware, CYW43436/43436s/43430 WiFi firmware, BT `.hcd` patches, licence texts and the reading model chibi-yomi and the voice model chibi-tts (group `models`) into `tools/cache/firmware/` (gitignored, never committed) |
| `tools/gen_music.py` | synthesises 4 CC0 test tracks (WAV 44.1k, FLAC, MP3 128k, 440 Hz WAV 48k) into `tools/cache/music/` (FLAC/MP3 via ffmpeg or flac/lame) |
| `tools/mkimage.py` | `--emu` → `<build>/sd.img` (power-of-two size for QEMU; `--keep` only replaces `kernel8.img` in an existing image); `--release` → `build/release/{sdcard/, *-sdcard.zip, *-sd.img, SHA256SUMS}`; host helpers `sd_read/sd_list/sd_write` |
| `config/config.txt` | firmware config for bare metal + battery on the CM0 (commented line by line) |
| `config/settings.ini` | default `/system/settings.ini` |
| `config/sd-README.txt` | `/README.txt` on the card (EN + JA) |
| `tools/qa.py` | QA round: strict + normal build, host tests, integration tests → `docs/STATUS.md` |
| `tests/integration/` | `run_all.py` + `test_*.py`: 30 tests — build, boot (time, headless, initcalls, CZ_SELFTEST), shell (serial, line edit), sd (mount incl. LFN/Japanese names, write), settings persistence, ui (launcher + every app screenshot, music playing, terminal), audio (WAV/MP3/FLAC non-silent, 440 Hz), power (idle CPU, dim/sleep/wake, battery, music during display sleep), net (DHCP, ping, DNS), ssh (OpenSSH key+password login, guest client), wifi (scan, connect), bt (scan) |
| `Makefile` | `all strict image release run console emu test test-quick hosttest selftest firmware music clean help` (`run/console/emu` keep an existing `sd.img`) |

## SD card layout (contract for other modules)

MBR, partition 1 = FAT32 LBA (type 0x0C) starting at **LBA 2048 (1 MiB)**, to the end of the card,
volume label `CARDPUTER`, 2 KiB clusters at 256 MiB. Mounted by the storage module at `/sd`.

```
/bootcode.bin /start_cd.elf /fixup_cd.dat /start.elf /fixup.dat /start_x.elf /fixup_x.dat
               /LICENCE.broadcom   GPU firmware (with `start_x=1` in config.txt the full
               VPU firmware start_x.elf boots: hardware H.264 decode, see docs/modules/vc.md)
/config.txt /kernel8.img /README.txt
/firmware/brcm/brcmfmac43436s-sdio.bin  brcmfmac43436s-sdio.txt  brcmfmac43436s-sdio.nolpo.txt
               brcmfmac43436-sdio.bin   brcmfmac43436-sdio.txt   brcmfmac43436-sdio.nolpo.txt  brcmfmac43436-sdio.clm_blob
               brcmfmac43430-sdio.bin   brcmfmac43430-sdio.txt   brcmfmac43430-sdio.clm_blob
               BCM43430A1.hcd  BCM43430B0.hcd  BCM4343A2.hcd
/firmware/licenses/LICENCE.broadcom LICENSE.synaptics LICENCE.cypress LICENCE.broadcom-bcm43xx
/system/settings.ini      defaults: display.brightness=60 power.dim_s=20 power.sleep_s=60 audio.volume=50
                          wifi.enabled=1 wifi.autoconnect=1 bt.enabled=0 bt.name=Cardputer ssh.enabled=1
                          ssh.password=cardputer time.tz_offset_min=540 time.tz_min=540 (JST) time.24h=1
                          ('#' comment lines!)
/system/version.txt       "CardputerOS <ver>", build time, kernel sha256
/system/fonts/DejaVuSansMono.ttf DejaVuSans.ttf DejaVuSans-Bold.ttf LICENSE-dejavu.txt
                          scalable fonts for the HDMI desktop (tools/fetch_firmware.py group `fonts`)
/system/ssh/              (empty; authorized_keys when mkimage --authorized-keys is used)
/music/01-arpeggio.wav 02-chords.flac 03-chiptune.mp3 04-tone440.wav LICENSE.txt
/apps/<id>.elf            ELF apps from build/<dir>/elfapps (docs/modules/elf.md)
/apps/data/chimera/chibi-yomi-int4.gguf words.tsv LICENSE-chibi-yomi.txt
/system/models/chibi-tts-int4.gguf LICENSE-chibi-tts.txt
                          the Japanese reading and voice models (group `models`; left out with --no-models or --no-firmware,
                          and so not in the images that CI publishes).
                          The integration tests' cards have them only with `sd_image(models=True)`
```

**WiFi firmware choice** (what Raspberry Pi OS does): the CM0 board (`raspberrypi,0-compute-module`)
maps `brcmfmac43430-sdio` to **`brcmfmac43436s-sdio.bin` + `brcmfmac43436s-sdio.nolpo.txt`** (no
external LPO, no CLM blob). The wifi driver loads from `/sd/firmware/brcm` (setting `wifi.fw_dir`),
trying 43436, then 43436s, then 43430; BT loads `/sd/firmware/brcm/<name>.hcd`. Chips that report 43430 rev ≥ 2 (= 43436, "43430b0") use
`brcmfmac43436-sdio.bin` + `.txt` + `.clm_blob`. 43430A1 (rev 1 on Pi 3B/Zero W) uses
`brcmfmac43430-sdio.*`. BT: pick the `.hcd` matching the controller name from HCI Read Local Name
(`BCM43430A1`, `BCM43430B0`, `BCM4343A2`, `BCM4343A2-0071`).

## config.txt highlights
`arm_64bit=1`, `kernel=kernel8.img`, `gpu_mem=64` + `start_x=1` (the full VPU firmware
`start_x.elf`/`fixup_x.dat`: VideoCore RAM 0x1C000000-0x20000000, ARM RAM ends at 0x1C000000 -
H.264 and the VCHIQ transport need it; see docs/modules/vc.md), `enable_uart=1`
(mini UART console GPIO14/15; pins core clock), `core_freq=250`/`core_freq_min=250` (fixed APB clock
for SPI0/BSC1/mini UART dividers), `arm_freq=1000`, `arm_freq_min=600`, `force_turbo=0`,
`initial_turbo=0` (the firmware leaving its boot turbo stalled a running USB transfer), `disable_splash=1`, `boot_delay=0`, `force_eeprom_read=0`, `ignore_lcd=1`,
`camera_auto_detect=0`, `display_auto_detect=0`, HDMI on hot-plug (no `hdmi_ignore_hotplug`; the kernel
shows its own planes and powers the output down when unused, see hdmi.md), `disable_overscan=1`,
CEC ignored, `enable_tvout=0`, `max_framebuffers=0`, `avoid_warnings=1`. `arm_boost` is Pi 4-only and not used. QEMU ignores config.txt.

## Testing (how this module was tested)
```
python3 tools/fetch_firmware.py && python3 tools/fetch_firmware.py --verify
python3 tools/mkimage.py --emu -B build/image      # then boots with czrun --sd; mdir/mtype check contents
python3 tools/mkimage.py --release -B build/image
python3 tests/integration/run_all.py --build       # whole suite, artifacts in build/test-artifacts/
python3 tools/qa.py                                # QA round + docs/STATUS.md (host suites run with KERNEL=build/image/kernel8.img)
```

## Known limitations / TODO
* The release `.img` is 256 MiB (`--size` to change); for full card capacity format the card FAT32 and
  copy `sdcard/` (or the zip) instead — see docs/FLASHING.md.
* The real-device boot (config.txt, firmware on a real CM0) could not be tested here (no hardware).
* Integration tests detect features by symbols/shell commands in `build/image/kernel8.map` and SKIP
  what has not landed; apps are opened with `app <id>`, settings via `cfg set/get` (fallback `set/get`).
* `tests/integration/czlib.py` replaces czrun's serial reader with an incremental UTF-8 decoder until
  czrun has one (requested in docs/requests/emu.md); otherwise Japanese output turns into U+FFFD.
* The default time zone is JST (540); users elsewhere change it in Settings > Date & time.
