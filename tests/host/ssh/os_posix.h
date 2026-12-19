/* Host test helpers around os_posix.c */
#pragma once
#include "ssh_int.h"

extern int ssh_host_log_level;
void host_lock(void);
void host_unlock(void);
ssh_io_t *host_sock_io(int fd);
int  host_listen(u16 port);
