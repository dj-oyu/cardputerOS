// Formal model of generic MMAL component/port lifecycle, multi-caller session
// mutual exclusion (e.g. UI camera thread + shell H.264/probe thread),
// multi-chunk input flow control (ril.image_decode), FORMAT_CHANGED reconfig,
// and DMA buffer ownership across ARM <-> VideoCore IV.
//
// Invariants:
//   - inv_single_session_owner:      at most one caller owns the VCHIQ MMAL FIFO;
//                                    components/buffers exist only while owned
//   - inv_no_close_while_referenced: service stays open while initRefs > 0 or compAlive
//   - inv_buffer_conservation:       ARM-owned + VPU-in-flight == TOTAL_BUFS
//   - inv_input_bound:               0 <= inFlightIn <= MAX_IN_BUFS (strict 1-in-flight)
//   - inv_no_uaf_on_destroy:         component cannot be destroyed while VPU holds any buffer
module mmal_pipeline {
  pure val TOTAL_BUFS = 2
  pure val MAX_IN_BUFS = 1

  var serviceOpen: bool
  var initRefs: int
  var sessionOwner: str     // "" | "UI" | "SHELL"
  var compAlive: bool
  var compEnabled: bool
  var portEnabled: bool
  var tunneled: bool
  var armOwned: int
  var vpuInFlight: int
  var inFlightIn: int       // input DMA chunks currently owned by VPU
  var outReconfigPending: bool
  var flushRequested: bool

  action init = all {
    serviceOpen' = false,
    initRefs' = 0,
    sessionOwner' = "",
    compAlive' = false,
    compEnabled' = false,
    portEnabled' = false,
    tunneled' = false,
    armOwned' = TOTAL_BUFS,
    vpuInFlight' = 0,
    inFlightIn' = 0,
    outReconfigPending' = false,
    flushRequested' = false,
  }

  // Acquire exclusive MMAL streaming session (cz_mmal_session_acquire)
  action acquireSession(who: str): bool = all {
    sessionOwner == "",
    serviceOpen' = true,
    initRefs' = initRefs + 1,
    sessionOwner' = who,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  // Release streaming session (cz_mmal_session_release): only after component destroyed
  action releaseSession(who: str): bool = {
    val nextRefs = initRefs - 1
    all {
      sessionOwner == who,
      not(compAlive),
      initRefs > 0,
      initRefs' = nextRefs,
      serviceOpen' = nextRefs > 0,
      sessionOwner' = "",
      compAlive' = false,
      compEnabled' = false,
      portEnabled' = false,
      tunneled' = false,
      armOwned' = armOwned,
      vpuInFlight' = 0,
      inFlightIn' = 0,
      outReconfigPending' = false,
      flushRequested' = false,
    }
  }

  // Concurrent non-streaming init/deinit (e.g. mmal version query)
  action extraInit = all {
    initRefs < 4,
    serviceOpen' = true,
    initRefs' = initRefs + 1,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  action extraDeinit = {
    val nextRefs = initRefs - 1
    all {
      initRefs > (if (sessionOwner != "") 1 else 0),
      initRefs' = nextRefs,
      serviceOpen' = if (nextRefs > 0 or compAlive) true else false,
      sessionOwner' = sessionOwner,
      compAlive' = compAlive,
      compEnabled' = compEnabled,
      portEnabled' = portEnabled,
      tunneled' = tunneled,
      armOwned' = armOwned,
      vpuInFlight' = vpuInFlight,
      inFlightIn' = inFlightIn,
      outReconfigPending' = outReconfigPending,
      flushRequested' = flushRequested,
    }
  }

  action createComp = all {
    sessionOwner != "",
    serviceOpen,
    not(compAlive),
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = true,
    compEnabled' = false,
    portEnabled' = false,
    tunneled' = false,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = 0,
    outReconfigPending' = false,
    flushRequested' = false,
  }

  action connectTunnel = all {
    compAlive,
    not(portEnabled),
    not(tunneled),
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = true,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  action disconnectTunnel = all {
    compAlive,
    not(portEnabled),
    tunneled,
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = false,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  action enableComp = all {
    compAlive,
    not(compEnabled),
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = true,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  action enablePort = all {
    compAlive,
    not(portEnabled),
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = true,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn,
    outReconfigPending' = false,
    flushRequested' = false,
  }

  // Output buffer queue & return
  action submitBuffer = all {
    compAlive,
    compEnabled,
    portEnabled,
    not(flushRequested),
    not(outReconfigPending),
    armOwned > 0,
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned - 1,
    vpuInFlight' = vpuInFlight + 1,
    inFlightIn' = inFlightIn,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  action completeBuffer = all {
    vpuInFlight > 0,
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned + 1,
    vpuInFlight' = vpuInFlight - 1,
    inFlightIn' = inFlightIn,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  // Multi-chunk input feed & CZ_MM_IN_OTHER_PORT return (strict MAX_IN_BUFS bound)
  action feedInputChunk = all {
    compAlive,
    compEnabled,
    portEnabled,
    not(flushRequested),
    inFlightIn < MAX_IN_BUFS,
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn + 1,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  action returnInputChunk = all {
    inFlightIn > 0,
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn - 1,
    outReconfigPending' = outReconfigPending,
    flushRequested' = flushRequested,
  }

  // Output FORMAT_CHANGED event -> must disable & re-enable output port
  action emitFormatChanged = all {
    compAlive,
    compEnabled,
    portEnabled,
    not(flushRequested),
    not(outReconfigPending),
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn,
    outReconfigPending' = true,
    flushRequested' = true,
  }

  action requestPortDisable = all {
    compAlive,
    portEnabled,
    not(flushRequested),
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    inFlightIn' = inFlightIn,
    outReconfigPending' = outReconfigPending,
    flushRequested' = true,
  }

  action finishPortDisable = all {
    compAlive,
    portEnabled,
    flushRequested,
    vpuInFlight == 0,
    inFlightIn == 0,
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = false,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = 0,
    inFlightIn' = 0,
    outReconfigPending' = false,
    flushRequested' = false,
  }

  action disableComp = all {
    compAlive,
    compEnabled,
    not(portEnabled),
    vpuInFlight == 0,
    inFlightIn == 0,
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = compAlive,
    compEnabled' = false,
    portEnabled' = false,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = 0,
    inFlightIn' = 0,
    outReconfigPending' = false,
    flushRequested' = false,
  }

  action destroyComp = all {
    compAlive,
    not(compEnabled),
    not(portEnabled),
    not(tunneled),
    vpuInFlight == 0,
    inFlightIn == 0,
    serviceOpen' = serviceOpen,
    initRefs' = initRefs,
    sessionOwner' = sessionOwner,
    compAlive' = false,
    compEnabled' = false,
    portEnabled' = false,
    tunneled' = false,
    armOwned' = armOwned,
    vpuInFlight' = 0,
    inFlightIn' = 0,
    outReconfigPending' = false,
    flushRequested' = false,
  }

  action step = any {
    acquireSession("UI"),
    acquireSession("SHELL"),
    releaseSession("UI"),
    releaseSession("SHELL"),
    extraInit,
    extraDeinit,
    createComp,
    connectTunnel,
    disconnectTunnel,
    enableComp,
    enablePort,
    submitBuffer,
    completeBuffer,
    feedInputChunk,
    returnInputChunk,
    emitFormatChanged,
    requestPortDisable,
    finishPortDisable,
    disableComp,
    destroyComp,
  }

  val inv_single_session_owner =
    (compAlive implies sessionOwner != "") and
    ((sessionOwner != "") implies (serviceOpen and initRefs >= 1))

  val inv_no_close_while_referenced =
    (initRefs >= 0) and ((initRefs > 0 or compAlive) implies serviceOpen)

  val inv_buffer_conservation =
    (armOwned >= 0) and (vpuInFlight >= 0) and (armOwned + vpuInFlight == TOTAL_BUFS)

  val inv_input_bound =
    (inFlightIn >= 0) and (inFlightIn <= MAX_IN_BUFS)

  val inv_no_uaf_on_destroy =
    (not(compAlive)) implies (vpuInFlight == 0 and inFlightIn == 0 and armOwned == TOTAL_BUFS and not(portEnabled) and not(tunneled))

  val inv_no_inflight_when_disabled =
    (not(portEnabled)) implies (vpuInFlight == 0 and inFlightIn == 0)

  val inv_all =
    inv_single_session_owner and
    inv_no_close_while_referenced and
    inv_buffer_conservation and
    inv_input_bound and
    inv_no_uaf_on_destroy and
    inv_no_inflight_when_disabled
}
