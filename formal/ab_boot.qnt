// Formal model of CardputerOS A/B slots, tryboot, and M4 Linux multiboot
// under arbitrary power loss at any point in the update/switch lifecycle.
//
// Invariant: inv_never_bricked — after any power loss or reboot, the
// Raspberry Pi firmware ALWAYS selects a valid, bootable OS slot.
module ab_boot {
  type SlotState = str // "GOOD" | "WRITING" | "BAD" | "EMPTY"
  type BootTarget = str // "A" | "B" | "LINUX"

  var slotA: SlotState
  var slotB: SlotState
  var linuxOk: bool
  var osTxt: BootTarget       // persistent default in os.txt ("A" or "B")
  var trybootTxt: str         // "" | "A" | "B" | "LINUX" (consumed once by firmware)
  var running: BootTarget
  var trialPending: bool

  pure def slotValid(s: SlotState): bool = s == "GOOD"

  pure def targetValid(t: BootTarget, a: SlotState, b: SlotState, lin: bool): bool =
    if (t == "A") slotValid(a)
    else if (t == "B") slotValid(b)
    else lin

  // What the RPi GPU firmware boots on the next power-on / reboot:
  //   - If tryboot.txt is set, try it once (only on soft reboot; power loss ignores tryboot!)
  //   - Otherwise boot os.txt; if os.txt is missing/corrupt, firmware defaults to slot A.
  pure def nextBootOnPowerLoss(a: SlotState, b: SlotState, os: BootTarget, lin: bool): BootTarget =
    os

  action init = all {
    slotA' = "GOOD",
    slotB' = "EMPTY",
    linuxOk' = true,
    osTxt' = "A",
    trybootTxt' = "",
    running' = "A",
    trialPending' = false,
  }

  // Only write to the INACTIVE slot (never overwrite the persistent os.txt slot!)
  action beginWriteOtherSlot = {
    val target = if (osTxt == "A") "B" else "A"
    all {
      not(trialPending),
      slotA' = if (target == "A") "WRITING" else slotA,
      slotB' = if (target == "B") "WRITING" else slotB,
      linuxOk' = linuxOk,
      osTxt' = osTxt,
      trybootTxt' = trybootTxt,
      running' = running,
      trialPending' = trialPending,
    }
  }

  // Finish writing inactive slot (could be GOOD or BAD/crashing kernel)
  action finishWriteGood = all {
    (slotA == "WRITING") or (slotB == "WRITING"),
    slotA' = if (slotA == "WRITING") "GOOD" else slotA,
    slotB' = if (slotB == "WRITING") "GOOD" else slotB,
    linuxOk' = linuxOk,
    osTxt' = osTxt,
    trybootTxt' = trybootTxt,
    running' = running,
    trialPending' = trialPending,
  }

  action finishWriteBad = all {
    (slotA == "WRITING") or (slotB == "WRITING"),
    slotA' = if (slotA == "WRITING") "BAD" else slotA,
    slotB' = if (slotB == "WRITING") "BAD" else slotB,
    linuxOk' = linuxOk,
    osTxt' = osTxt,
    trybootTxt' = trybootTxt,
    running' = running,
    trialPending' = trialPending,
  }

  // Schedule one-shot tryboot into the inactive slot (does NOT touch os.txt!)
  action startTrybootOtherSlot = {
    val target = if (osTxt == "A") "B" else "A"
    val canTry = if (target == "A") (slotA == "GOOD" or slotA == "BAD")
                 else (slotB == "GOOD" or slotB == "BAD")
    all {
      not(trialPending),
      canTry,
      slotA' = slotA,
      slotB' = slotB,
      linuxOk' = linuxOk,
      osTxt' = osTxt,
      trybootTxt' = target,
      running' = running,
      trialPending' = true,
    }
  }

  // M4 Multiboot: schedule one-shot tryboot into slim Linux (os.txt stays CardputerOS!)
  action startTrybootLinux = all {
    not(trialPending),
    linuxOk,
    slotA' = slotA,
    slotB' = slotB,
    linuxOk' = linuxOk,
    osTxt' = osTxt,
    trybootTxt' = "LINUX",
    running' = running,
    trialPending' = false,
  }

  // Soft reboot: firmware consumes tryboot.txt once. If target is BAD, watchdog/user
  // falls back to os.txt on next boot.
  action softReboot = all {
    slotA' = slotA,
    slotB' = slotB,
    linuxOk' = linuxOk,
    osTxt' = osTxt,
    trybootTxt' = "",
    running' =
      if (trybootTxt != "" and targetValid(trybootTxt, slotA, slotB, linuxOk)) trybootTxt
      else osTxt,
    trialPending' = (trybootTxt != "" and trybootTxt != "LINUX" and targetValid(trybootTxt, slotA, slotB, linuxOk)),
  }

  // Commit trial slot after 10s healthy: only allowed when running a GOOD non-Linux slot!
  action commitTrial = all {
    trialPending,
    running != "LINUX",
    targetValid(running, slotA, slotB, linuxOk),
    slotA' = slotA,
    slotB' = slotB,
    linuxOk' = linuxOk,
    osTxt' = running,
    trybootTxt' = "",
    running' = running,
    trialPending' = false,
  }

  // Arbitrary power loss at ANY point: hardware boots os.txt (tryboot cleared by power cycle)
  action powerLoss = all {
    slotA' = slotA,
    slotB' = slotB,
    linuxOk' = linuxOk,
    osTxt' = osTxt,
    trybootTxt' = "",
    running' = nextBootOnPowerLoss(slotA, slotB, osTxt, linuxOk),
    trialPending' = false,
  }

  action step = any {
    beginWriteOtherSlot,
    finishWriteGood,
    finishWriteBad,
    startTrybootOtherSlot,
    startTrybootLinux,
    softReboot,
    commitTrial,
    powerLoss,
  }

  // Core anti-bricking invariants:
  // 1. The persistent default in os.txt is ALWAYS a valid GOOD CardputerOS slot.
  val inv_os_txt_always_good =
    (osTxt == "A" and slotA == "GOOD") or (osTxt == "B" and slotB == "GOOD")

  // 2. Currently running OS is always valid.
  val inv_running_valid =
    targetValid(running, slotA, slotB, linuxOk)

  // 3. After an immediate power loss from any state, the booted OS is always valid.
  val inv_never_bricked =
    inv_os_txt_always_good and inv_running_valid
}
