/* Settings > Bluetooth: power, name, visibility, scan, pair/connect/forget,
 * paired devices, audio output.  Uses the device cache of the BT stack
 * (cz/bt_hci.h): it keeps the paired devices itself ("bt.paired").       */
#include "settings.h"
#include <cz/wireless.h>
#include <cz/bt_hci.h>
#include <cz/audio_drv.h>
#include <string.h>
#include <stdio.h>

enum { R_POWER = 1, R_NAME, R_VISIBLE, R_ADDR, R_SCAN, R_PAIRED, R_AUDIO, R_AUTO, R_AAC, R_NA, R_HIDDEN, R_DEV = 100 };

#define MAX_DEVS 24

static cz_bt_device_t devs[MAX_DEVS];      /* scan results */
static int ndevs, scan_err, nhidden;       /* nhidden: nameless LE devices left out */
static bool picking;                       /* scanning for an audio output */
static cz_bt_device_t known[MAX_DEVS];     /* paired + recently seen (stack cache) */
static int nknown;

static bool have_bt(void)
{
    return AK_HAVE(cz_bt_state) && AK_HAVE(cz_bt_power);
}

static int bt_state(void)
{
    return have_bt() ? cz_bt_state() : CZ_BT_OFF;
}

static void addr_str(const u8 a[6], char out[18])
{
    if (AK_HAVE(cz_bt_addr_str)) {
        cz_bt_addr_str(a, out);
        return;
    }
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static const char *dev_label(const cz_bt_device_t *d, char *buf)
{
    if (d->name[0])
        return d->name;
    addr_str(d->addr, buf);
    return buf;
}

static bool is_audio(const cz_bt_device_t *d)
{
    return ((d->cod >> 8) & 0x1F) == 0x04;     /* major class audio / video */
}

/* Icon from the BR/EDR class of device, or the LE appearance. */
static int dev_icon(const cz_bt_device_t *d)
{
    switch ((d->cod >> 8) & 0x1F) {
    case 0x01: return AK_IC_DISPLAY;           /* computer */
    case 0x02: return AK_IC_PHONE;
    case 0x04: return AK_IC_DEVICE;            /* audio / video */
    case 0x05: return AK_IC_KEYBOARD;          /* peripheral */
    default: break;
    }
    if (d->le && AK_HAVE(cz_bt_device_info)) {
        cz_bt_devinfo_t di;
        if (cz_bt_device_info(d->addr, &di) == 0 && di.appearance) {
            int cat = di.appearance >> 6;      /* GAP appearance category */
            if (cat == 1) return AK_IC_PHONE;
            if (cat == 2) return AK_IC_DISPLAY;
            if (cat == 15) return AK_IC_KEYBOARD; /* HID */
            if (cat == 0x25 || cat == 0x21) return AK_IC_DEVICE; /* audio sink / headset */
        }
    }
    return AK_IC_BT;
}

static void load_known(void)
{
    nknown = AK_HAVE(cz_bt_devices) ? cz_bt_devices(known, MAX_DEVS) : 0;
    if (nknown < 0)
        nknown = 0;
}

static int paired_count(void)
{
    load_known();
    int n = 0;
    for (int i = 0; i < nknown; i++)
        n += known[i].paired;
    return n;
}

static void local_name(char *out, size_t n)
{
    if (!AK_HAVE(cz_bt_get_name) || cz_bt_get_name(out, n) < 0 || !out[0])
        snprintf(out, n, "%s", cz_setting_get("bt.name", "Cardputer"));
}

/* ------------------------------------------------------------ jobs ------- */
static int power_job(void *arg)
{
    return cz_bt_power(arg != NULL);
}

static int scan_job(void *arg)
{
    (void)arg;
    int n = cz_bt_scan(devs, MAX_DEVS, 8000);
    ndevs = n > 0 ? n : 0;
    return n;
}

enum { OP_PAIR, OP_CONNECT, OP_AUDIO, OP_DISCONNECT, OP_FORGET };
static u8 job_addr[6];
static int job_op;

static int dev_job(void *arg)
{
    (void)arg;
    switch (job_op) {
    case OP_PAIR: return AK_HAVE(cz_bt_pair) ? cz_bt_pair(job_addr, 30000) : -CZ_ENOSYS;
    case OP_CONNECT: return AK_HAVE(cz_bt_connect) ? cz_bt_connect(job_addr, 15000) : -CZ_ENOSYS;
    case OP_AUDIO: return AK_HAVE(cz_bt_audio_connect) ? cz_bt_audio_connect(job_addr) : -CZ_ENOSYS;
    case OP_DISCONNECT: return AK_HAVE(cz_bt_disconnect) ? cz_bt_disconnect(job_addr) : -CZ_ENOSYS;
    default: return AK_HAVE(cz_bt_unpair) ? cz_bt_unpair(job_addr) : -CZ_ENOSYS;
    }
}

static const char *bt_err(int r)
{
    switch (r) {
    case -CZ_ENOSYS: return "not supported";
    case -CZ_ETIMEDOUT: return "no answer";
    case -CZ_EAUTH: return "rejected";
    case -CZ_ENOENT: return "device not found";
    case -CZ_EBUSY: return "busy";
    default: return "error";
    }
}

/* Pairing we started: show the code in the progress dialog (ak_job_run
 * re-reads the message every frame).  Runs in the BT RX thread.            */
static char job_msg[96], job_name[16];

static int pair_handler(int kind, const u8 addr[6], u32 passkey)
{
    bool ours = memcmp(addr, job_addr, 6) == 0;
    if (kind == CZ_BT_PAIR_CONFIRM && ours)
        snprintf(job_msg, sizeof job_msg, "Code %06u - accept on %s", (unsigned)passkey, job_name);
    else if (kind == CZ_BT_PAIR_DISPLAY && ours)
        snprintf(job_msg, sizeof job_msg, "Type %06u + Enter on %s", (unsigned)passkey, job_name);
    return ours ? 1 : 0;
}

/* Run job_op on one device behind a progress box and report the result. */
static bool device_op(const cz_bt_device_t *d, int op)
{
    char a[18];
    static const char *const msgs[] = { "Pairing with %s...", "Connecting to %s...", "Audio to %s...",
                                        "Disconnecting %s...", "Forgetting %s..." };
    static const int expect[] = { 6000, 3000, 4000, 500, 300 };
    snprintf(job_name, sizeof job_name, "%s", dev_label(d, a));
    snprintf(job_msg, sizeof job_msg, msgs[op], job_name);
    memcpy(job_addr, d->addr, 6);
    job_op = op;
    bool hook = op == OP_PAIR && AK_HAVE(cz_bt_set_pairing_handler);
    if (hook)
        cz_bt_set_pairing_handler(pair_handler);
    int r = ak_job_run("Bluetooth", job_msg, dev_job, NULL, expect[op]);
    if (hook)
        cz_bt_set_pairing_handler(NULL);
    if (r >= 0) {
        static const char *const ok[] = { "Paired", "Connected", "Audio output connected", "Disconnected",
                                          "Device forgotten" };
        ak_toast(ok[op]);
        return true;
    }
    char text[128];
    snprintf(text, sizeof text, "%s failed: %s (%d).", op == OP_PAIR ? "Pairing" : "Operation", bt_err(r), r);
    ak_message("Bluetooth", text);
    return false;
}

/* ----------------------------------------------------------- info page --- */
static cz_bt_device_t info_dev;                /* as listed; the cache has fresher data */
static cz_bt_device_t info_scan[MAX_DEVS];

static const char *class_name(const cz_bt_device_t *d, int appearance)
{
    static const char *const major[] = { "Other", "Computer", "Phone", "Network", "Audio / video", "Keyboard / mouse",
                                         "Printer / camera", "Wearable", "Toy", "Health" };
    if (d->cod) {
        u32 m = (d->cod >> 8) & 0x1F;
        return m < CZ_ARRAY_SIZE(major) ? major[m] : "Other";
    }
    switch (appearance >> 6) {
    case 1: return "Phone";
    case 2: return "Computer";
    case 3: return "Watch";
    case 15: return "Keyboard / mouse";
    case 0x21: case 0x25: return "Audio / video";
    default: return "Unknown";
    }
}

static void info_row(ak_page_t *p, const char *label, const char *value)
{
    ak_row_value(ak_row_add(p, AK_ROW_INFO, 1 + p->nrows, label), "%s", value);
}

static void info_build(ak_page_t *p)
{
    char v[48];
    cz_bt_devinfo_t di;
    memset(&di, 0, sizeof di);
    if (!AK_HAVE(cz_bt_device_info) || cz_bt_device_info(info_dev.addr, &di) < 0)
        di.d = info_dev;
    const cz_bt_device_t *d = &di.d;
    ak_page_clear(p);
    info_row(p, "Name", d->name[0] ? d->name : "(none)");
    /* a scan measures dBm; for a link the controller only tells the distance
     * from its ideal range (BR/EDR) */
    ak_row_t *r = ak_row_add(p, AK_ROW_INFO, 1 + p->nrows, "Signal (last scan)");
    if (d->rssi > -127) {
        ak_row_value(r, "%d dBm", d->rssi);
        r->bars = (i8)ak_rssi_bars(d->rssi);
    } else {
        ak_row_value(r, "not scanned");
    }
    int rssi, quality;
    if (d->connected && AK_HAVE(cz_bt_link_info) && cz_bt_link_info(d->addr, &rssi, &quality) == 0) {
        if (d->le)
            snprintf(v, sizeof v, "%d dBm", rssi);
        else if (rssi == 0)
            snprintf(v, sizeof v, "in ideal range");
        else
            snprintf(v, sizeof v, "%d dB %s ideal", rssi < 0 ? -rssi : rssi, rssi < 0 ? "below" : "above");
        info_row(p, "Signal now", v);
        if (quality >= 0) {
            snprintf(v, sizeof v, "%d / 255", quality);
            info_row(p, "Link quality", v);
        }
    }
    snprintf(v, sizeof v, "%s%s%s", d->connected ? "connected" : d->paired ? "paired" : "not paired",
             d->connected && d->paired ? ", paired" : "", d->connected && di.encrypted ? ", encrypted" : "");
    info_row(p, "State", v);
    if (d->connected && is_audio(d) && AK_HAVE(cz_bt_audio_format) && cz_bt_audio_format(v, sizeof v) == 0) {
        info_row(p, "Audio", v);
        if (AK_HAVE(cz_bt_audio_volume_linked))
            info_row(p, "Volume", cz_bt_audio_volume_linked() ? "on the headphones" : "on this device");
        cz_audio_status_t as;
        if (AK_HAVE(cz_audio_status) && cz_audio_status(&as) == 0) {
            snprintf(v, sizeof v, "%u since start", (unsigned)as.underruns);
            info_row(p, "Dropouts", v);
        }
    }
    if (d->connected && AK_HAVE(cz_bt_is_input_active) && cz_bt_is_input_active(d->addr))
        info_row(p, "Input", "keyboard / mouse in use");
    info_row(p, "Type", class_name(d, di.appearance));
    info_row(p, "Radio", d->le ? (di.bredr ? "Classic + LE" : "LE") : "Classic");
    if (d->cod) {
        snprintf(v, sizeof v, "0x%06X", (unsigned)d->cod);
        info_row(p, "Class", v);
    }
    addr_str(d->addr, v);
    info_row(p, "Address", v);
    if (!d->connected && di.last_seen_ms) {
        ak_fmt_duration(v, sizeof v, (cz_time_ms() - di.last_seen_ms) / 1000);
        strncat(v, " ago", sizeof v - strlen(v) - 1);
        info_row(p, "Last seen", v);
    }
}

static int info_scan_job(void *arg)
{
    (void)arg;
    return cz_bt_scan(info_scan, MAX_DEVS, 5000);
}

static bool info_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    if (k->action != CZ_KEY_PRESSED)
        return false;
    if (k->ch == 'i' || k->ch == 'I') {
        *res = AK_BACK;
        return true;
    }
    if (k->ch != 'r' && k->ch != 'R')
        return false;
    if (ak_job_run("Bluetooth", "Measuring the signal...", info_scan_job, NULL, 5000) < 0)
        ak_toast("Scan failed");
    ak_page_invalidate(p);
    return true;
}

static ak_page_t info_page = {
    .title = "Device info",
    .hint = "R: measure signal   Esc: back",
    .tick_ms = 1000,
    .build = info_build,
    .on_key = info_key,
};

static int show_info(const cz_bt_device_t *d)
{
    info_dev = *d;
    info_page.sel = info_page.top = 0;
    return ak_page_run(&info_page);
}

/* I on a device row of the scan or paired list. */
static bool info_shortcut(ak_page_t *p, const cz_bt_device_t *d, const cz_key_event_t *k, int *res)
{
    if (!d || k->action != CZ_KEY_PRESSED || (k->ch != 'i' && k->ch != 'I'))
        return false;
    *res = show_info(d) == AK_QUIT ? AK_QUIT : AK_STAY;
    ak_page_invalidate(p);
    return true;
}

/* Action menu for one device (scan result or cache entry).  Returns true when
 * the device became the audio output. */
static bool device_menu(const cz_bt_device_t *d)
{
    char a[18];
    const char *name = dev_label(d, a);
    const char *items[5];
    int ops[5], n = 0;
    bool can_audio = !(AK_HAVE(cz_bt_audio_active) && cz_bt_audio_active() && d->connected);
    if (can_audio && is_audio(d)) {              /* what headphones are for: first */
        items[n] = "Use as audio output";
        ops[n++] = OP_AUDIO;
    }
    if (!d->paired) {
        items[n] = "Pair";
        ops[n++] = OP_PAIR;
    }
    if (!d->connected) {
        items[n] = "Connect";
        ops[n++] = OP_CONNECT;
    }
    if (can_audio && !d->cod && !d->le) {        /* class not known: let the user try */
        items[n] = "Use as audio output";
        ops[n++] = OP_AUDIO;
    }
    if (d->connected) {
        items[n] = "Disconnect";
        ops[n++] = OP_DISCONNECT;
    }
    if (d->paired) {
        items[n] = "Forget device";
        ops[n++] = OP_FORGET;
    }
    int c = ak_menu(name, items, n, 0);
    if (c < 0 || cz_ui_should_quit())
        return false;
    if (ops[c] == OP_FORGET) {
        char q[96];
        snprintf(q, sizeof q, "Forget %s?", name);
        if (!ak_confirm("Bluetooth", q))
            return false;
    }
    return device_op(d, ops[c]) && ops[c] == OP_AUDIO;
}

/* ----------------------------------------------------------- scan page --- */
static void scan_build(ak_page_t *p)
{
    ak_page_clear(p);
    for (int i = 0; i < ndevs; i++) {
        char a[18];
        ak_row_t *r = ak_row_add(p, AK_ROW_ACTION, R_DEV + i, dev_label(&devs[i], a));
        r->icon = (u8)dev_icon(&devs[i]);
        r->bars = (i8)ak_rssi_bars(devs[i].rssi);
        if (devs[i].connected)
            ak_row_value(r, "connected");
        else if (devs[i].paired)
            ak_row_value(r, "paired");
        else if (devs[i].le)
            ak_row_value(r, "LE");
    }
    if (nhidden && ndevs) {
        ak_row_t *r = ak_row_add(p, AK_ROW_INFO, R_HIDDEN, "Nameless devices");
        ak_row_value(r, "%d hidden", nhidden);
    }
    p->empty_text = scan_err < 0 ? "Scan failed" : "No devices found";
}

/* Audio devices first, then the strongest. */
static bool before(const cz_bt_device_t *a, const cz_bt_device_t *b)
{
    return is_audio(a) != is_audio(b) ? is_audio(a) : a->rssi > b->rssi;
}

static void do_scan(ak_page_t *p)
{
    ndevs = 0;
    scan_err = ak_job_run("Bluetooth", "Searching for devices...", scan_job, NULL, 8000);
    /* LE beacons without a name (a dozen in any room) only bury the rest */
    int k = 0;
    for (int i = 0; i < ndevs; i++)
        if (!devs[i].le || devs[i].name[0] || devs[i].paired)
            devs[k++] = devs[i];
    nhidden = ndevs - k;
    ndevs = k;
    for (int i = 1; i < ndevs; i++)
        for (int j = i; j > 0 && before(&devs[j], &devs[j - 1]); j--) {
            cz_bt_device_t t = devs[j];
            devs[j] = devs[j - 1];
            devs[j - 1] = t;
        }
    p->sel = p->top = 0;
}

static int scan_enter(ak_page_t *p, ak_row_t *r)
{
    if (r->id >= R_DEV && r->id - R_DEV < ndevs) {
        cz_bt_device_t d = devs[r->id - R_DEV];
        if (AK_HAVE(cz_bt_device_info)) {        /* fresher paired/connected flags */
            cz_bt_devinfo_t di;
            if (cz_bt_device_info(d.addr, &di) == 0) {
                d.paired = di.d.paired;
                d.connected = di.d.connected;
            }
        }
        if (device_menu(&d) && picking)
            return AK_BACK;                      /* chosen: back to where the user came from */
        /* reflect the new state in the list */
        if (AK_HAVE(cz_bt_device_info)) {
            cz_bt_devinfo_t di;
            if (cz_bt_device_info(d.addr, &di) == 0) {
                devs[r->id - R_DEV].paired = di.d.paired;
                devs[r->id - R_DEV].connected = di.d.connected;
            }
        }
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static bool scan_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    if (info_shortcut(p, r && r->id >= R_DEV && r->id - R_DEV < ndevs ? &devs[r->id - R_DEV] : NULL, k, res))
        return true;
    if (k->action != CZ_KEY_PRESSED || (k->ch != 'r' && k->ch != 'R'))
        return false;
    do_scan(p);
    ak_page_invalidate(p);
    return true;
}

static ak_page_t scan_page = {
    .title = "Bluetooth devices",
    .hint = "Enter: pair/connect  I: info  R: rescan  Esc: back",
    .build = scan_build,
    .on_enter = scan_enter,
    .on_key = scan_key,
};

/* --------------------------------------------------------- paired page --- */
static void paired_build(ak_page_t *p)
{
    ak_page_clear(p);
    load_known();
    for (int i = 0; i < nknown; i++) {
        if (!known[i].paired)
            continue;
        char a[18];
        ak_row_t *r = ak_row_add(p, AK_ROW_ACTION, R_DEV + i, dev_label(&known[i], a));
        r->icon = (u8)dev_icon(&known[i]);
        if (known[i].connected)
            ak_row_value(r, "connected");
    }
    p->empty_text = "No paired devices";
}

static int paired_enter(ak_page_t *p, ak_row_t *r)
{
    if (r->id >= R_DEV && r->id - R_DEV < nknown) {
        cz_bt_device_t d = known[r->id - R_DEV];
        device_menu(&d);
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static bool paired_key(ak_page_t *p, ak_row_t *r, const cz_key_event_t *k, int *res)
{
    return info_shortcut(p, r && r->id >= R_DEV && r->id - R_DEV < nknown ? &known[r->id - R_DEV] : NULL, k, res);
}

static ak_page_t paired_page = {
    .title = "Paired devices",
    .hint = "Enter: options   I: info   Esc: back",
    .tick_ms = 2000,
    .build = paired_build,
    .on_enter = paired_enter,
    .on_key = paired_key,
};

/* -------------------------------------------------------- audio output --- */
static bool audio_active(void)
{
    return AK_HAVE(cz_bt_audio_active) && cz_bt_audio_active();
}

static const char *local_output(void)
{
    return cz_audio_headphones() ? "Headphones" : "Speaker";
}

void st_audio_output_name(char *out, size_t n)
{
    if (!audio_active()) {
        snprintf(out, n, "%s", local_output());
        return;
    }
    load_known();
    for (int i = 0; i < nknown; i++)
        if (known[i].connected && is_audio(&known[i])) {
            char a[18];
            ak_fit(out, n, dev_label(&known[i], a), 20);
            return;
        }
    snprintf(out, n, "Bluetooth");
}

static bool power_on(void)
{
    if (bt_state() != CZ_BT_OFF)
        return true;
    if (ak_job_run("Bluetooth", "Turning Bluetooth on...", power_job, (void *)1, 1500) >= 0)
        return true;
    ak_message("Bluetooth", "Could not turn Bluetooth on.");
    return false;
}

int st_audio_output_pick(void)
{
    enum { MAX_OUT = 8 };
    static cz_bt_device_t out[MAX_OUT];          /* paired audio devices */
    static char labels[MAX_OUT][32];
    const char *items[MAX_OUT + 2];
    int nout = 0, n = 0, cur = 0;
    bool active = audio_active();
    if (!have_bt() || !AK_HAVE(cz_bt_audio_connect)) {
        ak_toast("Bluetooth is not available");
        return AK_STAY;
    }
    items[n++] = active ? "Speaker / wired" : local_output();
    load_known();
    for (int i = 0; i < nknown && nout < MAX_OUT; i++) {
        if (!known[i].paired || !is_audio(&known[i]))
            continue;
        char a[18];
        out[nout] = known[i];
        ak_fit(labels[nout], sizeof labels[0], dev_label(&known[i], a), 28);
        if (active && known[i].connected)
            cur = n;
        items[n++] = labels[nout++];
    }
    items[n++] = "Find Bluetooth audio...";
    int c = ak_menu("Audio output", items, n, cur);
    if (cz_ui_should_quit())
        return AK_QUIT;
    if (c < 0 || (c == cur && c <= nout))
        return AK_STAY;
    if (c == 0) {
        if (AK_HAVE(cz_bt_audio_disconnect))
            cz_bt_audio_disconnect();
    } else if (power_on()) {
        if (c <= nout) {
            device_op(&out[c - 1], OP_AUDIO);
        } else {
            do_scan(&scan_page);
            if (!cz_ui_should_quit()) {
                picking = true;
                int r = ak_page_run(&scan_page);
                picking = false;
                if (r == AK_QUIT)
                    return AK_QUIT;
            }
        }
    }
    return cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

/* ----------------------------------------------------------- main page --- */
static void build(ak_page_t *p)
{
    ak_page_clear(p);
    if (!have_bt()) {
        ak_row_t *r = ak_row_add(p, AK_ROW_INFO, R_NA, "Bluetooth");
        ak_row_value(r, "not available");
        r->disabled = true;
        return;
    }
    int s = bt_state();
    ak_row_t *r = ak_row_add(p, AK_ROW_TOGGLE, R_POWER, "Bluetooth");
    r->on = s != CZ_BT_OFF;
    if (s == CZ_BT_OFF) {
        p->hint = ST_HINT_LIST;
        return;
    }
    r = ak_row_add(p, AK_ROW_NAV, R_AUDIO, "Audio output");
    st_audio_output_name(r->value, sizeof r->value);
    ak_row_add(p, AK_ROW_NAV, R_SCAN, "Scan for devices");
    r = ak_row_add(p, AK_ROW_NAV, R_PAIRED, "Paired devices");
    ak_row_value(r, "%d", paired_count());
    r = ak_row_add(p, AK_ROW_TOGGLE, R_AUTO, "Reconnect headphones");
    r->on = cz_setting_get_int("bt.audio_auto", 1) != 0;
    r = ak_row_add(p, AK_ROW_TOGGLE, R_AAC, "AAC sound (else SBC)");
    r->on = strcmp(cz_setting_get("bt.codec", "auto"), "sbc") != 0;
    r = ak_row_add(p, AK_ROW_ACTION, R_NAME, "Device name");
    local_name(r->value, sizeof r->value);
    r = ak_row_add(p, AK_ROW_TOGGLE, R_VISIBLE, "Visible to others");
    r->on = AK_HAVE(cz_bt_is_discoverable) && cz_bt_is_discoverable();
    r->disabled = !AK_HAVE(cz_bt_set_discoverable);
    u8 a[6];
    if (AK_HAVE(cz_bt_local_addr) && cz_bt_local_addr(a) >= 0) {
        r = ak_row_add(p, AK_ROW_INFO, R_ADDR, "Address");
        addr_str(a, r->value);
    }
}

static void adjust(ak_page_t *p, ak_row_t *r, int dir)
{
    bool on = dir == 0 ? !r->on : dir > 0;
    if (on == r->on)
        return;
    if (r->id == R_POWER) {
        int res = ak_job_run("Bluetooth", on ? "Turning Bluetooth on..." : "Turning Bluetooth off...", power_job,
                             on ? (void *)1 : NULL, on ? 1500 : 300);
        if (res < 0)
            ak_message("Bluetooth", on ? "Could not turn Bluetooth on." : "Could not turn Bluetooth off.");
        ak_page_invalidate(p);
    } else if (r->id == R_AUTO) {
        st_set_int("bt.audio_auto", on);
    } else if (r->id == R_AAC) {
        st_set_str("bt.codec", on ? "auto" : "sbc");
        if (audio_active())
            ak_toast("From the next connection on");
    } else if (r->id == R_VISIBLE) {
        if (cz_bt_set_discoverable(on) >= 0 && on) {
            int s = cz_setting_get_int("bt.discoverable_s", 180);
            if (s > 0) {
                char m[48];
                snprintf(m, sizeof m, "Visible for %d min", (s + 59) / 60);
                ak_toast(m);
            }
        }
    }
}

static int enter(ak_page_t *p, ak_row_t *r)
{
    int res = AK_STAY;
    if (r->id == R_NAME) {
        char name[33];
        local_name(name, sizeof name);
        if (ak_input("Bluetooth", "Device name", name, sizeof name, false) > 0) {
            if (AK_HAVE(cz_bt_set_name))
                cz_bt_set_name(name);       /* persists bt.name */
            else
                st_set_str("bt.name", name);
        }
    } else if (r->id == R_SCAN) {
        do_scan(&scan_page);
        if (!cz_ui_should_quit())
            res = ak_page_run(&scan_page);
    } else if (r->id == R_PAIRED) {
        res = ak_page_run(&paired_page);
    } else if (r->id == R_AUDIO) {
        res = st_audio_output_pick();
    }
    return res == AK_QUIT || cz_ui_should_quit() ? AK_QUIT : AK_STAY;
}

static ak_page_t page = {
    .title = "Bluetooth",
    .hint = ST_HINT_LIST,
    .tick_ms = 2000,
    .build = build,
    .on_adjust = adjust,
    .on_enter = enter,
};

int st_bt_run(void)
{
    return ak_page_run(&page);
}

void st_bt_summary(char *out, size_t n)
{
    if (!have_bt())
        snprintf(out, n, "n/a");
    else if (bt_state() == CZ_BT_OFF)
        snprintf(out, n, "Off");
    else if (AK_HAVE(cz_bt_audio_active) && cz_bt_audio_active())
        snprintf(out, n, "Audio");
    else
        snprintf(out, n, "On");
}
