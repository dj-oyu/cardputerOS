/* Paravirtual device ABI between the CardputerOS kernel (running in
 * QEMU raspi3ap) and the host-side emulator bridge (emu/).
 *
 * The guest RAM is a shared file (QEMU -object memory-backend-file,share=on)
 * that the bridge mmaps too.  The 16 MiB window at physical CZ_PV_BASE holds
 * the structures below.  The guest maps it non-cacheable.
 *
 * Protocol rules:
 *   - The HOST writes czpv_header.magic = CZPV_MAGIC (and version, features)
 *     into the file BEFORE starting QEMU.  The guest detects the bridge by
 *     reading that magic at boot (plus board revision of a QEMU raspi3ap).
 *   - Rings are single-producer/single-consumer.  The producer writes the
 *     payload, issues a barrier, then increments `head`.  The consumer reads
 *     payload at tail % size, barrier, increments `tail`.  head/tail are
 *     free-running u32 counters.
 *   - The guest polls PV rings from a 10 ms kernel timer (no IRQ doorbell).
 *   - All multi-byte values are little endian.
 * This header is shared verbatim by the host bridge (C99, no kernel deps).
 */
#pragma once
#include <stdint.h>

#define CZPV_MAGIC       0x56505A43u  /* "CZPV" */
#define CZPV_GUEST_MAGIC 0x54535547u  /* "GUST" written by guest when attached */
#define CZPV_VERSION     1u
#define CZPV_PHYS_BASE   0x1B000000u
#define CZPV_SIZE        0x01000000u

/* feature bits (host_features / guest_features) */
#define CZPV_F_DISPLAY   (1u << 0)
#define CZPV_F_INPUT     (1u << 1)
#define CZPV_F_AUDIO     (1u << 2)
#define CZPV_F_NET       (1u << 3)
#define CZPV_F_WIFI      (1u << 4)
#define CZPV_F_BT        (1u << 5)
#define CZPV_F_POWER     (1u << 6)
#define CZPV_F_CONSOLE   (1u << 7)
#define CZPV_F_USB       (1u << 8)   /* USB device port (guest = device, host = PC) */
#define CZPV_F_FIRMWARE  (1u << 9)   /* host emulates the boot firmware: picks the
                                        kernel from the SD card per config.txt /
                                        tryboot.txt on every (re)boot          */
#define CZPV_F_IMU       (1u << 10)  /* the emulated device has the IMU and
                                        CZPV_F_CAMERA the camera.  The
                                        Cardputer Zero Lite has neither: the
                                        host leaves both bits clear.            */
#define CZPV_F_CAMERA    (1u << 11)
#define CZPV_F_MIC       (1u << 13)  /* the host feeds czpv_audio's microphone      */
#define CZPV_F_IR        (1u << 14)  /* struct czpv_ir: infrared LED and receiver   */
#define CZPV_F_HDMI      (1u << 12)  /* the host shows QEMU's bcm2835 frame
                                        buffer as an HDMI screen; hdmi_hpd
                                        says whether a sink is plugged in   */

/* offsets inside the window */
#define CZPV_OFF_HEADER   0x000000u
#define CZPV_OFF_DISPLAY  0x001000u
#define CZPV_OFF_INPUT    0x002000u
#define CZPV_OFF_AUDIO    0x003000u
#define CZPV_OFF_NET      0x004000u
#define CZPV_OFF_WIFI     0x005000u
#define CZPV_OFF_BT       0x006000u
#define CZPV_OFF_POWER    0x007000u
#define CZPV_OFF_CONSOLE  0x008000u
#define CZPV_OFF_USB      0x009000u   /* struct czpv_usb (owner: services/usb)  */
#define CZPV_OFF_IMU      0x00A000u   /* struct czpv_imu (owner: drivers/imu)   */
#define CZPV_OFF_CAMERA   0x00B000u   /* struct czpv_camera (owner: drivers/camera) */
#define CZPV_OFF_IR       0x00C000u   /* struct czpv_ir (owner: drivers/ir)     */
#define CZPV_OFF_FB       0x010000u   /* 320*170*2 = 108800 bytes        */
#define CZPV_OFF_AUDIO_RING 0x100000u /* 1 MiB PCM ring                  */
#define CZPV_AUDIO_RING_BYTES 0x100000u
#define CZPV_OFF_NET_RX   0x200000u   /* host -> guest frames             */
#define CZPV_OFF_NET_TX   0x220000u   /* guest -> host frames             */
#define CZPV_OFF_BT_H2G   0x240000u   /* host -> guest HCI H4 byte ring   */
#define CZPV_OFF_BT_G2H   0x250000u   /* guest -> host HCI H4 byte ring   */
#define CZPV_BT_RING_BYTES 0x10000u
#define CZPV_OFF_CON_H2G  0x260000u   /* host -> guest console bytes      */
#define CZPV_OFF_CON_G2H  0x270000u   /* guest -> host console bytes      */
#define CZPV_CON_RING_BYTES 0x10000u
#define CZPV_OFF_USB_H2G  0x280000u   /* host -> guest USB message ring       */
#define CZPV_OFF_USB_G2H  0x2A0000u   /* guest -> host USB message ring       */
#define CZPV_USB_RING_BYTES 0x20000u
#define CZPV_OFF_CAM_BUF  0x300000u   /* camera frames: CZPV_CAM_BUFS x CZPV_CAM_BUF_BYTES */
#define CZPV_CAM_BUFS     3u
#define CZPV_CAM_BUF_BYTES 0x50000u   /* 320 KiB >= 640 x 480 RAW8            */

#define CZPV_OFF_MIC_RING 0x3F0000u   /* host -> guest S16LE mono microphone ring */
#define CZPV_MIC_RING_BYTES 0x10000u

struct czpv_header {
    uint32_t magic;            /* host: CZPV_MAGIC */
    uint32_t version;          /* host: CZPV_VERSION */
    uint32_t host_features;    /* host: CZPV_F_* */
    uint32_t guest_magic;      /* guest: CZPV_GUEST_MAGIC once attached */
    uint32_t guest_features;   /* guest: CZPV_F_* it actually uses */
    uint32_t guest_heartbeat;  /* guest: incremented by the 10 ms poll timer */
    uint64_t host_unix_time;   /* host: wall clock seconds, updated ~1 Hz */
    uint32_t guest_state;      /* guest: CZPV_STATE_* */
    uint32_t host_request;     /* host: CZPV_REQ_* (guest clears to 0 when handled) */
    uint32_t reboot_flags;     /* guest: CZPV_REBOOT_F_* written just before a
                                  reboot (the mailbox SET_REBOOT_FLAGS of real
                                  firmware); host clears it after the reboot   */
    uint32_t hdmi_hpd;         /* host: 1 = an HDMI sink is plugged in (with
                                  CZPV_F_HDMI); the guest polls it every 10 ms */
    uint32_t hdmi_mode;        /* host: (width << 16) | height of the emulated
                                  sink; 0 = 1920x1080                          */
    uint32_t hdmi_fb;          /* guest: physical address of the frame buffer
                                  QEMU scans out, 0 = none / output off        */
    uint32_t hdmi_fb_wh;       /* guest: (width << 16) | height                */
    uint32_t hdmi_fb_pitch;    /* guest: bytes per row                         */
    uint32_t hdmi_fb_format;   /* guest: CZ_HDMI_RGB565 (16) / XRGB8888 (32)   */
    uint32_t hdmi_seq;         /* guest: ++ after each cz_hdmi_flush()         */
    uint32_t reserved[46];
};
#define CZPV_REBOOT_F_TRYBOOT 1u      /* next boot uses tryboot.txt (once)    */
enum { CZPV_STATE_BOOT = 0, CZPV_STATE_RUNNING = 1, CZPV_STATE_IDLE = 2,
       CZPV_STATE_SLEEP = 3, CZPV_STATE_POWEROFF = 4, CZPV_STATE_REBOOT = 5, CZPV_STATE_PANIC = 6 };
enum { CZPV_REQ_NONE = 0, CZPV_REQ_SHUTDOWN = 1 };

/* ---- display: guest renders into the RGB565 fb at CZPV_OFF_FB ----------- */
struct czpv_display {
    uint32_t width, height;    /* guest: 320, 170 */
    uint32_t format;           /* guest: 0 = RGB565 little endian, stride = width*2 */
    uint32_t fb_offset;        /* guest: CZPV_OFF_FB */
    uint32_t frame_seq;        /* guest: ++ after each completed flush */
    uint32_t backlight;        /* guest: 0..100 */
    uint32_t power;            /* guest: 1 panel on, 0 sleeping (host shows black) */
    uint32_t dirty_x0, dirty_y0, dirty_x1, dirty_y1;  /* guest: last flush rect */
};

/* ---- input: host -> guest key events ------------------------------------ */
enum {
    CZPV_EV_MATRIX = 1,   /* row/col of the TCA8418 5x10 matrix (exercise keymap) */
    CZPV_EV_KEY    = 2,   /* already translated: code (CZ_KEY_*), mods, ch       */
    CZPV_EV_BUTTON = 3,   /* side buttons: code = CZ_KEY_POWER / ESC / HOME ...   */
};
struct czpv_input_event {
    uint8_t  type;        /* CZPV_EV_* */
    uint8_t  pressed;     /* 1 press, 0 release */
    uint8_t  row, col;    /* MATRIX */
    uint16_t code;        /* KEY/BUTTON: CZ_KEY_* */
    uint8_t  mods;        /* KEY: CZ_MOD_* */
    uint8_t  pad;
    uint32_t ch;          /* KEY: unicode */
    uint32_t reserved;
};
#define CZPV_INPUT_SLOTS 128
struct czpv_input {
    uint32_t head;        /* host writes */
    uint32_t tail;        /* guest writes */
    uint32_t pad[2];
    struct czpv_input_event ev[CZPV_INPUT_SLOTS];
};

/* ---- audio: guest -> host S16LE PCM ring -------------------------------- */
struct czpv_audio {
    uint32_t enabled;      /* guest: 1 while a stream is open */
    uint32_t sample_rate;  /* guest */
    uint32_t channels;     /* guest: 1 or 2 */
    uint32_t format;       /* guest: 0 = S16LE */
    uint32_t ring_offset;  /* guest: CZPV_OFF_AUDIO_RING */
    uint32_t ring_bytes;   /* guest: CZPV_AUDIO_RING_BYTES */
    uint32_t write_pos;    /* guest: free-running byte counter */
    uint32_t read_pos;     /* host: free-running byte counter */
    uint32_t volume;       /* guest: 0..100 (host applies it) */
    uint32_t underruns;    /* host */
    uint32_t headphones;   /* host: 1 = headphones plugged */
    /* microphone (with CZPV_F_MIC): S16LE mono at CZPV_OFF_MIC_RING */
    uint32_t mic_source;   /* guest: 0 off, 1 built in, 2 headset */
    uint32_t mic_rate;     /* guest */
    uint32_t mic_write;    /* host: free-running byte counter */
    uint32_t mic_read;     /* guest: free-running byte counter */
};

/* ---- net: Ethernet frames (behind the virtual WiFi link) ---------------- */
#define CZPV_NET_SLOTS     64
#define CZPV_NET_SLOT_SIZE 2048   /* 4-byte length + up to 1536 byte frame */
struct czpv_net_ring {
    uint32_t head, tail;     /* producer / consumer counters */
    uint32_t slots;          /* CZPV_NET_SLOTS */
    uint32_t slot_size;      /* CZPV_NET_SLOT_SIZE; slot = {uint32 len; uint8 data[]} */
};
struct czpv_net {
    uint32_t link_up;        /* host: 1 when the virtual WiFi is associated */
    uint8_t  mac[6];         /* host: guest MAC address */
    uint8_t  pad[2];
    struct czpv_net_ring rx; /* host produces at CZPV_OFF_NET_RX */
    struct czpv_net_ring tx; /* guest produces at CZPV_OFF_NET_TX */
    uint32_t rx_dropped, tx_dropped;
};

/* ---- wifi: command mailbox (the host simulates access points) ----------- */
enum { CZPV_WIFI_CMD_NONE = 0, CZPV_WIFI_CMD_SCAN = 1, CZPV_WIFI_CMD_CONNECT = 2,
       CZPV_WIFI_CMD_DISCONNECT = 3, CZPV_WIFI_CMD_POWERSAVE = 4 };
enum { CZPV_WIFI_IDLE = 0, CZPV_WIFI_SCANNING = 1, CZPV_WIFI_CONNECTING = 2,
       CZPV_WIFI_CONNECTED = 3, CZPV_WIFI_FAILED = 4 };
enum { CZPV_SEC_OPEN = 0, CZPV_SEC_WEP = 1, CZPV_SEC_WPA = 2, CZPV_SEC_WPA2 = 3, CZPV_SEC_WPA3 = 4 };
#define CZPV_WIFI_MAX_SCAN 32
struct czpv_wifi_ap {
    char     ssid[33];
    uint8_t  bssid[6];
    int8_t   rssi;
    uint8_t  channel;
    uint8_t  security;       /* CZPV_SEC_* */
    uint8_t  pad[4];
};
struct czpv_wifi {
    uint32_t cmd;            /* guest */
    uint32_t cmd_seq;        /* guest: ++ after filling cmd/args */
    uint32_t done_seq;       /* host: = cmd_seq when finished */
    int32_t  status;         /* host: 0 ok, <0 -CZ_E* */
    char     ssid[33];       /* guest: CONNECT args */
    char     pass[64];
    uint8_t  pad[3];
    uint32_t powersave;      /* guest: POWERSAVE arg (0 off, 1 on) */
    uint32_t state;          /* host: CZPV_WIFI_* */
    int32_t  rssi;           /* host: current link rssi */
    uint32_t scan_count;     /* host */
    struct czpv_wifi_ap scan[CZPV_WIFI_MAX_SCAN];
};

/* ---- bluetooth: raw HCI H4 byte streams; host simulates a controller ---- */
struct czpv_byte_ring {
    uint32_t head, tail, size, pad;   /* data lives at the matching CZPV_OFF_* */
};
struct czpv_bt {
    uint32_t powered;               /* guest: 1 = controller "powered" */
    uint32_t pad[3];
    struct czpv_byte_ring h2g;      /* host -> guest (events, ACL) */
    struct czpv_byte_ring g2h;      /* guest -> host (commands, ACL) */
};

/* ---- power / battery ----------------------------------------------------- */
struct czpv_power {
    uint32_t battery_pct;     /* host */
    uint32_t battery_mv;      /* host */
    uint32_t charging;        /* host */
    uint32_t power_btn_count; /* host: ++ per power button press */
    uint32_t cpu_mhz;         /* guest: current ARM clock */
    uint32_t led;             /* guest */
    uint32_t idle_permille;   /* guest: idle ratio over the last second */
};

/* ---- IMU (owner: drivers/imu): host-simulated motion sensor ---------------
 * Present only with CZPV_F_IMU.  Values are in DEVICE axes (docs/modules/
 * imu.md: x to the right, y towards the top edge of the screen, z out of the
 * keyboard); a device lying flat reads accel (0, 0, +1000 mg).  The host
 * writes the values, then increments seq.                                 */
struct czpv_imu {
    uint32_t active;          /* guest: 1 while sampling (open)                 */
    uint32_t seq;             /* host: ++ after each update                     */
    int32_t  accel_mg[3];     /* host: milli-g                                  */
    int32_t  gyro_mdps[3];    /* host: milli-degrees per second                 */
    int32_t  mag_nt[3];       /* host: nanotesla (only with has_mag)            */
    int32_t  temp_mc;         /* host: milli-degrees Celsius                    */
    uint32_t has_mag;         /* host: 1 = magnetometer present                 */
    uint32_t reads;           /* guest: samples read (info)                     */
    uint32_t pad[2];
};

/* ---- camera (owner: drivers/camera): host-simulated image sensor ----------
 * Present only with CZPV_F_CAMERA.  Like the real sensor the host delivers
 * RAW8 Bayer frames; the guest's ISP (demosaic, white balance, exposure) runs
 * on them exactly as on hardware.  Buffers: nbufs frames at buf_offset, frame
 * n (n = frame_seq) in buffer n % nbufs.  The guest names the buffer it is
 * reading in guest_buf (0xFFFFFFFF = none) and the host never writes that
 * one: it skips to the next buffer.  The host simulates exposure: brightness
 * scales with exposure_us * gain_x256 (nominal at 10000 us x 256).          */
enum { CZPV_CAM_RAW8_RGGB = 1 };
#define CZPV_CAM_NONE 0xFFFFFFFFu
struct czpv_camera {
    uint32_t width, height;   /* host: frame size (640 x 480)                    */
    uint32_t format;          /* host: CZPV_CAM_*                                */
    uint32_t stride;          /* host: bytes per line                            */
    uint32_t buf_offset;      /* host: CZPV_OFF_CAM_BUF                          */
    uint32_t buf_bytes;       /* host: CZPV_CAM_BUF_BYTES                        */
    uint32_t nbufs;           /* host: CZPV_CAM_BUFS                             */
    uint32_t streaming;       /* guest: 1 = produce frames                       */
    uint32_t fps;             /* guest: requested frame rate (1..30)             */
    uint32_t exposure_us;     /* guest: simulated exposure time                  */
    uint32_t gain_x256;       /* guest: simulated gain (256 = 1x)                */
    uint32_t frame_seq;       /* host: number of the newest complete frame       */
    uint32_t guest_buf;       /* guest: buffer being read, CZPV_CAM_NONE = none  */
    uint32_t hflip, vflip;    /* guest: sensor readout mirror / flip (info)      */
    uint32_t pad[3];
};

/* ---- infrared (owner: drivers/ir) -------------------------------------------
 * Present only with CZPV_F_IR.  A signal is a list of durations in
 * microseconds: mark (carrier on), space, mark ...  The writer fills the
 * list, then increments the sequence number.  The host sends only while
 * rx_on; it should not overwrite a signal within 20 ms (the guest polls
 * every 10 ms).                                                          */
#define CZPV_IR_MAX 1024u
struct czpv_ir {
    uint32_t rx_on;           /* guest: 1 while the receiver is open            */
    uint32_t rx_seq;          /* host: ++ after rx[] was written                */
    uint32_t rx_count;        /* host: durations in rx[]                        */
    uint32_t tx_seq;          /* guest: ++ after tx[] was written               */
    uint32_t tx_count;        /* guest: durations in tx[]                       */
    uint32_t tx_hz;           /* guest: carrier                                 */
    uint32_t tx_duty;         /* guest: percent                                 */
    uint32_t pad;
    uint32_t rx[CZPV_IR_MAX];
    uint32_t tx[CZPV_IR_MAX];
};

/* ---- console: extra byte channel (e.g. bridge terminal / test harness) -- */
struct czpv_console {
    struct czpv_byte_ring h2g;
    struct czpv_byte_ring g2h;
};

/* ---- usb: the device port (guest = USB device, host = the PC) ------------ *
 * Owner: services/usb.  Guest: drivers/pv/pv_udc.c, host: tools/emu/usbhost.py.
 * Full description: docs/modules/usb.md.  Two byte rings carry messages:
 * a 16-byte struct czpv_usb_msg, then `len` payload bytes, the whole message
 * padded to a multiple of 16 (so a header never wraps).  A message is
 * published with a single head update; it is at most 16 + CZPV_USB_MAX_PAYLOAD.
 * Packetisation is implicit: a data payload of n bytes is n / maxpacket full
 * packets plus one short packet when n % maxpacket != 0 (n = 0: one ZLP).
 *   - Connect: the guest sets pullup = 1 (and ++session) on soft-connect; with
 *     vbus = 1 the host drops stale g2h data and sends H_RESET(speed).
 *   - Control: H_SETUP(tag) carries the 8 setup bytes + any OUT data stage;
 *     the guest answers G_CTRL_DONE(tag, arg 0 = ACK / 1 = STALL) with the IN
 *     data stage as payload.  SET_ADDRESS is answered by the guest driver.
 *   - Bulk OUT is credit based (no NAKed data ever blocks the ring): every
 *     request the gadget queues is announced as G_OUT_READY(ep, tag, arg =
 *     buffer bytes).  The host sends H_OUT(ep, tag) bursts for the oldest
 *     credit, never more than its remaining room; the request completes when
 *     full or on a short packet (host and guest apply the same rule).  Each
 *     burst is answered with G_OUT_ACK(tag, arg = bytes accepted, flags STALL
 *     / CANCELLED).  G_OUT_FLUSH(ep) voids every credit of ep (the guest
 *     re-announces requests that are still queued).
 *   - Bulk IN is token based: H_IN(ep, tag, arg = max bytes) is the host's
 *     transfer; the guest answers with G_IN_DATA(tag) messages, the last one
 *     flagged END (short packet / ZLP / max reached, or STALL / CANCELLED).
 *     H_IN_CANCEL(ep, tag) always gets a G_IN_DATA(tag, END | CANCELLED).
 *   - G_HALT(ep, arg 1/0) reports halt changes, so a host transfer on a
 *     halted endpoint fails with a STALL as on the bus.                     */
#define CZPV_USB_MAX_PAYLOAD 0x8000u      /* 32 KiB per data message          */
#define CZPV_USB_MSG_ALIGN   16u
struct czpv_usb {
    uint32_t vbus;             /* host: 1 = cable in a PC (VBUS present)         */
    uint32_t pullup;           /* guest: 1 = soft-connected (D+ pull-up on)       */
    uint32_t session;          /* guest: ++ on every soft-connect                 */
    uint32_t address;          /* guest: USB address (info)                       */
    uint32_t configured;       /* guest: bConfigurationValue (info)               */
    uint32_t pad[3];
    struct czpv_byte_ring h2g; /* host -> guest messages, data at CZPV_OFF_USB_H2G */
    struct czpv_byte_ring g2h; /* guest -> host messages, data at CZPV_OFF_USB_G2H */
};
struct czpv_usb_msg {
    uint8_t  type;             /* CZPV_USB_H_* / CZPV_USB_G_*                     */
    uint8_t  ep;               /* endpoint address, bit 7 = IN                    */
    uint16_t flags;            /* CZPV_USBF_*                                     */
    uint32_t len;              /* payload bytes after the header                  */
    uint32_t tag;              /* transfer id (SETUP, IN token, OUT credit)       */
    uint32_t arg;              /* type specific                                   */
};
enum {  /* host -> guest */
    CZPV_USB_H_RESET      = 0x01,   /* bus reset done, arg = CZ_USB_SPEED_*      */
    CZPV_USB_H_DISCONNECT = 0x02,   /* host gone / cable out                       */
    CZPV_USB_H_SUSPEND    = 0x03,
    CZPV_USB_H_RESUME     = 0x04,
    CZPV_USB_H_SETUP      = 0x05,   /* tag; payload = setup[8] + OUT data stage    */
    CZPV_USB_H_OUT        = 0x06,   /* ep, tag = credit; payload = packets         */
    CZPV_USB_H_IN         = 0x07,   /* ep, tag, arg = max bytes                    */
    CZPV_USB_H_IN_CANCEL  = 0x08,   /* ep, tag                                     */
};
enum {  /* guest -> host */
    CZPV_USB_G_CTRL_DONE  = 0x81,   /* tag, arg 0 ACK / 1 STALL; payload IN data   */
    CZPV_USB_G_OUT_READY  = 0x82,   /* ep, tag = credit, arg = bytes               */
    CZPV_USB_G_OUT_FLUSH  = 0x83,   /* ep                                          */
    CZPV_USB_G_OUT_ACK    = 0x84,   /* ep, tag, arg = bytes accepted, flags        */
    CZPV_USB_G_IN_DATA    = 0x85,   /* ep, tag, payload, flags                     */
    CZPV_USB_G_HALT       = 0x86,   /* ep, arg = 1 halted / 0 cleared              */
};
#define CZPV_USBF_END        0x01u  /* G_IN_DATA: last message of this transfer   */
#define CZPV_USBF_STALL      0x02u  /* endpoint answered STALL                     */
#define CZPV_USBF_CANCELLED  0x04u  /* transfer / credit no longer exists          */
#define CZPV_USBF_BABBLE     0x08u  /* device sent more than the host asked for    */
