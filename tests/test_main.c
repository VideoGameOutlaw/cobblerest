/* Test runner: cobblerest-tests [source-root] [name-filter] */
#include "t.h"

#include <stdarg.h>
#include <stdlib.h>

int t_failures, t_checks;
const char *t_root = ".";
char t_logbuf[8192];
static cr_task tcbs[SC_MAX_TASKS];
static unsigned ntcb;
static cr_trace_event trace[1 << 20];

extern const t_case kernel_cases[], object_cases[], mutex_cases[], stress_cases[], rta_cases[], verify_cases[];

void t_kernel(unsigned slice, int tickless, cr_tick start_tick)
{
    cr_config cfg;
    cr_config_default(&cfg);
    cfg.time_slice = slice;
    cfg.tickless = tickless;
    cfg.start_tick = start_tick;
    cfg.checks = 1;
    cr_kernel_init(&cfg);
    cr_trace_start(trace, sizeof trace / sizeof trace[0]);
    ntcb = 0;
    t_logbuf[0] = '\0';
}

cr_task *t_spawn(const char *name, cr_task_fn fn, void *arg, unsigned prio)
{
    size_t size;
    void *stack = sc_stack(ntcb, &size);
    cr_task *t = &tcbs[ntcb++];
    if (cr_task_create(t, name, fn, arg, prio, stack, size) != CR_OK) {
        printf("FAIL: cannot create task %s\n", name);
        exit(1);
    }
    return t;
}

void t_log(const char *fmt, ...)
{
    size_t len = strlen(t_logbuf);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t_logbuf + len, sizeof t_logbuf - len, fmt, ap);
    va_end(ap);
    len = strlen(t_logbuf);
    if (len + 1 < sizeof t_logbuf) {
        t_logbuf[len] = ' ';
        t_logbuf[len + 1] = '\0';
    }
}

const char *t_switches(void)
{
    static char buf[8192];
    size_t len = 0;
    buf[0] = '\0';
    const cr_trace_event *ev = cr_trace_events();
    for (size_t i = 0; i < cr_trace_count(); i++) {
        if (ev[i].type != CR_TR_SWITCH)
            continue;
        cr_task *t = cr_task_by_id(ev[i].task);
        if (!t || t == cr_idle_task() || t == cr_timer_task())
            continue;
        len += (size_t)snprintf(buf + len, sizeof buf - len, "%s%s@%llu", len ? " " : "", t->name,
                                (unsigned long long)(ev[i].time / cr_kernel_config()->subticks_per_tick));
        if (len >= sizeof buf)
            break;
    }
    return buf;
}

static void check_failed(const char *msg)
{
    printf("FAIL invariant: %s\n", msg);
    exit(1);
}

int main(int argc, char **argv)
{
    if (argc > 1)
        t_root = argv[1];
    const char *filter = argc > 2 ? argv[2] : NULL;
    cr_set_check_failure_hook(check_failed);
    const t_case *groups[] = {kernel_cases, object_cases, mutex_cases, stress_cases, rta_cases, verify_cases};
    int ran = 0;
    for (size_t g = 0; g < sizeof groups / sizeof groups[0]; g++)
        for (const t_case *c = groups[g]; c->name; c++) {
            if (filter && !strstr(c->name, filter))
                continue;
            int before = t_failures;
            c->fn();
            ran++;
            printf("%s %s\n", t_failures == before ? "ok  " : "FAIL", c->name);
            fflush(stdout);
        }
    printf("%d tests, %d checks, %d failures (context switch: %s)\n", ran, t_checks, t_failures,
           cr_sim_switch_method());
    return t_failures ? 1 : 0;
}
