#pragma once
#include <cz/types.h>

void companion_init(void);
int companion_timeout(u64 now, int limit);
void companion_draw(void);
bool companion_animate(void);
bool companion_changed(void);
bool companion_scroll(int dir);
