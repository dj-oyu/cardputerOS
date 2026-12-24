#pragma once

#include <cz/tty.h>

typedef struct node_view node_view_t;
bool oxide_widget(node_view_t *v, int count, const int *args, const char *text, bool enabled);
int node_view_action(node_view_t *view);
int node_view_vm(node_view_t *view, cz_tty_t *tty, const char *path, const char *source, size_t len);
int node_view_show(const char *path);
