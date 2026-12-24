/* An inference server of ZClaw: one file in /sd/zclaw/servers, and /sd/zclaw/inference.json points to the one in use.
 * Portable (tests/host/apps). */
#pragma once
#include <cz/types.h>

typedef struct {
    char name[40], url[200], model[96], key[200];
    bool images;                /* the model takes pictures */
    char effort[12];            /* of thinking; "": the server decides */
    bool plain;                 /* the user allowed the key over http: "privateTest" in the file */
    bool stateless;             /* the server is not to keep conversations: all of it is sent every time */
    char server[48];            /* the file only points to this server: {"server":"openai"} */
    char other[400];            /* members this page does not know, as written: ,"a":1,"b":[2] */
} infer_cfg_t;

/* 0, or -1: no flat JSON object, or a member that does not fit. */
int  infer_parse(const char *json, infer_cfg_t *c);
int  infer_format(const infer_cfg_t *c, char *out, size_t n);
/* What was typed ("host:8080") as the full address of the endpoint.  0, or -1: not an address.
 * One that does not say which API gets the best one of a known service, or `api`. */
int  infer_url(const char *typed, int api, char *out, size_t n);
/* The API is the end of the address. */
enum { INFER_CHAT = 0, INFER_RESPONSES, INFER_MESSAGES, INFER_INTERACTIONS, INFER_APIS };
int  infer_api(const char *url);
void infer_set_api(infer_cfg_t *c, int api);
/* Services with an entry in the "add" menu. */
typedef struct {
    const char *id, *name, *host, *path;
    const char *keeps;          /* how long it keeps a conversation; NULL: it does not */
    int  api;
    bool images, only;          /* most models take pictures; it speaks no other API at this address */
} infer_service_t;
extern const infer_service_t infer_services[];
enum { INFER_SERVICES = 4 };
const infer_service_t *infer_service(const char *url);     /* NULL: some other server */
/* A file name for a server called `name`, without ".json". */
void infer_id(const char *name, char *out, size_t n);
bool infer_id_ok(const char *id);
/* "host:8080" of an address. */
void infer_host(const char *url, char *out, size_t n);
bool infer_same_server(const char *a, const char *b);
static inline bool infer_is_http(const char *url) { return url[0] && url[4] == ':'; }
