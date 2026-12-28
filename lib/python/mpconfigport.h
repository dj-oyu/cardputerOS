/* MicroPython configuration for CardputerOS (lib/python).
 *
 * MicroPython itself is vendored unmodified in third_party/micropython
 * (tools/micropython.py pins/updates it); everything CardputerOS-specific
 * is in lib/python.  Defaults come from py/mpconfig.h at the "everything"
 * ROM level: the kernel image has room, and the more of CPython we cover the
 * fewer surprises for scripts.  Only what does not fit the platform is
 * switched off below.                                                       */
#pragma once
#include <stdint.h>
#include <alloca.h>

/* ---- feature level -------------------------------------------------------- */
#define MICROPY_CONFIG_ROM_LEVEL            (MICROPY_CONFIG_ROM_LEVEL_EVERYTHING)

/* ---- platform --------------------------------------------------------------- */
typedef long mp_off_t;
#define MICROPY_HW_BOARD_NAME               "Cardputer Zero"
#define MICROPY_HW_MCU_NAME                 "BCM2710A1"
#define MICROPY_PY_SYS_PLATFORM             "cardputer"
#define MICROPY_BANNER_MACHINE              MICROPY_HW_BOARD_NAME " (CardputerOS) with " MICROPY_HW_MCU_NAME
#define MICROPY_MPHALPORT_H                 "mphalport.h"
#define MP_STATE_PORT                       MP_STATE_VM
#define MICROPY_ALLOC_PATH_MAX              (512)
#define MICROPY_USE_INTERNAL_ERRNO          (1)     /* Linux numbering = CZ_E* codes */
#define MICROPY_USE_INTERNAL_PRINTF         (0)
#define MICROPY_EPOCH_IS_1970               (1)
#define MICROPY_TIMESTAMP_IMPL              (MICROPY_TIMESTAMP_IMPL_LONG_LONG)

/* Non-local return: setjmp/longjmp from lib/libc saves d8-d15 as well
 * (py/nlraarch64.c does not, and the kernel is built with FP/SIMD). */
#define MICROPY_NLR_SETJMP                  (1)

/* ---- memory ------------------------------------------------------------------ */
#define MICROPY_ENABLE_GC                   (1)
#define MICROPY_GCREGS_SETJMP               (1)     /* scan x19-x30 and d8-d15 */
#define MICROPY_ENABLE_FINALISER            (1)
#define MICROPY_GC_ALLOC_THRESHOLD          (1)
#define MICROPY_MEM_STATS                   (1)     /* micropython.mem_total() etc. */
#define MICROPY_MALLOC_USES_ALLOCATED_SIZE  (1)
#define MICROPY_ENABLE_EMERGENCY_EXCEPTION_BUF (1)
#define MICROPY_EMERGENCY_EXCEPTION_BUF_SIZE (256)
#define MICROPY_STACK_CHECK                 (1)
#define MICROPY_STACK_CHECK_MARGIN          (16 * 1024)

/* ---- language ------------------------------------------------------------------ */
#define MICROPY_LONGINT_IMPL                (MICROPY_LONGINT_IMPL_MPZ)
#define MICROPY_FLOAT_IMPL                  (MICROPY_FLOAT_IMPL_DOUBLE)
#define MICROPY_ERROR_REPORTING             (MICROPY_ERROR_REPORTING_DETAILED)
#define MICROPY_WARNINGS                    (1)
#define MICROPY_ENABLE_SOURCE_LINE          (1)
#define MICROPY_PERSISTENT_CODE_LOAD        (0)     /* .mpy bytecode is not checked: it could do anything */
#define MICROPY_PY_MARSHAL                  (0)     /* the same: marshal.loads() makes code of bytes */
#define MICROPY_ENABLE_SCHEDULER            (1)
#define MICROPY_MODULE_OVERRIDE_MAIN_IMPORT (1)     /* python -m */
#define MICROPY_KBD_EXCEPTION               (1)
#define MICROPY_ASYNC_KBD_INTR              (0)
#define MICROPY_PY_THREAD                   (0)     /* cooperative kernel: no _thread */

/* ---- REPL ------------------------------------------------------------------------- */
#define MICROPY_HELPER_REPL                 (1)
#define MICROPY_REPL_AUTO_INDENT            (1)
#define MICROPY_REPL_EMACS_KEYS             (1)
#define MICROPY_USE_READLINE_HISTORY        (1)
#define MICROPY_READLINE_HISTORY_SIZE       (50)
#define MICROPY_HAL_HAS_VT100               (1)
#define MICROPY_PYEXEC_ENABLE_EXIT_CODE_HANDLING (1)
#define MICROPY_PY_BUILTINS_HELP            (1)
#define MICROPY_PY_BUILTINS_HELP_MODULES    (1)
#define MICROPY_PY_BUILTINS_HELP_TEXT       cz_mp_help_text
#define MICROPY_PY_BUILTINS_INPUT           (1)
#define MICROPY_PORT_BUILTINS \
    { MP_ROM_QSTR(MP_QSTR_exit), MP_ROM_PTR(&cz_mp_exit_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_quit), MP_ROM_PTR(&cz_mp_exit_obj) },

/* ---- modules ------------------------------------------------------------------------ */
#define MICROPY_MODULE_FROZEN_STR           (1)     /* asyncio + lib/python/frozen */
/* FROZEN_MPY too (with an empty table): py/frozenmod.c finds str entries only
 * when both are enabled (it counts them under FROZEN_STR && FROZEN_MPY). */
#define MICROPY_MODULE_FROZEN_MPY           (1)
#define MICROPY_PY_SYS_STDFILES             (1)
#define MICROPY_PY_SYS_STDIO_BUFFER         (1)
#define MICROPY_PY_SYS_EXC_INFO             (1)
#define MICROPY_PY_SYS_ATEXIT               (1)
#define MICROPY_PY_SYS_EXECUTABLE           (0)
#define MICROPY_PY_SYS_SETTRACE             (0)
#define MICROPY_VFS                         (1)
#define MICROPY_READER_VFS                  (1)
#define MICROPY_PY_OS                       (1)
#define MICROPY_PY_OS_INCLUDEFILE           "inc/cz_modos.c"
#define MICROPY_PY_OS_UNAME                 (1)
#define MICROPY_PY_OS_URANDOM               (1)
#define MICROPY_PY_OS_STATVFS               (1)
#define MICROPY_PY_OS_ERRNO                 (0)     /* unix-only extension */
#define MICROPY_PY_OS_SYSTEM                (1)     /* os.system(): a CardputerOS shell command */
#define MICROPY_PY_OS_GETENV_PUTENV_UNSETENV (1)    /* shell variables */
#define MICROPY_PY_OS_SYNC                  (0)
#define MICROPY_PY_OS_DUPTERM               (0)
#define MICROPY_PY_TIME                     (1)
#define MICROPY_PY_TIME_GMTIME_LOCALTIME_MKTIME (0) /* own versions: UTC vs local time */
#define MICROPY_PY_TIME_TIME_TIME_NS        (1)
#define MICROPY_PY_TIME_CUSTOM_SLEEP        (1)
#define MICROPY_PY_TIME_INCLUDEFILE         "inc/cz_modtime.c"
#define MICROPY_PY_RANDOM_SEED_INIT_FUNC    (cz_mp_random_u32())
#define MICROPY_PY_SELECT                   (1)
#define MICROPY_PY_SELECT_SELECT            (1)
#define MICROPY_PY_ASYNCIO                  (1)
#define MICROPY_PY_FRAMEBUF                 (1)
#define MICROPY_PY_DEFLATE                  (1)
#define MICROPY_PY_HASHLIB                  (1)
#define MICROPY_PY_HASHLIB_SHA256           (1)
#define MICROPY_PY_UCTYPES                  (0)     /* raw access to all memory */
#define MICROPY_PY_VFS                      (1)
#define MICROPY_PY_MACHINE                  (0)
#define MICROPY_PY_NETWORK                  (0)
#define MICROPY_PY_SOCKET                   (0)
#define MICROPY_PY_LWIP                     (0)
#define MICROPY_PY_SSL                      (0)
#define MICROPY_PY_CRYPTOLIB                (0)
#define MICROPY_PY_BTREE                    (0)
#define MICROPY_PY_WEBSOCKET                (0)
#define MICROPY_PY_WEBREPL                  (0)
#define MICROPY_PY_ONEWIRE                  (0)
#define MICROPY_PY_BLUETOOTH                (0)
#define MICROPY_VFS_ROM                     (0)
#define MICROPY_VFS_POSIX                   (0)
#define MICROPY_VFS_FAT                     (0)
#define MICROPY_VFS_LFS1                    (0)
#define MICROPY_VFS_LFS2                    (0)

/* ---- cooperative scheduling ---------------------------------------------------------
 * The kernel is cooperative: Python must give the CPU away regularly or the
 * UI, network and audio stop.  Every 64 VM branch/return points we look at
 * the clock; every ~5 ms we poll the terminal (Ctrl+C) and cz_yield(). */
void cz_mp_vm_hook(void);
#define MICROPY_VM_HOOK_COUNT               (64)
#define MICROPY_VM_HOOK_INIT                static unsigned int vm_hook_divisor = MICROPY_VM_HOOK_COUNT;
#define MICROPY_VM_HOOK_POLL                if (--vm_hook_divisor == 0) { \
        vm_hook_divisor = MICROPY_VM_HOOK_COUNT; \
        cz_mp_vm_hook(); \
}
#define MICROPY_VM_HOOK_LOOP                MICROPY_VM_HOOK_POLL
#define MICROPY_VM_HOOK_RETURN              MICROPY_VM_HOOK_POLL
/* select.poll(), asyncio, input waits: mp_event_wait_ms() -> handle pending
 * events, then block (in the kernel, not spinning) until terminal input or
 * the timeout. */
void cz_mp_wfe(int timeout_ms);
#define MICROPY_INTERNAL_EVENT_HOOK         cz_mp_event_poll()
#define MICROPY_INTERNAL_WFE(TIMEOUT_MS)    cz_mp_wfe(TIMEOUT_MS)

/* ---- declarations used by the macros above ---------------------------------------- */
extern const char cz_mp_help_text[];
uint32_t cz_mp_random_u32(void);
void cz_mp_event_poll(void);
struct _mp_obj_fun_builtin_var_t;
extern const struct _mp_obj_fun_builtin_var_t cz_mp_exit_obj;
