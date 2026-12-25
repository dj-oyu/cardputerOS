# Requests from the apps agent

## gui and libc: a single time zone key
libc `localtime()` reads `time.tz_offset_min`, but the status bar (`gui/ui/statusbar.c`) reads
`time.tz_min`. For now Settings > Date & time writes both keys (`ak_set_tz_minutes()`). Please
make the status bar read `time.tz_offset_min` (and fall back to `time.tz_min`) so that a
`settings set` from the shell cannot leave the two clocks out of step.

## bt (optional): expose the remote IO capability
`cz_bt_devinfo_t` has no field for the remote side's IO capability (`remote_io` is internal to
`hci_core.c`). Settings would like to tell "just works" from numeric comparison. With that it
could ask "Does Pixel Phone show 123456?" through `cz_bt_pairing_reply()`, instead of accepting
and only showing the code. An additive `u8 remote_io` (0xFF = unknown) at the end of
`cz_bt_devinfo_t` would be enough.
