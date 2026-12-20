// Formal model of generic MMAL component/port lifecycle, GPU-internal tunneling,
// and DMA buffer ownership across ARM <-> VideoCore IV.
//
// Applies to:
//   - Local playback: video_decode ==(tunnel)==> isp -> RGB565 LCD
//   - Camera/HTTP:    camera ==(tunnel)==> video_encode -> lwIP HTTP
//
// Invariants:
//   - inv_buffer_conservation: ARM-owned + VPU-in-flight buffers always == TOTAL_BUFS (no leak / double-free)
//   - inv_no_uaf_on_destroy:   component cannot be destroyed while VPU holds any buffer
//   - inv_tunnel_safety:       tunnel connect/disconnect only when ports are disabled
module mmal_pipeline {
  pure val TOTAL_BUFS = 2   // fixed double-buffer in DMA pool (2 x 108.8 KB for 320x170 RGB565)

  var compAlive: bool
  var compEnabled: bool
  var portEnabled: bool
  var tunneled: bool
  var armOwned: int         // buffers owned by ARM (free or rendering)
  var vpuInFlight: int      // buffers submitted to VPU (BUFFER_FROM_HOST, awaiting BUFFER_TO_HOST)
  var flushRequested: bool

  action init = all {
    compAlive' = false,
    compEnabled' = false,
    portEnabled' = false,
    tunneled' = false,
    armOwned' = TOTAL_BUFS,
    vpuInFlight' = 0,
    flushRequested' = false,
  }

  action createComp = all {
    not(compAlive),
    compAlive' = true,
    compEnabled' = false,
    portEnabled' = false,
    tunneled' = false,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    flushRequested' = false,
  }

  // MMAL rule: connect/disconnect tunnel ONLY when port is disabled
  action connectTunnel = all {
    compAlive,
    not(portEnabled),
    not(tunneled),
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = true,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    flushRequested' = flushRequested,
  }

  action disconnectTunnel = all {
    compAlive,
    not(portEnabled),
    tunneled,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = false,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    flushRequested' = flushRequested,
  }

  action enableComp = all {
    compAlive,
    not(compEnabled),
    compAlive' = compAlive,
    compEnabled' = true,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    flushRequested' = flushRequested,
  }

  action enablePort = all {
    compAlive,
    not(portEnabled),
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = true,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    flushRequested' = false,
  }

  // ARM submits one DMA buffer to VPU (BUFFER_FROM_HOST)
  action submitBuffer = all {
    compAlive,
    compEnabled,
    portEnabled,
    not(flushRequested),
    armOwned > 0,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned - 1,
    vpuInFlight' = vpuInFlight + 1,
    flushRequested' = flushRequested,
  }

  // VPU returns one completed (or flushed) buffer to ARM (BUFFER_TO_HOST)
  action completeBuffer = all {
    vpuInFlight > 0,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned + 1,
    vpuInFlight' = vpuInFlight - 1,
    flushRequested' = flushRequested,
  }

  // Begin disabling port: blocks new submits until VPU returns all in-flight buffers
  action requestPortDisable = all {
    compAlive,
    portEnabled,
    not(flushRequested),
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = portEnabled,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = vpuInFlight,
    flushRequested' = true,
  }

  // Port disable completes ONLY after VPU has returned all in-flight buffers
  action finishPortDisable = all {
    compAlive,
    portEnabled,
    flushRequested,
    vpuInFlight == 0,
    compAlive' = compAlive,
    compEnabled' = compEnabled,
    portEnabled' = false,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = 0,
    flushRequested' = false,
  }

  action disableComp = all {
    compAlive,
    compEnabled,
    not(portEnabled),
    vpuInFlight == 0,
    compAlive' = compAlive,
    compEnabled' = false,
    portEnabled' = false,
    tunneled' = tunneled,
    armOwned' = armOwned,
    vpuInFlight' = 0,
    flushRequested' = false,
  }

  // Destroy component: requires port disabled, tunnel disconnected, and zero in-flight buffers
  action destroyComp = all {
    compAlive,
    not(compEnabled),
    not(portEnabled),
    not(tunneled),
    vpuInFlight == 0,
    compAlive' = false,
    compEnabled' = false,
    portEnabled' = false,
    tunneled' = false,
    armOwned' = armOwned,
    vpuInFlight' = 0,
    flushRequested' = false,
  }

  action step = any {
    createComp,
    connectTunnel,
    disconnectTunnel,
    enableComp,
    enablePort,
    submitBuffer,
    completeBuffer,
    requestPortDisable,
    finishPortDisable,
    disableComp,
    destroyComp,
  }

  val inv_buffer_conservation =
    (armOwned >= 0) and (vpuInFlight >= 0) and (armOwned + vpuInFlight == TOTAL_BUFS)

  val inv_no_uaf_on_destroy =
    (not(compAlive)) implies (vpuInFlight == 0 and armOwned == TOTAL_BUFS and not(portEnabled) and not(tunneled))

  val inv_no_inflight_when_disabled =
    (not(portEnabled)) implies (vpuInFlight == 0)

  val inv_all = inv_buffer_conservation and inv_no_uaf_on_destroy and inv_no_inflight_when_disabled
}
