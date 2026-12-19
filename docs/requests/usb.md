# Requests from the usb module (services/usb, PV UDC, usbhost)

1. **kernel (`include/cz/types.h`)**: `include/cz/usb_udc.h` uses `-CZ_ESHUTDOWN` / `-CZ_ECANCELED`
   for request completions, but types.h does not define them. usb_udc.h now defines them itself
   (guarded by `#ifndef`, errno values 108 / 125). Please add them to types.h with the other `CZ_E*`.
2. **kernel (`include/cz/pv_guest.h`)**: a `CZ_PV_USB()` accessor like the other PV areas would let
   pv_udc.c drop its own `cz_pv(CZPV_OFF_USB)` cast. Optional.
3. **emu plugin (CardputerZero GUI emulator, out of scope here)**: to have a USB drive in the GUI
   emulator too, the plugin needs to advertise `CZPV_F_USB`, set the two ring sizes
   (`usbhost.pv_init()` shows what) and implement the host side of the message protocol in
   `include/cz/pv.h` / docs/modules/usb.md (or embed tools/emu/usbhost.py).
4. **project / release**: VID:PID `1209:0001` is the pid.codes test PID. Request a real PID
   (https://pid.codes, free for open-source hardware/firmware) before shipping, and change
   `USBG_PID` in services/usb/usb_priv.h.
5. **drivers/usb (dwc2)**: services/usb calls `cz_udc_set_configured()` on SET_CONFIGURATION, never
   calls `ep_set_halt(IN, true)` with requests queued, and relies on `ep_disable` / bus reset /
   `stop` completing every queued request with `-CZ_ESHUTDOWN` before returning (as the contract says).
   It expects a reset callback before any SETUP and a disconnect callback when VBUS goes away (the update flow uses DISCONNECTED as "cable pulled").
