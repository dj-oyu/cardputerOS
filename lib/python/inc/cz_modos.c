/* Port part of the `os` module, included by extmod/modos.c
 * (MICROPY_PY_OS_INCLUDEFILE).
 *
 *   os.system(cmd)            run a CardputerOS shell command on Python's
 *                             terminal, in Python's current directory;
 *                             returns its exit status
 *   os.getenv / putenv / unsetenv   the shell variables of the session    */
#include <stdio.h>
#include <string.h>
#include <cz/tty.h>
#include <cz/vfs.h>
#include "py/mperrno.h"
#include "extmod/vfs.h"
#include "cz_python.h"

static cz_tty_t *os_tty(void)
{
    if (!cz_mp_cur || cz_mp_cur->closed)
        mp_raise_OSError(MP_EIO);
    return cz_mp_cur->tty;
}

static bool shell_quote(char *out, size_t n, const char *s)
{
    if (strchr(s, '\'') || strlen(s) + 3 > n)
        return false;
    snprintf(out, n, "'%s'", s);
    return true;
}

static mp_obj_t mp_os_system(mp_obj_t cmd_in)
{
    const char *cmd = mp_obj_str_get_str(cmd_in);
    cz_tty_t *t = os_tty();
    /* the shell has its own cwd per session: run the command in Python's */
    char old[CZ_PATH_MAX], q[CZ_PATH_MAX + 8], line[CZ_PATH_MAX + 16];
    strlcpy(old, cz_shell_cwd(t), sizeof(old));
    const char *pycwd = mp_obj_str_get_str(mp_vfs_getcwd());
    bool moved = false;
    if (strcmp(old, pycwd) != 0 && shell_quote(q, sizeof(q), pycwd)) {
        snprintf(line, sizeof(line), "cd %s", q);
        moved = cz_shell_exec(t, line) == 0;
    }
    int rc = cz_shell_exec(t, cmd);
    if (moved && shell_quote(q, sizeof(q), old)) {
        snprintf(line, sizeof(line), "cd %s", q);
        cz_shell_exec(t, line);
    }
    mp_handle_pending(MP_HANDLE_PENDING_CALLBACKS_AND_EXCEPTIONS);
    return MP_OBJ_NEW_SMALL_INT(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_1(mp_os_system_obj, mp_os_system);

static mp_obj_t mp_os_getenv(size_t n_args, const mp_obj_t *args)
{
    const char *v = cz_shell_getvar(os_tty(), mp_obj_str_get_str(args[0]));
    if (!v)
        return n_args > 1 ? args[1] : mp_const_none;
    return mp_obj_new_str_from_cstr(v);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mp_os_getenv_obj, 1, 2, mp_os_getenv);

static mp_obj_t mp_os_putenv(mp_obj_t key_in, mp_obj_t value_in)
{
    int r = cz_shell_setvar(os_tty(), mp_obj_str_get_str(key_in), mp_obj_str_get_str(value_in));
    if (r < 0)
        mp_raise_OSError(cz_mp_errno(r));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_2(mp_os_putenv_obj, mp_os_putenv);

static mp_obj_t mp_os_unsetenv(mp_obj_t key_in)
{
    cz_shell_setvar(os_tty(), mp_obj_str_get_str(key_in), NULL);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(mp_os_unsetenv_obj, mp_os_unsetenv);
