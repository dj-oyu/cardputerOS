# Requests from the radio hardware bring-up review (WiFi SDIO + BT UART, Dec 2026)

Scope of the review: drivers/wifi/**, drivers/bt/uart_hci.c, drivers/bt/bt_os_kernel.c, the radio headers
and host tests. What was fixed inside that scope is listed in docs/modules/wifi.md and docs/modules/bt.md
("Hardware bring-up checklist"). The items below are outside the scope.

## image (tools/fetch_firmware.py): add the CYW43439 WiFi files (high: without them a CM0 with a CYW43439 has no WiFi)
Raspberry Pi sells the CM0 with either a CYW43436s or a CYW43439. RPi-Distro/firmware-nonfree commit
"Add support for CM0s with CYW43439" maps `brcmfmac43439-sdio.raspberrypi,0-compute-module.{bin,txt,clm_blob}`
to `../cypress/cyfmac43439-sdio.*`. The SD image has no 43439 file at all, so `wifi on` on such a board stops
with "no firmware for chip 43439". The driver looks for `brcmfmac43439-sdio.*` first and then `cyfmac43439-sdio.*`
in `/sd/firmware/brcm`. Please add (pinned commit `323b1ec66b69c7b8f0f5cfa47e282d085b2e129e`, checked here):

| dest (under firmware/) | URL (U_NF +) | size | sha256 |
|---|---|---|---|
| `brcm/brcmfmac43439-sdio.bin` | `cypress/cyfmac43439-sdio.bin` | 229520 | `4130a8b89245a210633738dce32f811100bba3d6ae757b1b3aeed6998b0c8c93` |
| `brcm/brcmfmac43439-sdio.txt` | `cypress/cyfmac43439-sdio.txt` | 1438 | `d677deb9a3a39a6cc8f932d6a7c7c32971fa9878ad845c5d92d60c9768afe0e8` |
| `brcm/brcmfmac43439-sdio.clm_blob` | `cypress/cyfmac43439-sdio.clm_blob` | 3208 | `c5cdf90b0067efbc31e1cd67f6a26ef7a8214ce4e89efea4c4e2ec85a6e67ec6` |

Fetch them from `cypress/`. The files under `brcm/brcmfmac43439-sdio.*` are git symlinks, and raw.githubusercontent
returns only the link text for them. Licence: "cypress" (the same as the existing `brcmfmac43430-sdio.bin`). The NVRAM
has `boardflags3=0x04000000`, the internal-LPO setting, which is right for the CM0. Its BT patch `BCM4343A2.hcd` is
already on the card.

## image: optional, `brcm/SYN43430A1.hcd` (low)
bluez-firmware `synaptics/SYN43430A1.hcd` (46979 B, sha256 `55071227c94d86369d04f9aff3bbfd4197a78a53dc350295123e1a8b048bba8f`,
pinned BLUEZ commit) is the CYW43436s BT patch on the Zero 2 W (`BCM43430A1.raspberrypi,model-zero-2-w.hcd`).
For the CM0, bluez-firmware.links has no BCM43430A1 entry, so Raspberry Pi OS loads the generic `BCM43430A1.hcd`.
That file is already on the card, and the driver uses it first. SYN43430A1 is only a second choice if
BCM43430A1.hcd misbehaves on the device. Add it only if that happens.

## power / soc / board: never drive GPIO43 or GPCLK2 on this board (no change needed today)
`bcm2710-rpi-cm0.dts` (raspberrypi/linux rpi-6.12.y) names GPIO43 `EMMC_REENABLE_N`. On the Zero 2 W the same pin
is `WIFI_CLK` (GPCLK2, 32.768 kHz LPO). The CM0 radio has no external sleep clock, and Raspberry Pi OS loads the
`.nolpo` NVRAM (`brcmfmac43436s-sdio.raspberrypi,0-compute-module.txt -> brcmfmac43436s-sdio.nolpo.txt`). So
**no GPCLK2 setup is needed**. Driving GPIO43 as a clock output on the CM0 would toggle the eMMC re-enable line
instead. A grep on 2026-12-19 found that no module touches GPIO41-43 or CM_GP2 today. Please keep it that way.
Also keep GPIO41 (WL_REG_ON) and GPIO42 (BT_REG_ON) out of any boot-trim or "unused GPIO" parking: the radio
drivers own them.

## soc (uart0.c): confirm that the PL011 clock is 48 MHz on the device (medium)
BT runs at 3 Mbaud (`IBRD 1, FBRD 0` at 48 MHz). `cz_uart0_init` raises the UART clock to 48 MHz through the mailbox
when it is lower. If the firmware refuses, `cz_uart0_set_baud(3000000)` would land on a wrong divisor, and every
post-patch command would time out. Please log the final UARTCLK once at boot on the device.
