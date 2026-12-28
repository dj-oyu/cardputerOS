/* `python` command: MicroPython sessions on a CardputerOS terminal.
 *
 *   python                      interactive REPL (Ctrl+D or exit() leaves)
 *   python FILE [ARGS...]       run a script (sys.argv = [FILE, ARGS...])
 *   python -c CODE [ARGS...]    run CODE
 *   python -m MODULE [ARGS...]  run a module as __main__
 *   options: -i (REPL after the script), -q (no banner), --raw (start in
 *            the raw REPL, for tools), --heap SIZE (e.g. 16M)
 *
 * The interpreter runs in its own thread (large stack, setting
 * python.stack_kb, default 256) with a private GC heap (python.heap_kb,
 * default 8192) that is freed when the session ends.  Exit status: 0, the
 * SystemExit code, 1 for an uncaught exception, 130 after Ctrl+C.
 * Raw REPL (Ctrl+A at the prompt): Ctrl+D on an empty input soft-resets the
 * interpreter and stays in raw mode, as on MicroPython boards, so tools
 * written for them (pyboard.py, mpremote, tools/mpy_runtests.py) work.    */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <setjmp.h>
#include <cz/proc.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include <cz/services.h>

#include "py/compile.h"
#include "py/mphal.h"
#include "py/runtime.h"
#include "py/gc.h"
#include "py/cstack.h"
#include "py/mperrno.h"
#include "py/builtin.h"
#include "shared/readline/readline.h"
#include "shared/runtime/pyexec.h"
#include "shared/runtime/gchelper.h"
#include "cz_python.h"

#define TAG "python"

static cz_mp_session_t *busy;          /* the running session (one at a time) */
static jmp_buf fatal_jb;               /* nlr_jump_fail() escape */

/* ---- builtins / texts ---------------------------------------------------------- */
const char cz_mp_help_text[] =
    "Welcome to MicroPython on CardputerOS!\n"
    "\n"
    "This is Python 3 (MicroPython " MICROPY_VERSION_STRING "), running directly on the\n"
    "Cardputer.  Files: open('/sd/notes.txt'), os.listdir('/sd'), os.getcwd().\n"
    "Run scripts from the shell with `python file.py`; modules in /sd/lib can be\n"
    "imported.  os.system('ls') runs a CardputerOS shell command.\n"
    "\n"
    "Control commands:\n"
    "  Ctrl-C        -- interrupt a running program\n"
    "  Ctrl-D        -- on a blank line, leave Python (or exit())\n"
    "  Ctrl-E        -- paste mode (Ctrl-D runs the pasted code)\n"
    "  Ctrl-A        -- raw REPL (for tools), Ctrl-B back to normal\n"
    "  Tab           -- complete names; Up/Down -- history\n"
    "\n"
    "For a list of available modules, type help('modules')\n";

static mp_obj_t cz_mp_exit(size_t n_args, const mp_obj_t *args)
{
    mp_raise_type_arg(&mp_type_SystemExit, n_args ? args[0] : mp_const_none);
}
MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(cz_mp_exit_obj, 0, 1, cz_mp_exit);

MP_NORETURN void nlr_jump_fail(void *val)
{
    cz_printk("python: FATAL: uncaught NLR %p\n", val);
    if (cz_mp_cur)
        snprintf(cz_mp_cur->fail, sizeof(cz_mp_cur->fail), "fatal error (uncaught NLR %p)", val);
    longjmp(fatal_jb, 1);
}

/* ---- interpreter setup ----------------------------------------------------------- */
static void set_sys_path(const char *script_dir)
{
    mp_obj_list_init(MP_OBJ_TO_PTR(mp_sys_path), 0);
    mp_obj_list_append(mp_sys_path, script_dir ? mp_obj_new_str_from_cstr(script_dir)
                                               : MP_OBJ_NEW_QSTR(MP_QSTR_));
    mp_obj_list_append(mp_sys_path, MP_OBJ_NEW_QSTR(MP_QSTR__dot_frozen));
    mp_obj_list_append(mp_sys_path, mp_obj_new_str_from_cstr("/sd/lib"));
}

static void set_sys_argv(cz_mp_session_t *s)
{
    mp_obj_list_init(MP_OBJ_TO_PTR(mp_sys_argv), 0);
    for (int i = 0; i < s->argc; i++)
        mp_obj_list_append(mp_sys_argv, mp_obj_new_str_from_cstr(s->argv[i]));
}

static void interp_init(cz_mp_session_t *s, void *heap, const char *script_dir)
{
    gc_init(heap, (char *)heap + s->heap_size);
    mp_init();
    set_sys_path(script_dir);
    set_sys_argv(s);
    cz_mp_vfs_mount_root(s->cwd);
    readline_init0();
}

/* Exit status from a pyexec_*() result (MICROPY_PYEXEC_ENABLE_EXIT_CODE_HANDLING). */
static int exit_status(int ret)
{
    return ret & 0xff;
}

static int run_module(const char *name)
{
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_hal_set_interrupt_char(CHAR_CTRL_C);
        mp_obj_t args[4] = {
            mp_obj_new_str_from_cstr(name), mp_const_none, mp_const_none,
            mp_const_false,        /* import as __main__ (MICROPY_MODULE_OVERRIDE_MAIN_IMPORT) */
        };
        mp_builtin___import__(MP_ARRAY_SIZE(args), args);
        mp_hal_set_interrupt_char(-1);
        mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
        nlr_pop();
        return 0;
    }
    mp_hal_set_interrupt_char(-1);
    mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_CLEAR_EXCEPTIONS);
    mp_obj_t exc = MP_OBJ_FROM_PTR(nlr.ret_val);
    if (mp_obj_is_subclass_fast(MP_OBJ_FROM_PTR(mp_obj_get_type(exc)), MP_OBJ_FROM_PTR(&mp_type_SystemExit))) {
        mp_obj_t val = mp_obj_exception_get_value(exc);
        if (val == mp_const_none)
            return 0;
        if (mp_obj_is_int(val))
            return (int)mp_obj_int_get_truncated(val) & 0xff;
        mp_obj_print_helper(MICROPY_ERROR_PRINTER, val, PRINT_STR);
        mp_print_str(MICROPY_ERROR_PRINTER, "\n");
        return 1;
    }
    mp_obj_print_exception(&mp_plat_print, exc);
    if (mp_obj_is_subclass_fast(MP_OBJ_FROM_PTR(mp_obj_get_type(exc)), MP_OBJ_FROM_PTR(&mp_type_KeyboardInterrupt)))
        return 130;
    return 1;
}

/* Run the script / -c / -m part.  Returns its exit status; *forced is set
 * when it ended with SystemExit (then -i does not enter the REPL). */
static int run_target(cz_mp_session_t *s, bool *forced)
{
    int ret;
    *forced = false;
    switch (s->mode) {
    case CZ_MP_FILE:
        ret = pyexec_file(s->target);
        break;
    case CZ_MP_STRING: {
        vstr_t v;
        vstr_init(&v, strlen(s->target) + 1);
        vstr_add_str(&v, s->target);
        ret = pyexec_vstr(&v, true);
        vstr_clear(&v);
        break;
    }
    case CZ_MP_MODULE:
        return run_module(s->target);
    default:
        return 0;
    }
    if (ret & PYEXEC_FORCED_EXIT)
        *forced = true;
    return exit_status(ret);
}

/* sys.atexit() callback, before the interpreter goes away (as the unix port). */
static void run_atexit(void)
{
    if (!mp_obj_is_callable(MP_STATE_VM(sys_exitfunc)))
        return;
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_call_function_0(MP_STATE_VM(sys_exitfunc));
        nlr_pop();
    } else {
        mp_obj_print_exception(&mp_plat_print, MP_OBJ_FROM_PTR(nlr.ret_val));
    }
}

static void session_end(void)
{
    run_atexit();
    gc_sweep_all();             /* finalisers: close files, user __del__ */
    mp_deinit();
    cz_mp_vfs_close_all();      /* whatever is still open */
}

static void session_main(cz_mp_session_t *s, void *heap)
{
    char dirbuf[CZ_PATH_MAX];
    const char *script_dir = NULL;
    if (s->mode == CZ_MP_FILE) {
        /* sys.path[0] = the script's directory, as in CPython */
        if (cz_path_join(dirbuf, sizeof(dirbuf), s->cwd, s->target) == 0) {
            char *slash = strrchr(dirbuf, '/');
            if (slash == dirbuf)
                slash[1] = 0;
            else if (slash)
                *slash = 0;
            script_dir = dirbuf;
        }
    }
    interp_init(s, heap, script_dir);
    pyexec_mode_kind = s->raw_repl ? PYEXEC_MODE_RAW_REPL : PYEXEC_MODE_FRIENDLY_REPL;

    if (s->mode != CZ_MP_REPL) {
        bool forced;
        s->exit_code = run_target(s, &forced);
        if (!s->inspect || forced || s->closed) {
            session_end();
            return;
        }
    }

    for (;;) {
        int ret;
        if (s->closed)
            break;
        if (pyexec_mode_kind == PYEXEC_MODE_RAW_REPL) {
            ret = pyexec_raw_repl();
            if (ret & PYEXEC_FORCED_EXIT) {
                if (s->closed)
                    break;
                /* soft reset, back into the raw REPL (pyboard.py protocol) */
                session_end();
                mp_hal_stdout_tx_str("MPY: soft reboot\r\n");
                interp_init(s, heap, NULL);
                pyexec_mode_kind = PYEXEC_MODE_RAW_REPL;
            }
        } else {
            ret = pyexec_friendly_repl();
            if (ret & PYEXEC_FORCED_EXIT) {
                s->exit_code = exit_status(ret);
                break;
            }
        }
    }
    session_end();
}

static void python_thread(void *arg)
{
    cz_mp_session_t *s = arg;
    void *heap = cz_malloc(s->heap_size);
    if (!heap) {
        snprintf(s->fail, sizeof(s->fail), "cannot allocate a %u KiB heap", (unsigned)(s->heap_size / 1024));
        s->exit_code = 1;
        return;
    }
    cz_mp_cur = s;
    cz_mp_hal_session_start(s);
    /* C stack for recursion checks: what is left of this thread's stack */
    mp_cstack_init_with_sp_here(s->stack_size - 4096);
    if (setjmp(fatal_jb) == 0) {
        session_main(s, heap);
    } else {
        s->exit_code = 134;
    }
    cz_mp_vfs_close_all();          /* also after a fatal exit (no finalisers ran) */
    mp_hal_set_interrupt_char(-1);
    cz_mp_cur = NULL;
    cz_free(heap);
}

/* ---- the shell command ------------------------------------------------------------- */
static size_t parse_size(const char *s)
{
    char *end;
    unsigned long v = strtoul(s, &end, 10);
    if (*end == 'k' || *end == 'K')
        v *= 1024;
    else if (*end == 'm' || *end == 'M')
        v *= 1024 * 1024;
    else if (*end == 0)
        v *= 1024;          /* plain number: KiB */
    else
        return 0;
    return v;
}

static int usage(cz_tty_t *t)
{
    cz_tty_puts(t, "usage: python [-i] [-q] [--raw] [--heap SIZE] [-c CODE | -m MODULE | FILE | -] [ARGS...]\n");
    return 2;
}

static int cmd_python(cz_tty_t *t, int argc, char **argv)
{
    if (busy) {
        cz_tty_puts(t, "python: already running in another session (MicroPython runs one interpreter at a time)\n");
        return 1;
    }
    cz_mp_session_t *s = cz_calloc(1, sizeof(*s));
    if (!s)
        return cz_shell_error(t, "python", NULL, -CZ_ENOMEM);
    s->tty = t;
    s->mode = CZ_MP_REPL;
    s->heap_size = (size_t)cz_setting_get_int("python.heap_kb", 8192) * 1024;
    s->stack_size = (size_t)cz_setting_get_int("python.stack_kb", 256) * 1024;
    static char *empty_argv[] = { "" };
    s->argv = empty_argv;
    s->argc = 1;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-i")) {
            s->inspect = true;
        } else if (!strcmp(a, "-q")) {
            /* no banner difference in MicroPython's REPL: accepted for CPython compatibility */
        } else if (!strcmp(a, "--raw")) {
            s->raw_repl = true;
        } else if (!strcmp(a, "--heap") && i + 1 < argc) {
            s->heap_size = parse_size(argv[++i]);
            if (!s->heap_size) {
                cz_free(s);
                return usage(t);
            }
        } else if (!strcmp(a, "-c") || !strcmp(a, "-m")) {
            if (i + 1 >= argc) {
                cz_free(s);
                return usage(t);
            }
            s->mode = a[1] == 'c' ? CZ_MP_STRING : CZ_MP_MODULE;
            s->target = argv[i + 1];
            /* sys.argv[0] = "-c" (CPython); for -m the module name */
            argv[i + 1] = a[1] == 'c' ? "-c" : argv[i + 1];
            i++;
            break;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            cz_free(s);
            usage(t);
            return 0;
        } else if (!strcmp(a, "-")) {
            i++;                       /* "-": the REPL reads stdin */
            break;
        } else if (a[0] == '-' && a[1]) {
            cz_tty_printf(t, "python: unknown option %s\n", a);
            cz_free(s);
            return usage(t);
        } else {
            s->mode = CZ_MP_FILE;
            s->target = a;
            break;
        }
    }
    if (s->mode != CZ_MP_REPL) {
        s->argv = &argv[i];
        s->argc = argc - i;
    }
    strlcpy(s->cwd, cz_shell_cwd(t), sizeof(s->cwd));
    if (s->mode == CZ_MP_FILE) {
        char path[CZ_PATH_MAX];
        cz_stat_t st;
        if (cz_shell_path(t, s->target, path, sizeof(path)) < 0 || cz_stat(path, &st) < 0 || st.is_dir) {
            cz_tty_printf(t, "python: can't open file '%s': [Errno 2] No such file or directory\n", s->target);
            cz_free(s);
            return 2;
        }
    }
    /* heap: what the user asked for, or what fits */
    cz_heap_stats_t hs;
    cz_heap_stats(&hs);
    if (s->heap_size < 64 * 1024)
        s->heap_size = 64 * 1024;
    if (s->heap_size > hs.largest_free / 2)
        s->heap_size = CZ_MAX(hs.largest_free / 2, (size_t)64 * 1024) & ~(size_t)4095;
    if (s->stack_size < 64 * 1024)
        s->stack_size = 64 * 1024;

    busy = s;
    cz_thread_t *th = cz_proc_thread_create("python", python_thread, s, s->stack_size, CZ_PRIO_NORMAL);
    int rc;
    if (!th) {
        cz_tty_puts(t, "python: cannot start the interpreter thread (out of memory)\n");
        rc = 1;
    } else {
        cz_thread_join(th);
        if (s->fail[0])
            cz_tty_printf(t, "python: %s\n", s->fail);
        rc = s->exit_code;
    }
    busy = NULL;
    cz_free(s);
    return rc;
}

static int cmd_python3(cz_tty_t *t, int argc, char **argv)
{
    return cmd_python(t, argc, argv);
}

CZ_SHELL_CMD(python, "python [-i] [-c CODE | -m MOD | FILE] [ARGS] - Python 3 (MicroPython)", cmd_python);
CZ_SHELL_CMD(python3, "python3 ... - same as python", cmd_python3);
