/*
 * sys.stdin / sys.stdout / sys.stderr for CardputerOS.
 *
 * Port-owned replacement for upstream shared/runtime/sys_stdio_mphal.c
 * (MIT, Copyright (c) 2013-2019 Damien P. George), same objects and names
 * (mp_sys_stdin_obj ...), with what a program run from the CardputerOS shell
 * expects of its standard streams:
 *   - fileno() (0, 1, 2) and flush() on the text streams and on .buffer;
 *   - one .buffer object per stream (sys.stderr.buffer is fd 2, not 0);
 *   - end of input: Ctrl+D typed at the start of a read, or the terminal
 *     session going away, reads as EOF (b"") instead of a 0x04 byte, so
 *     sys.stdin.read() / readline() / iteration terminate;
 *   - text stdin turns CR (Enter on a terminal) into LF, as upstream.
 * Output goes through mp_hal_stdout_tx_strn_cooked (LF -> CR LF on terminals).
 */
#include <string.h>

#include "py/obj.h"
#include "py/stream.h"
#include "py/mperrno.h"
#include "py/mphal.h"
#include "shared/readline/readline.h"

#include "cz_python.h"

#define STDIO_FD_IN  (0)
#define STDIO_FD_OUT (1)
#define STDIO_FD_ERR (2)

typedef struct _sys_stdio_obj_t {
    mp_obj_base_t base;
    int fd;
} sys_stdio_obj_t;

static void stdio_obj_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind)
{
    (void)kind;
    sys_stdio_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_printf(print, "<io.%s %d>", mp_obj_get_type_str(self_in), self->fd);
}

/* Read up to `size` bytes.  Text reads return at the end of a line (the
 * stream layer keeps calling for more when it wants more).  Ctrl+D returns
 * what was read so far, so at the start of a read it is EOF (0 bytes), like
 * a terminal in canonical mode. */
static mp_uint_t stdio_read_common(sys_stdio_obj_t *self, byte *buf, mp_uint_t size, int *errcode, bool text)
{
    if (self->fd != STDIO_FD_IN) {
        *errcode = MP_EPERM;
        return MP_STREAM_ERROR;
    }
    mp_uint_t i = 0;
    while (i < size) {
        if (cz_mp_cur && cz_mp_cur->closed)
            break;                                  /* session gone: EOF */
        int c = mp_hal_stdin_rx_chr();
        if (c == CHAR_CTRL_D)
            break;                                  /* EOF / flush the partial line */
        if (text && c == '\r')
            c = '\n';
        buf[i++] = (byte)c;
        if (text && c == '\n')
            break;                                  /* hand over a complete line */
    }
    return i;
}

static mp_uint_t stdio_read(mp_obj_t self_in, void *buf, mp_uint_t size, int *errcode)
{
    return stdio_read_common(MP_OBJ_TO_PTR(self_in), buf, size, errcode, true);
}

static mp_uint_t stdio_buffer_read(mp_obj_t self_in, void *buf, mp_uint_t size, int *errcode)
{
    return stdio_read_common(MP_OBJ_TO_PTR(self_in), buf, size, errcode, false);
}

static mp_uint_t stdio_write(mp_obj_t self_in, const void *buf, mp_uint_t size, int *errcode)
{
    sys_stdio_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->fd != STDIO_FD_OUT && self->fd != STDIO_FD_ERR) {
        *errcode = MP_EPERM;
        return MP_STREAM_ERROR;
    }
    mp_hal_stdout_tx_strn_cooked(buf, size);
    return size;
}

static mp_uint_t stdio_ioctl(mp_obj_t self_in, mp_uint_t request, uintptr_t arg, int *errcode)
{
    (void)self_in;
    switch (request) {
    case MP_STREAM_POLL:
        return mp_hal_stdio_poll(arg);
    case MP_STREAM_FLUSH:                           /* output is unbuffered */
    case MP_STREAM_CLOSE:                           /* closing stdio is a no-op */
        return 0;
    default:
        *errcode = MP_EINVAL;
        return MP_STREAM_ERROR;
    }
}

static mp_obj_t stdio_fileno(mp_obj_t self_in)
{
    sys_stdio_obj_t *self = MP_OBJ_TO_PTR(self_in);
    return MP_OBJ_NEW_SMALL_INT(self->fd);
}
static MP_DEFINE_CONST_FUN_OBJ_1(stdio_fileno_obj, stdio_fileno);

static mp_obj_t stdio_isatty(mp_obj_t self_in)
{
    (void)self_in;
    return mp_const_true;
}
static MP_DEFINE_CONST_FUN_OBJ_1(stdio_isatty_obj, stdio_isatty);

#if MICROPY_PY_SYS_STDIO_BUFFER
static const sys_stdio_obj_t stdio_buffer_objs[3];
#endif

#define STDIO_COMMON_METHODS \
    { MP_ROM_QSTR(MP_QSTR_read), MP_ROM_PTR(&mp_stream_read_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_readinto), MP_ROM_PTR(&mp_stream_readinto_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_readline), MP_ROM_PTR(&mp_stream_unbuffered_readline_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_readlines), MP_ROM_PTR(&mp_stream_unbuffered_readlines_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_write), MP_ROM_PTR(&mp_stream_write_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_flush), MP_ROM_PTR(&mp_stream_flush_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_fileno), MP_ROM_PTR(&stdio_fileno_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_isatty), MP_ROM_PTR(&stdio_isatty_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_close), MP_ROM_PTR(&mp_identity_obj) }, \
    { MP_ROM_QSTR(MP_QSTR___enter__), MP_ROM_PTR(&mp_identity_obj) }, \
    { MP_ROM_QSTR(MP_QSTR___exit__), MP_ROM_PTR(&mp_stream___exit___obj) }

static const mp_rom_map_elem_t stdio_buffer_locals_dict_table[] = {
    STDIO_COMMON_METHODS,
};
static MP_DEFINE_CONST_DICT(stdio_buffer_locals_dict, stdio_buffer_locals_dict_table);

/* The text objects: the common methods, and `buffer` resolved per object by
 * the attr handler below (a locals_dict entry would be the same for all three). */
static const mp_rom_map_elem_t stdio_locals_dict_table[] = {
    STDIO_COMMON_METHODS,
};
static MP_DEFINE_CONST_DICT(stdio_locals_dict, stdio_locals_dict_table);

static void stdio_attr(mp_obj_t self_in, qstr attr, mp_obj_t *dest)
{
    if (dest[0] != MP_OBJ_NULL)
        return;                                     /* no store / delete */
#if MICROPY_PY_SYS_STDIO_BUFFER
    if (attr == MP_QSTR_buffer) {
        sys_stdio_obj_t *self = MP_OBJ_TO_PTR(self_in);
        dest[0] = MP_OBJ_FROM_PTR(&stdio_buffer_objs[self->fd]);
        return;
    }
#endif
    dest[1] = MP_OBJ_SENTINEL;                      /* continue lookup in locals_dict */
}

static const mp_stream_p_t stdio_obj_stream_p = {
    .read = stdio_read,
    .write = stdio_write,
    .ioctl = stdio_ioctl,
    .is_text = true,
};

MP_DEFINE_CONST_OBJ_TYPE(
    stdio_obj_type,
    MP_QSTR_TextIOWrapper,
    MP_TYPE_FLAG_ITER_IS_STREAM,
    print, stdio_obj_print,
    attr, stdio_attr,
    protocol, &stdio_obj_stream_p,
    locals_dict, &stdio_locals_dict
    );

const sys_stdio_obj_t mp_sys_stdin_obj = {{&stdio_obj_type}, .fd = STDIO_FD_IN};
const sys_stdio_obj_t mp_sys_stdout_obj = {{&stdio_obj_type}, .fd = STDIO_FD_OUT};
const sys_stdio_obj_t mp_sys_stderr_obj = {{&stdio_obj_type}, .fd = STDIO_FD_ERR};

#if MICROPY_PY_SYS_STDIO_BUFFER
static mp_uint_t stdio_buffer_write(mp_obj_t self_in, const void *buf, mp_uint_t size, int *errcode)
{
    sys_stdio_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if (self->fd != STDIO_FD_OUT && self->fd != STDIO_FD_ERR) {
        *errcode = MP_EPERM;
        return MP_STREAM_ERROR;
    }
    mp_hal_stdout_tx_strn(buf, size);
    return size;
}

static const mp_stream_p_t stdio_buffer_obj_stream_p = {
    .read = stdio_buffer_read,
    .write = stdio_buffer_write,
    .ioctl = stdio_ioctl,
    .is_text = false,
};

static MP_DEFINE_CONST_OBJ_TYPE(
    stdio_buffer_obj_type,
    MP_QSTR_FileIO,
    MP_TYPE_FLAG_ITER_IS_STREAM,
    print, stdio_obj_print,
    protocol, &stdio_buffer_obj_stream_p,
    locals_dict, &stdio_buffer_locals_dict
    );

static const sys_stdio_obj_t stdio_buffer_objs[3] = {
    {{&stdio_buffer_obj_type}, .fd = STDIO_FD_IN},
    {{&stdio_buffer_obj_type}, .fd = STDIO_FD_OUT},
    {{&stdio_buffer_obj_type}, .fd = STDIO_FD_ERR},
};
#endif
