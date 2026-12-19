/* POSIX-ish basic types (LP64). */
#ifndef _CZ_LIBC_SYS_TYPES_H
#define _CZ_LIBC_SYS_TYPES_H
#include <stddef.h>
#include <stdint.h>

typedef long ssize_t;            /* same as include/cz/types.h */
typedef long off_t;
typedef long long off64_t;
typedef unsigned int mode_t;
typedef int pid_t;
typedef unsigned int uid_t;
typedef unsigned int gid_t;
typedef unsigned int id_t;
typedef unsigned long ino_t;
typedef unsigned long dev_t;
typedef unsigned int nlink_t;
typedef long blksize_t;
typedef long blkcnt_t;
typedef long suseconds_t;
typedef unsigned int useconds_t;
typedef int key_t;
typedef char *caddr_t;
#ifndef _CZ_TIME_T_DEFINED
#define _CZ_TIME_T_DEFINED
typedef long time_t;
typedef long clock_t;
typedef int clockid_t;
#endif
/* BSD-style shorthands used by older network code */
typedef unsigned char  u_char;
typedef unsigned short u_short;
typedef unsigned int   u_int;
typedef unsigned long  u_long;
typedef uint8_t  u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;
#endif
