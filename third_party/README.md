# Third-party components

| Name | Version | URL | License | Added by |
|---|---|---|---|---|
| lwIP | 2.2.1 (STABLE-2_2_1_RELEASE) + 1 small TCP patch (third_party/lwip/PATCHES.md) | https://github.com/lwip-tcpip/lwip | BSD-3-Clause (third_party/lwip/COPYING) | net |
| Raspberry Pi boot firmware (bootcode.bin, start_cd.elf, ...) — downloaded by tools/fetch_firmware.py, not committed | raspberrypi/firmware@65b6a5a7 | https://github.com/raspberrypi/firmware | Broadcom binary redistribution licence (boot/LICENCE.broadcom) | image |
| CYW43436/43436s/43430 WiFi firmware + BCM4343x BT patches — downloaded, not committed | firmware-nonfree@323b1ec6, bluez-firmware@924fde7d | https://github.com/RPi-Distro/firmware-nonfree, https://github.com/RPi-Distro/bluez-firmware | Synaptics / Cypress binary licences (copied to firmware/licenses/ on the SD card) | image |
| Monocypher (X25519, Ed25519/SHA-512 from optional/monocypher-ed25519) | 4.0.2 | https://github.com/LoupVaillant/Monocypher | BSD-2-Clause OR CC0-1.0 (third_party/monocypher/LICENCE.md) | crypto |
| BearSSL aes_ct64 bitsliced AES core (adapted into lib/crypto/aes.c, notice kept in the file) | git master (2016 code) | https://bearssl.org/gitweb/?p=BearSSL;a=tree;f=src/symcipher | MIT | crypto |
| minimp3 (minimp3.h only) | git master 1e6bba12 (2026-12-18) | https://github.com/lieff/minimp3 | CC0-1.0 (third_party/minimp3/LICENSE) | music |
| dr_flac (dr_libs) | 0.13.5 | https://github.com/mackron/dr_libs | Public domain (Unlicense) OR MIT-0 (third_party/dr_libs/LICENSE) | music |
| stb_vorbis | 1.25 | https://github.com/nothings/stb | Public domain (Unlicense) OR MIT (third_party/stb_vorbis/LICENSE) | music |
| Spleen 8x16 bitmap font (converted to gui/gfx/fonts/font_8x16.c by gui/gfx/tools/genfonts.py) | git master (2026) | https://github.com/fcambus/spleen | BSD-2-Clause (gui/gfx/fonts/LICENSE-spleen.txt) | gui |
| DejaVu Sans Condensed: the digits and colon of the launcher clock, rendered to alpha masks in apps/launcher/assets.c by apps/launcher/tools/gen_assets.py | 2.37 | https://github.com/dejavu-fonts/dejavu-fonts | Bitstream Vera licence (permissive, MIT style); DejaVu changes public domain (apps/launcher/LICENSE-dejavu.txt) | apps |
| X11 misc-fixed 5x7, 6x9, 12x13ja bitmap fonts (converted to gui/gfx/fonts/font_5x7.c, font_6x8.c, font_ja12.c) | xorg/font/misc-misc master | https://gitlab.freedesktop.org/xorg/font/misc-misc | Public domain ("Public domain font. Share and enjoy.") | gui |
| musl libc: libm (lib/libc/math/, ~150 files, double+float) and the printf/scanf/strtod cores (lib/libc/printf.c, lib/libc/scan.c), adapted to a double-only build; each file names its origin | 1.2.5 | https://musl.libc.org (mirror https://github.com/kraj/musl tag v1.2.5) | MIT (lib/libc/math/COPYRIGHT) | libc |
| Arm optimized-routines: AArch64 memcpy/memmove, memset, memcmp, strlen, strchr, strcmp (lib/libc/arch/aarch64/) | v24.01 | https://github.com/ARM-software/optimized-routines | MIT OR Apache-2.0 WITH LLVM-exception (lib/libc/arch/aarch64/LICENSE) | libc |
| FatFs (ff.c, ffunicode.c; configuration in source/ffconf.h) | R0.16 (2025-07) | http://elm-chan.org/fsw/ff/ | FatFs licence (1-clause BSD style, third_party/fatfs/LICENSE.txt) | storage |
| MicroPython (subset: py/, extmod/, shared/{readline,runtime,timeutils}, lib/{re1.5,uzlib,crypto-algorithms}, oofatfs headers), unmodified; pinned and updated by tools/micropython.py (pin: third_party/micropython/CARDPUTER.json) | v1.29.0 (0fd6c573) | https://github.com/micropython/micropython | MIT (third_party/micropython/LICENSE; lib/ parts carry their own MIT/BSD/zlib notices) | python |
