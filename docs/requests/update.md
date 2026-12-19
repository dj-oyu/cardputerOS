# Requests from services/update (fail-safe USB updates)

Design: [docs/modules/update.md](../modules/update.md). None of these block the feature; all are
small follow-ups in other owners' files.

1. **shell** (`services/shell`, `version` command): also print the build id and slot, e.g.
   `build 1a95e2f7d7c7a0c8, slot A`. API: `const char *cz_build_id(void)` (`include/cz/update.h`,
   declare it weak if the shell must link without services/update); slot via
   `cz_update_info(&i, false)` → `i.slot`.
2. **image** (`config/sd-README.txt`): the "Updating: replace kernel8.img" text is outdated.
   Suggested: "Updating: copy cardputeros-<ver>-update.czu onto the card (USB app → Connect to PC,
   or a card reader); the device offers it. Recovery: edit os.txt (kernel=kernel8.img or
   kernel=kernel8b.img)."
3. **emu** (`emu/core`, GUI emulator): emulate the boot firmware like `tools/emu/czfw.py` does for
   czrun: at every relaunch read and clear `czpv_header.reboot_flags` (`CZPV_REBOOT_F_TRYBOOT`),
   choose `tryboot.txt` or `config.txt` (+ `include os.txt`, `kernel=`), extract that kernel from
   the SD image, and set `CZPV_F_FIRMWARE` in `host_features`. Until then the GUI emulator reports
   "tryboot: NOT available" and `update apply` refuses (only `--no-tryboot` works, and the A/B
   slot is ignored because `-kernel` is fixed). Optionally treat a guest panic during a tryboot
   boot as a watchdog reset (QEMU's PM watchdog resets immediately, so the kernel never arms it
   in the emulator).
4. **usb / czrun verbs** (in progress by the usb agent): `tests/integration/test_update.py`
   `update.update_usb_copy` enables itself once `tools/emu/czrun.py` contains `usb connect` and
   `usb copy`. It runs: `serial usb drive\n; waitnew SD card exported; usb connect;
   usb copy <pkg> /x.czu; usb eject; waitnew mounted at /sd again; serial update apply\n` with
   `--fw`. Please keep those verb names (or tell me the final ones).
5. **tests** (`tests/integration/run_all.py`): add `"update"` to `AREA_ORDER` (after `"sd"`);
   it currently sorts last, which works.
6. **docs** (`docs/STATUS.md`, `docs/HW_BRINGUP.md`): add the update module / host test and a
   bring-up step linking the checklist in `docs/modules/update.md` ("Hardware bring-up
   checklist": tryboot mailbox, `include os.txt` in `start_cd.elf`, watchdog return).
7. **kernel** (`include/cz/types.h`): an errno for "cancelled" (e.g. `CZ_ECANCELED`) would be
   nice; services/update uses a private value for an aborted install.
8. **power** (optional): a `cz_reboot_ex(flags)` with a tryboot flag. services/update currently
   sets the mailbox flag itself and sends `NOTIFY_REBOOT` from a `cz_pm_add_shutdown_hook` hook
   before `cz_reboot()`; that works but keeps firmware-mailbox knowledge outside power.
