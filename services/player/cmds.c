/* Shell commands of the player: play, pause, stop, next, prev, np, seek,
 * queue, shuffle, repeat. */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <cz/kernel.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <cz/services.h>
#include <cz/music_codec.h>
#include <cz/music_player.h>

static void fmt_time(char *out, size_t n, u32 ms)
{
    u32 s = ms / 1000;
    if (s >= 3600)
        snprintf(out, n, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
    else
        snprintf(out, n, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

static const char *state_name(int st)
{
    return st == CZ_PLAYER_PLAYING ? "playing" : st == CZ_PLAYER_PAUSED ? "paused" : "stopped";
}

static void resolve(cz_tty_t *tty, const char *arg, char *out, size_t n)
{
    const char *cwd = cz_shell_cwd(tty);
    if (cz_path_join(out, n, cwd ? cwd : "/", arg) < 0)
        strlcpy(out, arg, n);
}

static int cmd_play(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 2) {
        cz_player_resume();
        return 0;
    }
    bool flat = argc > 2 && !strcmp(argv[1], "-n");
    const char *arg = flat ? argv[2] : argv[1];
    char path[256];
    resolve(tty, arg, path, sizeof(path));
    cz_stat_t st;
    if (cz_stat(path, &st) < 0) {
        cz_tty_printf(tty, "play: %s: not found\n", path);
        return 1;
    }
    if (st.is_dir) {
        int n = cz_player_play_dir(path, !flat, NULL);
        if (n < 0) {
            cz_tty_printf(tty, "play: no playable files in %s\n", path);
            return 1;
        }
        cz_player_status_t s;
        cz_player_status(&s);
        cz_tty_printf(tty, "queued %d tracks\n", s.count);
        return 0;
    }
    if (cz_player_is_playlist(path)) {
        int n = cz_player_play_playlist(path, 0);
        if (n < 0) {
            cz_tty_printf(tty, "play: %s: %s\n", path, n == -CZ_ENOENT ? "no playable entries" : "cannot read it");
            return 1;
        }
        cz_player_status_t s;
        cz_player_status(&s);
        cz_tty_printf(tty, "queued %d tracks\n", s.count);
        return 0;
    }
    if (!cz_decoder_supported(path)) {
        cz_tty_printf(tty, "play: unsupported format (%s, m3u)\n", cz_decoder_extensions());
        return 1;
    }
    return cz_player_play_file(path) < 0;
}

static int cmd_pause(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc; (void)argv;
    cz_player_toggle();
    cz_player_status_t s;
    cz_player_status(&s);
    cz_tty_printf(tty, "%s\n", state_name(s.state));
    return 0;
}

static int cmd_stop(cz_tty_t *tty, int argc, char **argv)
{
    (void)tty; (void)argc; (void)argv;
    cz_player_stop();
    return 0;
}

static int cmd_next(cz_tty_t *tty, int argc, char **argv)
{
    (void)tty; (void)argc; (void)argv;
    cz_player_next();
    return 0;
}

static int cmd_prev(cz_tty_t *tty, int argc, char **argv)
{
    (void)tty; (void)argc; (void)argv;
    cz_player_prev();
    return 0;
}

static int cmd_np(cz_tty_t *tty, int argc, char **argv)
{
    (void)argc; (void)argv;
    cz_player_status_t s;
    cz_player_status(&s);
    if (!s.path[0]) {
        cz_tty_printf(tty, "%s, %d tracks queued\n", state_name(s.state), s.count);
        return 0;
    }
    cz_player_stats_t x;
    cz_player_stats(&x);
    char pos[16], dur[16];
    fmt_time(pos, sizeof(pos), s.position_ms);
    fmt_time(dur, sizeof(dur), s.duration_ms);
    cz_tty_printf(tty, "[%s] %d/%d  %s / %s  %s%s\n", state_name(s.state), s.index + 1, s.count, pos, dur,
                  s.shuffle ? "shuffle " : "", s.repeat ? "repeat" : "");
    cz_tty_printf(tty, "  %s%s%s%s%s%s\n", s.title, s.artist[0] ? " - " : "", s.artist,
                  s.album[0] ? " (" : "", s.album, s.album[0] ? ")" : "");
    if (x.codec[0]) {
        u32 load = 0;
        if (x.decoded_frames && s.sample_rate)
            load = (u32)(x.decode_us * (u64)s.sample_rate / x.decoded_frames / 100);  /* 0.01 % units */
        cz_tty_printf(tty, "  %s %u kbps, %u Hz %s -> %u Hz, decode load %u.%02u %%, underruns %u\n",
                      x.codec, (unsigned)x.bitrate_kbps, (unsigned)s.sample_rate,
                      s.channels == 1 ? "mono" : "stereo", (unsigned)x.out_rate,
                      (unsigned)(load / 100), (unsigned)(load % 100), (unsigned)x.underruns);
    }
    cz_tty_printf(tty, "  %s\n", s.path);
    return 0;
}

static int cmd_seek(cz_tty_t *tty, int argc, char **argv)
{
    if (argc < 2) {
        cz_tty_printf(tty, "usage: seek <[+|-]seconds | mm:ss>\n");
        return 1;
    }
    const char *a = argv[1];
    int sign = 0;
    if (*a == '+' || *a == '-') {
        sign = *a == '+' ? 1 : -1;
        a++;
    }
    int secs = 0;
    const char *colon = strchr(a, ':');
    if (colon)
        secs = atoi(a) * 60 + atoi(colon + 1);
    else
        secs = atoi(a);
    if (sign)
        cz_player_seek_rel_ms(sign * secs * 1000);
    else
        cz_player_seek_ms((u32)secs * 1000);
    return 0;
}

static int cmd_queue(cz_tty_t *tty, int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "save")) {
        char path[256];
        resolve(tty, argv[2], path, sizeof(path));
        if (!cz_player_is_playlist(path)) {
            cz_tty_printf(tty, "queue: the name must end in .m3u or .m3u8\n");
            return 1;
        }
        int n = cz_player_save_playlist(path);
        if (n < 0) {
            cz_tty_printf(tty, "queue: cannot write %s (%d)\n", path, n);
            return 1;
        }
        cz_tty_printf(tty, "%s: %d tracks\n", path, n);
        return 0;
    }
    if (argc >= 2) {
        cz_tty_printf(tty, "usage: queue [save FILE.m3u8]\n");
        return 1;
    }
    cz_player_status_t s;
    cz_player_status(&s);
    for (int i = 0; i < s.count; i++) {
        const char *p = cz_player_queue_item(i);
        cz_tty_printf(tty, "%c%4d  %s\n", i == s.index ? '>' : ' ', i + 1, p ? p : "?");
    }
    cz_tty_printf(tty, "%d tracks%s%s\n", s.count, s.shuffle ? ", shuffle" : "", s.repeat ? ", repeat" : "");
    return 0;
}

static int onoff(cz_tty_t *tty, int argc, char **argv, bool cur, void (*set)(bool), const char *name)
{
    bool v = !cur;
    if (argc > 1)
        v = !strcmp(argv[1], "on") || !strcmp(argv[1], "1");
    set(v);
    cz_tty_printf(tty, "%s %s\n", name, v ? "on" : "off");
    return 0;
}

static int cmd_shuffle(cz_tty_t *tty, int argc, char **argv)
{
    cz_player_status_t s;
    cz_player_status(&s);
    return onoff(tty, argc, argv, s.shuffle, cz_player_set_shuffle, "shuffle");
}

static int cmd_repeat(cz_tty_t *tty, int argc, char **argv)
{
    cz_player_status_t s;
    cz_player_status(&s);
    return onoff(tty, argc, argv, s.repeat, cz_player_set_repeat, "repeat");
}

CZ_SHELL_CMD(play, "play [-n] [file|dir|list.m3u] - play a file, a folder (recursive; -n: not) or a playlist, no arg: resume", cmd_play);
CZ_SHELL_CMD(pause, "pause - pause / resume playback", cmd_pause);
CZ_SHELL_CMD(stop, "stop - stop playback", cmd_stop);
CZ_SHELL_CMD(next, "next - next track", cmd_next);
CZ_SHELL_CMD(prev, "prev - previous track (restart if > 3 s in)", cmd_prev);
CZ_SHELL_CMD(np, "np - now playing", cmd_np);
CZ_SHELL_CMD(seek, "seek <[+|-]secs|mm:ss> - seek in the current track", cmd_seek);
CZ_SHELL_CMD(queue, "queue [save FILE.m3u8] - list the play queue, or save it as a playlist", cmd_queue);
CZ_SHELL_CMD(shuffle, "shuffle [on|off] - toggle shuffle", cmd_shuffle);
CZ_SHELL_CMD(repeat, "repeat [on|off] - toggle repeat", cmd_repeat);
