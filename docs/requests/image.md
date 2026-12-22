
## From the power agent (config.txt / settings.ini)
* `config/config.txt` already matches what the power manager needs: `arm_freq=1000`, `arm_freq_min=600`
  (the governor uses the firmware min/max), `force_turbo=0`, `gpu_mem=16`, `core_freq=250`, HDMI ignore/blanking,
  `disable_splash=1`, `boot_delay=0`, no camera/display auto-detect. Thanks! Please do not add `force_turbo=1`
  or `over_voltage`. `initial_turbo=0`: leaving the boot turbo stalled a running USB transfer.
* Optional `settings.ini` defaults: `power.cpu_policy=1` (0 powersave, 1 ondemand, 2 performance),
  `power.critical_pct=2` (auto power-off level, 0 = off), and `power.trim=1` (switch off unused SoC power domains
  at boot). If these keys are missing, the code uses the same defaults.
