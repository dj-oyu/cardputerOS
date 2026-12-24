# wifi: WiFi manager, emulator backend, CYW43436 driver

Owner: wifi agent. Paths: `drivers/wifi/**`, `include/cz/wifi_manager.h`, `tests/host/wifi/**`.

| file | what |
|---|---|
| `drivers/wifi/manager.c` | `cz_wifi_*` API from `wireless.h` + `wifi_manager.h`: backend dispatch, saved networks, autoconnect, reconnect with backoff, radio parking, status cache for the UI |
| `drivers/wifi/wifi_cmd.c` | `wifi` shell command; `-D CZ_SELFTEST_WIFI` boot self test |
| `drivers/wifi/pv_wifi.c` | emulator backend (`CZ_PLATFORM_EMU`): drives the PV mailbox `struct czpv_wifi` |
| `drivers/wifi/cyw43/cyw43.c` | hardware backend (`CZ_PLATFORM_HW`): CYW43436 FullMAC bring-up, ioctls, events, scan, join, data path |
| `drivers/wifi/cyw43/sdio_emmc.c` | SDIO host on the Arasan "EMMC" controller (GPIO34-39 ALT3, IRQ 62) |
| `drivers/wifi/cyw43/cyw43_proto.c` | portable protocol layer (SDPCM, BCDC, BDC, events, escan, join state machine, NVRAM, EROM); host tested |

## Using it

```
wifi                       status (same as `wifi status`)
wifi on | off              user switch, persisted as wifi.enabled
wifi scan                  strongest first: ssid, channel, rssi, security
wifi connect <ssid> [pass] join; saved on success (omit pass to use the saved one)
wifi disconnect            stays disconnected until `wifi on`, `connect` or autoconnect
wifi restart               power the radio off and on (a fresh chip and firmware), then rejoin;
                           a join the AP ignores is retried in the background
wifi save [<ssid> [pass]]  save (no args: the current network)
wifi forget <ssid> | list
wifi ps on | off           802.11 power save while associated (wifi.powersave)
wifi info | debug <0-3>    driver / manager diagnostics, verbosity (wifi.debug)
wifi counters              the firmware's packet counters (HW): WLC_GET_PKTCNTS, the "counters"
                           iovar with names for the TX/RX error words, and the frames the host
                           handed over ("host: tx N frames, B bytes (pure TCP ACKs ...)")
wifi iovar <name> [value]  read or write a u32 firmware variable (HW, diagnosis; not saved)
```

Settings (`/sd/system/settings.ini`):

| key | default | meaning |
|---|---|---|
| `wifi.enabled` | 1 (shipped settings.ini: 0) | user switch; 0 = radio fully off |
| `wifi.autoconnect` | 1 | join saved networks unprompted (boot, `wifi on`); 0 = only re-join a network the user chose after it drops |
| `wifi.net.N.ssid` / `.pass` | - | saved networks, N = 0..7, most recently used first |
| `wifi.powersave` | 1 | PM2 while associated |
| `wifi.idle_off_s` | 120 | power the radio down after this long unconnected (0 = never) |
| `wifi.debug` | 0 | 1 = driver steps, 2 = + SDIO errors / fw verify, 3 = + every SDIO command |
| `wifi.country` | (fw default) | 2-letter regulatory country (HW) |
| `wifi.wl_on_gpio` | 41 | WL_REG_ON pin (HW). >= 128 means firmware expander GPIO (value - 128) |
| `wifi.sdio_mhz` | 25 | SDIO clock; > 25 enables SDIO high speed (50 MHz max) (HW) |
| `wifi.fw_dir` / `wifi.fw_name` | `/sd/firmware/brcm`, then `/sd/firmware` / auto | firmware location / base name override: `<name>.bin` + `.txt` (+ `.clm_blob`) tried first (HW) |
| `wifi.nvram` | auto | NVRAM file name in `wifi.fw_dir` that replaces the table's choice, e.g. `brcmfmac43436s-sdio.txt` on a board WITH an external 32 kHz LPO (HW) |
| `wifi.poll_ms` | 0 | poll the chip every N ms instead of using the SDIO card interrupt (HW debugging) |
| `wifi.mpc` | 1 | firmware `mpc`: radio off while not associated (HW) |
| `wifi.nudge` | 1 | write a harmless request when an ioctl answer is late (see "Requests left queued"), 0 = off (HW) |
| `wifi.ampdu_tx` | 0 | 1 = A-MPDU (802.11n aggregation) on send. The 43439 firmware then stops sending under many small frames; see "Sending stalls" (HW) |
| `wifi.btc_mode` | 1 | firmware `btc_mode`: share the antenna with Bluetooth. The 43439's NVRAM file says 0, and A2DP then stutters at times while WiFi is connected (HW run 39) |

API for other modules: `include/cz/wireless.h` (scan/connect/status/saved networks/autoconnect)
and `include/cz/wifi_manager.h` (status bar: `cz_wifi_status_cached()` never blocks,
`cz_wifi_status_seq()` changes on every state change, `cz_wifi_rssi_bars()`, `cz_wifi_strerror()`;
settings UI: `cz_wifi_set_enabled()`, `cz_wifi_saved_*`, `cz_wifi_last_scan()`).
Backends call `cz_wifi_register_backend()` at `CZ_INIT_DRIVER` and `cz_wifi_notify_link(false)` on
link loss. Data frames go through `cz_netdev_*` (net module): the HW driver registers `wlan0`;
in the emulator frames go over the PV net ring (`pv0`, net module) and the WiFi mailbox only
controls association.

## Manager behaviour

* Radio powered lazily (first scan/connect) and parked after `wifi.idle_off_s` unconnected.
* Boot (`CZ_INIT_NET` thread, starts after `CZ_INIT_APP`): if enabled and networks are saved,
  scan and join the strongest visible saved network (all saved ones are tried if the scan fails).
* Link loss: retry after 1 s, then backoff 5 s doubling up to 300 s; from 60 s the radio is parked
  between attempts. Errors that mean "no hardware" (`-ENODEV`) or "disabled" stop the retries.
  An AP that did not answer the authentication (`-EHOSTUNREACH`) is retried once after 1 s
  before the backoff starts (see the limitations).
* A user `wifi disconnect` is respected until an explicit `connect`, `wifi on` or autoconnect.
* A backend that reports a fault (`cz_wifi_notify_fault()`: the chip stopped sending or answering)
  gets its radio powered off and on, then the network is rejoined after 0.5 s. A fault within a
  minute of the last one waits 5 s, then 10 s, doubling up to 300 s, so a broken chip does not
  spin. `wifi restart` (`cz_wifi_restart()`) does the same on request. A join that fails after
  either is retried like after a link loss. `wifi info` shows "restarts after a fault N, last: why".

## Hardware driver (CYW43436 on the CM0) - what it does

Power: WL_REG_ON = **SoC GPIO41** (BT_REG_ON = GPIO42), as in the Raspberry Pi device trees for the
CM0 and Zero 2 W (`bcm2710-rpi-cm0.dts`, `bcm2710-rpi-zero-2-w.dts`); configurable via
`wifi.wl_on_gpio`. The GPU firmware leaves WL_REG_ON high at boot (Linux has no mmc-pwrseq for
these boards); the driver pulses it low for 20 ms on every power-on, which is a full chip reset.
Sleep clock: **the CM0 has no external 32.768 kHz LPO**. `bcm2710-rpi-cm0.dts` names GPIO43
`EMMC_REENABLE_N`; only the Zero 2 W routes GPCLK2 to the radio there (`WIFI_CLK`). The chip runs on its
internal LPO, selected by the `.nolpo.txt` NVRAM (`boardflags3=0x04000000`), exactly as Raspberry Pi
OS does for `raspberrypi,0-compute-module`. Nobody may drive GPIO43 as GPCLK2 on this board.

Bring-up: SDIO at 400 kHz (CMD0, CMD5 OCR 3.2-3.4 V, CMD3, CMD7), 4-bit bus, 25 MHz (or 50 MHz HS),
F1/F2 block sizes 64/512, ALP clock, EROM core scan (falls back to the known 43430 layout),
ARM CM3 halted, D11 + SOCRAM reset, 43430 bank 3 PDA cleared, firmware download over the
32 KB backplane window (CMD53 block mode, 511-block chunks), NVRAM condensed and written to the
end of RAM with its length token, ARM released, HT clock wait, mailbox handshake, F2 enabled,
card interrupt (SDIO IRQ via the Arasan controller) drives the `wifi-io` thread.
Firmware (`cyw_fw_candidates()`, first set whose `.bin` and NVRAM exist in `wifi.fw_dir`; the file
names are the Raspberry Pi OS ones (RPi-Distro/firmware-nonfree), and `tools/fetch_firmware.py` puts them on the card):

| chip id / rev (log line "chip N rev R") | part | firmware + NVRAM (+ CLM) |
|---|---|---|
| 43430 rev 1 | CYW43436s (CM0) | `brcmfmac43436s-sdio.bin` + `brcmfmac43436s-sdio.nolpo.txt`, then `.txt`, then the CYW43438 set `brcmfmac43430-sdio.*` |
| 43430 rev >= 2 | CYW43436 | `brcmfmac43436-sdio.bin` + `.nolpo.txt` (then `.txt`) + `brcmfmac43436-sdio.clm_blob` |
| 43439 | CYW43439 (CM0 variant, the Cardputer Zero) | `brcmfmac43439-sdio.*`, then `cyfmac43439-sdio.*`. NVRAM from RPi-Distro; **firmware + CLM from Infineon's WiFi Host Driver** (7.95.88, has the in-chip supplicant, see below) |
| other / 43430 rev 0 | - | nothing (set `wifi.fw_name`) |

When a CLM blob exists, it is uploaded with `clmload` in 1400-byte chunks. Without one, the firmware's built-in table is used.
Protocol: SDPCM with credit flow control (initial window 1), BCDC ioctls/iovars (one at a time,
0.3-1 s timeouts; clmload chunks longer; a GET frame is cut to 1500 bytes while its CDC length
still asks for the whole answer: the firmware does not answer a larger control frame, as Infineon
WHD also notes), BDC data frames, async events (ethertype 0x886C) with an event mask, escan
(results merged by SSID, strongest BSS kept, hidden SSIDs skipped, security from RSN/WPA IEs).
Join: firmware supplicant (`wsec`, `wpa_auth`, `sup_wpa=1`, `wsec_pmk` passphrase or 64-hex PMK,
`SET_SSID`) with a state machine on SET_SSID / AUTH / LINK / PSK_SUP / DEAUTH events; open, WPA-PSK,
WPA2-PSK (incl. WPA2/WPA3 transition APs) and WPA3-SAE (in-chip SAE, `sae_password`). PM2 when associated with power save on; full
power-off (WLC_DOWN, controller off, WL_REG_ON low, pins parked) when disabled or parked.

### Real-hardware findings (CM0, CYW43439 rev 5, 2026-12-19)
* **SDIO card interrupt (Arasan SDHCI)**: the card interrupt *status* must be enabled only while the
  interrupt is armed. With `IRPT_MASK` bit 8 left on, the controller latches DAT1 activity of our own
  CMD53 transfers as a card interrupt, and that status bit is not write-1-to-clear: every service pass
  produced the next interrupt (CCCR pending 00, core intstatus 0, DAT1 high, INT 0x100), ~28 000 IRQs/s,
  CPU 100 %, WLC_UP timed out. `emmc_isr` now clears both `IRPT_EN` and `IRPT_MASK` bit 8 and
  `sdio_cardirq_arm` sets both again (Linux `sdhci_enable_sdio_irq_nolock`). Result: 15 card interrupts
  for the whole bring-up. A guard still rate-limits wake-ups that find nothing to do (logged once, with
  CCCR pending / intstatus / host registers at the 1st, 100th, 10 000th occurrence; `empty` in `wifi info`).
* **sdpcm_shared on save/restore chips**: 43430/43439 keep a 64 KiB SR area at the top of RAM; the
  firmware writes the shared pointer at `ramsize - 64 KiB - 4` (Linux `brcmf_sdio_readshared`), the
  NVRAM token at the very top stays. `fw_diag` reads both, so the firmware console is dumped on errors.
* WLC_UP gets 3 s (Linux: 2 s for every ioctl); on the CM0 it answers in ~20 ms.
* **Firmware without the in-chip supplicant**: RPi-Distro's `cyfmac43439-sdio.bin` 7.95.75 is built for
  Linux + wpa_supplicant (`sdio-g-pool-p2p-...-extsae-...`, no `idsup`): `sup_wpa` fails with
  BCME_UNSUPPORTED (-23) and every WPA2 join failed with "I/O error". Infineon's WHD build
  `43439A0.bin` 7.95.88 (`sdio-g-pool-p2p-idsup-idauth-...-sae-...`) has it and also does SAE in the
  chip; `tools/fetch_firmware.py` now takes the 43439 firmware + CLM blob from there (NVRAM stays the
  CM0 one). The driver probes `sup_wpa` after boot: without it `wifi info` says "no in-chip WPA
  supplicant", a secured join returns -CZ_ENOSYS with a log line naming the cause.
  Verified on HW: WPA2-PSK join, DHCP, SNTP, ping from the Mac, SSH login.
* **WPA3-Personal** (verified on HW against a WPA3-only 2.4 GHz AP: RSN AES/AES, AKM 8, MFPR+MFPC):
  networks that only offer SAE (RSN AKM 8/24) join with the in-chip SAE of the WHD firmware: `wsec`
  AES, `wpa_auth` WPA3_AUTH_SAE_PSK (0x40000), `auth` 3 (SAE), `mfp` 2 (required), `sup_wpa` 1,
  `sae_password` {u16 len, password[128]} (as WHD `whd_wifi_prepare_join`). WPA2/WPA3 transition
  networks join as WPA2-PSK. Without in-chip SAE, a WPA3 join returns -CZ_ENOSYS with a log line.
  Passwords up to 64 characters (the manager's limit).
  - **Order matters**: `mfp` must come *after* `wsec` (WHD: "setting wsec will overwrite mfp in older
    branches") and before `wpa_auth`. Sent first, the join was pruned before any frame went out:
    `PRUNE` event reason 8 (RSN mismatch), then `SET_SSID` status 1. The sequence is now PM, INFRA,
    AUTH, WSEC, `sup_wpa*`, (PMK | `sae_password`), AUTH again for SAE, `mfp`, WPA_AUTH, SET_SSID.
    `mfp` is always sent for WPA3; for WPA/WPA2 only to put it back to 0 after a WPA3 join.
  - Right after a link loss the firmware once refused `mfp` with BCME_NOTDOWN (-5): `set_mfp` then
    leaves the network and retries, and as a last resort sets it with the interface down (WLC_DOWN/UP).
  - Result: SAE + 4-way handshake 1.4 s after the join starts (WPA2: 2.7 s), IP 6.8 s after boot;
    ping and SSH over the link. Re-joining the same network takes 0.5-0.6 s.
  - `wifi debug 2` + `wifi scan` logs each BSS's capability word and its raw RSN (48), RSNXE (244) and
    rate (1, 50) elements: this is how the AP's AKM / MFP bits were read.
* **Requests left queued after a disassociation** (firmware 7.95.88): after leaving a network, some
  requests (`sup_wpa`, `escan`, `WLC_SET_INFRA`, `WLC_SET_WSEC` ...) got no answer until the host wrote
  the next frame, then both were answered in order (`stale ioctl response id N`). The chip was awake
  (CHIPCLKCSR d2: HT available + forced, SLEEPCSR 03) and it happened with `mpc` 0 and power save off
  too. Every re-join (`wifi connect` while connected, scan after `wifi disconnect`) failed with
  "timed out". `wl_ioctl` now writes a harmless WLC_GET_VERSION (answer dropped as stale) when an
  answer is 30 ms late, again at 180 ms, then every 500 ms: re-joins work, 3 nudges on the first one
  after boot, none later. `wifi info` counts "late answers" and nudges; `wifi.nudge=0` turns it off.
* **Reboot without leaving the network**: the first join after a silent reboot failed after the 2.5 s
  supplicant timeout (the AP still held the old association), the retry 5 s later worked (13 s to
  link). A shutdown hook now sends WLC_DISASSOC before reboot / power off: link 4.2 s after boot,
  IP 7.9 s.
* **Throughput** (2026-12-20, a PC on the same LAN over wired Ethernet, -57 dBm, power save on,
  `tcpecho` modes, 8 MiB each):

  | Test | Before | Now (`ack_ratio` 0) |
  |---|---|---|
  | Device sends (`tcpecho 7777 source`) | 2.55-2.62 MiB/s | 2.43 MiB/s (20 Mbit/s) |
  | Device receives (`tcpecho 7778 discard`) | 2.68-2.69 MiB/s | 2.57-2.65 MiB/s (22 Mbit/s) |
  | Both ways at once (`tcpecho` echo) | 0.13-0.17 MiB/s each way | 1.65-1.71 MiB/s each way |
  | `http` download of 8 MB / 32 MB from the PC | 2.5-2.7 MB/s / 1.0-1.5 MB/s | - |

  **Firmware TCP ACK ratio.** The firmware starts with `ack_ratio` 2: it drops TCP frames it takes
  for redundant ACKs. `wifi counters` showed the firmware sending fewer frames than the host handed
  over, with no failure counted: 36 % of the pure ACKs when the device only receives (harmless),
  but with traffic both ways also 5-8 frames that carried data per 2 MiB (the missing bytes were
  90 per frame, a pure ACK is 62). The PC then got the device's data with holes, and lwIP
  recovered each one only by its retransmission timeout, 1.0-1.5 s, because the PC's duplicate
  ACKs carried data (lwIP counts only pure ACKs for fast retransmit, as RFC 5681 says, and has no
  SACK): 10 such stalls took 13.8 of 14.9 s. The driver sets `ack_ratio` 0 after WLC_UP; then the
  host's and the firmware's counts match exactly and the echo has no stalls. Power save on or off
  made no difference either way.
  **Power**, `ack_ratio` 0 against 2 (battery gauge read every 2 s with USB unplugged, display off,
  power save on, about 70 s per phase): connected and idle 141 mA; receiving at 2.6 MiB/s
  184.4 / 185.2 mA against 183.9 / 183.9 mA (+0.9 mA, within the gauge's noise); the echo 229 mA at
  1.49 + 1.44 MiB/s against 156 mA at 0.16 + 0.16 MiB/s, a sixth of the charge per MiB. Over these
  76 s the echo still dipped for about a second a few times (not in the 8 MiB runs).

  **The dips.** Each dip was one frame that still failed after all its 802.11 retries. In a 90 s
  run with one dip, `wifi counters` showed one `tx bad` frame among 220,000. lwIP then waited for
  its retransmission timeout, because the PC's duplicate ACKs carried data. lwIP now recovers by
  fast retransmit, using SACK and NewReno (see [net.md](net.md)).

  The test was three 90 s echoes on a noisier day: the PC also retransmitted up to 34 packets per
  run, and the device lost frames often.

  | Build | Echo, each way | Dips over 1 s |
  |---|---|---|
  | Committed build | 0.63 / 1.01 / 1.23 MiB/s | 10 or more per run |
  | Now | 1.72 / 1.67 / 1.65 MiB/s | 1 in 270 s |

  In the new build's runs `netstat -s` counted 41 fast retransmits and 3 timeouts.

  The firmware also counts `rxnobuf` (received frames dropped for lack of buffers): about 500 per
  8 MiB echo, 20 per 8 MiB sent, none when only receiving. The PC retransmitted nothing, so the AP's
  802.11 retries cover them; a faster SDIO bus would make them rarer.
  `nd_tx` used to drop frames when its 8-slot TX queue was full (238 in these tests, each a TCP
  retransmission). It now waits up to 50 ms for room (`wifi info`: "tx N (drops D, waits W)").

### Sending stalls (HW run 37)

Before this, WiFi stopped for good during large SSH output (`hexdump` of a screenshot, HW run 35).
The device kept running, but nothing went out until a reboot. The cause is in the firmware (7.95.88):
* **Trigger:** A-MPDU on send, under a stream of small frames. Our SSH server sends each output line
  as its own packet, so `hexdump` sends thousands of ~80-byte frames a second.
* **What the firmware does:** it keeps every frame the host has handed it and never grants SDPCM
  credit again (`tx seq` = `max`). It is not crashed (no trap in its console). It still delivers
  received frames, and they carry the same window.
* **Ruled out:** power save off, a host-to-device mailbox interrupt and a write-frame terminate
  while blocked, and frames padded to whole 512-byte blocks all left it stalled. There were no
  flow-control bits in the headers or the mailbox, and no SDIO errors.
* **Aggregation settings:** a block-ack window of 16 or 8 made the stalls rarer. Aggregates of at
  most 4 frames (the setting of the Pico W drivers) made them more frequent.
* **The fix:** with A-MPDU off on send, the stall did not happen in 13 runs of 2.2 MB `hexdump`.
  * The cost is speed. Small frames go much slower (`hexdump` 170 instead of 540 KiB/s).
  * An SSH binary download went 1.1–1.37 instead of 1.25–1.41 MiB/s.
  * Receiving keeps A-MPDU.
  * `wifi.ampdu_tx=1` turns it back on.

The driver also watches for a stopped chip. Each check runs in the `wifi-io` thread's loop, which
only runs often while there is work:
* **When it counts as stopped:** something waits to be sent and there has been no credit for
  10 s, or 3 ioctls in a row got no answer, or the mailbox says the firmware halted.
* **What the log gets:**
  * the SDPCM state (seq, window, flow control, queue);
  * the time since the last frame each way;
  * the counters;
  * the CCCR, clock and sleep registers;
  * the SDIO core's interrupt and mailbox registers;
  * the firmware's shared area and the tail of its console.
* **Then:** it takes the link down, stops using the bus, and reports the fault to the manager,
  which restarts the radio.

With `wifi.ampdu_tx=1` on the device, each stall was found 10 s after it began. The radio was back
and joined 8–18 s later (the first join after a power cycle is ignored by the AP, see below).
Running TCP connections survived when the outage was short. `wifi info` adds the flow-control
counters (header bits, mailbox, bus `FC_CHANGE`), the frames with a bad SDPCM header and the
stalls.

## Tests

```sh
tests/host/wifi/run.sh            # host unit tests (cc + ASan/UBSan): 491 checks
python3 tools/build.py -B build/wifi -j4 -D CZ_SELFTEST_WIFI
python3 tools/emu/czrun.py -k build/wifi/kernel8.img --net --timeout 40 \
    --expect 'wifitest: PASS' --run 'wait wifitest: (PASS|FAIL)'
```

* `test_proto`: SDPCM/BCDC/BDC encode+decode, credit window, event parsing, escan/bss_info parsing
  (merge, security detection incl. WPA/WPA3/WEP/transition), join state machine (success, wrong
  password, supplicant failure, no network, auth reject, timeout), SSID/PMK/country params,
  NVRAM condensing, firmware sets per chip/rev (nolpo first, 43439, no fallback for unknown chips),
  EROM parsing (64-bit descriptors, non-4 KiB slave regions skipped), GET control frames cut to
  1500 bytes (CDC length kept, SET frames never cut), pure TCP ACK classification.
* `test_manager`: the real `manager.c` with a mock backend and a fake clock: lazy power, sorting,
  errors, saved list (order, dedupe, cap, forget), autoconnect choice, `wifi.autoconnect=0`,
  reconnect backoff + parking, the one quick retry when the AP did not answer, idle park,
  enable/disable, broken radio, the restart after a fault (backoff when it repeats, nothing while
  parked or after a user disconnect) and `wifi restart` (a join the AP ignores goes to the retries).
* `test_pv`: the real `pv_wifi.c` against a simulated mailbox host (async completion, timeouts,
  link loss detection, secret wiping, pre-connect scan).
* Integration `wifi.restart` (QEMU `--net`): joined `CardputerNet`, `wifi restart` powers the
  radio off and on, rejoins, and ping answers again. The driver's stall watch has run only on the
  device (above); `tests/hwmode` checks that `wifi restart` without a chip fails cleanly.
* QEMU (`--net`): self test passes 8/8 (scan, wrong password -201, unknown SSID -2, connect, saved,
  DHCP 10.0.2.15, disconnect, autoconnect). Also checked by hand on an SD image: settings persist,
  boot autoconnect, forget, `wifi off/on`.
* `-D CZ_WIFI_HW_ON_EMU` (run **without** `--sd`): runs the cyw43 driver in QEMU against the
  emulated Arasan controller with no SDIO card: controller init, clocking, CMD5 retries, clean
  `-ENODEV` failure and power-down are exercised. (`build.py` does not rebuild when only `-D`
  changes: `touch drivers/wifi/*.c drivers/wifi/cyw43/*.c` after such builds.)

## Not verified / limitations

* Real hardware (CM0 + CYW43439, Infineon WHD firmware): WPA2-PSK and WPA3-SAE joins, DHCP, SNTP,
  ping, SSH, re-joins verified (see above). Not tried on HW: open and WPA(1) networks, WPA2/WPA3
  transition APs, 50 MHz SDIO. Start debugging with `wifi debug 2` and `wifi info`.
* PIO only (no DMA) on the SDIO data port; no rx/tx glomming; one ioctl in flight.
* The mailbox's flow-control bits (`HMB_DATA_FC`) and the bus-level `FC_CHANGE` are only counted
  (`wifi info`); the driver acts only on the flow-control bits in frame headers. Neither has been
  seen on the device.
* `wifi counters` names the main words of counter versions 10 (this firmware) and 30 (xtlv) from
  Infineon WHD's `whd_wlioctl.h`; other words are printed by index. The MAC ucode counters and
  the AMPDU statistics are not decoded.
* WEP is refused (`-ENOSYS`); no enterprise (802.1X); no 5 GHz (43436/43439 are 2.4 GHz); no SAE-PK,
  no H2E-only APs checked (the RSNXE is logged at `wifi debug 2`).
* Link-loss reconnect is only unit-tested: the emulator cannot yet drop an AP (request in
  `docs/requests/emu.md`).
* **The first join after `wifi off` / `wifi on`** (seen on the device, HW_BRINGUP runs 23 and 24):
  * The firmware confirms our disassociation (`DISASSOC` status 0, 100 ms after the request).
  * The first join after that still fails: the AP does not answer the 802.11 authentication
    (`AUTH` status 2, a timeout).
    * It happened with gaps of 0.4, 5, 6, 10, 15 and 40 s, and not with 30 or 90 s.
    * It has never happened at boot.
  * The next attempt always joined.
  * The driver reports this as `-CZ_EHOSTUNREACH`, "the access point did not answer"; it used to
    say "authentication failed (wrong password?)".
    * It is not a password problem: WPA2's authentication step is open, and the password is
      checked later, in the handshake.
    * With SAE (WPA3) the authentication checks the password, so a timeout there stays
      `-CZ_EAUTH`.
  * The manager retries it once after 1 s instead of the 5 s backoff. `wifi on` to joined took
    7.6 s instead of 11.7 s.
* **Current after `wifi off` / `wifi on`:** connected and idle, it is the same 140 mA as after a
  fresh boot (power.md). Run 24 checked three re-enables, with gaps of 0.4 s, 10 s and 40 s.
  * Run 23 once saw 6 mA more that stayed for 5 minutes, with the same CPU wakeups, power-save
    variables and beacon count. It has not happened again, and the cause is not known.

## Hardware bring-up checklist

Reviewed in Dec 2026 against `bcm2710-rpi-cm0.dts`, RPi-Distro/firmware-nonfree (CM0 symlinks), Linux brcmfmac
(`chip.c`, `sdio.c`, `bcmsdh.c`, `firmware.c`) and Plan 9 `ether4330.c`/`emmc.c`. Found correct: GPIO34-39 ALT3 with
pulls (CLK none, CMD/DAT up), 400 kHz identification, CMD5/3/7, 4-bit, 25/50 MHz, F1 64 / F2 512 block sizes,
CMD53 byte vs block mode, R5 error bits, ALP request, the CM3/D11/SOCRAM reset, NVRAM condensing and length token,
the HT wait, the SDPCM protocol version, hostintmask, watermark 8, F2 enable, clmload framing, SDPCM/BCDC/BDC headers,
the credit window, event mask, escan params, and the `wsec`/`wpa_auth`/`wsec_pmk` join.

Fixed in this review:
* Firmware choice: 43430 rev 1 (the CM0's CYW43436s) used to get the CYW43438 firmware and LPO NVRAM. It now gets
  `43436s.bin` + `43436s.nolpo.txt`. CYW43439 is recognised. Unknown chips no longer get a wrong-chip blob.
* The docs said the LPO comes from GPCLK2/GPIO43. That is wrong for the CM0 (see "Hardware driver" above).
* EROM: 64-bit address descriptors (`0x5|0x8`) were misparsed. Slave regions other than 4 KiB are now skipped, as in Linux.
* SOCRAM bank count: the extra mask bit for core rev >= 23 is now applied. Bank-3 PDA is now also cleared on the 43439.
* KSO bit set (SLEEPCSR) for SDIO core rev >= 12. Added the 65 us settle time after FORCE_ALP. SDIO intstatus is
  cleared before the ARM is released.
* CMD7 (R1b) without a busy-end interrupt no longer aborts enumeration. The card-interrupt status is cleared before
  re-arming, which avoids a possible IRQ storm.
* The NVRAM placeholder MAC (`00:90:4c:c5:12:38` or `00:90:4c:2d:a0:05`) is replaced with the board MAC from the
  mailbox (or a locally administered one from the serial number).
* Firmware diagnostics: on a failed bring-up, the first ioctl timeout, and `wifi info` with `wifi debug 2`, the
  driver logs whether the firmware started. It also logs trap/assert state and the tail of the firmware console.
* When associated with no card interrupt seen, the I/O thread polls every 50 ms and logs it once.

Verify on the device, in this order (`wifi debug 2`, then `wifi on`):
1. `chip 43430 rev 1` (or `43439`), `SOCRAM 512 KiB`, and `... brcmfmac43436s-sdio.bin + brcmfmac43436s-sdio.nolpo.txt`.
   With "card not ready (CMD5 ...)", check WL_REG_ON = GPIO41 and the SDIO pins.
2. "HT clock did not come up": read the `fw:` lines after it. If the log says "firmware never started (NVRAM token)",
   the problem is the firmware/NVRAM pair or the sleep clock. Try `wifi.nvram=brcmfmac43436s-sdio.txt` only if
   the board does have a 32 kHz LPO.
3. A `firmware: wl0: ... version ...` line, and a MAC that is not `00:90:4c:...`.
4. `wifi scan`, then `wifi info`. `card irqs` must grow. If it stays 0 and the log says "polling every 50 ms",
   the SDIO card interrupt (DAT1 / IRQ 62) does not work.
5. Join WPA2-PSK, then DHCP. After that, try `wifi.sdio_mhz=50`.
6. A CYW43439 board needs the files from `docs/requests/review-radio.md` on the card.
