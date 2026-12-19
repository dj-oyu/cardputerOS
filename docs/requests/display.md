# Requests from the display agent

## soc (low priority)
* Panic screens: `cz_display_flush()` with IRQs masked uses polled `cz_spi_transfer()`. If a multi-chunk
  `cz_spi_write_dma()` was running, its next chunk is started from the IRQ, so `s.busy` never clears and
  `bus_acquire()` would block. A `cz_spi_abort(void)` (stop DMA, release the bus, IRQ-safe) would let the
  display driver take over the bus in that case.

## gui (FYI, battery)
* `cz_display_is_on()` is false while the panel sleeps. The driver then only updates its shadow copy (no SPI
  traffic) and writes the changes on wake, so drawing while off is correct but wastes CPU; skip rendering then.
* The ST7789 driver diffs every flush against what the panel shows and sends only changed pixels, so flushing
  a too-large dirty rect is cheap, but rendering less is still cheaper.
