# drivers/vc — VCHIQ transport to the VideoCore IV

CardputerOS talks to the VideoCore through **VCHIQ**: a shared-memory message
channel in RAM the boot firmware hands back to us.  This module is M1 of the
VideoCore work (the H.264 pipeline): a freestanding C11 transport with service
open/close/send/recv, written from the public BCM2835 ARM Peripherals
documentation and the protocol as observed in the Linux kernel's VCHIQ driver
(BSD-licensed; consulted as reference only - none of its code is vendored).
It runs on hardware only; the emulator and plain QEMU degrade cleanly
(`cz_vchiq_connect()` returns `-CZ_ENODEV`, state `unavailable (emulated)`).

## What the firmware needs (M0)

`config/config.txt` sets `start_x=1` and `gpu_mem=64`, so the boot firmware is
`start_x.elf` + `fixup_x.dat` - the full VPU firmware (hardware H.264).
VideoCore RAM is then `0x1C000000-0x20000000` (64 MiB) and ARM RAM ends at
`0x1C000000`; the MMU leaves the VideoCore region unmapped on hardware
(docs/modules/kernel.md).  The DMA pool (`CZ_DMA_BASE 0x1A000000`, 16 MiB,
non-cacheable) still sits below all of it, so slot memory can never collide
with the GPU.  `hwinfo` shows the split: `memory ARM 0x00000000-0x1c000000`
plus `GPU 0x1c000000 (64 MiB)` (from mailbox tag 0x00010005).

## The wire contract (exact, with static asserts in `vc_priv.h`)

The channel base is one page the ARM allocates and publishes to the firmware;
`slot index 0` is slot zero itself, then 64 data slots of 4096 bytes:

```
cz_vc_slot_zero_t (1288 B, offset asserts):
  magic 'VCHI', version 8 / min 3, slot_zero_size, slot_size 4096,
  max_slots 128, max_slots_per_side 64, platform_data[2]
  master (offset 32) ... slave (offset 404) ... slots[] (offset 776)
```

Each side's shared state (`cz_vc_shared_state_t`, 372 B) carries:
`initialised`, its two `remote_event`s (`trigger`, `recycle`; each
`armed`,`fired` - peer fields we may write), `tx_pos`, the published
`slot_queue[64]` of slot indices plus `slot_queue_recycle` (the cursor the
*consumer* writes back when it releases a slot), the slot-range claim
(`slot_sync`, `slot_first`, `slot_last`), and `debug[11]` (DEBUG_ENTRIES +
10 conditional entries, `VCHIQ_ENABLE_DEBUG=1` in `vchiq_cfg.h`).  We are the **slave**; the firmware
owns the master side.  Both sides compute the same split: one sync slot plus
31 data slots each - master 1..32, slave 33..64, which the firmware checks
against its own arithmetic.  `platform_data[0]`/`[1]` publish the bulk
fragment pool (64 x 128 B right after the slots, chained as bus addresses);
control traffic never touches it - it exists for M2 bulk transfers.

Messages are `{int msgid; int size}` headers at byte-exact positions in the
slot stream: `msgid = type<<24 | srcport<<12 | dstport`, wire types
PADDING 0, CONNECT 1, OPEN 2 (fourcc + client_id + versions), OPEN_ACK 3
(short version), CLOSE 4, DATA 5 (BULK_* 6-9 reserved), PAUSE 10, RESUME 11.
A message never crosses a slot end: the producer writes a PADDING header that
exactly fills the remainder (its `size` is the leftover bytes minus the
header; the padding `msgid` is literal zero).  Strides are eight-byte aligned
(`vc_calc_stride`).  Slot queue positions are byte cursors divided by 4096 and
masked with 63 - wrap-around is exercised in the host suite.

## Bring-up sequence (`vc_transport_init`, then `cz_vchiq_connect`)

1. `cz_dma_alloc(65*4096 + fragments)` from the non-cacheable pool; the bus
   address is `CZ_PHYS_TO_BUS` (bit 30 = the L2-uncached alias, the
   `dma-ranges` of `bcm2837.dtsi`).  Idempotent; a failed mailbox call keeps
   the allocation so `vchiq init` only redoes the firmware handshake.
2. Fill slot zero: identity fields, both slot ranges, the fragment chain, and
   seed our published `slave.slot_queue` with indices 34..64 plus the recycle
   cursor at 31, exactly like the firmware seeds its own side; we also mark
   **our** `slave.initialised = 1` before the mailbox call (each side marks its
   own state - on hardware the firmware waits for ours as it sets
   `master.initialised` in return).
3. Mailbox tag **VCHIQ_INIT 0x00048010** with the slot-zero bus address as the
   value; `cz_mbox_call_tag()` sends it and the firmware zeroes the value when
   it accepts the channel (the same check Linux makes).  On hardware that also
   lights `master.initialised` - `vc_wait_peer_initialised()` gates the first
   message on it (bounded, no idle timer).
4. Attach the doorbell IRQ - exactly one line, like Linux: the BCM2835
   basic-block bit 2, which our `kernel/core/irq.c` numbers as 64 + 2 = 66
   (`VC_IRQ_BASIC_BIT2`; matches the Raspberry Pi device-tree binding of the
   VCHIQ doorbell).  The ARM<->VC doorbell block sits at peripheral offset
   0xB840 (`VC_DOORBELL_BASE`): reading BELL0 (offset 0) acknowledges the
   ARM-side bell (`VC_ARM_DS_ACTIVE` marks a real ring), writing BELL2
   (offset 8) interrupts the VPU slot handler.  An earlier run also attached
   bank-1 line 2 "just in case"; on the CM0 that produced a stuck-pending
   storm (~150-200 pointless dispatches/s while idle, rule 9 violation), so
   it is gone - measured behavior shows every real peer message waking us via
   basic bit 2 (`vchiq status` counts both lines apart for bring-up).
5. Start one cooperative RX thread (priority normal), then exchange CONNECT:
   our CONNECT carries nothing (the peer learns versions from slot zero); the
   arriving CONNECT's wire type is 1 and `version_common` becomes the peer's
   slot-zero `version`.  `cz_vchiq_connected()` flips once both directions have
   landed.

## Hardware bring-up log (honest, still open)

Runs with `start_x.elf` on the Cardputer Zero (gpu_mem=64):

* With the fixed layout the handshake now **succeeds on hardware**:
  VCHIQ_INIT answers `value 0x00000000` (acceptance, exactly like Linux's
  check), `master.initialised` lights, the firmware writes `debug[0] = 11`
  over our seeded value (its own DEBUG_MAX - proof it parsed our shared
  state), seeds `master.slot_queue` byte-identically to our pre-seed
  (`q[0..3]=2 3 4 5`, recycle cursor 31), and sends `VCHIQ_MSG_CONNECT`
  (msgid `0x01000000`) into `master.tx_pos`.  `vchiq status` reports
  `connected`, peer version 8, tx/rx `0x8`, one basic-bit doorbell ring for
  that CONNECT; idle afterwards adds **zero** wakeups from this module.
* Earlier runs saw VCHIQ_INIT answer `value 0xffffffff` - a rejection under
  Linux's semantics - with every slot zero variant tried then (debug counts,
  remote-event padding, versions 8 and 6, bus vs plain addresses).
  **Root cause was the layout**: an earlier build used
  `DEBUG_MAX = 12` / shared state 376 B / slot zero 1296 B and
  `max_slots 65` / `max_slots_per_side 32`; the firmware's exact ABI
  (`tools/cache/ref/vchiq/vchiq_cfg.h` + `vchiq_core.h`, fetched BSD-3 headers)
  demands `VCHIQ_MAX_SLOTS 128`, `VCHIQ_MAX_SLOTS_PER_SIDE 64`, shared state
  **372** bytes (`slot_queue[64]` + `debug[11]`) and slot zero **1288** bytes,
  with `max_slots`/`max_slots_per_side` published verbatim from `vchiq_cfg.h`
  even though we only allocate 65 slot pages (upstream Linux's `TOTAL_SLOTS`
  is the same).  The static asserts in `vc_priv.h` now pin those numbers.
* Mailbox **ALLOCATE_MEMORY (0x0003000C) / LOCK_MEMORY (0x0003000D)** work
  (`vchiq fw`): handle `2`, size echo, locked address around `0x1eb.....`
  which sits inside the GPU carve-out.  Writing slot zero into that locked
  buffer **hard-hung the device** once - treat locked carve addresses as off
  limits until proven; the transport allocates from our own DMA pool again.
* With the wrong tag `0x0003000C` (memory allocation, mistaken for INIT) the
  firmware returned success and rang our bell repeatedly without initialising
  anything - that is why the first probes looked alive while silent.

`connected` is now observed on hardware.  The service primitives remain
partially proven: `vchiq open MMAL` sends OPEN correctly (payload `{fourcc,
client_id, version, version_min}` = 12 bytes, exactly upstream's
`vchiq_open_payload`) but the firmware answers with
`MAKE_CLOSE(0, srcport)` - its `fail_open` path, meaning no listening
service for `MMAL` exists in this firmware state until something else
registers it.  That is M2 work (VC service discovery / keepalive), not a
transport defect: OPEN/CLOSE framing, ports and the close-echo all travel
the wire fine (tx `0x28`, rx `0x10`, one more real doorbell ring).  Idle
after a failed open stays quiet (no storm), and `master.trigger` ends
unarmed-unfired like upstream expects.

## Remote events and the doorbell (no polling, power-safe)

Upstream semantics are kept for the wait side: a waiter sets its local event's
`armed` before sleeping and clears it after (with barriers); the signalling
side writes `fired` into the *peer's* state; the IRQ handler reads BELL0
(which acks) and re-fires every fired+armed pair so a lost doorbell can never
strand a sleeper.  **Ring policy differs from upstream on purpose:** we ring
the VPU bell on every signal even when the peer has not armed - during
bring-up the start_x stub on the CM0 was seen firing our trigger while its
own armed flag stayed clear, and an ARM that only rang on armed risked
starving the channel there.  While idle nothing fires: the RX thread waits on one wait
queue armed around `trigger` + `recycle`, wakes only on the doorbell IRQ,
drains everything without sleeping, then blocks again.  No timers, no busy-wait
(AGENTS rule 9).

## Transmit / receive algorithms

TX mirrors `reserve_space` + `queue_message`: a private byte cursor, a
PADDING header when a message would cross the slot end, flush-and-signal
(publish `slave.tx_pos` up to the boundary, fire the peer's trigger, then wait
on our availability queue) when the next queue position has no recycled slot
yet - with a bounded timeout so senders never hang forever.  Publish order is
strictly content, barrier, `tx_pos`, signal.

RX mirrors `parse_rx_slots`: follow the peer's published `master.tx_pos` byte by
byte; take the slot index from `master.slot_queue[position & 63]` at each
boundary, hold one use-count reference per slot, dispatch, release when the
slot is fully read (release pushes the index into the **peer's** `slot_queue`
at its recycle cursor and fires the peer's recycle event).  Dispatch handles:
CONNECT (peer version), OPEN_ACK (marks our service open), CLOSE - the wire
protocol has no close acknowledge, a second CLOSE travelling back *is* the ack,
so an in-flight close completes on it and an unsolicited one is echoed and
drops the entry; PAUSE is answered with RESUME right away; DATA lands in the
per-service ring (`VC_RX_RING` entries, usable capacity RING-1, messages over
`VC_SVC_MSG_MAX` = 768 bytes truncated with a log, overflow drops newest with a
log rather than corrupting).

## Service API (`include/cz/vchiq.h`)

Local ports are 0..7 and the handle is port+1.
`cz_vchiq_open()` sends the OPEN payload `{fourcc, client_id 0, version,
version_min}`; a timed-out call leaves the entry OPENING and a retry only waits
again - it never double-sends.  `cz_vchiq_close()` is retryable the same way:
CLOSE out once, then wait for the echo CLOSE; the entry frees when it arrives.
An abandoned OPEN/CLOSESENT entry keeps its port until reboot (one of eight) -
an accepted M1 trade-off; firmware tolerates repeated CLOSEs.  Send/recv return
`-CZ_EINVAL` for dead handles; oversize sends (> 4088 B) are rejected before
anything hits the wire.

## Generic MMAL client (M2: `include/cz/mmal.h`, `drivers/vc/mmal.c`)

The MMAL service is opened with the reference identity exactly: FOURCC built
LOWERCASE (`CZ_MMAL_SERVICE_FOURCC` = `'m','m','a','l'` = `0x6d6d616c`) and
versions `15` / minimum `10`.  The message magic uses the opposite packing
(`CZ_MMAL_MAGIC` = `0x6c616d6d`); mixing them up makes the firmware take its
`fail_open` path and answer OPEN with CLOSE.

* **Wire ABI** is pinned by `_Static_assert`s in `include/cz/mmal.h`, measured
  against `tools/cache/ref/mmal/`: header 24 B, port 64 B, es format 32 B, es
  union 44 B, port-info reply 292 B (port @24, format @88, es @120,
  extradata @164), action-with-port 76 B, action-with-handles 20 B,
  buffer message 272 B, parameter set/get 400 / 396 B, whole message ≤ 512 B.
  `VC_SVC_MSG_MAX` is asserted ≥ `CZ_MMAL_MSG_MAX_SIZE`, so a full MMAL reply
  never gets truncated on the way in.
* **Synchronous RPC**: every request carries a per-message `context` (never 0;
  0 marks an unsolicited message).  The client matches a reply on
  `(magic, type, context)`; events (`MMAL_MSG_TYPE_EVENT_TO_HOST`),
  service-closed notices and late answers after a timeout are drained and
  logged instead of being mistaken for our answer.  Status codes are mapped to
  `-CZ_E*` once by `cz_mmal_status_to_err()`.
* **Generic plane** for both target pipelines: `cz_mmal_component_create /
  _destroy / _enable / _disable` (components live in a static pool of 6; the
  slot index doubles as `client_component`), `cz_mmal_port_info_get / _set /
  _refresh`, port enable/disable through the with-port PORT_ACTION frame, and
  `cz_mmal_port_parameter_set / _get` with the reference size accounting
  (`size = 8 + value_size`).
* **GPU-internal tunnel** `cz_mmal_port_connect(out, in)`: disable the source
  port if it carries traffic, DISCONNECT any previous partner on handles,
  copy the geometry the tunnel needs onto the destination, PORT_INFO_SET +
  PORT_INFO_GET there, then `MMAL_MSG_PORT_ACTION_TYPE_CONNECT` naming the
  destination's component/port handles - no ARM buffers move.  `_disconnect`
  is the reverse order and clears the bookkeeping on BOTH sides.  Measured on
  hardware this firmware does NOT answer a handle-variant PORT_ACTION that
  names a real peer (see "Firmware matrix" below); the client semantics follow
  the reference driver so it works wherever the VPU implements it.
* **Short buffers without bulk**: `cz_mmal_port_post_short(port, data, len)`
  sends BUFFER_FROM_HOST with the payload inside the message - the path
  upstream uses for opaque and clock ports.  No reply is expected; later
  traffic drains whatever the VPU returns.  Measured on hardware: posts are
  accepted, yet tunnelling still does not come up on this build.
* **Bring-up verbs for actions**: `cz_mmal_port_action_with_port()` sends any
  action number in the with-port frame, and
  `cz_mmal_ports_action_with_handles()` sends any action in the handle frame.
  They touch no client state and exist because firmware builds answer
  different subsets.  `cz_mmal_port_set_requirements()` is the normal wrapper
  for action 6 (SET_REQUIREMENTS).
* **Service name override**: the setting `mmal.fourcc` (hex integer, default
  unset = lowercase `'mmal'`) opens a differently-named MMAL service; measured
  here, uppercase `'MMAL'` (0x4d4d414c) is NOT registered (-CZ_ENOENT), while
  the lowercase service works.  `cz_mmal_set_service_fourcc()` sets the same
  thing at runtime for experiments (`mmal svc`).
* **Buffer shapes ready for M3**: `cz_mm_buffer_msg_t` (272 B) mirrors
  BUFFER_FROM_HOST / BUFFER_TO_HOST including `drvbuf`, the echoed header and
  `short_data`; `cz_mmal_buffer_fill_wire() / _parse_wire()` convert our DMA
  descriptor without needing a VPU, so host tests cover them.
* **Power-safe and lazy**: nothing opens at boot and no timer ever runs; the
  service comes up on first use and `cz_mmal_deinit()` closes it again while
  no component owns it (`-CZ_EBUSY` refuses to tear down a live pipeline).
  Idle after a command stays quiet.  On emulated platforms every entry point
  returns `-CZ_ENODEV` cleanly.

## Shell command

```
vchiq            (same as status; on hardware the first look brings the channel up)
vchiq init       explicit bring-up / retry after a failure
vchiq status     platform, state, slot-zero bus + sizes, versions, tx/rx byte
                 positions, doorbell counts per line, open services, last error
vchiq peek       raw slot-zero fields both sides (bring-up diagnostics)
vchiq dump SLOTS head  - hexdump a slot's first words + BELL0 status (hardware)
vchiq st          system-timer window + irq counts (storm attribution)
vchiq fw          ALLOCATE_MEMORY/LOCK_MEMORY mailbox probe (hardware only)
vchiq open FOURCC  connect + one service OPEN attempt (live wire probe)

mmal                     usage line (exit 1)
mmal version             GET_VERSION: `mmal: version major=... minor=... minimum=...`
mmal probe               create video_decode, create the isp (both name forms),
                       fall back to an available target when isp is missing,
                       rehearse the GPU tunnel, then disconnect / destroy /
                       close; every step prints what the firmware really said
                       and the summary ends PASS or FAIL.  Exit 0 only when
                       everything it claims actually worked
mmal try NAME            create one component by name and show its ports
mmal pair A B [FLAGS]    create two components and try out0 -> in0; FLAGS tune
                       the rehearsal for bring-up measurements:
                         ena   enable both ports first
                         both  also push the source format
                         raw   plain DISCONNECT with no peer first
                         post  enable ports after a failed attempt
                         dst / src   enable only one side
                         noset skip the format push on the target
                         reqs  SET_REQUIREMENTS on the target first
                         buf   post short buffers on both sides first
                         rep   repeat the connect attempt up to four times
mmal act NAME DIR IDX enable|disable|set|get     one verb on one port
mmal post NAME DIR IDX [LEN]  send one short buffer (payload in the message)
mmal dbgact NAME DIR IDX ACT   raw action number in the with-port frame (0..6)
mmal dbgtun A DIR IDX B DIR IDX ACT  raw action number in the handle frame
mmal svc HEX|default     open the service under another fourcc and report what
                       answers there (video_decode / isp / tunnel), then revert
mmal req VER MIN|default re-open asking for another protocol revision and show
                       exactly what that revision answers; restores the pinned
                       request afterwards
mmal status                vchiq state, whether 'mmal' is open, live components
mmal close                 release the service when nothing uses it
```
DIR is `ctl`, `in`, `out` or `clk`; IDX is the port index inside that type.

## Firmware matrix (measured 2026-12-20, build ae193da248b5543e, slot A/B both)

The Cardputer Zero's start_x build speaks MMAL versions 15/10 over lowercase
`'mmal'` and answers GET_VERSION `major=16 minor=1 minimum=10`.  Component
registration differs from upstream clients: **plain names** work while
`vc.ril.*` is refused with status ENOSYS (-38 mapped).

| Name | Create |
|---|---|
| `null_sink`, `clock`, `video_render`, `opaque_copy`, `scheduler`, `splitter`, `video_encode`, `video_decode` | ok (handle 0x40-ish per component) |
| `isp`, `resize`, `image_fx`, `video_splitter`, `image_decode`, `egl_render`, `hvs`, `source`, `rawcam`, `coverage`, `transition`, `visualisation`, `audio_render`, `text_scheduler`, `camera_render`, `vc.ril.*` | -CZ_ENOSYS |
| `camera` | -CZ_ENOMEM (path exists; `gpu_mem=64` cannot host it) |

Verbs answered (measured through `mmal act` / `dbgact` / `dbgtun`):

| Message | Result on hardware |
|---|---|
| COMPONENT_CREATE / DESTROY, PORT_INFO_GET / _SET, COMPONENT_ENABLE / DISABLE | status success |
| PORT_ACTION with-port ENABLE(1), FLUSH(3), SET_REQUIREMENTS(6) | status success |
| PORT_ACTION with-port INVALID(0), DISABLE on some ports, CONNECT-as-port(4) | status EINVAL |
| PORT_ACTION with-handles DISCONNECT with **zero** peer handles | status success |
| PORT_ACTION with-handles any action naming a **real** peer (video, clock, self) | no reply at all: the client times out after 3 s (-CZ_ETIMEDOUT) and the service survives |
| uppercase `'MMAL'` service | OPEN refused (-CZ_ENOENT) |

Two further hypotheses were measured and rejected:

* **Buffers first.** Posting short buffers on both sides (`mmal pair ... buf`,
  `mmal post`) succeeds - `post out0 64: 0; post in0 64: 0` - and then the
  tunnel behaves exactly as before: EINVAL where formats mismatch, silence
  where they would fit.  So waiting ports are not the cause.
* **Connect before enabling.** Raw CONNECT straight after create with nothing
  enabled and no format pushed (`mmal dbgtun video_decode out 0 opaque_copy in 0 4`,
  scheduler -> opaque_copy, decode -> null_sink) timed out too: `handles
  action 4: -110` each time, components destroyed cleanly afterwards.  Cold
  ordering changes nothing either.
* **Protocol revision.** `mmal req VER MIN` re-opens asking for versions 14/10
  and 12/10 as well; every one of them answers GET_VERSION `major=16 minor=1
  minimum=10`, creates the same components, and the tunnel attempt is still
  EINVAL / silence.  Nothing is hidden behind an older revision.
* **Scheduler in the middle.** Upstream clients wire graphs through a
  `scheduler` component, and this firmware does register one (`mmal try
  scheduler` gives a real handle and ports 1/1/1).  Tried both directions:
  `video_decode out -> scheduler in` produced only silence (-CZ_ETIMEDOUT),
  and `scheduler out -> opaque_copy in` answered EINVAL immediately even
  with SET_REQUIREMENTS and short buffers posted first.  Mediating through
  the scheduler changes nothing.
* **Firmware variant.** The pinned fetch keeps exactly one boot set in
  `tools/cache/firmware/boot/` (bootcode.bin, fixup_x.dat, start_x.elf,
  plus start.elf/start_cd.elf for other carve-outs); there is no second
  MMAL-bearing build cached here, and `gpu_mem` cannot go above 64 because
  our kernel needs ARM RAM to reach 0x1B000000.  Other service names were
  probed directly too: uppercase `'MMAL'`, `'vcsm'`, `'vcos'`, `'khrn'` answer
  OPEN with ENOENT, `'ril!'` and `'maxl'` come back EAGAIN (-104), and exotic
  component spellings (`ril_isp`, `isp0`, `image_write`) are refused like the
  isp itself.  Of these only the lowercase `'mmal'` control plane answers.
  Shared memory was asked for by the wrong name here: see below.
  The upstream connect path was audited too: `mmal_vc_port_connect()` builds
  the same handle-variant PORT_ACTION we build (`component_handle`,
  `port_handle`, `action`, `param.connect.component_handle`,
  `param.connect.port_handle`) and sends it synchronously, so our framing and
  ordering match the reference driver exactly.

So on this build the control plane works except GPU tunnels: CONNECT/DISCONNECT
on handles are never answered for real peers.  `mmal probe` therefore reports
`tunnel connect FAILED` honestly; nothing pretends a tunnel came up.
Repeatability was confirmed: two probe runs in a row leave no components
behind (`mmal status` empty afterwards, service closed).

On emulated platforms everything prints cleanly with state
`unavailable (emulated)` and exit status 0 - booting under QEMU is unaffected.

* **Licensing honesty**: the wire shapes and the action / status numbers come
  from the BSD-3-licensed MMAL reference headers under `tools/cache/ref/mmal/`
  (`mmal-msg.h`, `mmal_port.h`, ...) which are read-only references here; the
  code is our own C11.  The Linux kernel's `mmal-vchiq.c/.h` (GPL-2.0) was
  consulted only for *behaviour facts* during bring-up (which verbs answer);
  no text or structure was copied from GPL files into this tree.

### Shared memory: the SMEM service

The firmware can take a range of our RAM as a memory object of its own (the service behind Linux's `vc-sm-cma`, "vcsm").
Its name is `'SMEM'`, version 1. A refusal (-104) says only that the name or the versions do not fit: `vchiq open FOURCC VERSION MINIMUM`
asks with others than 8 and 3, and a minimum of 0 is sent as 3.

`drivers/vc/smem.c` (`include/cz/smem.h`) is the client: open, lend a range, take it back. `vchiq smem` tries it with 64 KB.
The exchange, as seen on a Cardputer Zero (2027-01-02):

| Request (`type`, id, body) | Answer |
|---|---|
| 9, client version 2 | `80000009`: it will say when memory is free again |
| 8, import: type 1 (not cached), bus address, size, our tag, allocator, name[32] | the id, and a handle |
| 4, free: handle, 0 | `8000000b`: bus address, size, our tag, handle |

* **The memory belongs to the firmware until that last answer**, also after the handle was given up: MMAL holds a reference of
  its own. `cz_smem_take_back()` waits for it; when it fails, the memory has to stay allocated.
* Ranges are whole 4 KB pages. They may be cacheable heap: `cz_smem_lend()` writes the CPU cache back and empties it, and whoever
  reads what the VideoCore wrote invalidates it first. The CPU must not write there meanwhile.
* The service stays open while anything is lent. A firmware that does not announce releases is refused.
* The firmware may ask for memory itself (type 12); that is always declined (type 10 with address 0). It has not asked yet.

**Zero copy in MMAL.** `cz_mmal_port_zero_copy()` sets the port parameter ZERO_COPY (4, a 32-bit boolean) while the port is
disabled. Buffer messages then carry `is_zero_copy` and the SMEM handle in the data field of their header, and no bulk transfer
follows, in either direction. A returned buffer says with offset and length where the picture is. `services/video` uses it
(docs/modules/video.md); for an input port it has not been tried.

## Testing

* **Host suite** `tests/host/vc/run.sh` (ASan/UBSan, `-DCZ_VC_HOST_TEST`: MMIO,
  mailbox and IRQ hooks become stubs; wait queues never block - an idle hook
  drives the mock instead).  `mock_vpu.c` mirrors the firmware's master-side
  algorithm byte-exactly against our own slot memory: it seeds its side on the
  accepted VCHIQ_INIT, answers OPEN/CLOSE inline, and recycles slots.
  `test_vc.c` checks: the 1288-byte slot-zero layout with every offset; message packing
  and round trips; strides and padding written over dirtied tails; queue
  position wrap past 64 with real recycle stalls (a producer outrunning a
  consumer that only catches up when driven); the full CONNECT handshake;
  armed/unarmed doorbell rules (ring only while armed, handler ack + re-fire,
  both lines counted apart); service open/close/send/recv round trips including
  the retry-no-double-send semantics, truncation at the queue cap, ring
  overflow drop, unsolicited CLOSE echo, PAUSE->RESUME; oversize-send and
  bad-handle negatives; emulated degradation.
* **MMAL client** is covered by `test_mmal.c` against a firmware-side worker,
  `mock_mmal.c`, which answers DATA through a responder hook added to
  `mock_vpu.c` (default NULL leaves every older check untouched): it parses
  `cz_mm_msg_t`, verifies magic/type/context, and replies byte-correctly to
  GET_VERSION (15/1/10), COMPONENT_CREATE (distinct handles, per-name port
  counts: decode 1/1/0, isp 1/2/0), PORT_INFO_GET (port handle, requirements
  3 x 2048 minimum / 5 x 4096 recommended, es video geometry 1920x1080,
  'avc1' on the decode output and ISP 'RV1F' on isp outputs, SPS extradata),
  PORT_INFO_SET (stored, echoed back, format/extradata compared with the
  client cache) and PORT_ACTION - asserting that ENABLE/DISABLE arrive in the
  with-port frame while CONNECT/DISCONNECT arrive in the handle frame with the
  right partner handles (the builder was also read side-by-side against
  upstream `port_action_handle()`: same five u32 fields in the same order,
  sent at `sizeof(port_action_handle)`, so the refusals on hardware cannot be
  blamed on our framing).  Two knobs reproduce what firmware forces on us: one
  failing status (EINVAL on create -> -CZ_EINVAL with the pool slot released
  and no bogus DESTROY; ENOENT on a port read -> -CZ_ENOENT with the cache
  kept), and junk ahead of the real reply (an EVENT_TO_HOST frame plus a
  dead-context look-alike the client must drain).  Wire ABI sizes/offsets, the
  lowercase 'mmal' fourcc and magic, the receive cap (no truncation of a
  512-byte message), status mapping, the buffer conversions, lazy open/close
  counts, the GPU tunnel round trip, emulated degradation and the timeout bound
  are all checked, and the whole probe runs three times to prove teardown
  leaves no slot behind.  BUFFER_FROM_HOST is modelled too (shape checks on
  `drvbuf`, `payload_in_message` and the short payload; the worker answers
  nothing because buffers return filled).  Destroying a component frees its
  port records as firmware does, so the tables cannot fill up out of order.
* **Zero copy** is covered by `test_zero.c`: `services/video` and `smem.c` against `mock_zero.c`, a firmware model that writes
  into the lent memory and checks who owns it. It plays whole streams, changes the picture size, stops in the middle, refuses at
  each step (service, protocol, parameter, a single range) and releases late or never.
  Total 6235 checks with the two MMAL parts, all pass, under ASan/UBSan and TSan.
* **Integration**: boot under QEMU headless and run `serial vchiq status` plus
  `serial mmal version` - both commands exist and report cleanly (`mmal version`
  prints the protocol it speaks, labelled `emulated: ... nothing answered`) and
  exit without disturbing boot.
* **Integration script** `tests/integration/test_mmal.py` follows the czlib
  conventions (guest boot, `cmd()` on the serial shell, artifact transcripts,
  `@test(id, "shell")`).  It asserts the emulated degradation strings for
  `mmal version` / `status` / `probe`, that `close` stays clean, and that
  boot itself logs nothing about `mmal` (lazy open).  This sandbox has no
  Python interpreter at all, so it could not be executed here; a live bridge
  scenario printed exactly:
  `mmal: protocol major=15 minimum=10 (emulated: no VideoCore here, nothing
  answered)` → `vchiq idle (not started), services open 0` +
  `mmal service closed` → `mmal unavailable (emulated): no VideoCore here` →
  `mmal service closed`, `[czrun] exit 0` with no fault anywhere.
* **Integration checks** are scripted in `tests/integration/test_mmal.py`: it
  boots a guest, runs `mmal version`, `status`, `probe` and `close`, asserts the
  emulated degradation strings, and asserts that nothing about `mmal` appears at
  boot (lazy by design).  Inside this sandbox there is no Python interpreter,
  so the suite could not be executed here; a live headless scenario through the
  emulator bridge did run instead and printed exactly:
  `protocol major=15 minimum=10 (emulated: no VideoCore here, nothing answered)`,
  `vchiq idle (not started), services open 0 / mmal service closed`,
  `mmal unavailable (emulated): no VideoCore here`, then `mmal service closed`
  and `[czrun] exit 0` with no fault anywhere.
* **Hardware**: after deploy, `hwinfo` must show `GPU 0x1c000000 (64 MiB)` and
  `vchiq status` must reach `connected`; doorbell counters move when messages
  travel.  Each device round is recorded in docs/HW_BRINGUP.md.

## Bulk receive cache ownership

Page lists live in the non-cacheable DMA pool. A bulk receive can also
target contiguous kernel heap memory. The caller owns whole 64-byte ARM
cache lines, including any padding after the last 32-byte firmware line.
VCHIQ cleans and invalidates the range before publishing the request and
invalidates it after a successful DONE. The pool skips both operations.
MMAL copies inline payloads with the CPU. Callers can consume either kind
of frame immediately and must not unconditionally invalidate it again.

An idle MMAL port returns `-CZ_ETIMEDOUT`. A missing bulk RX completion
returns `-CZ_ESHUTDOWN` and the destination must remain allocated until the
service acknowledges closure. The VC host suite checks cache operation
order on cached RX, the pool and inline paths, and a missing DONE. On the
device the pictures match those of zero copy; the timeout recovery path has
not run there.

## Not done yet (later milestones)

* A full service registry (we hand out fixed local ports 0..7 only).
* A2DP headphones and the USB drive (mass storage) mode; standby current.

M3 is done: BUFFER_FROM_HOST / BUFFER_TO_HOST with bulk transfers, format-change
events and the ARM-side colour conversion live in `services/video`
(docs/modules/video.md), measured on hardware.  The isp component stays
unregistered, so scaling and RGB565 conversion run on the Cortex-A53.
