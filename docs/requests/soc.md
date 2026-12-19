# Requests from the soc agent

## kernel (low priority)
* `include/cz/kernel.h`: the comment on `CZ_IRQ_DMA(n)` says "channels 0-12". The GPU IRQ map is:
  * 16+n for channels 0-10
  * 27 shared by channels 11-14
  * 28 for "all channels"
  `drivers/soc/dma.c` handles this itself. Please change the comment so others don't register `CZ_IRQ_DMA(12)`.
* A `bool cz_irqs_masked(void)` (DAIF.I) would be useful. `drivers/soc` reads DAIF directly so that SPI never
  blocks or yields when it is called with IRQs masked (the panic screen).

## FYI for users of soc
* display: `cz_spi_abort()` now exists and is IRQ-safe. After it, `cz_spi_transfer()` works in IRQ context or with IRQs masked:
  * it returns -EBUSY instead of blocking when the bus is taken
  * it never yields
* crypto: `cz_hwrng_read()` no longer sleeps. It returns the bytes in the FIFO right now (possibly 0 during warm-up).
  `cz_hwrng_read_full()` is the blocking variant.
* storage: `cz_dma_wait(ch, ms)` and `cz_dma_set_callback()` are available if polling `cz_dma_active()` gets costly.
  Set `CZ_DMA_TI_INTEN` in the last CB to get the IRQ.
