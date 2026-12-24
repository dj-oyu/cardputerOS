#pragma once

#include <cz/tty.h>

typedef struct node_view node_view_t;
#ifdef CZ_OXIDE_SHELL
bool oxide_widget(node_view_t *v, int count, const int *args, const char *text, bool enabled);
#else
#include "quickjs.h"
JSValue node_view_publish(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv);
node_view_t *node_view_owner(JSContext *ctx);
#endif
int node_view_action(node_view_t *view);
#ifdef CZ_NODE
#define NODE_FRAME 65536
#define NODE_COMMIT 131072
#if defined(CZ_ZCLAW) && defined(CZ_IME_SKK)
JSValue node_view_commit(JSContext *ctx, node_view_t *view);
#endif
JSValue node_surface(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv);
void node_frame_done(node_view_t *view, JSRuntime *rt, size_t backing);
#endif
int node_view_vm(node_view_t *view, cz_tty_t *tty, const char *path, const char *source, size_t len);
int node_view_show(const char *path);
