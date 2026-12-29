/* Build with mkelfapp.py against a --oxide-el0 build. No device permissions. */
#include <cz/elfapp.h>
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/oxide.h>
#include <cz/services.h>

static void measure(void *arg)
{
    (void)arg;
    static const char init[] = "globalThis.n=0; n;";
    static const char step[] = "n+=1;";
    enum { N = 100 };
    cz_heap_stats_t before, first, after, reset;
    int out = -1;
    cz_heap_stats(&before);
    u64 t = cz_time_us();
    int rc = cz_oxide_eval(init, sizeof init - 1, &out);
    u64 cold = cz_time_us() - t;
    cz_heap_stats(&first);
    if (!rc && out != 0) rc = -CZ_EIO;
    u64 warm = 0;
    for (int i = 1; !rc && i <= N; ++i) {
        t = cz_time_us();
        rc = cz_oxide_eval(step, sizeof step - 1, &out);
        warm += cz_time_us() - t;
        if (!rc && out != i) rc = -CZ_EIO;
        if (!(i % 8)) cz_yield();
    }
    cz_heap_stats(&after);
    if (cz_oxide_eval_reset() && !rc) rc = -CZ_EBUSY;
    cz_heap_stats(&reset);
    cz_setting_set_int("cold_us", (int)cold);
    cz_setting_set_int("warm_us", (int)(warm / N));
    cz_setting_set_int("first", (int)first.used - (int)before.used);
    cz_setting_set_int("last", (int)after.used - (int)before.used);
    cz_setting_set_int("reset", (int)reset.used - (int)before.used);
    cz_setting_set_int("rc", rc);
}

CZ_ELF_APP("oxelcheck", .title = "Oxide EL0", .main = measure);
