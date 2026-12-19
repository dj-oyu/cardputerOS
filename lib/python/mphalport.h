/* MicroPython HAL for CardputerOS (implemented in mphal.c).
 * stdin/stdout are the terminal (tty) of the shell session that started
 * Python; shared/runtime/pyexec.c provides the no-op stdio mode switches. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "shared/runtime/interrupt_char.h"

void mp_hal_get_random(size_t n, void *buf);
