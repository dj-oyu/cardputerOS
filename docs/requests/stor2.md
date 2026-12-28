# Requests from the storage work (GPT, removable SD card)

* **services/usb** (`usbdrive.c`, `cmd_usbmsc.c`): the loops that try `sd0p1`, `sd0p2`, ... after the export can
  become one `cz_sd_mount(NULL)`. They work as they are, because `cz_mount("/sd", "sd0*")` picks the partition itself.
* **drivers/usb msc**: when the card is pulled during the export, block I/O returns `-CZ_ENODEV`. Reporting
  "medium not present" (sense 02/3A/00) would tell the PC more than the read error it gets now.
