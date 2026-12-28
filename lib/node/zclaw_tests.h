/* Keep test code out of the agent VM, including its ZClaw bridge privileges. */
typedef struct {
    char dir[48];
    char *out;
    size_t used;
} test_job_t;

static int test_output(cz_tty_t *tty,const void *buf,size_t n)
{
    test_job_t *job=tty->priv;
    /* Keep the tail, where the runner prints the aggregate. Use the
       existing result buffer so noisy tests don't shift it on every write. */
    size_t len=CZ_MIN(n,2048u);
    if (job->used+len>=RESULT_CAP) {
        memmove(job->out,job->out+job->used-2048,2048);
        job->used=2048;
    }
    if (len) memcpy(job->out+job->used,(const char *)buf+(n-len),len);
    job->used+=len;
    job->out[job->used]=0;
    return (int)n;
}

static int run_node_tests(void *arg)
{
    test_job_t *job=arg;
    cz_tty_t tty={.priv=job,.write=test_output,.read=empty,.get_size=dims};
    char *args[]={"node","--test",job->dir,NULL};
    int rc=cz_zclaw_run(&tty,3,args);
    cz_tty_release(&tty);
    return rc;
}

static int observe_tests(char *msg)
{
    test_job_t job={.out=msg};
    snprintf(job.dir,sizeof job.dir,"/wt/%s",project);
    cz_proc_spec_t spec={.name="node-test",.main=run_node_tests,.arg=&job,
                         .stack_size=2u<<20,.prio=CZ_PRIO_NORMAL};
    int pid=cz_proc_spawn(&spec), status=1;
    if (pid<0) return -1;
    u64 until=cz_time_ms()+30000;
    while (cz_proc_wait(pid,&status,100)==-CZ_ETIMEDOUT) {
        if (cz_proc_stopping() || cancelled || cz_time_ms()>=until) {
            cz_proc_kill(pid,CZ_SIGTERM);
            cz_proc_wait(pid,NULL,-1);
            strcpy(msg,"node --test timed out or cancelled");
            return -1;
        }
    }
    if (job.used>2048) {
        const char *start=msg+job.used-2048;
        while (((unsigned char)*start & 0xc0)==0x80) start++;
        memmove(msg,start,job.used-(size_t)(start-msg)+1);
    }
    if (!strstr(msg,"# tests ")) {
        strlcat(msg,"\nIncomplete node --test output",RESULT_CAP);
        return -1;
    }
    return status ? -1 : 0;
}
