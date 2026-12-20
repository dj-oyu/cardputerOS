# services/video — H.264 hardware decode and the ARM side of the picture (M3)

`vc.ril.video_decode` turns Annex-B H.264 into I420 on the VideoCore; this module
receives those pictures over MMAL and turns them into RGB565 for the 320x170
panel on the Cortex-A53.  `vc.ril.isp` is not registered in this firmware
(docs/modules/vc.md), so colour conversion and scaling live here, on the ARM.

## Files

| File | Role |
|---|---|
| `nal.c` | Annex-B walk: 3- and 4-byte start codes, emulation prevention, NAL census, access-unit grouping (IDR boundaries, `first_mb_in_slice`, trailing parameter sets), bounds checks for malformed streams |
| `csc.c` | BT.601 limited-range I420 -> RGB565 with fixed point (x256): `R = 298*(Y-16) + 409*(Cr-128)`, `G = ... - 208*(Cb-128) - 100*(Cr-128)`, `B = ... + 516*(Cb-128)`, each `+128` then `>>8`.  The portable row is the reference; a linked `cz_csc_row_fast` replaces it for contiguous rows |
| `csc_neon.c` | AArch64 fast row: eight pixels through int32x4 lanes, chroma duplicated pairwise because 4:2:0 shares one sample per two columns.  Products are summed before the single `>>8`, so its output matches the scalar row exactly.  Host suites never compile this file |
| `session.c` | One-session MMAL pipeline: open, configure ports, feed access units, take pictures, render, close |
| `cmd_h264.c` | `h264 bench|play|info <file>` shell command |

## Session sequence that this firmware actually accepts (measured on hardware)

1. Create `video_decode`; read both port formats with `PORT_INFO_GET`.
2. INPUT: push the reported format with our buffering (`buffer_num 4`, our DMA
   size) via `PORT_INFO_SET`, then enable.  Enabling without a prior SET is
   refused (-CZ_EINVAL); zeroing `es` was accepted but decoded nothing.
3. OUTPUT: keep the geometry/fourcc the component reported (it answers I420),
   raise the buffer count, `PORT_INFO_SET`, enable, and queue our own DMA
   buffers with `length = 0` (the VPU fills them).
4. Feed the first access unit (SPS+PPS+IDR together works).  The decoder sends
   `EVENT_FORMAT_CHANGED` on the output port with the true coded size and its
   recommended buffers (e.g. 320x176, 1 x 84480).  Then - and only then - do
   `PORT_INFO_SET` again, enable, and re-queue every buffer; pictures arrive
   after that.  Without the second SET the worker kept its old surface and
   never filled a frame.
5. Waiting happens on the VCHIQ doorbell inside `cz_mmal_port_wait()`; there is
   no polling loop and no timer in this module.  Buffers come from
   `cz_dma_alloc()` and are published with `CZ_PHYS_TO_BUS()`.
6. EOS is a flag-only buffer with `length = 0`; no dummy bulk transfer travels
   for it (an eight-byte dummy timed out against this firmware).

Geometry uses the crop/letterbox arithmetic that `formal/cbmc_video_frame.c`
proves: a fill-crop source rectangle inside the picture, or a letterbox
destination rectangle inside the panel, never a write past `dst_w x dst_h`
pixels.  Visible-rectangle cropping comes from the format event when present.

## Measured on hardware (320x176 stream, 60 access units, `.pi/perf-log.json`)

| Stage | convert us/frame | end-to-end us/frame | bench fps |
|---|---|---|---|
| scalar reference row | ~27610 | 60736 | ~9 |
| chroma LUT + pairwise chroma sampling | ~19118 | 52836 | ~16 |
| shared-chroma two-row conversion | ~13653 | 46408 | ~21 |
| NEON fast rows (also used by the two-row path) | ~4418 | 37553 | **~26** |

Run-to-run variance is real on this board (about +-15 %); every stage above was
reproduced over repeated benches of the same flashed kernel.

## Shell command

```
h264 bench /sd/test_320x176.h264   # decode only: frames=, coded/visible size, us/frame, fps, csc=name
h264 play  /sd/something.h264      # decode and present each frame to the panel
h264 info  /sd/something.h264      # NAL census and access-unit split without decoding
```

Ctrl+C (the shell interrupt) stops a running bench or play cleanly; the session
closes and `dmesg` shows `video: session closed after N frames`.

## Tests

* `tests/host/video/run.sh` - 481 checks over `nal.c` and `csc.c`: start codes,
  prevention bytes, NAL census, AU grouping, malformed bounds, a colour sweep
  against an independent floating-point BT.601 decoder, geometry invariants,
  scaled and letterboxed conversions into exactly-sized destinations.  It runs
  two sanitizer passes (ASan, then UBSan) over the same assertions because this
  toolchain crashes when both sanitizers are linked together at `-O1`; either
  sanitizer alone is clean, and the combined build passes at `-O0`.
* MMAL/VCHIQ transport, including bulk paths, is covered by `tests/host/vc`
  (1008 checks).
* `formal/cbmc_video_frame.c` proves the geometry helpers through `run.sh`.

## Not checked yet

* The NEON row has never been compared pixel-for-pixel against the scalar row
  on a captured device screenshot; its arithmetic mirrors the reference, and the
  host suite only covers the scalar path.  Visual confirmation on the panel
  during `h264 play` is pending.
* A2DP, USB mass storage and standby current remain open (docs/HW_BRINGUP.md).
