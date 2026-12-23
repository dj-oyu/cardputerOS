#pragma once
#include <cz/types.h>
#include <cz/vfs.h>

#define CZ_SORA_APP "/sd/zclaw/Sora.js"
#define CZ_SORA_CHAT "/sd/zclaw/chat.mjs"

typedef struct {
    char draft[385], reply[1201], path[CZ_PATH_MAX];
    char provider[32], model[48], result[32];
    char expression[16];
    u64 expression_end;
    u64 elapsed_ms;
    bool busy, unread;
} cz_sora_state_t;

/* Borrowed on the UI core until the next yield. */
const cz_sora_state_t *cz_sora_state(void);
bool cz_sora_enabled(void);
int cz_sora_timeout(void);
void cz_sora_clear(void);
void cz_sora_open_file(void);
void cz_sora_review(void);
bool cz_sora_from_editor(const char *path);
