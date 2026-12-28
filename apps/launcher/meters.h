#pragma once
#include <cz/types.h>

void meters_init(void);
int meters_timeout(u64 now, int limit);
bool meters_update(bool redraw);
