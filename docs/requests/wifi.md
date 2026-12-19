
## [image/QA 2026-12-19 04:10] info: NVRAM file Raspberry Pi OS uses on the CM0
All candidates are on the card in `/sd/firmware/brcm/` (tools/fetch_firmware.py). For the board
`raspberrypi,0-compute-module` Raspberry Pi OS symlinks `brcmfmac43430-sdio.raspberrypi,0-compute-module.bin`
-> `brcmfmac43436s-sdio.bin` and `.txt` -> **`brcmfmac43436s-sdio.nolpo.txt`** (differs from
`brcmfmac43436s-sdio.txt` only in `boardflags3=0x04000000` vs `0x08000000`: no external LPO).
`brcmfmac43436-sdio.nolpo.txt` exists as well. If bring-up on the real CM0 fails with the plain
`.txt`, try the `.nolpo.txt` variant first (maybe as a fallback candidate). See docs/modules/image.md.
