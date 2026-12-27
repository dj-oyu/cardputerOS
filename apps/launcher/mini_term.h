#pragma once
#include <cz/zclaw.h>

void mini_term_init(void);
void mini_term_sync(const cz_zclaw_activity_t *a,bool show,bool motion);
int mini_term_timeout(u64 now,int limit);
bool mini_term_animate(void);
void mini_term_frame(void);
void mini_term_draw(u64 now);
