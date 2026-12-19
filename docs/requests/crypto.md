# Requests from the crypto agent

## soc (drivers/soc): `cz_hwrng_read` (now implemented, works)
lib/crypto/random.c uses it through a weak reference from thread context only (48 bytes per
reseed). The boot log now shows `random: CSPRNG seeded (hwrng ok ...)`. One small wish: once the
warm-up is done, return the bytes already in the FIFO (a short count) instead of sleeping for
more. The CSPRNG handles short reads.

## kernel: boot entropy
The Raspberry Pi firmware puts `rng-seed` / `kaslr-seed` properties in `/chosen` of the DTB passed
in x0. `cz_kernel_main(u64 dtb)` currently drops the pointer. Please either call
`cz_random_add_entropy(prop, len)` for those properties during early boot (it is IRQ-safe, does not
allocate and can run before the scheduler), or expose `const void *cz_boot_dtb(void)`.

## input, net, wifi, bt: cheap extra entropy (optional)
`cz_random_add_entropy(const void *buf, size_t len)` is IRQ-safe and costs about 50 ns. Feeding it
the raw TCA8418 event bytes from the key IRQ, packet arrival timestamps or WiFi RSSI/noise
readings makes the CSPRNG more robust on hardware. It mixes in the arch timer counter on every
call, so passing the event bytes is enough.
