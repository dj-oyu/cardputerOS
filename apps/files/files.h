/* Files app internals (owner: apps). */
#pragma once
#include <cz/types.h>

/* Text / hex viewer. Returns false if the app must quit. */
bool fv_view(const char *path, bool force_hex);
