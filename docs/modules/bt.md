# bt: Bluetooth host stack (HCI, pairing, L2CAP, A2DP, AVRCP, HFP microphone, keyboards and mice, LE), transports, controller simulator

Owner paths: `drivers/bt/**`, `emu/sim/bt/**`, `include/cz/bt_hci.h`, `tests/host/bt/**`.

## Files
| File | What |
|---|---|
| `drivers/bt/hci_core.c` | Portable HCI host: command queue with credits and a 5 s timeout, init sequence, device cache (32), inquiry + LE scan, remote names, ACL connect/accept/disconnect, SSP, link keys, discoverable/connectable, `cz_bt_*` API |
| `drivers/bt/h4.c` | H4 packet reassembly with garbage resync |
| `drivers/bt/l2cap.c` | L2CAP basic mode: reassembly, signalling (conn/config/disc/echo/info; LE connection parameters), PSM registry, the fixed LE channels (ATT, SMP) |
| `drivers/bt/a2dp.c` | A2DP source: AVDTP INT + ACP, AAC (LATM) or SBC in RTP packets, audio sink for the audio core, idle SUSPEND |
| `drivers/bt/avrcp.c` | AVRCP on one AVCTP channel: target (buttons, playback status) and controller (absolute volume) |
| `drivers/bt/hfp.c` | The headphones' microphone: RFCOMM client, hands-free audio gateway (AT commands), SCO/eSCO over HCI, source for `cz_mic_*` |
| `drivers/bt/hid.c` | BR/EDR keyboards and mice (HIDP), which devices may type, reports to the input system (shared with LE; descriptor parser of the USB host) |
| `drivers/bt/smp.c` | LE pairing as the central: Secure Connections and legacy, just works and passkey; key distribution, resolvable addresses |
| `drivers/bt/gatt.c` | ATT client and HID over GATT |
| `drivers/bt/sdp.c` | SDP server: constant records for A2DP source, AVRCP target and controller; a one-attribute client |
| `drivers/bt/audio_auto.c` | Reconnects the headphones used last |
| `drivers/bt/sbc_enc.c`, `sbc.h` | Float SBC encoder: 8 subbands, 4-16 blocks, mono/dual/stereo/joint, loudness/SNR, CRC |
| `drivers/bt/pv_hci.c` | Emulator transport `pv-h4` (PV byte rings, `CZPV_F_BT`) |
| `drivers/bt/uart_hci.c` | Hardware transport `uart-h4`: BT_ON GPIO42, UART0 115200 then 3 Mbaud, BCM patchram chosen by LMP subversion, BD_ADDR. **Hardware only** |
| `drivers/bt/bt_os_kernel.c` | Kernel glue: wait queue, mutexes, `bt-rx` thread, `CZ_INIT` (transport by platform), autostart if `bt.enabled` |
| `drivers/bt/bt_cmd.c` | `bt` shell command |
| `drivers/bt/bt_selftest.c` | QEMU end-to-end self test (`-D CZ_SELFTEST_BT [-D CZ_SELFTEST_BT_AUDIO]`) |
| `emu/sim/bt/` | Host-side controller simulator (plain C99, no dependencies). See its README.md |
| `tests/host/bt/` | Host unit tests (`run.sh`) and the QEMU wrapper `qemu_bt.py`, which serves the PV rings from Python |

## API (see `include/cz/wireless.h` and `include/cz/bt_hci.h`)
* **`wireless.h` contract**: `cz_bt_power/state/local_addr/scan/pair/connect/disconnect/set_name/set_discoverable/audio_connect/audio_active`.
* **`bt_hci.h` extras**:
  * Addresses: `cz_bt_addr_str/parse`. Addresses are in display order (MSB first).
  * Devices: `cz_bt_devices`, `cz_bt_device_info` (BR/EDR / LE, appearance, flags, key type, handle, encrypted), `cz_bt_find` (address or name prefix), `cz_bt_unpair`.
  * Pairing: `cz_bt_set_pairing_handler` (confirm/display/incoming; reply now or later with `cz_bt_pairing_reply`), `cz_bt_set_io_capability`.
  * Events: `cz_bt_add_listener` (power, scan, found, connect, disconnect, pairing, audio).
  * Diagnostics: `cz_bt_info`, `cz_bt_hci_command` (raw HCI), `cz_bt_last_hci_status` + `cz_bt_hci_status_str`.
  * Other: `cz_bt_set_connectable`, `cz_bt_audio_disconnect`.
* **Pairing defaults**:
  * SSP with IO capability DisplayYesNo. Numeric comparison auto-accepts unless a handler is set.
  * A passkey to type on a keyboard goes to the log and to `cz_ui_notify`. LE pairing uses the same handler.
  * Legacy PIN: `bt.pin` (default 0000).
* **Settings**:
  * `bt.enabled`: set by `bt on/off`; BT is powered at boot if 1.
  * `bt.name` (default "Cardputer"). `bt.discoverable_s` (default 180; 0 = until turned off).
  * `bt.audio_dev`: address of the headphones in use, empty for the local output. `bt.audio_auto` (default 1):
    reconnect them. `bt.absvol` (default 1): let the headphones apply the volume.
  * `bt.codec`: `auto` (default: AAC when the headphones have it) or `sbc`.
  * `bt.hid`: the keyboards and mice that may type (written when one is paired or connected from here).
  * `bt.le.<ADDR>` = LTK, Rand, EDIV, flags, IRK of an LE device. A secret like `bt.key.*`: never paste it.
  * `bt.key.<ADDR>` = 32 hex link key + type. `bt.dev.<ADDR>` = "cod,le,name". `bt.paired` = list.
  * Hardware: `bt.firmware` (patch name in `/sd/firmware/brcm`, without `.hcd`; tried first), `bt.lpm` (UART sleep VSC, opt-in; **leave off on the CM0**, which has no BT_WAKE/HOST_WAKE lines).
* **A2DP**:
  * `cz_bt_audio_connect(addr)` pairs/connects, then DISCOVER, GET_CAPS of the sink endpoints, SET_CONFIG, OPEN, media channel, START.
  * AAC first (MPEG-2 AAC LC, 44.1 kHz stereo, up to 256 kbit/s or what the sink allows, one frame per packet, LATM with
    its configuration in every packet), our own encoder: [music.md](music.md). When the sink has no AAC, refuses it or
    allows less than 128 kbit/s: SBC 44.1 kHz joint, 16 blocks, loudness, bitpool ≤53. We offer both when the
    headphones set the stream up.
  * The audio core is then routed to the BT sink with `cz_audio_set_sink`, so players and beeps play to the headphones.
  * Writes are paced in real time with 120 ms ahead. Volume is a software gain on the codec curve, or the headphones' own (AVRCP, below).
  * After 2 s idle the stream is SUSPENDed; the next write sends START.
  * `underruns` (in `audio` and `np`) counts the times the link fell behind real time. A writer that pauses is not
    counted. It cannot see audio lost after the controller took it.
  * Disconnect, link loss or `bt off` route audio back to the local output.
  * Headphones may also set the stream up themselves (we act as ACP). Real earbuds stop at the media channel: the
    reconnect round then routes the audio to them, and the first write sends START.
* **Reconnecting** (`audio_auto.c`): `cz_bt_audio_connect` remembers the device, `cz_bt_audio_disconnect` (the user
  chose the speaker) forgets it. Tries are bounded, so nothing pages for ever:
  * After power on: at once, then after 15 s and 45 s. After a lost link (supervision timeout): after 3 s, then the same.
  * When they connect to us and have not set up audio within 2 s, we do. This also opens the AVRCP channel.
  * Not after a normal disconnect (switched off, in the case, taken over by a phone): they connect by themselves later.
  * It never pairs: a lost key ends the tries. If the remembered device was forgotten, another paired audio device
    (the one paired last) takes its place.
* **AVRCP** (`avrcp.c`), opened after the audio stream:
  * Buttons: play, pause, stop, next and previous go to the player, without waking the display. The headphones are told
    playback status and track changes, checked at most every 200 ms while the RX thread runs anyway (500 ms round).
  * Title, artist and album are answered on request.
  * Volume: we register for their volume, then set ours. Once they accept, the stream goes out at full scale and
    `cz_bt_audio_volume_linked()` is true. Their volume keys change `audio.volume`. When the channel closes, or if they
    refuse, the software gain is back.
* **Microphone** (`hfp.c`), used through `cz_mic_open()` ([audio.md](audio.md)):
  * Only while the headphones are the audio output. The first use looks up the hands-free service (SDP), opens its RFCOMM
    channel and answers the AT commands of the service level connection. That stays open, idle.
  * On the Cardputer Zero's CYW43439 (LMP 2310, Raspberry Pi's `BCM4343A2.hcd`) every synchronous connection makes the
    controller stop answering, also with the legacy Add SCO command and with PCM routing (HW run 42). Murata's
    build 0071 (`BCM4343A2-0071.hcd`, tried first) works: samples arrive at 8 kHz. With the older patch the microphone is
    not offered unless `bt.mic` is 1.
  * Headphones may open the RFCOMM channel themselves: `sdp.c` has an audio gateway record. Redmi Buds 5 Pro send no AT
    command without it.
  * While the microphone is on, `bt_a2dp_hold()` suspends the music stream (both at once gave no samples and stuttering
    music on the device); the player goes on in real time, unheard.
  * Headphones switch the microphone on during a call only, so they are told that one is active, then the synchronous link
    opens: 16-bit samples over HCI (Broadcom VSC 0xFC1C), CVSD on the air, 8 kHz. `cz_mic_close()` ends both.
  * Speech goes one way: the call's own sound is silence. Most headphones pause A2DP music meanwhile.
* **Keyboards and mice** (`hid.c`, `gatt.c`):
  * `cz_bt_pair` / `cz_bt_connect` set the HID service up after the link. Reports go through the USB host's descriptor
    parser to `cz_keyboard_hid_usage` and `cz_pointer_report`, so layouts, key repeat, media keys and the mouse work as
    over USB; the lock lights are written back. `cz_bt_is_input_active(addr)`.
  * Only devices in `bt.hid` may open HID channels, and reports count only on an encrypted link. Anyone in range can
    connect, and a keyboard is a way in.
  * BR/EDR keyboards connect to us on a key press. For LE ones the controller waits with its accept list (interval 1.28 s,
    window 22.5 ms), only while such a device is paired and not connected.
  * LE pairing: Secure Connections (P-256, `lib/crypto`) if the device has them, else legacy. Keys are kept in `bt.le.*`;
    a device that lost its key is forgotten, as with BR/EDR.
* **Shell**:
  * `bt [status] | on | off | scan [s] | devices | pair|unpair|connect|disconnect <addr|name> | audio <dev>|off | name [n] | discoverable on|off | info | hci <ogf> <ocf> [bytes]`

## Tests
* `tests/host/bt/run.sh`: **PASSED, 985 checks**. It links the real core and all profiles with the simulator under ASan/UBSan, on virtual time. It covers:
  * H4 and addresses; init and power cycles; a scan that finds all 4 devices (EIR, remote name, LE AD).
  * Just Works, keyboard passkey, numeric comparison reject/accept; unpair; incoming accept/reject; discoverable timeout.
  * Lost remote key; page timeout and command errors; L2CAP.
  * SBC round trip, more than 50 dB SNR in all 4 modes.
  * A2DP:
    * 1.5 s of audio decoded by the simulated headphones: gain 1.0, more than 40 dB SNR, real-time pacing.
    * Resampling 22.05 kHz mono and the volume curve; suspend/resume.
    * Moving a playing stream to BT and back; link loss; power off.
  * AVRCP buttons, playback status, volume both ways without an echo; SDP requests, continuation and truncated input.
  * Reconnecting after link loss, after power on, and when the headphones connect (with and without their own set-up);
    none after a normal disconnect or once the speaker is chosen.
  * AAC (`test_hid.c`, as all below): one second arrives complete and at more than 30 dB SNR; SBC when `bt.codec` says so.
  * The microphone: 8000 samples of the simulator's tone twice over one connection; the headphones leave meanwhile. The
    simulator counts wrong frame checks and missing credits: none.
  * Keyboard and mouse over BR/EDR and LE: keys, movement, lights, a held key released when the link is lost, reconnecting,
    power cycle, forgetting; a paired device that is not on the list cannot type.
  * LE pairing: the specification's sample data for f4, f5, f6, g2, c1, s1, ah; legacy and Secure Connections, just works
    and passkey, a wrong passkey, a lost key.
* `tests/integration/run_all.py -k bt.`: `hid` (types commands into Terminal), `microphone`, `music_codecs`, `scan`, `audio_output`.
* `python3 tools/build.py -B build/bt -j4 -D CZ_SELFTEST_BT -D CZ_SELFTEST_BT_AUDIO` + `python3 tests/host/bt/qemu_bt.py -k build/bt/kernel8.img --expect "BT SELFTEST (PASSED|FAILED)" --timeout 60 --wav-bt build/bt/a2dp.wav`: **BT SELFTEST PASSED**.
  * Scan finds 3 devices in 4.2 s; pairing takes about 200 ms.
  * A2DP: 345 SBC frames, 0 bad. The WAV holds the 1 kHz tone.
  * Link loss while playing falls back to `pv-audio` and the writer is not blocked.
* Shell in QEMU (`qemu_bt.py --run 'serial bt on\n; ...'`): on, scan, pair (keyboard passkey shown), devices, info, name, discoverable, disconnect/connect, `bt audio <addr>` + `audio tone` to the headphones, `bt audio off`, off. Also works through the emu agent's `czrun.py --net --helper` (czhelper built with the simulator).

## Hardware only / untested
* Works on the CM0 with a CYW43439 (HW run 39): BT_ON, the patchram, 3 Mbaud, scan, pairing and A2DP to one pair of
  earbuds (Redmi Buds 5 Pro: SBC 44.1 kHz joint, bitpool 39), with WiFi connected and busy. Untested:
  * AVRCP: the volume link in both directions, play, pause, next and previous work, and so does a set-up the headphones start: the earbuds (run 40) and Sony WH-1000XM6 headphones (run 41).
    Reconnecting after a lost link ran only against the simulator.
  * **Everything in `hid.c`, `smp.c`, `gatt.c` and `hfp.c`, and AAC**, ran against the simulator only so far. To watch
    first: whether VSC 0xFC1C routes SCO to the UART on this chip, and the load of the AAC encoder at 600 MHz.
  * The CYW43436 / CYW43436s; more headphones; UART sleep mode (`bt.lpm`).
  * The CM0 has no external 32 kHz LPO: GPIO43 is `EMMC_REENABLE_N` there, and nothing here touches it.
* BT/WiFi coexistence needs the WiFi firmware's `btc_mode` = 1. The WiFi driver sets it (`wifi.btc_mode`), because the
  43439's NVRAM file says 0 and A2DP then stutters at times.
* Not implemented:
  * LE devices with a private address that changes pair and work, but do not reconnect by themselves (the accept list
    cannot match them): connect them from the paired list. Only the first HID service of a device is used.
  * Wide band speech (mSBC, 16 kHz), telephone calls, AVRCP browsing, LDAC / aptX (licences), EDR 2/3-Mbit packet-type tuning.

## Hardware bring-up checklist

Reviewed in Dec 2026 against `bcm2710-rpi-cm0.dts` / `bcm2708-rpi-bt.dtsi`, Linux `hci_bcm.c` + `btbcm.c`
(+ hci_serdev's speed handling), and RPi-Distro/bluez-firmware `debian/bluez-firmware.links`. Found correct: UART0 on
GPIO30-33 ALT3 with pulls (CTS up, RTS none, TXD none, RXD up), RTS/CTS flow control, 115200 then 3 Mbaud (PL011 at
48 MHz: IBRD 1 FBRD 0), BT_ON = GPIO42 with 100 ms to UART ready, HCI_Reset, the Update Baud VSC 0xFC18
`{u16 0, u32 baud}`, Download Minidriver 0xFC2E + 50 ms, Write RAM / Launch RAM records + 250 ms, back to 115200
after the patch, BD_ADDR VSC 0xFC01 (LSB first, `B8:27:EB` + serial-derived, like the Pi `btuart` script), and
the 12-byte sleep VSC 0xFC27 parameters.

Patch per ROM LMP subversion (log line "controller ROM lmp subversion XXXX"), as Linux btbcm + the Raspberry Pi links:

| subver | chip | patch tried (in `/sd/firmware/brcm`) |
|---|---|---|
| 2209 | CYW43436s (CM0) / CYW43438 | `BCM43430A1.hcd` (what RPi OS loads on a CM0), then `SYN43430A1.hcd` (Zero 2 W) |
| 410c | CYW43436 | `BCM43430B0.hcd`, then `SYN43430B0.hcd` (identical file) |
| 2310 | CYW43439 (CM0 variant) | `BCM4343A2-0071.hcd`, else `BCM4343A2.hcd` |
| other | - | none: ROM firmware (`bt.firmware` forces a file) |

Fixed in this review:
* Subversion 0x2310 (the CYW43439 on CM0s) was missing. Every unknown controller got `BCM43430B0.hcd` or
  `BCM4343A2.hcd` blindly, and a patch for another chip can wedge the controller. Unknown controllers now stay on
  the ROM firmware.
* A failed or truncated patch download used to leave the controller half-patched at 3 Mbaud. It is now power-cycled
  through BT_ON and brought up again on its ROM firmware at 115200.
* A lost Command Complete for the second baud switch no longer leaves host and controller at different rates.
  The driver probes both rates.

Verify on the device, in this order (`bt on`, then read the log):
1. `controller ROM lmp subversion 2209` (or `2310` / `410c`). If HCI_Reset gets no answer, check BT_ON = GPIO42,
   ALT3 on GPIO30-33, and CTS (GPIO30) asserted by the chip.
2. `patch BCM43430A1: N records @3M`, then `controller up: B8:27:EB:..` with `lmp` showing the patched subversion.
   If the 3M download fails, the driver retries without a patch. Next, check that the PL011 clock is 48 MHz
   (`docs/requests/review-radio.md`).
3. `bt scan 5` finds devices. Then pair and play A2DP while WiFi is associated: this is the coexistence check.
   The combo chip's firmware arbitrates the shared 2.4 GHz radio when `wifi iovar btc_mode` is 1.
   Watch for audio dropouts during a WiFi scan.
4. Keep `bt.lpm` at 0. If `BCM43430A1.hcd` misbehaves on a CYW43436s, try `bt.firmware=SYN43430A1` after adding the file.
