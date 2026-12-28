/* Included by zclaw.c. Only the foreground-independent request owner
 * advances the stream. No pointers into the per-request JS VM survive. */
#define CHAT_BYTES (4u << 20)
#define CHAT_CHUNK 8192
#include <cz/power_pm.h>

static struct {
    chat_turn_t *head, *tail, *pending, *cursor;
    size_t used, pos;
    unsigned turns, phase;
    char scope[512];
    char buf[CHAT_CHUNK+1];
    chat_turn_t *dirty;
    unsigned dirty_count;
    size_t dirty_bytes;
    char model[80];
    char last[256];             /* the response the server keeps of this chat, for the Responses API */
    bool recorded, flushing, paged;     /* paged: somewhere in it is the text of a page */
} chat;

bool cz_zclaw_flush(void)
{
    if (!chat.dirty) return true;
    if (chat.flushing) return false;
    chat.flushing=true;
    bool ok=cz_zclaw_save_turns(chat.dirty,chat.model);
    if (ok) {
        chat.dirty=NULL;
        chat.dirty_count=0;
        chat.dirty_bytes=0;
    }
    chat.flushing=false;
    return ok;
}

static void chat_shutdown(int reason)
{
    if (reason!=CZ_SHUTDOWN_POWERFAIL) cz_zclaw_flush();
}

static int chat_init(void) { return cz_pm_add_shutdown_hook(chat_shutdown); }
CZ_INIT(chat_init,CZ_INIT_APP);

static void chat_cancel(void)
{
    cz_free(chat.pending);
    chat.pending=NULL;
    chat.cursor=NULL;
}

static void chat_reset(void)
{
    if (!cz_zclaw_flush()) cz_printk("zclaw: discarding unsaved chat on reset\n");
    chat_cancel();
    while (chat.head) {
        chat_turn_t *t=chat.head;
        chat.head=t->next;
        cz_free(t->reply);
        cz_free(t);
    }
    memset(&chat,0,sizeof chat);
}

static bool chat_string(const oxide_arg_t *arg)
{
    return arg->kind==OX_STR && arg->len && arg->len==strlen(arg->data);
}

/* Produce comma-prefixed messages following the system message. Never split
 * a code point or an escape across the C string -> Oxide boundary. */
static const char *chat_chunk(void)
{
    static const char hex[]="0123456789abcdef";
    size_t n=0;
    while (chat.cursor && n+40<=CHAT_CHUNK) {
        chat_turn_t *t=chat.cursor;
        if (!(chat.phase&1)) {
            const char *p=chat.phase ? ",{\"role\":\"assistant\",\"content\":\""
                                     : ",{\"role\":\"user\",\"content\":\"";
            size_t len=strlen(p);
            memcpy(chat.buf+n,p,len);
            n+=len;
            chat.phase++;
        }
        const unsigned char *p=(const unsigned char *)(chat.phase==1?t->question:t->reply);
        while (p[chat.pos] && n+6<=CHAT_CHUNK) {
            unsigned c=p[chat.pos++];
            if (c<32) {
                memcpy(chat.buf+n,"\\u00",4);
                n+=4;
                chat.buf[n++]=hex[c>>4];
                chat.buf[n++]=hex[c&15];
            } else {
                if (c=='"' || c=='\\') chat.buf[n++]='\\';
                chat.buf[n++]=(char)c;
                while ((p[chat.pos]&0xc0)==0x80) chat.buf[n++]=(char)p[chat.pos++];
            }
        }
        if (p[chat.pos]) break;
        chat.buf[n++]='"';
        chat.buf[n++]='}';
        chat.pos=0;
        if (chat.phase==1 && t->reply) chat.phase=2;
        else {
            chat.cursor=t==chat.pending?NULL:(t->next?t->next:chat.pending);
            chat.phase=0;
        }
    }
    chat.buf[n]=0;
    return chat.buf;
}

static const char *chat_bridge(int argc,const oxide_arg_t *a,oxide_result_t *out)
{
    if (argc==3 && chat_string(a) && chat_string(a+1) && chat_string(a+2)) {
        if (a[0].len>=sizeof chat.scope || a[1].len>262144) return "Invalid session input";
        if (strcmp(chat.scope,a[0].data)) {
            /* Another server or model: the chat goes on, but that server has nothing of it yet. */
            if (!cz_zclaw_flush()) cz_printk("zclaw: chat not saved before the server changed\n");
            chat.last[0]=0;
            strlcpy(chat.scope,a[0].data,sizeof chat.scope);
            strlcpy(chat.model,a[2].data,sizeof chat.model);
        }
        chat_cancel();
        size_t n=sizeof(chat_turn_t)+a[1].len+1;
        if (chat.used+n>CHAT_BYTES) return "Session full";
        chat.pending=cz_malloc(n);
        if (!chat.pending) return "Session allocation failed";
        *chat.pending=(chat_turn_t){.stamp=cz_wallclock(),.speaker=cz_zclaw_state()->speaker,
            .shown=page_question(a[1].data)};
        memcpy(chat.pending->question,a[1].data,a[1].len+1);
        chat.cursor=chat.head?chat.head:chat.pending;
        chat.pos=chat.phase=0;
        return NULL;
    }
    if (!chat.pending) return "No active chat request";
    if (argc==1 && a->kind==OX_BUF && a->len>=CHAT_CHUNK) {
        out->kind=OX_BUF;
        out->text=chat_chunk();
        return NULL;
    }
    if (!argc) {
        out->text=chat_chunk();
        return NULL;
    }
    if (argc==1 && a->kind==OX_NUM) {
        // A stored response includes the old system prompt. Replay local
        // turns once with the new speaker, keeping the same chat.
        out->text=chat.tail && chat.tail->speaker!=chat.pending->speaker?"":chat.last;
        return NULL;
    }
    /* With the third argument the server may have known the chat: not all of it was sent. */
    const bool kept=argc==3 && a[2].kind==OX_STR && a[2].len<sizeof chat.last && a[2].len==strlen(a[2].data);
    if ((argc!=2 && !kept) || !chat_string(a) || a[1].kind!=OX_NUM || (chat.cursor && !kept) ||
        !(a[1].value>=0 && a[1].value<=2147483647)) return "Invalid session reply";
    chat_turn_t *t=chat.pending;
    size_t bytes=sizeof(*t)+strlen(t->question)+a[0].len+2;
    if (chat.used+bytes>CHAT_BYTES) return "Session full";
    t->reply=cz_malloc(a[0].len+1);
    if (!t->reply) return "Session allocation failed";
    memcpy(t->reply,a[0].data,a[0].len+1);
    t->tokens=(int)a[1].value;
    t->input_tokens=cz_zclaw_state()->input_tokens;
    t->output_tokens=cz_zclaw_state()->output_tokens;
    if (chat.tail) chat.tail->next=t;
    else chat.head=t;
    chat.tail=t;
    chat.pending=NULL;
    chat.cursor=NULL;
    strlcpy(chat.last,kept?a[2].data:"",sizeof chat.last);
    chat.used+=bytes;
    chat.turns++;
    chat.recorded=true;
    chat.paged|=t->shown!=0;
    if (cz_setting_get_int("zclaw.history",1)) {
        t->save=true;
        if (!chat.dirty) chat.dirty=t;
        chat.dirty_bytes+=bytes;
        if (++chat.dirty_count>=16 || chat.dirty_bytes>=262144)
            cz_zclaw_flush();
    }
    cz_printk("zclaw chat turns=%u bytes=%lu tokens=%d\n",chat.turns,chat.used,t->tokens);
    return NULL;
}
