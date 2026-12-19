/* Port part of the `time` module, included by extmod/modtime.c
 * (MICROPY_PY_TIME_INCLUDEFILE).
 *
 * time.time() is UTC seconds since 1970 (float, from the RTC / SNTP clock).
 * time.localtime() applies the "time.tz_offset_min" setting like the
 * CardputerOS libc (and the `date` command); time.gmtime() does not;
 * time.mktime() takes a local time tuple.  Tuples have 9 fields like CPython
 * (tm_isdst is always 0).  time.sleep() blocks in the kernel and still
 * reacts to Ctrl+C.                                                       */
#include <time.h>
#include <cz/kernel.h>
#include "shared/timeutils/timeutils.h"

static mp_obj_t mp_time_time_get(void)
{
    return mp_obj_new_float((mp_float_t)mp_hal_time_ns() / 1e9);
}

static void mp_time_sleep(mp_obj_t seconds_o)
{
    mp_float_t s = mp_obj_get_float(seconds_o);
    if (s < 0)
        mp_raise_ValueError(MP_ERROR_TEXT("sleep length must be non-negative"));
    u64 us = (u64)(s * 1e6);
    if (us >= 1000)
        mp_hal_delay_ms((mp_uint_t)(us / 1000));
    if (us % 1000)
        mp_hal_delay_us((mp_uint_t)(us % 1000));
}

static mp_obj_t time_tuple(time_t t, bool local)
{
    struct tm tm;
    if (!(local ? localtime_r(&t, &tm) : gmtime_r(&t, &tm)))
        mp_raise_msg(&mp_type_OverflowError, MP_ERROR_TEXT("timestamp out of range"));
    mp_obj_tuple_t *tuple = MP_OBJ_TO_PTR(mp_obj_new_tuple(9, NULL));
    tuple->items[0] = MP_OBJ_NEW_SMALL_INT(tm.tm_year + 1900);
    tuple->items[1] = MP_OBJ_NEW_SMALL_INT(tm.tm_mon + 1);
    tuple->items[2] = MP_OBJ_NEW_SMALL_INT(tm.tm_mday);
    tuple->items[3] = MP_OBJ_NEW_SMALL_INT(tm.tm_hour);
    tuple->items[4] = MP_OBJ_NEW_SMALL_INT(tm.tm_min);
    tuple->items[5] = MP_OBJ_NEW_SMALL_INT(tm.tm_sec);
    tuple->items[6] = MP_OBJ_NEW_SMALL_INT((tm.tm_wday + 6) % 7);   /* Monday = 0 */
    tuple->items[7] = MP_OBJ_NEW_SMALL_INT(tm.tm_yday + 1);
    tuple->items[8] = MP_OBJ_NEW_SMALL_INT(0);
    return MP_OBJ_FROM_PTR(tuple);
}

static time_t time_arg(size_t n_args, const mp_obj_t *args)
{
    if (n_args == 0 || args[0] == mp_const_none)
        return (time_t)cz_wallclock();
    return (time_t)timeutils_obj_get_timestamp(args[0]);
}

static mp_obj_t cz_time_gmtime(size_t n_args, const mp_obj_t *args)
{
    return time_tuple(time_arg(n_args, args), false);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(cz_time_gmtime_obj, 0, 1, cz_time_gmtime);

static mp_obj_t cz_time_localtime(size_t n_args, const mp_obj_t *args)
{
    return time_tuple(time_arg(n_args, args), true);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(cz_time_localtime_obj, 0, 1, cz_time_localtime);

static mp_obj_t cz_time_mktime(mp_obj_t tuple_in)
{
    size_t len;
    mp_obj_t *elem;
    mp_obj_get_array(tuple_in, &len, &elem);
    if (len < 8 || len > 9)
        mp_raise_TypeError(MP_ERROR_TEXT("mktime needs a tuple of length 8 or 9"));
    struct tm tm = {
        .tm_year = mp_obj_get_int(elem[0]) - 1900,
        .tm_mon = mp_obj_get_int(elem[1]) - 1,
        .tm_mday = mp_obj_get_int(elem[2]),
        .tm_hour = mp_obj_get_int(elem[3]),
        .tm_min = mp_obj_get_int(elem[4]),
        .tm_sec = mp_obj_get_int(elem[5]),
        .tm_isdst = -1,
    };
    return timeutils_obj_from_timestamp((mp_timestamp_t)mktime(&tm));
}
static MP_DEFINE_CONST_FUN_OBJ_1(cz_time_mktime_obj, cz_time_mktime);

#define MICROPY_PY_TIME_EXTRA_GLOBALS \
    { MP_ROM_QSTR(MP_QSTR_gmtime), MP_ROM_PTR(&cz_time_gmtime_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_localtime), MP_ROM_PTR(&cz_time_localtime_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_mktime), MP_ROM_PTR(&cz_time_mktime_obj) },
