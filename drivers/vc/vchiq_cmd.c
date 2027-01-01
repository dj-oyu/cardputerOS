/* `vchiq` shell command: status + lazy bring-up of the VideoCore IV channel. */
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/board.h>
#include <cz/mem.h>
#include <cz/smem.h>
#include <cz/vchiq.h>
#include <stdlib.h>
#include <string.h>
#include "vc_priv.h"

/* drivers/vc/vchiq.c (kernel builds only): the mailbox bring-up probe that
 * asks the firmware about ALLOCATE_MEMORY / LOCK_MEMORY.  Declared here at
 * file scope, never nested inside a function body.                    */
extern int vc_hw_fw_probe(u32 bytes, u32 align, u32 out[4]);

static const char *plat_name(int p)
{
    switch (p) {
    case CZ_PLATFORM_HW:   return "hw";
    case CZ_PLATFORM_EMU:  return "emu";
    case CZ_PLATFORM_QEMU: return "qemu";
    default:               return "unknown";
    }
}

static void print_status(cz_tty_t *t, const cz_vchiq_status_t *s)
{
    cz_tty_printf(t, "platform    %s\n", plat_name(s->platform));
    if (s->platform != CZ_PLATFORM_HW && !cz_vchiq_connected())
        cz_tty_printf(t, "state       unavailable (emulated): no VideoCore here\n");
    else
        cz_tty_printf(t, "state       %s\n", cz_vchiq_state_str(s->state));
    if (s->slot_zero_bus) {
        cz_tty_printf(t, "slot zero   bus 0x%08x (%u KiB slots + fragments)\n",
                      (unsigned)s->slot_zero_bus, (unsigned)(s->slot_mem_bytes >> 10));
        cz_tty_printf(t, "versions    local %d (min %d), peer %d\n",
                      (int)s->local_version, (int)s->version_min, (int)s->peer_version);
        cz_tty_printf(t, "positions   tx 0x%08x rx 0x%08x\n",
                      (unsigned)s->tx_pos, (unsigned)s->rx_pos);
    }
    cz_tty_printf(t, "doorbells   gpu line 2: %u, basic bit 2: %u\n",
                  (unsigned)s->doorbell_gpu, (unsigned)s->doorbell_basic);
    cz_tty_printf(t, "services    %u open\n", (unsigned)s->services_open);
    if (s->last_error)
        cz_tty_printf(t, "last error  %d (retry with: vchiq init)\n", s->last_error);
}

/* Raw peer-state dump for bring-up debugging on hardware.                  */
static void print_peek(cz_tty_t *t)
{
    const volatile cz_vc_slot_zero_t *z =
        (const volatile cz_vc_slot_zero_t *)vc_slot_base();
    if (!z) {
        cz_tty_printf(t, "no transport\n");
        return;
    }
    cz_tty_printf(t, "sz magic %08x ver %d min %d zsize %d slot %d max %d side %d pd0 %08x pd1 %d\n",
                  (unsigned)z->magic, z->version, z->version_min, z->slot_zero_size,
                  z->slot_size, z->max_slots, z->max_slots_per_side,
                  (unsigned)z->platform_data[0], z->platform_data[1]);
    cz_tty_printf(t, "master init %d first %d last %d sync %d tx %d\n",
                  z->master.initialised, z->master.slot_first, z->master.slot_last,
                  z->master.slot_sync, z->master.tx_pos);
    cz_tty_printf(t, "  trig a/f %d/%d recy a/f %d/%d syncT a/f %d/%d syncR a/f %d/%d\n",
                  z->master.trigger.armed, z->master.trigger.fired,
                  z->master.recycle.armed, z->master.recycle.fired,
                  z->master.sync_trigger.armed, z->master.sync_trigger.fired,
                  z->master.sync_release.armed, z->master.sync_release.fired);
    cz_tty_printf(t, "  queue_recycle %d q[0..3]=%d %d %d %d debug[0..3]=%d %d %d %d\n",
                  z->master.slot_queue_recycle, z->master.slot_queue[0],
                  z->master.slot_queue[1], z->master.slot_queue[2], z->master.slot_queue[3],
                  z->master.debug[0], z->master.debug[1], z->master.debug[2],
                  z->master.debug[3]);
    cz_tty_printf(t, "slave  init %d first %d last %d sync %d tx %d\n",
                  z->slave.initialised, z->slave.slot_first, z->slave.slot_last,
                  z->slave.slot_sync, z->slave.tx_pos);
    cz_tty_printf(t, "  trig a/f %d/%d recy a/f %d/%d queue_recycle %d\n",
                  z->slave.trigger.armed, z->slave.trigger.fired,
                  z->slave.recycle.armed, z->slave.recycle.fired,
                  z->slave.slot_queue_recycle);
    /* Headers visible at the start of the interesting slots.             */
    for (int i = 1; i <= 3; i++) {
        const volatile cz_vc_header_t *h =
            (const volatile cz_vc_header_t *)VC_SLOT_DATA(vc_slot_base(), i);
        cz_tty_printf(t, "  slot %d hdr msgid %08x size %d\n", i,
                      (unsigned)h->msgid, (int)h->size);
    }
}

/* Raw slot byte dump + doorbell register status (hardware bring-up).   */
static void print_dump(cz_tty_t *t, int slot, int words)
{
    const volatile u32 *base = (const volatile u32 *)vc_slot_base();
    if (!base || slot < 0 || slot >= 65) {
        cz_tty_printf(t, "no transport / bad slot\n");
        return;
    }
    cz_tty_printf(t, "bell0 %08x\n", vc_hw_rd(VC_BELL0));
    for (int i = 0; i < words; i += 4) {
        cz_tty_printf(t, "slot %d @%4d: %08x %08x %08x %08x\n", slot, i * 4,
                      base[slot * 1024 + i], base[slot * 1024 + i + 1],
                      base[slot * 1024 + i + 2], base[slot * 1024 + i + 3]);
    }
}

/* BCM2835 legacy system timers sit at peripheral module offset 0x3000
 * (kernel/core/selftest.c uses the same window); bank1 line 2 is a system
 * timer IRQ in that numbering.  Dump CS + counters + comparators to tell
 * stuck-pending timer noise from real VCHIQ doorbell rings (bring-up aid). */
static void print_st(cz_tty_t *t)
{
    const uintptr_t st = CZ_PERIPH_BASE + 0x3000;
    /* Raw window; selftest uses CS +0, "CLO" +4 and C3 +0x18. */
    cz_tty_printf(t, "st 0x3000: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                  mmio_read32(st), mmio_read32(st + 4), mmio_read32(st + 8),
                  mmio_read32(st + 0x0C), mmio_read32(st + 0x10),
                  mmio_read32(st + 0x14), mmio_read32(st + 0x18),
                  mmio_read32(st + 0x1C));
    cz_tty_printf(t, "irq counts: bank1 line 2 %u, basic bit 2 %u\n",
                  cz_irq_count(VC_IRQ_GPU_LINE2), cz_irq_count(VC_IRQ_BASIC_BIT2));
}

static int sub_st(cz_tty_t *tty)
{
    if (cz_platform() != CZ_PLATFORM_HW) {
        cz_tty_printf(tty, "st needs hardware\n");
        return 1;
    }
    print_st(tty);
    return 0;
}

static int sub_dump(cz_tty_t *tty, int argc, char **argv)
{
    if (cz_platform() != CZ_PLATFORM_HW || !vc_slot_base()) {
        cz_tty_printf(tty, "dump needs hardware with a live transport\n");
        return 1;
    }
    int slot = argc >= 3 ? atoi(argv[2]) : -1;
    int words = argc >= 4 ? atoi(argv[3]) : 16;
    if (words > 64) words = 64;
    print_dump(tty, slot, words);
    return 0;
}

static int sub_peek(cz_tty_t *tty)
{
    print_peek(tty);
    return 0;
}

/* Mailbox bring-up probe: ALLOCATE_MEMORY / LOCK_MEMORY echoes. */
static int sub_fw(cz_tty_t *tty)
{
    if (cz_platform() != CZ_PLATFORM_HW) {
        cz_tty_printf(tty, "fw probe needs hardware\n");
        return 1;
    }
    u32 out[4];
    cz_vchiq_status_t st0;
    cz_vchiq_get_status(&st0);
    u32 bytes = st0.slot_mem_bytes ? st0.slot_mem_bytes
                                   : (128u * 4096u + 4u * VC_FRAG_BYTES);
    int r = vc_hw_fw_probe(bytes, 4096, out);
    cz_tty_printf(tty, "alloc/lock r=%d: %08x %08x | lock %08x %08x\n",
                  r, out[0], out[1], out[2], out[3]);
    return r < 0 ? 1 : 0;
}

/* Bring the channel up and try one service OPEN - a live probe that
 * also wakes the firmware's VCHIQ master if it was idle.       */
static int sub_open(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 3 || strlen(argv[2]) != 4) {
        cz_tty_printf(tty, "usage: vchiq open FOURCC [VERSION [MINIMUM]] (4 characters)\n");
        return 1;
    }
    /* A service whose version does not fit refuses like one that is not there. */
    short ver = argc > 3 ? (short)atoi(argv[3]) : 8, min = argc > 4 ? (short)atoi(argv[4]) : argc > 3 ? ver : 3;
    u32 fourcc = CZ_VCHIQ_FOURCC(argv[2][0], argv[2][1], argv[2][2], argv[2][3]);
    int r = cz_vchiq_connect();
    if (r == -CZ_ENODEV) {
        cz_tty_printf(tty, "vchiq unavailable (emulated): no VideoCore here\n");
        return 1;
    }
    unsigned h = 0; short pv = 0;
    cz_tty_printf(tty, "opening %s (%08x)...\n", argv[2], fourcc);
    int ro = cz_vchiq_open(fourcc, ver, min, &h, &pv, 15000);
    if (ro == 0) {
        cz_tty_printf(tty, "open ok: handle %u peer version %d\n", h, (int)pv);
        (void)cz_vchiq_close(h, 2000);
    }
    else
        cz_tty_printf(tty, "open failed (%d)\n", ro);
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    print_status(tty, &st);
    return ro == 0 ? 0 : 1;
}

/* Lends the firmware's SMEM service (drivers/vc/smem.c) a buffer and takes it back. */
static int sub_smem(cz_tty_t *tty)
{
    enum { BYTES = 64 << 10 };
    int r = cz_smem_open();
    if (r < 0) {
        cz_tty_printf(tty, "smem: no service (%d)\n", r);
        return 1;
    }
    u32 handle = 0;
    u8 *buf = cz_memalign(CZ_SMEM_ALIGN, BYTES);
    r = buf ? cz_smem_lend(buf, BYTES, &handle) : -CZ_ENOMEM;
    cz_tty_printf(tty, "smem: %u KB lent: %d, handle %08x\n", BYTES >> 10, r, handle);
    bool keep = r == -CZ_ETIMEDOUT;
    if (r == 0) {
        r = cz_smem_take_back(handle, 3000);
        keep = r < 0;
        cz_tty_printf(tty, "smem: taken back: %d\n", r);
    }
    if (!keep)
        cz_free(buf);
    cz_smem_close();
    cz_tty_printf(tty, "smem: %s, %u ranges still lent\n", r == 0 ? "PASS" : "FAIL", cz_smem_lent());
    return r == 0 ? 0 : 1;
}

static int sub_connect(cz_tty_t *tty)
{
    cz_tty_printf(tty, "connecting VCHIQ...\n");
    int r = cz_vchiq_connect();
    if (r == 0)
        cz_tty_printf(tty, "vchiq connected\n");
    else if (r == -CZ_ENODEV)
        cz_tty_printf(tty, "vchiq unavailable (emulated): no VideoCore here\n");
    else
        cz_tty_printf(tty, "vchiq connect failed (%d)\n", r);
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    print_status(tty, &st);
    return cz_vchiq_connected() ? 0 : 1;
}

/* On hardware a plain `vchiq status` brings the channel up once, so
 * the first look already reports the live state.  A failure stays
 * repairable with `vchiq init`.                                 */
static int sub_status(cz_tty_t *tty)
{
    if (cz_platform() == CZ_PLATFORM_HW && !cz_vchiq_connected()) {
        int r = cz_vchiq_connect();
        if (r < 0)
            cz_tty_printf(tty, "(handshake incomplete, retry: vchiq init)\n");
    }
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    print_status(tty, &st);
    /* Plain status stays informational: it reported success before even
     * when the handshake was incomplete (`vchiq init` is the failing
     * path), so this returns 0 exactly like the old do_connect == false
     * tail of cmd_vchiq.                                                 */
    return 0;
}

/* Short argument router: every subcommand lives in its own helper above. */
static int cmd_vchiq(cz_tty_t *tty, int argc, char **argv)
{
    const char *sub = argc >= 2 ? argv[1] : "status";
    if (!strcmp(sub, "st"))
        return sub_st(tty);
    if (!strcmp(sub, "dump"))
        return sub_dump(tty, argc, argv);
    if (!strcmp(sub, "peek"))
        return sub_peek(tty);
    if (!strcmp(sub, "fw"))
        return sub_fw(tty);
    if (!strcmp(sub, "open"))
        return sub_open(tty, argc, argv);
    if (!strcmp(sub, "smem"))
        return sub_smem(tty);
    if (!strcmp(sub, "init") || !strcmp(sub, "connect"))
        return sub_connect(tty);
    if (!strcmp(sub, "status"))
        return sub_status(tty);
    cz_tty_printf(tty, "usage: vchiq [status|peek|init|open FOURCC [VERSION [MINIMUM]]|smem] - VideoCore IV VCHIQ transport\n");
    return 1;
}

CZ_SHELL_CMD(vchiq, "vchiq [status|peek|init|open FOURCC|smem] - VideoCore IV VCHIQ transport",
             cmd_vchiq);
