#pragma once
#include <cz/shapo.h>
#include <cz/zclaw.h>
void mini_fire_prepare(void *atlas,unsigned bytes);
void mini_skin_draw(cz_shapo_rig_t **rig,enum cz_zclaw_skin skin,u64 t,
                    bool think,bool type,bool nod,bool worry,bool sleep);
