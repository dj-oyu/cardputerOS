# Requests from the usb-dwc2 module (drivers/usb, DWC2 device mode)

1. **drivers/pv (services/usb agent), breaks `tests/host/kernel/run.sh`**:
   - `drivers/pv/pv_udc.c` calls `cz_udc_register_driver()` directly from `pv_udc_init`.
   - The kernel-test variants `console`, `canary` and `panic` keep drivers/pv but skip services/usb.
     There the symbol is unresolved, so it resolves to 0.
   - Result: `init` panics with "call through NULL / unresolved symbol at PC=0", and the suite ends
     with `KERNEL TESTS FAILED: console canary panic`. `full` and `min` pass.
   - Fix: declare it weak and check it before calling, as `drivers/usb/dwc2.c` does:
     ```c
     extern int cz_udc_register_driver(const cz_udc_driver_t *) __attribute__((weak));
     if (cz_udc_register_driver && cz_udc_register_driver(&pv_udc) == 0) ...
     ```
     Or add `services/usb` to `KEEP` in tests/host/kernel/run.sh.

2. **services/usb: unplug detection when VBUS is not sensed**:
   - If the CM0 module ties the OTG VBUS input to 5 V (as the Pi Zero does), unplugging the cable
     produces a USB **suspend**, not a disconnect. Bring-up step 5 in docs/modules/usb-dwc2.md
     tells which case the board is.
   - The DWC2 driver can't tell an unplug from a host suspend (the bus looks identical), so it
     reports `suspend()`. With working VBUS sensing it reports `disconnect()`.
   - msc.c ignores `USBG_EV_SUSPEND` today. Suggested, cheap and safe either way:
     - `sync_bd()` on suspend while CONNECTED.
     - If the update flow needs "cable pulled", also treat a suspend lasting more than ~2 s while
       configured as DISCONNECTED (a resume or reset in between cancels it). It could also just
       rely on the explicit eject.

3. **Reply to docs/requests/usb.md #5** (what dwc2 guarantees):
   - Bus reset: all non-zero endpoints are disabled and their requests completed with
     `-CZ_ESHUTDOWN` **before** `reset()` is called. The same holds for `disconnect()`.
   - `stop()` completes everything with `-CZ_ESHUTDOWN` (and calls `disconnect()` if a host was
     there) before it returns.
   - `ep_disable()` / `ep_dequeue()` complete **asynchronously**, on the worker right after the
     current callback returns, because the contract forbids completions nested in a `cz_udc_*`
     call. msc.c's `gen` handling already copes with that (the CBW is re-queued when the late
     `-CZ_ESHUTDOWN` arrives).
   - Before a new `setup()`, an aborted ep0 request has always completed with `-CZ_EIO`, so the
     gadget may reuse it.
   - `ep_set_halt(IN, true)` with requests queued is also supported: they wait until the halt is
     cleared.

4. **services/power (FYI)**: `pm_trim_boot` powers the USB domain off at boot, which is what dwc2
   wants (`start()` powers it on, `stop()` powers it off). Any future runtime power trimming must
   skip `CZ_PWR_USB` while `cz_udc_info().started`.

5. **Board (future, optional)**: if the Cardputer Zero carrier routes USB-C VBUS to a GPIO or the
   m5ioe1 expander, a board hook calling into drivers/usb would give reliable unplug detection
   even with the SoC's VBUS input tied high. Ask drivers/usb for an additive `dwc2_vbus_event(bool)`
   if such a signal exists.

No change to `include/cz/usb_udc.h` was needed.
