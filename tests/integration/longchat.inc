/* Hardware only, opt-in. Run on a fresh boot with an empty conversation.
 * Generate unique weather station data on the board. Only inference leaves it.
 * Only usage.prompt_tokens measures the current context. */
typedef struct {
    size_t bytes,heap;
    unsigned ms;
    int tokens,rows;
    char reply[96];
} observation;
static observation samples[96];
static int observed;
static bool running;
static bool stop_test;
static bool japanese;

static int long_worker(void *unused)
{
    unsigned rows=japanese?240:512;
    sample=cz_malloc(131072);
    if (!sample) goto end;
    while (!stop_test && observed<96) {
        int n=observed;
        int last=n?samples[n-1].tokens:0;
        bool recall=last>=250000;
        if (!n) {
            strlcpy(sample,japanese?
                "この日誌の合言葉は「月見草」、観測所IDはP9R18。後で両方を尋ねます。今は了解とだけ答えて。":
                "この観測の合言葉は「瑠璃の帆船」、観測所IDはK7M42。後で両方を尋ねます。今は了解とだけ答えて。",65536);
        } else if (recall) {
            strlcpy(sample,"最初の発言で指定した合言葉と観測所IDを正確に答えて。説明は不要。",65536);
        } else {
            if (n>1) {
                int delta=last-samples[n-2].tokens;
                if (delta<=0 || delta>40000) break;
                unsigned target=CZ_MIN(11000,252000-last);
                rows=CZ_CLAMP((unsigned)samples[n-1].rows*target/(unsigned)delta,8u,1400u);
            }
            size_t pos=snprintf(sample,65536,japanese?"第%d回、沿岸の観測日誌です。\n":
                "観測表 %d。列は行番号、気温、湿度、風速。最終行の気温だけ答えて。\n",n);
            if (japanese && rows>640) rows=640;
            const char *weather[]={"快晴","曇天","小雨","霧","雨上がり","粉雪","晴れ","雷雨"};
            const char *place[]={"岬","防波堤","山頂","灯台","船着場","砂浜","河口","港"};
            unsigned seed=n*7919u;
            for (unsigned i=0;i<rows;i++) {
                seed=seed*1664525u+1013904223u;
                if (japanese)
                    pos+=snprintf(sample+pos,131072-pos,
                        "第%u地点「%s」では\"%s\"。気温%u度、湿度%u%%。風速は毎秒%uメートル。記録番号\\%u\n",
                        i,place[(seed>>14)%8],weather[(seed>>9)%8],seed%30,(seed>>6)%100,(seed>>18)%25,seed);
                else pos+=snprintf(sample+pos,131072-pos,"%u,%u.%u,%u,%u.%u\n",
                    i,seed%30,(seed>>6)%10,(seed>>10)%100,(seed>>19)%25,(seed>>24)%10);
            }
            if (japanese) snprintf(sample+pos,131072-pos,
                "今回の最終地点の天気だけを答えて。地点名や説明は不要です。");
            else snprintf(sample+pos,131072-pos,"表%dの最後の行の気温は？数値だけ。",n);
        }
        if (!start_request("@longchat",MESSAGE)) break;
        while (zclaw.busy) cz_sleep_ms(100);
        if (chat.turns!=(unsigned)n+1 || !chat.tail || chat.tail->tokens<=last) break;
        cz_heap_stats_t h;
        cz_heap_stats(&h);
        samples[n]=(observation){chat.used,h.used,zclaw.elapsed_ms,chat.tail->tokens,
                                 !n||recall?0:(int)rows,{0}};
        strlcpy(samples[n].reply,zclaw.reply,sizeof samples[n].reply);
        observed++;
        if (recall || chat.tail->tokens>=259900) break;
    }
    cz_free(sample);
    sample=NULL;
    cz_zclaw_flush();
end:
    running=false;
    return 0;
}

static int cmd_longchat(cz_tty_t *tty,int argc,char **argv)
{
    if (argc==2 && (!strcmp(argv[1],"start") || !strcmp(argv[1],"jp"))) {
        if (running || zclaw.busy || chat.turns || *zclaw.draft || !cz_setting_get_int("zclaw.online",1)) return 1;
        stop_test=false;
        japanese=!strcmp(argv[1],"jp");
        running=true;
        observed=0;
        cz_proc_spec_t spec={.name="longchat",.main=long_worker,.prio=CZ_PRIO_NORMAL,
                            .stack_size=65536,.flags=CZ_PROC_F_AUTOREAP};
        if (cz_proc_spawn(&spec)<=0) { running=false; return 1; }
    }
    if (argc==2 && !strcmp(argv[1],"stop")) stop_test=true;
    int count=observed;
    for (int i=0;i<count;i++) {
        observation *o=&samples[i];
        cz_tty_printf(tty,"%d rows=%d prompt=%d bytes=%lu heap=%lu ms=%u reply=%s\n",
                      i+1,o->rows,o->tokens,o->bytes,o->heap,o->ms,o->reply);
    }
    cz_tty_printf(tty,"running=%d busy=%d pending=%u status=%s\n",running,zclaw.busy,
                  chat.dirty_count,zclaw.result);
    if (!running && !chat.turns) cz_tty_printf(tty,"%s\n",zclaw.reply);
    return 0;
}
CZ_SHELL_CMD(longchat,"longchat [start|jp|stop]",cmd_longchat);
