/* "hwinfo" shell command: board / firmware / clocks / thermal / memory. */
#include <cz/kernel.h>
#include <cz/soc.h>
#include <cz/tty.h>
#include "soc_priv.h"

u32  soc_dma_used_mask(void);
void soc_i2c_stats(u32 *xfers, u32 *nacks, u32 *timeouts, u32 *irqs);
void soc_spi_stats(u32 *xfers, u32 *dma_xfers, u32 *chunks, u32 *timeouts, u64 *bytes);
void soc_uart0_stats(u32 *baud, u32 *errors, u32 *overruns);

static const char *platform_str(void)
{
    switch (cz_platform()) {
    case CZ_PLATFORM_HW:   return "hardware";
    case CZ_PLATFORM_EMU:  return "QEMU + emulator bridge";
    case CZ_PLATFORM_QEMU: return "QEMU";
    default:               return "unknown";
    }
}

static void print_mhz(cz_tty_t *t, const char *name, u32 clk)
{
    u32 hz = 0, meas = 0, mn = 0, mx = 0;
    if (cz_mbox_get_clock_rate(clk, &hz) < 0) {
        cz_tty_printf(t, "  %-6s n/a\n", name);
        return;
    }
    cz_tty_printf(t, "  %-6s %4u.%u MHz", name, hz / 1000000, (hz / 100000) % 10);
    if (cz_mbox_get_clock_rate_measured(clk, &meas) == 0)
        cz_tty_printf(t, "  measured %u.%u", meas / 1000000, (meas / 100000) % 10);
    if (cz_mbox_get_min_clock_rate(clk, &mn) == 0 && cz_mbox_get_max_clock_rate(clk, &mx) == 0 && mn != mx)
        cz_tty_printf(t, "  (%u-%u)", mn / 1000000, mx / 1000000);
    cz_tty_printf(t, "\n");
}

static int cmd_hwinfo(cz_tty_t *t, int argc, char **argv)
{
    (void)argc; (void)argv;
    u32 rev = 0, fw = 0, model = 0;
    soc_board_info_t bi;
    cz_tty_printf(t, "platform  %s\n", platform_str());
    if (cz_mbox_get_board_revision(&rev) == 0) {
        soc_decode_revision(rev, &bi);
        if (bi.new_style)
            cz_tty_printf(t, "board     rev 0x%06x: Pi %s (type 0x%02x) r1.%u, %s, %u MiB, %s\n", rev,
                          bi.type_name, bi.type, bi.revision, bi.processor_name, bi.mem_mb,
                          bi.manufacturer_name);
        else
            cz_tty_printf(t, "board     rev 0x%x (old style)\n", rev);
    }
    if (cz_mbox_get_board_model(&model) == 0 && model)
        cz_tty_printf(t, "model     0x%x\n", model);
    u64 serial = 0;
    if (cz_mbox_get_board_serial(&serial) == 0)
        cz_tty_printf(t, "serial    %016llx\n", (unsigned long long)serial);
    u8 mac[6];
    if (cz_mbox_get_mac(mac) == 0)
        cz_tty_printf(t, "MAC       %02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1], mac[2], mac[3],
                      mac[4], mac[5]);
    if (cz_mbox_get_firmware_revision(&fw) == 0)
        cz_tty_printf(t, "firmware  0x%08x (%u)\n", fw, fw);

    u32 ab = 0, as = 0, vb = 0, vs = 0;
    if (cz_mbox_get_arm_memory(&ab, &as) == 0)
        cz_tty_printf(t, "memory    ARM 0x%08x-0x%08x (%u MiB)", ab, ab + as, as >> 20);
    if (cz_mbox_get_vc_memory(&vb, &vs) == 0)
        cz_tty_printf(t, ", GPU 0x%08x (%u MiB)", vb, vs >> 20);
    cz_tty_printf(t, "\n");

    cz_tty_printf(t, "clocks\n");
    print_mhz(t, "arm", CZ_CLK_ARM);
    print_mhz(t, "core", CZ_CLK_CORE);
    print_mhz(t, "v3d", CZ_CLK_V3D);
    print_mhz(t, "sdram", CZ_CLK_SDRAM);
    print_mhz(t, "emmc", CZ_CLK_EMMC);
    print_mhz(t, "uart", CZ_CLK_UART);

    u32 temp = 0, tmax = 0, thr = 0;
    if (cz_mbox_get_temperature(&temp) == 0) {
        cz_tty_printf(t, "temp      %u.%u C", temp / 1000, (temp % 1000) / 100);
        if (cz_mbox_get_max_temperature(&tmax) == 0)
            cz_tty_printf(t, " (limit %u C)", tmax / 1000);
        cz_tty_printf(t, "\n");
    }
    if (cz_mbox_get_throttled(&thr) == 0) {
        char buf[160];
        soc_throttled_str(thr, buf, sizeof(buf));
        cz_tty_printf(t, "throttled 0x%05x %s\n", thr, buf);
    }

    u32 mask = 0;
    cz_mbox_get_dma_channels(&mask);
    cz_tty_printf(t, "dma       firmware mask 0x%04x, in use 0x%04x\n", mask, soc_dma_used_mask());
    {
        u8 rb[16];
        int got = cz_hwrng_read_full(rb, sizeof(rb), 1000);
        cz_tty_printf(t, "hwrng     %s\n", got == (int)sizeof(rb) ? "ok (16 bytes read)" : got == -CZ_ETIMEDOUT ? "NO DATA within 1 s" : "error");
    }
    u32 x, n, to, irqs, dx, ch, baud, err, ovr;
    u64 bytes;
    soc_i2c_stats(&x, &n, &to, &irqs);
    cz_tty_printf(t, "i2c1      %u Hz, %u transfers, %u nack, %u timeout\n", cz_i2c_get_speed(), x, n, to);
    soc_spi_stats(&x, &dx, &ch, &to, &bytes);
    cz_tty_printf(t, "spi0      %u polled, %u dma (%u chunks), %llu bytes, %u timeouts\n", x, dx, ch,
                  (unsigned long long)bytes, to);
    soc_uart0_stats(&baud, &err, &ovr);
    if (baud)
        cz_tty_printf(t, "uart0     %u baud, %u errors (%u overruns)\n", baud, err, ovr);
    static const char *const cmn[] = { "gp0", "gp1", "gp2", "pcm", "pwm" };
    for (int i = 0; i < 5; i++) {
        u32 hz = cz_clk_get(i);
        if (hz)
            cz_tty_printf(t, "clk %-5s %u Hz\n", cmn[i], hz);
    }
    return 0;
}
CZ_SHELL_CMD(hwinfo, "hwinfo - board, firmware, clocks, temperature, memory", cmd_hwinfo);
