#pragma once
#include <cz/tty.h>
typedef struct node_view node_view_t;
#ifdef CZ_ZCLAW
void node_chat_picture(const void *png,size_t len);
bool node_view_is_chat(const node_view_t *v);
int cz_zclaw_probe(const char *path,const char *keys,char *out,size_t cap);
#endif
#define NODE_FRAME 65536
#define NODE_IME 65537
#define NODE_COMMIT 131072
/* Synchronous Oxide calls borrow text and buffers until return. */
typedef struct {
    const void *data;
    size_t len;
    double value;
    int kind;
} oxide_arg_t;
enum { OX_NONE, OX_NUM, OX_BOOL, OX_STR, OX_BUF };
typedef struct {
    const char *text;
    double value;
    int kind;
    char *owned;
} oxide_result_t;
int node_view_action(node_view_t *);
const char *oxide_widget(node_view_t *,int,const oxide_arg_t *);
const char *oxide_surface(node_view_t *,int,const oxide_arg_t *);
void node_frame_done(node_view_t *,size_t,const size_t *);
int node_view_vm(node_view_t *, cz_tty_t *, const char *, const char *, size_t);
int node_view_show(const char *);
const char *node_view_commit(node_view_t *);
const char *node_view_ime(node_view_t *);

#ifdef CZ_ZCLAW
bool node_cat_frame(node_view_t *,int,float,float,int,float);
bool node_river_frame(node_view_t *);
void node_river_pause(void);
void node_river_resume(void);
#endif
