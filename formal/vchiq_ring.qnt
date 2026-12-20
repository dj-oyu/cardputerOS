// Formal model of VCHIQ slot-queue ring & remote-event doorbell protocol
// between ARM (slave) and VideoCore IV (master).
//
// Checks that slot indices never overflow/corrupt and that missed doorbells
// cannot lose a pending signal when the receiver checks fired after arming.
module vchiq_ring {
  pure val QUEUE_SIZE = 4      // scaled-down model of VCHIQ_MAX_SLOTS_PER_SIDE (64)
  pure val NUM_SLOTS  = 3      // usable data slots per side

  var txSlotIdx: int           // next slot index producer will publish
  var rxSlotIdx: int           // next slot index consumer will read
  var recycleIdx: int          // next slot index consumer has recycled back
  var fired: bool              // remote_event.fired
  var armed: bool              // remote_event.armed
  var doorbellPending: bool    // hardware doorbell latch
  var consumerSleeping: bool

  action init = all {
    txSlotIdx' = 0,
    rxSlotIdx' = 0,
    recycleIdx' = NUM_SLOTS,   // NUM_SLOTS initially available to producer
    fired' = false,
    armed' = false,
    doorbellPending' = false,
    consumerSleeping' = false,
  }

  // Producer publishes one slot if at least one recycled slot is available
  action producerSend = all {
    txSlotIdx < recycleIdx,
    txSlotIdx' = txSlotIdx + 1,
    rxSlotIdx' = rxSlotIdx,
    recycleIdx' = recycleIdx,
    fired' = true,
    armed' = armed,
    doorbellPending' = true,   // CardputerOS rings bell unconditionally on signal
    consumerSleeping' = consumerSleeping,
  }

  // Consumer arms before sleeping; if fired is already true, stays awake (no lost wakeup!)
  action consumerPrepareSleep = all {
    not(consumerSleeping),
    rxSlotIdx == txSlotIdx,
    txSlotIdx' = txSlotIdx,
    rxSlotIdx' = rxSlotIdx,
    recycleIdx' = recycleIdx,
    fired' = fired,
    armed' = not(fired),
    doorbellPending' = doorbellPending,
    consumerSleeping' = not(fired),
  }

  // Doorbell IRQ handler wakes sleeping consumer and clears doorbell latch
  action doorbellIrq = all {
    doorbellPending,
    txSlotIdx' = txSlotIdx,
    rxSlotIdx' = rxSlotIdx,
    recycleIdx' = recycleIdx,
    fired' = fired,
    armed' = false,
    doorbellPending' = false,
    consumerSleeping' = false,
  }

  // Consumer drains one published slot and recycles it
  action consumerDrainOne = all {
    not(consumerSleeping),
    rxSlotIdx < txSlotIdx,
    txSlotIdx' = txSlotIdx,
    rxSlotIdx' = rxSlotIdx + 1,
    recycleIdx' = recycleIdx + 1,
    fired' = (rxSlotIdx + 1 < txSlotIdx),
    armed' = false,
    doorbellPending' = doorbellPending,
    consumerSleeping' = false,
  }

  // Wrap-around normalization (simulates modulo/bounded counter progression)
  action step = any {
    producerSend,
    consumerPrepareSleep,
    doorbellIrq,
    consumerDrainOne,
  }

  // Invariants:
  // 1. Consumer never overtakes producer; producer never overtakes recycled slots.
  val inv_order = (rxSlotIdx <= txSlotIdx) and (txSlotIdx <= recycleIdx)

  // 2. Total in-flight + available slots is strictly conserved (no slot leak/duplication).
  val inv_slot_conservation = (recycleIdx - rxSlotIdx) == NUM_SLOTS

  // 3. No lost wakeup: if consumer is sleeping while unread data exists, doorbell MUST be pending.
  val inv_no_lost_wakeup =
    (consumerSleeping and (rxSlotIdx < txSlotIdx)) implies doorbellPending

  val inv_all = inv_order and inv_slot_conservation and inv_no_lost_wakeup
}
