/* Shared declarations of the display host-test mocks. */
#pragma once
#include <cz/types.h>

void   mock_kernel_init(void);
void   mock_gkl_lock(void);
void   mock_gkl_unlock(void);
double mock_now_ms(void);
bool   mock_is_dma_mem(const void *p, size_t n);
extern int mock_verbose;
extern int mock_irq_masked;     /* pretend IRQs are masked (panic context) */

/* One SPI transfer as seen on the wire. */
typedef struct {
    int    dma;        /* 0 polled cz_spi_transfer, 1 cz_spi_write_dma */
    int    dc;         /* DC (GPIO25) level while it was clocked out    */
    u8    *data;
    const void *dma_source;  /* address only, never dereferenced */
    size_t len;
    double t_ms;       /* start time                                    */
    double t_end_ms;   /* completion time                               */
    u32    hz;         /* requested SCLK                                */
} xfer_t;
extern xfer_t *mock_xfers;
extern volatile int mock_nxfers;

typedef struct { double t_ms; int ch, permille; } pwm_ev_t;
extern pwm_ev_t mock_pwm[4096];
extern int mock_npwm;

extern int mock_errors;           /* protocol violations seen by the mocks */
extern int mock_dc_fsel;          /* function selected for GPIO25          */
extern int mock_dma_inflight;
extern double mock_spi_mhz;       /* simulated wire speed                  */
extern int mock_dma_enosys;       /* make cz_spi_write_dma fail -CZ_ENOSYS */
extern int mock_dma_fail;         /* 1: DMA hangs, 2: done() 300 ms late with half the data */
extern int mock_spi_aborts;       /* cz_spi_abort calls */
void mock_hw_init(void);
void mock_hw_error(const char *fmt, ...);
