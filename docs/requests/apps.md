# Requests from the apps agent

## input or gui: play a key click when `audio.keyclick` = 1
Settings > Sound and Settings > Keyboard have a "Key click" toggle that saves `audio.keyclick`
(0/1, default 0). Nothing plays the click yet, and apps cannot do it themselves: there is no
global per-key hook, because the UI manager only gives events to the foreground app. Please play
a very short tick (about 3 ms at 2 to 3 kHz, quiet, through `cz_audio_*` or the beep path) on
key press. Read the setting the same way as `input.repeat_*` (re-read every 2 s), and skip it
while the music player is playing. The input driver's matrix path or `cz_input_push()` would be
a natural place for it.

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
