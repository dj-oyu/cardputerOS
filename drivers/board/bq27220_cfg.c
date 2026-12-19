/* BQ27220 data memory programming - see bq27220_cfg.h.  Portable C (no
 * kernel headers): built by the kernel and by tests/host/power.
 *
 * Protocol (TRM SLUUBD4A, vendor bq27xxx_battery.c):
 *   Control()/MAC command: write 16-bit LE to 0x00.
 *   OperationStatus() 0x3A: SEC bits [2:1] = 1 full access, 2 unsealed,
 *     3 sealed; bit 10 (byte 0x3B bit 2) = CFGUPDATE.
 *   Data memory read: write the 16-bit address (LE) to 0x3E, wait 10 ms,
 *     MACDataLen() 0x61 = block length + 4, MACData() 0x40 = block (values are
 *     big endian).
 *   Data memory write: select + read the block as above, patch it, write the
 *     whole block to 0x40, wait 10 ms, write { MACDataSum, MACDataLen } to
 *     0x60/0x61, wait 20 ms.  Every value is read back and compared.       */
#include "bq27220_cfg.h"
#include <stdarg.h>
#include <string.h>
#include <stdio.h>

#define R_CTRL        0x00
#define R_FLAGS       0x0A     /* BatteryStatus() */
#define FLAG_BATTPRES 0x0008
#define R_FCC         0x12
#define R_RC          0x10
#define R_DCAP        0x3C
#define R_OPSTAT      0x3A
#define R_OPSTAT_HI   0x3B
#define R_MAC_ADDR    0x3E
#define R_MAC_DATA    0x40
#define R_MAC_SUM     0x60
#define R_MAC_LEN     0x61
#define MAC_BLOCK     32
#define MAC_OVERHEAD  4

#define SEC_MASK      0x0006
#define SEC_FULL      0x0002
#define SEC_UNSEALED  0x0004
#define SEC_SEALED    0x0006
#define OPHI_CFGUPDATE 0x04

#define MAC_BAT_INSERT      0x000D
#define MAC_SEALED          0x0030
#define MAC_RESET           0x0041
#define MAC_ENTER_CFG       0x0090
#define MAC_EXIT_CFG_REINIT 0x0091
#define MAC_FULL_ACCESS     0xFFFF
#define KEY_1               0x0414     /* vendor/Linux default key 0x04143672 */
#define KEY_2               0x3672
#define KEY_TRM             0x8000     /* TRM ROM default (0x8000, 0x8000) */

#define OPA_TEMPS           0x8000
#define OPA_BI_ENABLE       0x0080
#define OPA_BI_PUP_EN       0x0020

#define ROM_DEFAULT_FCC     3000
#define FCC_MIN_MAH         250

const bqc_pack_t bqc_cardputer_zero_v5 = {
    .design_mah = 1750, .design_mv = 3700, .fixed_edv0_mv = 3000, .external_ntc = false,
};

/* vendor bq27220_f7_dm_defaults_u16 / _u8 (CEDV profile of the CardputerZero cell) */
static const struct { const char *name; uint16_t addr, val; } f7_u16[] = {
    { "gauging-config", 0x929B, 0x093B },
    { "emf", 0x92A7, 3526 },
    { "cedv-c0", 0x92A9, 36 },
    { "cedv-r0", 0x92AB, 1224 },
    { "cedv-t0", 0x92AD, 2624 },
    { "cedv-r1", 0x92AF, 2420 },
    { "start-dod0", 0x92BD, 4120 },
    { "start-dod10", 0x92BF, 3951 },
    { "start-dod20", 0x92C1, 3841 },
    { "start-dod30", 0x92C3, 3741 },
    { "start-dod40", 0x92C5, 3653 },
    { "start-dod50", 0x92C7, 3594 },
    { "start-dod60", 0x92C9, 3554 },
    { "start-dod70", 0x92CB, 3516 },
    { "start-dod80", 0x92CD, 3466 },
    { "start-dod90", 0x92CF, 3391 },
    { "start-dod100", 0x92D1, 3010 },
    { "smoothing-start-voltage", 0x9272, 3700 },
    { "smoothing-delta-voltage", 0x9274, 100 },
    { "max-smoothing-current", 0x9276, 8000 },
    { "battery-low", 0x9251, 700 },
    { "sleep-current", 0x9217, 10 },
};
static const struct { const char *name; uint16_t addr; uint8_t val; } f7_u8[] = {
    { "cedv-tc", 0x92B1, 11 },
    { "cedv-c1", 0x92B2, 0 },
    { "current-deadband", 0x91DE, 5 },
    { "smoothing-config", 0x9271, 0x09 },
    { "eoc-smooth-current", 0x927B, 2 },
    { "eoc-smooth-current-time", 0x927C, 60 },
    { "hibernate-current", 0x9221, 0 },
};

/* ---------------------------------------------------------------- helpers */
static void logf_(const bqc_bus_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void logf_(const bqc_bus_t *b, const char *fmt, ...)
{
    if (!b->log)
        return;
    char msg[112];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    b->log(b->ctx, msg);
}

static int ctl(const bqc_bus_t *b, uint16_t cmd)
{
    uint8_t w[3] = { R_CTRL, (uint8_t)(cmd & 0xFF), (uint8_t)(cmd >> 8) };
    return b->wr(b->ctx, w, sizeof(w)) ? BQC_EIO : 0;
}

static int rd16(const bqc_bus_t *b, uint8_t reg, uint16_t *v)
{
    uint8_t d[2];
    if (b->rd(b->ctx, reg, d, 2))
        return BQC_EIO;
    *v = (uint16_t)(d[0] | d[1] << 8);
    return 0;
}

static int sec_state(const bqc_bus_t *b)
{
    uint16_t v;
    int r = rd16(b, R_OPSTAT, &v);
    return r ? r : (int)(v & SEC_MASK);
}

uint8_t bqc_dm_checksum(uint16_t addr, const uint8_t *data, size_t len)
{
    unsigned sum = (addr & 0xFF) + (addr >> 8);
    for (size_t i = 0; i < len; i++)
        sum += data[i];
    return (uint8_t)~sum;
}

int bqc_seal(const bqc_bus_t *b)
{
    int s = sec_state(b);
    if (s == SEC_SEALED)
        return 0;
    for (int i = 0; i < 2; i++) {          /* one retry: do not leave it unsealed */
        if (ctl(b, MAC_SEALED) == 0) {
            b->sleep_ms(b->ctx, 10);
            s = sec_state(b);
            if (s == SEC_SEALED)
                return 0;
        }
    }
    if (s < 0)
        return s;
    if (s != SEC_SEALED) {
        logf_(b, "bq27220: failed to seal (SEC %d)", s >> 1);
        return BQC_EPERM;
    }
    return 0;
}

static int send_keys(const bqc_bus_t *b, uint16_t k1, uint16_t k2)
{
    if (ctl(b, k1))
        return BQC_EIO;
    b->sleep_ms(b->ctx, 50);
    if (ctl(b, k2))
        return BQC_EIO;
    b->sleep_ms(b->ctx, 50);
    return sec_state(b);
}

int bqc_unseal(const bqc_bus_t *b)
{
    int s = sec_state(b);
    if (s < 0)
        return s;
    if (s == SEC_UNSEALED || s == SEC_FULL)
        return 0;
    if (s != SEC_SEALED)
        return BQC_EPERM;
    s = send_keys(b, KEY_1, KEY_2);
    if (s >= 0 && s != SEC_UNSEALED && s != SEC_FULL)
        s = send_keys(b, KEY_TRM, KEY_TRM);     /* SLUUBD4A ROM default */
    if (s < 0)
        return s;
    if (s != SEC_UNSEALED && s != SEC_FULL) {
        logf_(b, "bq27220: unseal keys rejected");
        return BQC_EPERM;
    }
    return 0;
}

static int full_access(const bqc_bus_t *b)
{
    int s = sec_state(b);
    if (s < 0)
        return s;
    if (s == SEC_FULL)
        return 0;
    if (s != SEC_UNSEALED)
        return BQC_EPERM;
    s = send_keys(b, MAC_FULL_ACCESS, MAC_FULL_ACCESS);
    if (s < 0)
        return s;
    if (s != SEC_FULL) {
        logf_(b, "bq27220: full access rejected");
        return BQC_EPERM;
    }
    return 0;
}

static int cfgupdate_active(const bqc_bus_t *b)
{
    uint8_t v;
    if (b->rd(b->ctx, R_OPSTAT_HI, &v, 1))
        return BQC_EIO;
    return (v & OPHI_CFGUPDATE) != 0;
}

static int set_cfgupdate(const bqc_bus_t *b, bool on)
{
    if (ctl(b, on ? MAC_ENTER_CFG : MAC_EXIT_CFG_REINIT))
        return BQC_EIO;
    if (on)
        b->sleep_ms(b->ctx, 2000);       /* TRM: long delay before polling */
    for (int i = 0; i < 20; i++) {
        b->sleep_ms(b->ctx, 100);
        int a = cfgupdate_active(b);
        if (a < 0)
            return a;
        if (a == (int)on)
            return 0;
    }
    logf_(b, "bq27220: timeout waiting for CFGUPDATE=%d", on);
    return BQC_ETIMEDOUT;
}

static int select_dm(const bqc_bus_t *b, uint16_t addr, unsigned *blen)
{
    uint8_t w[3] = { R_MAC_ADDR, (uint8_t)(addr & 0xFF), (uint8_t)(addr >> 8) };
    if (b->wr(b->ctx, w, sizeof(w)))
        return BQC_EIO;
    b->sleep_ms(b->ctx, 10);
    uint8_t len;
    if (b->rd(b->ctx, R_MAC_LEN, &len, 1))
        return BQC_EIO;
    if (len < MAC_OVERHEAD || len > MAC_OVERHEAD + MAC_BLOCK)
        return BQC_EIO;
    *blen = len - MAC_OVERHEAD;
    return 0;
}

int bqc_read_dm16(const bqc_bus_t *b, uint16_t addr, uint16_t *val)
{
    unsigned blen;
    uint8_t d[2];
    int r = select_dm(b, addr, &blen);
    if (r)
        return r;
    if (blen < 2)
        return BQC_EIO;
    if (b->rd(b->ctx, R_MAC_DATA, d, 2))
        return BQC_EIO;
    *val = (uint16_t)(d[0] << 8 | d[1]);
    return 0;
}

int bqc_read_dm8(const bqc_bus_t *b, uint16_t addr, uint8_t *val)
{
    unsigned blen;
    int r = select_dm(b, addr, &blen);
    if (r)
        return r;
    if (blen < 1)
        return BQC_EIO;
    return b->rd(b->ctx, R_MAC_DATA, val, 1) ? BQC_EIO : 0;
}

static int write_dm(const bqc_bus_t *b, uint16_t addr, const uint8_t *val, unsigned n)
{
    unsigned blen;
    uint8_t w[1 + MAC_BLOCK];
    int r = select_dm(b, addr, &blen);
    if (r)
        return r;
    if (blen < n)
        return BQC_EIO;
    if (b->rd(b->ctx, R_MAC_DATA, w + 1, blen))
        return BQC_EIO;
    memcpy(w + 1, val, n);
    w[0] = R_MAC_DATA;
    if (b->wr(b->ctx, w, 1 + blen))
        return BQC_EIO;
    b->sleep_ms(b->ctx, 10);
    uint8_t c[3] = { R_MAC_SUM, bqc_dm_checksum(addr, w + 1, blen), (uint8_t)(blen + MAC_OVERHEAD) };
    if (b->wr(b->ctx, c, sizeof(c)))
        return BQC_EIO;
    b->sleep_ms(b->ctx, 20);
    return 0;
}

static int update_dm16(const bqc_bus_t *b, const char *name, uint16_t addr, uint16_t val, bool *updated)
{
    uint16_t old;
    int r = bqc_read_dm16(b, addr, &old);
    if (r) {
        logf_(b, "bq27220: cannot read %s: %d", name, r);
        return r;
    }
    if (old == val)
        return 0;
    logf_(b, "bq27220: %s %u -> %u", name, old, val);
    uint8_t be[2] = { (uint8_t)(val >> 8), (uint8_t)(val & 0xFF) };
    r = write_dm(b, addr, be, 2);
    if (!r)
        r = bqc_read_dm16(b, addr, &old);
    if (!r && old != val)
        r = BQC_EIO;
    if (r) {
        logf_(b, "bq27220: writing %s failed: %d", name, r);
        return r;
    }
    *updated = true;
    return 0;
}

static int update_dm8(const bqc_bus_t *b, const char *name, uint16_t addr, uint8_t val, bool *updated)
{
    uint8_t old;
    int r = bqc_read_dm8(b, addr, &old);
    if (r) {
        logf_(b, "bq27220: cannot read %s: %d", name, r);
        return r;
    }
    if (old == val)
        return 0;
    logf_(b, "bq27220: %s %u -> %u", name, old, val);
    r = write_dm(b, addr, &val, 1);
    if (!r)
        r = bqc_read_dm8(b, addr, &old);
    if (!r && old != val)
        r = BQC_EIO;
    if (r) {
        logf_(b, "bq27220: writing %s failed: %d", name, r);
        return r;
    }
    *updated = true;
    return 0;
}

/* ---------------------------------------------------------------- public */
int bqc_clear_stuck(const bqc_bus_t *b)
{
    uint16_t fcc, rc;
    if (rd16(b, R_FCC, &fcc) || rd16(b, R_RC, &rc))
        return 0;                                  /* vendor: read error = nothing to do */
    if (fcc <= 32767 && rc <= 32767)
        return 0;
    logf_(b, "bq27220: FCC 0x%04x RC 0x%04x invalid, resetting the gauge", fcc, rc);
    int r = bqc_unseal(b);
    if (!r) {
        b->sleep_ms(b->ctx, 50);
        r = ctl(b, MAC_RESET);
        if (!r) {
            b->sleep_ms(b->ctx, 2000);
            if (rd16(b, R_FCC, &fcc) == 0 && rd16(b, R_RC, &rc) == 0 && (fcc > 32767 || rc > 32767))
                logf_(b, "bq27220: FCC 0x%04x RC 0x%04x still invalid after reset", fcc, rc);
        }
    }
    int s = bqc_seal(b);
    if (r)
        return r;
    return s ? s : 1;
}

int bqc_configure(const bqc_bus_t *b, const bqc_pack_t *pack, bool force)
{
    if (pack->design_mah <= 0 || pack->design_mah > 32767 || pack->design_mv < 0 ||
        pack->design_mv > 32767 || pack->fixed_edv0_mv < 0 || pack->fixed_edv0_mv > 32767)
        return BQC_EINVAL;
    /* Design Capacity is retained while the gauge stays powered; when it
     * matches, do not enter CONFIG UPDATE (its exit re-initialises the SoC). */
    uint16_t dcap, flags;
    int r = rd16(b, R_DCAP, &dcap);
    if (!force && r == 0 && dcap == pack->design_mah) {
        /* configured; but if the BAT_INSERT that ends the sequence was lost
         * (BIEnable = 0: presence is host controlled) the gauge does not
         * gauge: send it again (unsealed, as the vendor sequence does) */
        if (rd16(b, R_FLAGS, &flags) != 0 || (flags & FLAG_BATTPRES))
            return 0;
        logf_(b, "bq27220: BATTPRES clear: sending BAT_INSERT");
        r = bqc_unseal(b);
        if (!r) {
            r = ctl(b, MAC_BAT_INSERT);
            b->sleep_ms(b->ctx, 300);
        }
        int s = bqc_seal(b);
        return r ? r : s ? s : 0;
    }
    if (r == 0)
        logf_(b, "bq27220: design capacity %u mAh, pack is %d mAh: programming", dcap, pack->design_mah);

    bool updated = false, in_cfg = false, bat_insert = false;
    r = bqc_unseal(b);
    if (r) {
        int s = bqc_seal(b);        /* the first key may have been accepted */
        (void)s;
        return r;
    }
    b->sleep_ms(b->ctx, 50);
    r = full_access(b);
    if (r)
        goto out_seal;
    r = set_cfgupdate(b, true);
    if (r) {
        int a = cfgupdate_active(b);   /* the enter may have worked after all */
        in_cfg = a > 0;
        goto out_exit;
    }
    in_cfg = true;

    /* FCC first, as the vendor does.  Seed it when it is invalid, the ROM
     * default or above the vendor's recommended start value. */
    int target = pack->design_mah < BQC_FCC_SEED_MAH ? pack->design_mah : BQC_FCC_SEED_MAH;
    uint16_t fcc;
    r = bqc_read_dm16(b, BQC_DM_FCC, &fcc);
    if (r) {
        /* the vendor driver carries on here; we abort instead so that the
         * whole sequence (Design Capacity is written last) runs again at the
         * next boot rather than leaving FCC at the ROM default 3000 mAh */
        logf_(b, "bq27220: cannot read FCC: %d", r);
        goto out_exit;
    } else if (force || fcc < FCC_MIN_MAH || fcc > 32767 ||
               (fcc == ROM_DEFAULT_FCC && target != ROM_DEFAULT_FCC) || fcc > target) {
        r = update_dm16(b, "full-charge-capacity", BQC_DM_FCC, (uint16_t)target, &updated);
        if (r)
            goto out_exit;
    }
    r = update_dm16(b, "near-full", BQC_DM_NEAR_FULL, (uint16_t)(pack->design_mah / 10), &updated);
    if (!r)
        r = update_dm16(b, "design-voltage", BQC_DM_DESIGN_VOLTAGE, (uint16_t)pack->design_mv, &updated);
    if (!r)
        r = update_dm16(b, "fixed-edv0", BQC_DM_FIXED_EDV0, (uint16_t)pack->fixed_edv0_mv, &updated);
    for (size_t i = 0; !r && i < sizeof(f7_u16) / sizeof(f7_u16[0]); i++)
        r = update_dm16(b, f7_u16[i].name, f7_u16[i].addr, f7_u16[i].val, &updated);
    for (size_t i = 0; !r && i < sizeof(f7_u8) / sizeof(f7_u8[0]); i++)
        r = update_dm8(b, f7_u8[i].name, f7_u8[i].addr, f7_u8[i].val, &updated);
    if (!r) {
        uint16_t opa;
        r = bqc_read_dm16(b, BQC_DM_OP_CONFIG_A, &opa);
        if (!r) {
            if (pack->external_ntc)
                opa |= OPA_TEMPS | OPA_BI_PUP_EN;
            else
                opa &= (uint16_t)~(OPA_TEMPS | OPA_BI_PUP_EN);
            r = update_dm16(b, "operation-config-a", BQC_DM_OP_CONFIG_A, opa, &updated);
            /* BIEnable = 0: battery presence is host controlled -> BAT_INSERT */
            bat_insert = !(opa & OPA_BI_ENABLE);
        }
    }
    /* Design Capacity last (the vendor writes it right after FCC): it is the
     * "configured" marker checked at every boot, so an interrupted sequence
     * is redone next time instead of leaving a half-written profile.  The
     * order inside CONFIG UPDATE does not matter to the gauge; FCC (1350)
     * stays below both the ROM default and the new Design Capacity. */
    if (!r)
        r = update_dm16(b, "design-capacity", BQC_DM_DESIGN_CAP, (uint16_t)pack->design_mah, &updated);

out_exit:
    if (in_cfg) {
        int e = set_cfgupdate(b, false);
        /* still in CONFIG UPDATE (the gauge does not gauge there): try again,
         * but never send EXIT when the gauge is no longer in the mode */
        if (e && cfgupdate_active(b) > 0)
            e = set_cfgupdate(b, false);
        if (e && !r)
            r = e;
    }
    if (!r && bat_insert) {
        r = ctl(b, MAC_BAT_INSERT);
        b->sleep_ms(b->ctx, 300);
    }
out_seal:;
    int s = bqc_seal(b);
    if (!r && s)
        r = s;
    if (!r)
        logf_(b, "bq27220: configured for %d mAh%s", pack->design_mah, updated ? "" : " (no change)");
    return r ? r : 1;
}
