/* Structs that user apps allocate or read.  Apps already on people's cards
 * were compiled with these sizes: a kernel that writes a larger struct would
 * overwrite the app's stack.  If an assertion fails, undo the change or add
 * a new function; if it has to be, raise CZ_APP_ABI (include/cz/appmod.h) and
 * update the number here.  Every installed app must then be rebuilt. */
#include <cz/appmod.h>
#include <cz/gfx.h>
#include <cz/hal.h>
#include <cz/kernel.h>
#include <cz/net.h>
#include <cz/mem.h>
#include <cz/pool.h>
#include <cz/port.h>
#include <cz/proc.h>
#include <cz/services.h>
#include <cz/tailscale.h>
#include <cz/v3d.h>
#include <cz/tgl.h>
#include <cz/vfs.h>
#include <cz/video.h>
#include <cz/wireless.h>
#include <stddef.h>

#define SIZE(type, n) _Static_assert(sizeof(type) == (n), "user app ABI: " #type " changed, see abi.c")
SIZE(cz_app_t, 48);
SIZE(cz_ui_event_t, 12);
SIZE(cz_key_event_t, 8);
SIZE(cz_theme_t, 24);
SIZE(cz_ui_notification_t, 136);
SIZE(cz_shell_cmd_t, 24);
SIZE(cz_font_t, 72);
SIZE(cz_gfx_t, 48);
SIZE(cz_gfx_state_t, 56);
SIZE(cz_glyph_t, 16);
SIZE(cz_rect_t, 16);
SIZE(cz_battery_t, 12);
SIZE(cz_thread_info_t, 72);
SIZE(cz_waitq_t, 16);
SIZE(cz_mutex_t, 48);
SIZE(cz_sem_t, 24);
SIZE(cz_timer_t, 56);
SIZE(cz_sched_stats_t, 64);
SIZE(cz_heap_stats_t, 48);
SIZE(cz_proc_spec_t, 56);
SIZE(cz_proc_info_t, 112);
SIZE(cz_handle_ops_t, 16);
SIZE(cz_msg_t, 16);
SIZE(cz_port_info_t, 56);
SIZE(cz_pool_spec_t, 64);
SIZE(cz_netinfo_t, 56);
SIZE(cz_player_status_t, 512);
SIZE(cz_decoder_info_t, 240);
SIZE(cz_stat_t, 24);
_Static_assert(offsetof(cz_stat_t, mtime) == 16, "cz_stat_t: preserve SD app mtime offset");
SIZE(cz_dirent_t, 272);
SIZE(cz_mount_info_t, 84);
SIZE(cz_wifi_ap_t, 42);
SIZE(cz_wifi_status_t, 40);
SIZE(cz_bt_device_t, 80);
SIZE(cz_tailscale_status_t, 192);
SIZE(cz_v3d_nv_vertex_t, 24);
SIZE(cz_v3d_gl_vertex_t, 36);
SIZE(cz_v3d_gl_draw_t, 168);
SIZE(cz_v3d_info_t, 56);
SIZE(cz_v3d_stats_t, 72);
SIZE(cz_v3d_frame_t, 88);
SIZE(cz_i420_t, 40);
SIZE(cz_box_t, 16);
SIZE(cz_video_stats_t, 40);
SIZE(tgl_error_t, 128);

/* tools/appsdk.py reads these two out of the linked app. */
_Static_assert(offsetof(cz_app_t, icon) == 16 && offsetof(cz_app_t, glyph) == 24 && offsetof(cz_app_t, color) == 26 &&
               offsetof(cz_app_t, main) == 32 && offsetof(cz_app_t, flags) == 40 && offsetof(cz_app_t, order) == 44,
               "cz_app_t: change tools/appsdk.py too");
_Static_assert(offsetof(cz_shell_cmd_t, help) == 8 && offsetof(cz_shell_cmd_t, fn) == 16,
               "cz_shell_cmd_t: change tools/appsdk.py too");
