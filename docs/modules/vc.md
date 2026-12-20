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
```

On emulated platforms everything prints cleanly with state
`unavailable (emulated)` and exit status 0 - booting under QEMU is unaffected.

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
  bad-handle negatives; emulated degradation.  362 checks, all pass.
* **Integration**: boot under QEMU headless and run `serial vchiq status` - the
  command exists and reports `unavailable (emulated)` without disturbing boot.
* **Hardware**: after deploy, `hwinfo` must show `GPU 0x1c000000 (64 MiB)` and
  `vchiq status` must reach `connected`; doorbell counters move when messages
  travel.  Each device round is recorded in docs/HW_BRINGUP.md.

## Not done yet (later milestones)

* Bulk transfers: the fragment pool is published but unused until M2's service
  (`cz_vchiq_bulk_*`) actually needs it.
* H.264 / MMAL services, A2DP over VCHIQ, and any sustained traffic shaping.
* A full service registry (we hand out fixed local ports 0..7 only).
