/* CardputerOS — common types, error codes and helper macros. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   i8;
typedef int16_t  i16;
typedef int32_t  i32;
typedef int64_t  i64;
typedef long     ssize_t;

/* Error codes: functions return 0 / positive on success, -CZ_Exxx on error. */
#define CZ_OK          0
#define CZ_EIO         5    /* hardware / bus error            */
#define CZ_ENOMEM      12
#define CZ_EBUSY       16
#define CZ_EEXIST      17
#define CZ_ENODEV      19
#define CZ_ENOTDIR     20
#define CZ_EISDIR      21
#define CZ_EINVAL      22
#define CZ_ENOSPC      28
#define CZ_ENOENT      2
#define CZ_EAGAIN      11
#define CZ_EPERM       1
#define CZ_ENOSYS      38   /* not implemented                  */
#define CZ_ETIMEDOUT   110
#define CZ_ECONNREFUSED 111
#define CZ_ECONNRESET  104
#define CZ_ENOTCONN    107
#define CZ_EHOSTUNREACH 113
#define CZ_ECLOSED     200  /* peer / stream closed             */
#define CZ_EPROTO      71
#define CZ_EAUTH       201  /* authentication failure           */
#define CZ_ESHUTDOWN   108  /* endpoint / transport shut down   */
#define CZ_ECANCELED   125  /* operation cancelled              */

#define CZ_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define CZ_MIN(a, b) ((a) < (b) ? (a) : (b))
#define CZ_MAX(a, b) ((a) > (b) ? (a) : (b))
#define CZ_CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define CZ_ALIGN_UP(x, a)   (((x) + ((a) - 1)) & ~((__typeof__(x))(a) - 1))
#define CZ_ALIGN_DOWN(x, a) ((x) & ~((__typeof__(x))(a) - 1))
#define CZ_CONTAINER_OF(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))

#define CZ_UNUSED      __attribute__((unused))
#define CZ_WEAK        __attribute__((weak))
#define CZ_PACKED      __attribute__((packed))
#define CZ_ALIGNED(n)  __attribute__((aligned(n)))
#define CZ_NORETURN    __attribute__((noreturn))
#define CZ_PRINTF(a, b) __attribute__((format(printf, a, b)))
#define CZ_LIKELY(x)   __builtin_expect(!!(x), 1)
#define CZ_UNLIKELY(x) __builtin_expect(!!(x), 0)

/* Intrusive doubly linked list */
typedef struct cz_list {
    struct cz_list *next, *prev;
} cz_list_t;

#define CZ_LIST_INIT(name) { &(name), &(name) }
static inline void cz_list_init(cz_list_t *l) { l->next = l->prev = l; }
static inline bool cz_list_empty(const cz_list_t *l) { return l->next == l; }
static inline void cz_list_add_tail(cz_list_t *l, cz_list_t *n) {
    n->prev = l->prev; n->next = l; l->prev->next = n; l->prev = n;
}
static inline void cz_list_add_head(cz_list_t *l, cz_list_t *n) {
    n->next = l->next; n->prev = l; l->next->prev = n; l->next = n;
}
static inline void cz_list_del(cz_list_t *n) {
    n->prev->next = n->next; n->next->prev = n->prev; n->next = n->prev = n;
}
#define cz_list_for_each(pos, head) for ((pos) = (head)->next; (pos) != (head); (pos) = (pos)->next)
#define cz_list_for_each_safe(pos, tmp, head) \
    for ((pos) = (head)->next, (tmp) = (pos)->next; (pos) != (head); (pos) = (tmp), (tmp) = (pos)->next)
