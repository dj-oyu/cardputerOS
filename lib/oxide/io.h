#pragma once
#include <cz/tty.h>
#include <cz/kernel.h>
#include <cz/mem.h>

/* Only the VM owns JS values. The worker posts an opaque completion ID. */
#include "../node/io.h"

node_io_t *oxide_io(void);
void oxide_fs_shutdown(node_io_t *io);
