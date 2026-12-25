# diag — bring-up logs on the SD card (services/diag)

For the first boots on real hardware without a serial adapter: everything the kernel logs, and the
output of a list of check commands, ends up on the SD card. Put the card back into a PC and read
`system/logs/`.

| file | written | content |
|---|---|---|
| `/sd/system/logs/boot.log` | appended at 5 s, 30 s, 120 s, 300 s, **every 0.5 s while the hardware check runs**, on `diag save` and at shutdown/reboot | the kernel log (`dmesg`); only new bytes are appended, so a freeze loses at most the last half second |
| `/sd/system/logs/boot.prev.log` | first save of a boot | the previous boot's `boot.log` |
| `/sd/system/logs/hwcheck.txt` | from 8 s, once per boot, only if `/sd/system/hwcheck.sh` exists | each command as `### cmd (t=…)`, its output, `### -> exit N, T ms` or `### -> TIMEOUT` |

* `hwcheck.sh`: one shell command per line, `#` comments, `# timeout N` sets the per-step limit in
  seconds (default 30). Each step runs in its own thread ("hwcheck"); a step still running at its
  limit is reported as TIMEOUT, left behind (its later output is dropped) and the check continues.
  Step starts are logged (`diag: step: …`), so `boot.log` shows what the kernel said during each step.
* The boot-log writer is its own high-priority thread ("diag-log"), independent of the steps.
* The default script is `config/hwcheck.sh` (≈ 3 min): system info, `wakeups` with the screen on,
  Bluetooth, `wifi test`, then `wakeups` with the screen asleep. Put it on a card with
  `python3 tools/mkimage.py --release --extra config/hwcheck.sh=system/hwcheck.sh` or copy it to
  `system/hwcheck.sh` by hand; delete the file to switch the check off.
* Commands run on a file-backed tty: bounded waits time out normally (`sleep` works), a
  wait-forever read reports the tty closed (interactive commands end instead of hanging).
* Settings: `diag.bootlog=0` / `diag.hwcheck=0` switch the two parts off.
* Nothing is written while `/sd` is not mounted (USB drive mode).
* Shell: `diag save` (append the boot log now), `diag hwcheck` (run the script now). In
  `-D CZ_STALLCHECK` builds also `stallcheck [spin S|i2c S]` (see docs/modules/kernel.md, "Stall check").
* Cost: two sleeping threads; small appends during the check, nothing afterwards.
* Not covered: a crash before /sd is mounted (≈ the first 0.2 s). Then only the screen (panic
  screen) or the serial console (GPIO14/15, 115200) tell more.

Related bring-up commands: `wakeups` (timer wakeups per thread, with `last 0x…`: the caller of the
sleep or timed wait the timer ended last; software timer callbacks and interrupts per IRQ since
the previous call — addresses resolve with `tools/symbolize.py build/<dir>/kernel8.elf` of the
same build id), `wifi test` (radio on without saving
`wifi.enabled`, info, scan, back to the previous state), `hwinfo` (now with a hwrng line).
