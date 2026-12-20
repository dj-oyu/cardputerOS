/* `mmal` shell command: lazy MMAL control-plane checks over VCHIQ.
 *
 *   mmal version            GET_VERSION and the service state
 *   mmal probe              video_decode -> isp GPU tunnel, then clean teardown
 *   mmal status | close     diagnostics / release the service
 *
 * Nothing here runs at boot and no timers exist: the service opens lazily and
 * `close` (or the end of a probe) releases it again so idle wakeups stay put.
 * On emulated platforms it prints one clear line and exits without touching
 * the transport.                                                          */
#include <cz/kernel.h>
#include <cz/board.h>
#include <cz/tty.h>
#include <cz/vchiq.h>
#include <cz/mmal.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

static const char *port_type_name(u32 t)
{
    switch ((cz_mmal_port_type_t)t) {
    case CZ_MMAL_PORT_CONTROL: return "control";
    case CZ_MMAL_PORT_INPUT:   return "input";
    case CZ_MMAL_PORT_OUTPUT:  return "output";
    case CZ_MMAL_PORT_CLOCK:   return "clock";
    default:                   return "unknown";
    }
}

/* Print a fourcc the way people read it: little-endian bytes in order. */
static void fourcc_text(char out[5], u32 v)
{
    out[0] = (char)(v & 0xffu);
    out[1] = (char)((v >> 8) & 0xffu);
    out[2] = (char)((v >> 16) & 0xffu);
    out[3] = (char)((v >> 24) & 0xffu);
    out[4] = '\0';
    for (int i = 0; i < 4; i++)
        if (out[i] < 0x20 || out[i] >= 0x7f)
            out[i] = '?';
}

static const char *es_type_name(u32 t)
{
    switch ((cz_mmal_es_type_t)t) {
    case CZ_MMAL_ES_CONTROL:     return "control";
    case CZ_MMAL_ES_AUDIO:       return "audio";
    case CZ_MMAL_ES_VIDEO:       return "video";
    case CZ_MMAL_ES_SUBPICTURE:  return "subpicture";
    default:                     return "unknown";
    }
}

static void print_port(cz_tty_t *t, const cz_mmal_port_t *p, const char *label)
{
    char enc[5];
    fourcc_text(enc, p->encoding);
    cz_tty_printf(t, "  %s %-4s handle 0x%08x bufs min %u x %u, rec %u x %u, cur %u x %u\n",
                  label, port_type_name(p->type), (unsigned)p->handle,
                  p->buffer_num_min, p->buffer_size_min,
                  p->buffer_num_recommended, p->buffer_size_recommended,
                  p->buffer_num, p->buffer_size);
    cz_tty_printf(t, "  %s   es type %s (%u) encoding '%s' (0x%08x)\n", label,
                  es_type_name(p->fmt_type), p->fmt_type, enc, p->encoding);
    if (p->fmt_type == CZ_MMAL_ES_VIDEO)
        cz_tty_printf(t, "  %s   %ux%u crop %d,%d %dx%d framerate %d/%d\n",
                      label, p->es.video.width, p->es.video.height,
                      p->es.video.crop.x, p->es.video.crop.y,
                      p->es.video.crop.width, p->es.video.crop.height,
                      p->es.video.frame_rate.numerator,
                      p->es.video.frame_rate.denominator);
}

static void print_component(cz_tty_t *t, const cz_mmal_component_t *c)
{
    cz_tty_printf(t, "%s: handle 0x%08x input %u output %u clock %u%s\n",
                  c->name, (unsigned)c->handle, c->inputs, c->outputs, c->clocks,
                  c->enabled ? " (enabled)" : "");
    print_port(t, &c->control, "ctl");
    for (unsigned i = 0; i < c->inputs && i < CZ_MMAL_MAX_PORTS; i++)
        print_port(t, &c->input[i], "in");
    for (unsigned i = 0; i < c->outputs && i < CZ_MMAL_MAX_PORTS; i++)
        print_port(t, &c->output[i], "out");
}

/* `mmal version`: connect + open lazily, ask the firmware what MMAL it has. */
static int cmd_version(cz_tty_t *t)
{
    int r = cz_mmal_init();
    if (r == -CZ_ENODEV) {
        /* No VideoCore here, but the protocol we speak is still well-defined:
         * print the client's version request honestly, labelled as such.  */
        cz_tty_printf(t, "mmal: protocol major=%u minimum=%u (emulated: no VideoCore here, nothing answered)\n",
                      (unsigned)CZ_MMAL_VER, (unsigned)CZ_MMAL_MIN_VER);
        return 0;
    }
    if (r < 0) {
        cz_tty_printf(t, "mmal open failed (%d); try again after `vchiq init`\n", r);
        return 1;
    }
    u32 major = 0, minor = 0, minimum = 0;
    r = cz_mmal_version(&major, &minor, &minimum);
    if (r < 0) {
        cz_tty_printf(t, "GET_VERSION failed (%d)\n", r);
        return 1;
    }
    cz_tty_printf(t, "mmal: version major=%u minor=%u minimum=%u\n", major, minor, minimum);
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    cz_tty_printf(t, "service fourcc 'mmal' (0x%08x), wanted %d min %d, peer %d\n",
                  (unsigned)CZ_MMAL_SERVICE_FOURCC, CZ_MMAL_VER, CZ_MMAL_MIN_VER,
                  (int)st.peer_version);
    return 0;
}

/* One line of the probe summary. */
static void ok_line(cz_tty_t *t, bool good, const char *what)
{
    cz_tty_printf(t, "%-26s %s\n", what, good ? "ok" : "FAILED");
}

static int destroy_quietly(cz_mmal_component_t *c)
{
    if (!c)
        return 0;
    int r = cz_mmal_component_destroy(c);
    return r == -CZ_EINVAL ? 0 : r;
}

/* Firmware component names: upstream MMAL clients ask for "vc.ril.<name>",
 * while this start_x build answers status ENOSYS for the prefixed form and
 * registers plain names instead (measured on hardware: video_decode,
 * null_sink, video_render, clock, video_encode, opaque_copy, scheduler,
 * splitter come up; isp / resize / image_fx are not registered here).
 * So each role is tried both ways and whatever the firmware accepts is used;
 * nothing is pretended.                                                       */
static const char *const ROLE_DECODE[] = { "vc.ril.video_decode", "video_decode" };
static const char *const ROLE_ISP[]    = { "vc.ril.isp", "isp" };
/* Plain-name fallbacks measured to exist when isp is absent. */
static const char *const ROLE_SINK[]   = { "opaque_copy", "splitter", "null_sink" };

/* Try one role through its known spellings; the first accepted name wins. */
static int probe_role(cz_tty_t *t, const char *label, const char *const *names,
                      unsigned n, cz_mmal_component_t **out)
{
    int last = -CZ_EINVAL;
    for (unsigned i = 0; i < n; i++) {
        int r = cz_mmal_component_create(names[i], out);
        if (r == 0) {
            cz_tty_printf(t, "%s: created as '%s'\n", label, names[i]);
            print_component(t, *out);
            return 0;
        }
        cz_tty_printf(t, "%s: '%s' -> %d\n", label, names[i], r);
        last = r;
    }
    return last;
}

/* Create the tunnel destination: prefer isp, fall back to a plain-name
 * component that exists in this firmware build, and say so plainly.       */
static int probe_destination(cz_tty_t *t, cz_mmal_component_t **dst, bool *was_isp)
{
    int r = probe_role(t, "isp", ROLE_ISP, 2, dst);
    if (r == 0) {
        *was_isp = true;
        return 0;
    }
    cz_tty_printf(t, "isp: not registered in this firmware build (%d)\n", r);
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(ROLE_SINK); i++) {
        int r2 = cz_mmal_component_create(ROLE_SINK[i], dst);
        if (r2 == 0) {
            cz_tty_printf(t, "tunnel target: '%s' stands in for the isp plane\n",
                          ROLE_SINK[i]);
            print_component(t, *dst);
            *was_isp = false;
            return 0;
        }
        cz_tty_printf(t, "target: '%s' -> %d\n", ROLE_SINK[i], r2);
    }
    return -CZ_ENOENT;
}

/* Wire decode's out0 to the destination's in0 through a GPU-internal tunnel. */
static void probe_tunnel(cz_tty_t *t, cz_mmal_component_t *dec,
                         cz_mmal_component_t *dst, const char *dst_name,
                         int *tunnel)
{
    cz_mmal_port_t *out = cz_mmal_port(dec, CZ_MMAL_PORT_OUTPUT, 0);
    cz_mmal_port_t *in = cz_mmal_port(dst, CZ_MMAL_PORT_INPUT, 0);
    if (!out || !in) {
        cz_tty_printf(t, "missing ports for the tunnel\n");
        return;
    }
    *tunnel = cz_mmal_port_connect(out, in);
    if (*tunnel == 0)
        cz_tty_printf(t, "tunnel: video_decode out0 -> %s in0 connected (GPU-internal MMAL)\n",
                      dst_name ? dst_name : "target");
    else
        cz_tty_printf(t, "tunnel connect failed (%d)\n", *tunnel);
}

/* Take the tunnel down again; a no-op unless it actually came up. */
static int probe_disconnect(cz_tty_t *t, cz_mmal_component_t *dec, int tunnel)
{
    if (tunnel != 0)
        return 0;                            /* nothing to disconnect      */
    cz_mmal_port_t *out = cz_mmal_port(dec, CZ_MMAL_PORT_OUTPUT, 0);
    int disc = 0;
    if (out)
        disc = cz_mmal_port_disconnect(out);
    if (disc < 0)
        cz_tty_printf(t, "tunnel disconnect failed (%d)\n", disc);
    return disc;
}

/* The probe summary lines plus the final PASS / FAIL verdict.
 * PASS means the control plane we exercised really worked: decode created,
 * the GPU tunnel came up and came down, and both components were destroyed.
 * The isp availability line is honest - firmware without it still passes the
 * tunnel rehearsal but the line says so.                                    */
static int probe_report(cz_tty_t *t, const char *dec_name, const char *dst_name,
                        bool isp_live, int r_dec, int r_isp, int tunnel,
                        int disc, int d_dec, int d_dst, int closed)
{
    ok_line(t, r_dec == 0, dec_name ? dec_name : "video_decode create");
    cz_tty_printf(t, "%-26s %s%s\n", "isp",
                  isp_live ? "ok" : "not registered here",
                  r_isp < 0 && !isp_live ? " (expected on this build)" : "");
    ok_line(t, tunnel == 0, "tunnel connect");
    ok_line(t, disc == 0, "tunnel disconnect");
    ok_line(t, d_dec == 0 && d_dst == 0, "components destroyed");
    ok_line(t, closed == 0 || closed == -CZ_EBUSY, "service closed");

    const bool all_ok = r_dec == 0 && tunnel == 0 && disc == 0 &&
                        d_dec == 0 && d_dst == 0;
    cz_tty_printf(t, "probe: video_decode %s isp %s tunnel %s -> %s\n",
                  r_dec == 0 ? "present" : "absent",
                  isp_live ? "present" : "unavailable (fallback target used)",
                  tunnel == 0 ? "ok" : "failed", all_ok ? "PASS" : "FAIL");
    return all_ok ? 0 : 1;
}

/* The M3 control-plane rehearsal on hardware: create the decoder, create the
 * destination (isp when the firmware registers it), wire them together with a
 * GPU-internal MMAL tunnel, then undo everything so the run is repeatable. */
static int cmd_probe(cz_tty_t *t)
{
    int rc = cz_mmal_init();
    if (rc == -CZ_ENODEV) {
        cz_tty_printf(t, "mmal unavailable (emulated): no VideoCore here\n");
        return 1;
    }
    if (rc < 0) {
        cz_tty_printf(t, "mmal open failed (%d)\n", rc);
        return 1;
    }

    cz_mmal_component_t *dec = NULL, *dst = NULL;
    const char *dec_name = NULL, *dst_name = NULL;
    bool isp_live = false;
    int r_dec = probe_role(t, "video_decode", ROLE_DECODE, 2, &dec);
    if (r_dec == 0)
        dec_name = dec->name;
    int r_isp = probe_destination(t, &dst, &isp_live);
    if (r_isp == 0)
        dst_name = dst->name;

    int tunnel = -CZ_EINVAL;
    if (r_dec == 0 && r_isp == 0)
        probe_tunnel(t, dec, dst, dst_name, &tunnel);

    /* Teardown: disconnect, then destroy both. */
    int disc = probe_disconnect(t, dec, tunnel);
    int d_dec = destroy_quietly(dec);
    int d_dst = destroy_quietly(dst);
    if (d_dec < 0 || d_dst < 0)
        cz_tty_printf(t, "component destroy problems: %d / %d\n", d_dec, d_dst);

    int closed = cz_mmal_deinit();
    if (closed < 0 && closed != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", closed);

    return probe_report(t, dec_name, dst_name, isp_live, r_dec, r_isp, tunnel,
                        disc, d_dec, d_dst, closed);
}

/* Diagnostic: try one component name by hand.  The firmware answers a
 * well-formed reply with its own status, so this separates "the create verb
 * is not implemented here" from "this particular name is not registered".
 * A live component is destroyed again right away so nothing leaks.       */
static int cmd_try(cz_tty_t *t, const char *name)
{
    int r = cz_mmal_init();
    if (r == -CZ_ENODEV) {
        cz_tty_printf(t, "mmal unavailable (emulated): no VideoCore here\n");
        return 1;
    }
    cz_mmal_component_t *c = NULL;
    int rc = cz_mmal_component_create(name, &c);
    cz_tty_printf(t, "try '%s': %d%s", name, rc, rc == 0 ? " ok" : "");
    if (rc == 0) {
        cz_tty_printf(t, ", handle 0x%08x, ports in %u out %u clock %u",
                      (unsigned)c->handle, c->inputs, c->outputs, c->clocks);
        print_component(t, c);
        int d = cz_mmal_component_destroy(c);
        cz_tty_printf(t, " (destroyed, %d)", d);
    }
    cz_tty_printf(t, "\n");
    int closed = cz_mmal_deinit();
    if (closed < 0 && closed != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", closed);
    return rc == 0 ? 0 : 1;
}

/* Diagnostic verbs for the control plane (hardware bring-up): these exercise
 * individual message types so we can see exactly what the firmware answers.
 * Everything created here is destroyed again afterwards.                  */
static int verb_port(cz_tty_t *t, cz_mmal_component_t *c, const char *dir,
                     unsigned idx, cz_mmal_port_t **out)
{
    cz_mmal_port_type_t ty = !strcmp(dir, "in") ? CZ_MMAL_PORT_INPUT :
                             !strcmp(dir, "out") ? CZ_MMAL_PORT_OUTPUT :
                             !strcmp(dir, "ctl") ? CZ_MMAL_PORT_CONTROL : CZ_MMAL_PORT_CLOCK;
    *out = cz_mmal_port(c, ty, idx);
    if (!*out) {
        cz_tty_printf(t, "no %s port %u on '%s'\n", dir, idx, c->name);
        return -CZ_EINVAL;
    }
    return 0;
}

/* Shared shape for the one-component diagnostics: open the service, create
 * a component, run one verb against one port, then tear everything down.
 * `verb` returns the measured result that becomes the exit status.       */
typedef int (*comp_verb_fn)(cz_tty_t *t, cz_mmal_component_t *c,
                            cz_mmal_port_t *p);

static int comp_verb(cz_tty_t *t, const char *name, const char *dir,
                     unsigned idx, comp_verb_fn verb)
{
    int r = cz_mmal_init();
    if (r == -CZ_ENODEV) {
        cz_tty_printf(t, "mmal unavailable (emulated): no VideoCore here\n");
        return 1;
    }
    cz_mmal_component_t *c = NULL;
    int rc = cz_mmal_component_create(name, &c);
    if (rc < 0) {
        cz_tty_printf(t, "create '%s' -> %d\n", name, rc);
        cz_mmal_deinit();
        return 1;
    }
    print_component(t, c);
    cz_mmal_port_t *p = NULL;
    int res = -CZ_EINVAL;
    if (verb_port(t, c, dir, idx, &p) == 0)
        res = verb(t, c, p);
    int d = destroy_quietly(c);
    cz_tty_printf(t, "destroy: %d\n", d);
    int closed = cz_mmal_deinit();
    if (closed < 0 && closed != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", closed);
    return res == 0 ? 0 : 1;
}

static int verb_enable(cz_tty_t *t, cz_mmal_component_t *c, cz_mmal_port_t *p)
{
    (void)c;
    int res = cz_mmal_port_enable(p);
    cz_tty_printf(t, "enable: %d (enabled=%d)\n", res, p->enabled ? 1 : 0);
    return res;
}

static int verb_disable(cz_tty_t *t, cz_mmal_component_t *c, cz_mmal_port_t *p)
{
    (void)c;
    int res = cz_mmal_port_disable(p);
    cz_tty_printf(t, "disable: %d (enabled=%d)\n", res, p->enabled ? 1 : 0);
    return res;
}

static int verb_set(cz_tty_t *t, cz_mmal_component_t *c, cz_mmal_port_t *p)
{
    (void)c;
    int res = cz_mmal_port_info_set(p);
    cz_tty_printf(t, "port_info_set: %d\n", res);
    return res;
}

static int verb_get(cz_tty_t *t, cz_mmal_component_t *c, cz_mmal_port_t *p)
{
    (void)c;
    int res = cz_mmal_port_refresh(p);
    cz_tty_printf(t, "port_refresh: %d\n", res);
    print_port(t, p, "after");
    return res;
}

/* mmal post NAME DIR IDX [LEN]: send one small buffer whose payload rides in
 * the message (the short-data path upstream uses for opaque and clock ports,
 * so no bulk registration is needed).  This is how we test whether a
 * firmware's tunnel handler starts answering once its ports have data.    */
static int cmd_post(cz_tty_t *t, const char *name, const char *dir,
                   unsigned idx, unsigned len)
{
    static u8 filler[CZ_MMAL_SHORT_DATA];
    for (unsigned i = 0; i < sizeof filler; i++)
        filler[i] = (u8)(0xA0 + i);
    if (len > CZ_MMAL_SHORT_DATA)
        len = CZ_MMAL_SHORT_DATA;

    int r = cz_mmal_init();
    if (r == -CZ_ENODEV) {
        cz_tty_printf(t, "mmal unavailable (emulated): no VideoCore here\n");
        return 1;
    }
    cz_mmal_component_t *c = NULL;
    int rc = cz_mmal_component_create(name, &c);
    if (rc < 0) {
        cz_tty_printf(t, "create '%s' -> %d\n", name, rc);
        cz_mmal_deinit();
        return 1;
    }
    print_component(t, c);
    cz_mmal_port_t *p = NULL;
    int res = -CZ_EINVAL;
    if (verb_port(t, c, dir, idx, &p) == 0) {
        res = cz_mmal_port_post_short(p, filler, len);
        cz_tty_printf(t, "post %u bytes to %s%u: %d\n", len, dir, idx, res);
    }
    int d = destroy_quietly(c);
    cz_tty_printf(t, "destroy: %d\n", d);
    int closed = cz_mmal_deinit();
    if (closed < 0 && closed != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", closed);
    return res == 0 ? 0 : 1;
}

/* mmal act NAME DIR IDX enable|disable - one PORT_ACTION on one port. */
static int cmd_act(cz_tty_t *t, const char *name, const char *dir,
                   unsigned idx, const char *what)
{
    if (!strcmp(what, "enable"))
        return comp_verb(t, name, dir, idx, verb_enable);
    if (!strcmp(what, "disable"))
        return comp_verb(t, name, dir, idx, verb_disable);
    if (!strcmp(what, "set"))
        return comp_verb(t, name, dir, idx, verb_set);
    if (!strcmp(what, "get"))
        return comp_verb(t, name, dir, idx, verb_get);
    cz_tty_printf(t, "act: only enable|disable|set|get here\n");
    return 1;
}

/* Diagnostic: create two components by name and connect out0 -> in0 with a
 * GPU-internal tunnel, printing both sides' port information.  With the
 * optional "ena" flag both ports are enabled first, which is how the tunnel
 * sequence was measured against real firmware (each step is reported apart).
 * Everything created here is destroyed again, and the service is closed.  */
/* Preconditions before a tunnel attempt, chosen by flags (bring-up matrix:
 * see the mmal pair documentation in docs/modules/vc.md).  Returns nothing;
 * each step prints its own measured result.                              */
static void pair_prep(cz_tty_t *t, cz_mmal_port_t *out, cz_mmal_port_t *in,
                      int flags)
{
    if (flags & 2)
        cz_tty_printf(t, "port_info_set out0: %d\n", cz_mmal_port_info_set(out));
    if (flags & 1)
        cz_tty_printf(t, "enable: out0 %d, in0 %d\n",
                      cz_mmal_port_enable(out), cz_mmal_port_enable(in));
    if (flags & 16)
        cz_tty_printf(t, "enable dst only: %d\n", cz_mmal_port_enable(in));
    if (flags & 32)
        cz_tty_printf(t, "enable src only: %d\n", cz_mmal_port_enable(out));
    /* Does the firmware answer a handle-variant PORT_ACTION at all?  A
     * DISCONNECT with no peer is the cheapest way to ask.                 */
    if (flags & 4)
        cz_tty_printf(t, "raw disconnect (no peer): %d\n", cz_mmal_port_disconnect(out));
    /* Posts short buffers on both sides first - the upstream path for
     * opaque / clock ports.  Some firmware only wires tunnels once the
     * destination has received data, so this measures exactly that.       */
    if (flags & 512) {
        unsigned n1 = out->buffer_size && out->buffer_size < CZ_MMAL_SHORT_DATA
                        ? out->buffer_size : 64u;
        unsigned n2 = in->buffer_size && in->buffer_size < CZ_MMAL_SHORT_DATA
                        ? in->buffer_size : 64u;
        static u8 filler[CZ_MMAL_SHORT_DATA];
        for (unsigned i = 0; i < sizeof filler; i++)
            filler[i] = (u8)(0xA0 + i);
        cz_tty_printf(t, "post out0 %u: %d; post in0 %u: %d\n", n1,
                      cz_mmal_port_post_short(out, filler, n1), n2,
                      cz_mmal_port_post_short(in, filler, n2));
    }
    if (!(flags & 64))
        cz_tty_printf(t, "port_info_set in0: %d\n", cz_mmal_port_info_set(in));
    /* SET_REQUIREMENTS is what upstream does for pass-through chains; try it
     * ahead of CONNECT to see whether this firmware starts answering.     */
    if (flags & 256)
        cz_tty_printf(t, "set_requirements in0: %d\n", cz_mmal_port_set_requirements(in));
}

/* Try the tunnel, optionally repeating so we can see whether a reply comes
 * late.  Prints every attempt with how long it took.                     */
static int pair_try(cz_tty_t *t, const char *aname, cz_mmal_port_t *out,
                    const char *bname, cz_mmal_port_t *in, int flags)
{
    int tries = (flags & 128) ? 4 : 1;
    int tunnel = -CZ_EINVAL;
    for (int i = 0; i < tries; i++) {
        u64 t0 = cz_time_ms();
        tunnel = cz_mmal_port_connect(out, in);
        cz_tty_printf(t, "tunnel: %s out0 (handle 0x%x) -> %s in0 (handle 0x%x): %d%s in %u ms\n",
                      aname, (unsigned)out->handle, bname, (unsigned)in->handle,
                      tunnel, tunnel == 0 ? " connected" : "",
                      (unsigned)(cz_time_ms() - t0));
        if (tunnel == 0)
            break;
    }
    return tunnel;
}

static int cmd_pair(cz_tty_t *t, const char *an, const char *bn, int flags)
{
    int r = cz_mmal_init();
    if (r == -CZ_ENODEV) {
        cz_tty_printf(t, "mmal unavailable (emulated): no VideoCore here\n");
        return 1;
    }
    cz_mmal_component_t *a = NULL, *b = NULL;
    int ra = cz_mmal_component_create(an, &a);
    int rb = cz_mmal_component_create(bn, &b);
    cz_tty_printf(t, "a '%s' -> %d; b '%s' -> %d\n", an, ra, bn, rb);
    if (ra == 0)
        print_component(t, a);
    if (rb == 0)
        print_component(t, b);

    int tunnel = -CZ_EINVAL, disc = 0;
    if (ra == 0 && rb == 0) {
        cz_mmal_port_t *out = cz_mmal_port(a, CZ_MMAL_PORT_OUTPUT, 0);
        cz_mmal_port_t *in = cz_mmal_port(b, CZ_MMAL_PORT_INPUT, 0);
        if (out && in) {
            pair_prep(t, out, in, flags);
            tunnel = pair_try(t, a->name, out, b->name, in, flags);
            if (tunnel == 0) {
                disc = cz_mmal_port_disconnect(out);
                cz_tty_printf(t, "disconnect: %d\n", disc);
            } else if (flags & 8) {
                cz_tty_printf(t, "enable after a failed attempt: out %d, in %d\n",
                              cz_mmal_port_enable(out), cz_mmal_port_enable(in));
            }
        } else {
            cz_tty_printf(t, "no out0/in0 on that pair\n");
        }
    }
    int da = destroy_quietly(a), db = destroy_quietly(b);
    cz_tty_printf(t, "destroy: a %d, b %d\n", da, db);
    int closed = cz_mmal_deinit();
    if (closed < 0 && closed != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", closed);
    return (ra == 0 && rb == 0 && tunnel == 0 && disc == 0 && da == 0 && db == 0) ? 0 : 1;
}

/* Sweep helper: mmal dbgact NAME DIR IDX ACTION sends one PORT_ACTION in the
 * port-structure shape with a raw action number (0..6), so we can see exactly
 * which actions this firmware implements.  Everything is torn down after.  */
static int cmd_dbgact(cz_tty_t *t, const char *name, const char *dir,
                      unsigned idx, unsigned actnum)
{
    int r = cz_mmal_init();
    if (r == -CZ_ENODEV) {
        cz_tty_printf(t, "mmal unavailable (emulated): no VideoCore here\n");
        return 1;
    }
    cz_mmal_component_t *c = NULL;
    int rc = cz_mmal_component_create(name, &c);
    if (rc < 0) {
        cz_tty_printf(t, "create '%s' -> %d\n", name, rc);
        cz_mmal_deinit();
        return 1;
    }
    print_component(t, c);
    cz_mmal_port_t *p = NULL;
    int res = -CZ_EINVAL;
    if (verb_port(t, c, dir, idx, &p) == 0) {
        res = cz_mmal_port_action_with_port(p, (cz_mm_action_t)actnum);
        cz_tty_printf(t, "dbgact port action %u: %d\n", actnum, res);
    }
    int d = destroy_quietly(c);
    cz_tty_printf(t, "destroy: %d\n", d);
    int closed = cz_mmal_deinit();
    if (closed < 0 && closed != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", closed);
    return res == 0 ? 0 : 1;
}

/* mmal dbgtun A DIRA IDXB B DIRB IDXB ACTNUM: the handle shape with a raw
 * action number, which is how CONNECT / DISCONNECT travel.                */
static int cmd_dbgtun(cz_tty_t *t, const char *an, const char *adir, unsigned aidx,
                      const char *bn, const char *bdir, unsigned bidx,
                      unsigned actnum)
{
    int r = cz_mmal_init();
    if (r == -CZ_ENODEV) {
        cz_tty_printf(t, "mmal unavailable (emulated): no VideoCore here\n");
        return 1;
    }
    cz_mmal_component_t *a = NULL, *b = NULL;
    int ra = cz_mmal_component_create(an, &a);
    int rb = cz_mmal_component_create(bn, &b);
    cz_tty_printf(t, "a '%s' -> %d; b '%s' -> %d\n", an, ra, bn, rb);
    int res = -CZ_EINVAL;
    if (ra == 0 && rb == 0) {
        cz_mmal_port_t *out = NULL;
        unsigned tya = !strcmp(adir, "in") ? CZ_MMAL_PORT_INPUT :
                       !strcmp(adir, "out") ? CZ_MMAL_PORT_OUTPUT : CZ_MMAL_PORT_CLOCK;
        unsigned tyb = !strcmp(bdir, "in") ? CZ_MMAL_PORT_INPUT :
                       !strcmp(bdir, "out") ? CZ_MMAL_PORT_OUTPUT : CZ_MMAL_PORT_CLOCK;
        out = cz_mmal_port(a, (cz_mmal_port_type_t)tya, aidx);
        res = cz_mmal_ports_action_with_handles(out, (cz_mm_action_t)actnum, b,
                                                tyb, bidx);
        cz_tty_printf(t, "dbgtun handles action %u: %d\n", actnum, res);
    }
    int da = destroy_quietly(a), db = destroy_quietly(b);
    cz_tty_printf(t, "destroy: a %d, b %d\n", da, db);
    int closed = cz_mmal_deinit();
    if (closed < 0 && closed != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", closed);
    return res == 0 ? 0 : 1;
}

/* mmal svc HEX|default - choose the MMAL VCHIQ service name and show what
 * answers under it.  Some firmware builds register "MMAL" as well as the
 * lowercase 'mmal'; this measures whether a variant behaves differently.
 * The service is opened, asked for its version, then closed again.       */
/* What a freshly-opened service should be asked: its version, whether the
 * components we care about exist there, and what a tunnel attempt says.
 * Everything created is destroyed again, and the service is closed.      */
static void probe_under_service(cz_tty_t *t)
{
    u32 major = 0, minor = 0, minimum = 0;
    int vr = cz_mmal_version(&major, &minor, &minimum);
    cz_tty_printf(t, "version: %d -> major=%u minor=%u minimum=%u\n", vr, major, minor, minimum);

    cz_mmal_component_t *dec = NULL, *dst = NULL;
    int rd = cz_mmal_component_create("video_decode", &dec);
    int ri = cz_mmal_component_create("isp", &dst);
    if (ri != 0)
        ri = cz_mmal_component_create("opaque_copy", &dst);
    cz_tty_printf(t, "video_decode create: %d; target create (isp else opaque_copy): %d\n",
                  rd, ri);
    int tun = -CZ_EINVAL;
    if (rd == 0 && ri == 0) {
        u64 t0 = cz_time_ms();
        tun = cz_mmal_port_connect(cz_mmal_port(dec, CZ_MMAL_PORT_OUTPUT, 0),
                                   cz_mmal_port(dst, CZ_MMAL_PORT_INPUT, 0));
        cz_tty_printf(t, "tunnel attempt: %d%s in %u ms\n", tun,
                      tun == 0 ? " connected" : "",
                      (unsigned)(cz_time_ms() - t0));
    }
    (void)destroy_quietly(dec);
    (void)destroy_quietly(dst);
}

static int cmd_svc(cz_tty_t *t, const char *arg)
{
    u32 fourcc = 0;
    if (strcmp(arg, "default")) {
        errno = 0;
        unsigned long v = strtoul(arg, NULL, 16);
        if (errno || !v || v > 0xffffffffUL) {
            cz_tty_printf(t, "svc: need a nonzero hex fourcc or 'default'\n");
            return 1;
        }
        fourcc = (u32)v;
    }
    int closed = cz_mmal_deinit();
    if (closed == -CZ_EBUSY) {
        cz_tty_printf(t, "components are still alive; close failed\n");
        return 1;
    }
    cz_mmal_set_service_fourcc(fourcc);
    cz_tty_printf(t, "service fourcc now 0x%08x (%s)\n",
                  fourcc ? fourcc : (unsigned)CZ_MMAL_SERVICE_FOURCC,
                  fourcc ? "override" : "default");
    int r = cz_mmal_init();
    if (r < 0) {
        cz_tty_printf(t, "open -> %d\n", r);
        cz_mmal_set_service_fourcc(0);
        return 1;
    }
    u32 major = 0, minor = 0, minimum = 0;
    int vr = cz_mmal_version(&major, &minor, &minimum);
    cz_tty_printf(t, "version: %d -> major=%u minor=%u minimum=%u\n", vr, major, minor, minimum);

    /* What does this variant say about isp and a tunnel? */
    probe_under_service(t);
    int c2 = cz_mmal_deinit();
    if (c2 < 0 && c2 != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", c2);
    cz_mmal_set_service_fourcc(0);
    return vr == 0 ? 0 : 1;
}

/* mmal req VER MIN|default - re-open the service asking for another protocol
 * revision, and report exactly what that revision answers.  Firmware builds
 * differ; this is how we measured whether tunnels live under a different
 * version.  Restores the pinned request afterwards.                       */
static int cmd_req(cz_tty_t *t, const char *a, const char *b)
{
    short ver = 0, min = 0;
    if (strcmp(a, "default")) {
        errno = 0;
        long v = strtol(a, NULL, 10), m = strtol(b, NULL, 10);
        if (errno || v <= 0 || v > 64 || m < 0 || m > 64) {
            cz_tty_printf(t, "req: need a version 1..64 and a minimum, or 'default'\n");
            return 1;
        }
        ver = (short)v;
        min = (short)m;
    }
    int closed = cz_mmal_deinit();
    if (closed == -CZ_EBUSY) {
        cz_tty_printf(t, "components are still alive; close failed\n");
        return 1;
    }
    cz_mmal_set_requested_versions(ver, min);
    cz_tty_printf(t, "asking for version %d minimum %d (%s)\n",
                  ver ? ver : (int)CZ_MMAL_VER, min ? min : (int)CZ_MMAL_MIN_VER,
                  ver ? "override" : "pinned");
    int r = cz_mmal_init();
    if (r < 0) {
        cz_tty_printf(t, "open -> %d\n", r);
        cz_mmal_set_requested_versions(0, 0);
        return 1;
    }
    probe_under_service(t);
    int c2 = cz_mmal_deinit();
    if (c2 < 0 && c2 != -CZ_EBUSY)
        cz_tty_printf(t, "service close failed (%d)\n", c2);
    cz_mmal_set_requested_versions(0, 0);
    return 0;
}

static int cmd_close(cz_tty_t *t)
{
    int r = cz_mmal_deinit();
    if (r == -CZ_EBUSY) {
        cz_tty_printf(t, "mmal still has components; destroy them first\n");
        return 1;
    }
    cz_tty_printf(t, r == 0 ? "mmal service closed\n" : "mmal close failed (%d)\n", r);
    return r == 0 ? 0 : 1;
}

static int cmd_status(cz_tty_t *t)
{
    cz_vchiq_status_t st;
    cz_vchiq_get_status(&st);
    cz_tty_printf(t, "vchiq %s, services open %d\n", cz_vchiq_state_str(st.state),
                  st.services_open);
    cz_tty_printf(t, "mmal service %s\n", cz_mmal_is_open() ? "open" : "closed");
    for (unsigned i = 0; i < CZ_MMAL_MAX_COMPONENTS; i++) {
        cz_mmal_component_t *c = cz_mmal_slot(i);
        if (c && c->in_use)
            print_component(t, c);
    }
    return 0;
}

/* The flags a tunnel rehearsal understands. */
static int pair_flag(const char *word)
{
    static const struct { const char *word; int bit; } table[] = {
        { "ena",   1   },   /* enable both ports first            */
        { "both",  2   },   /* also push the source format        */
        { "raw",   4   },   /* plain DISCONNECT before connecting */
        { "post",  8   },   /* enable after a failed attempt      */
        { "dst",   16  },   /* enable the destination only        */
        { "src",   32  },   /* enable the source only             */
        { "noset", 64  },   /* skip the format push on the target */
        { "rep",   128 },   /* repeat the connect attempt         */
        { "reqs",  256 },   /* SET_REQUIREMENTS on the target      */
        { "buf",   512 },   /* post short buffers on both sides    */
    };
    for (unsigned i = 0; i < CZ_ARRAY_SIZE(table); i++)
        if (!strcmp(word, table[i].word))
            return table[i].bit;
    return 0;
}

static int cmd_mmal(cz_tty_t *tty, int argc, char **argv)
{
    static const struct { const char *name; int need; } simple[] = {
        { "version", 2 }, { "probe", 2 }, { "close", 2 }, { "status", 2 },
        { "try", 3 }, { "pair", 4 }, { "act", 6 }, { "dbgact", 6 }, { "dbgtun", 8 },
        { "svc", 3 }, { "post", 5 }, { "req", 3 },
    };
    if (argc >= 2) {
        for (unsigned i = 0; i < CZ_ARRAY_SIZE(simple); i++) {
            if (strcmp(argv[1], simple[i].name) || argc < simple[i].need)
                continue;
            if (!strcmp(argv[1], "version"))
                return cmd_version(tty);
            if (!strcmp(argv[1], "probe"))
                return cmd_probe(tty);
            if (!strcmp(argv[1], "close"))
                return cmd_close(tty);
            if (!strcmp(argv[1], "status"))
                return cmd_status(tty);
            if (!strcmp(argv[1], "try"))
                return cmd_try(tty, argv[2]);
            if (!strcmp(argv[1], "pair")) {
                int flags = 0;
                for (int k = 4; k < argc; k++)
                    flags |= pair_flag(argv[k]);
                return cmd_pair(tty, argv[2], argv[3], flags);
            }
            if (!strcmp(argv[1], "dbgact"))
                return cmd_dbgact(tty, argv[2], argv[3], (unsigned)atoi(argv[4]),
                                  (unsigned)atoi(argv[5]));
            if (!strcmp(argv[1], "dbgtun"))
                return cmd_dbgtun(tty, argv[2], argv[3], (unsigned)atoi(argv[4]),
                                  argv[5], argv[6], (unsigned)atoi(argv[7]),
                                  (unsigned)atoi(argv[8]));
            if (!strcmp(argv[1], "svc"))
                return cmd_svc(tty, argv[2]);
            if (!strcmp(argv[1], "req"))
                return cmd_req(tty, argv[2], argc >= 4 ? argv[3] : "0");
            if (!strcmp(argv[1], "post"))
                return cmd_post(tty, argv[2], argv[3], (unsigned)atoi(argv[4]),
                                argc >= 6 ? (unsigned)atoi(argv[5]) : 64u);
            return cmd_act(tty, argv[2], argv[3], (unsigned)atoi(argv[4]), argv[5]);
        }
    }
    cz_tty_printf(tty, "usage: mmal [version|probe|try NAME|pair A B FLAGS|act NAME DIR IDX enable|disable|set|get|dbgact NAME DIR IDX ACT|dbgtun A DIR IDX B DIR IDX ACT|status|close] - MMAL control plane over VCHIQ\n");
    return 1;
}

CZ_SHELL_CMD(mmal, "mmal [version|probe|try|pair|act|set|status|close] - MMAL control plane", cmd_mmal);
