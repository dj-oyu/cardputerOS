#pragma once
#include <cz/tty.h>

bool cz_vc_pingpong_cpu_check(void);
int cz_vc_pingpong(cz_tty_t *tty, unsigned workers, unsigned count);
