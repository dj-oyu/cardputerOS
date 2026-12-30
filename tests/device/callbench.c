/* What a system call and a yield cost an ELF app at EL0 (the log has the answer).
 *   python3 tools/mkelfapp.py -o callbench.elf tests/device/callbench.c   -> /sd/apps, `app callbench` */
#include <cz/elfapp.h>
#include <cz/kernel.h>

static void callbench_main(void *arg)
{
    (void)arg;
    for (int r = 0; r < 5; r++) {
        u64 a = cz_time_us();
        for (int i = 0; i < 20000; i++)
            cz_time_us();
        u64 b = cz_time_us();
        for (int i = 0; i < 20000; i++)
            cz_yield();
        u64 c = cz_time_us();
        CZ_LOGI("callbench", "call %u ns, yield %u ns", (unsigned)((b - a) / 20), (unsigned)((c - b) / 20));
        cz_sleep_ms(50);
    }
}
CZ_ELF_APP("callbench", .title = "Call bench", .main = callbench_main);
