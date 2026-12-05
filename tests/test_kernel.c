/* Scheduler, ticks, delays, time slicing, tickless mode and simulated interrupts. */
#include "t.h"

static void test_lowest_bit(void)
{
    for (unsigned b = 0; b < 32; b++) {
        CHECK_EQ(cr__lowest_bit(1u << b), b);
        CHECK_EQ(cr__lowest_bit(0x80000000u | (1u << b)), b);
    }
    CHECK_EQ(cr__lowest_bit(0xFFFFFFFFu), 0);
    CHECK_EQ(cr__lowest_bit(0x00F00000u), 20);
}

static void worker(void *arg)
{
    unsigned ticks = (unsigned)(uintptr_t)arg;
    cr_work_ticks(ticks);
    t_log("%s@%u", cr_task_self()->name, cr_now());
}

static void sleeper(void *arg)
{
    cr_delay((cr_tick)(uintptr_t)arg);
    t_log("%s+%u", cr_task_self()->name, cr_now());
    cr_work_ticks(2);
    t_log("%s@%u", cr_task_self()->name, cr_now());
}

/* A higher-priority task preempts at the exact tick it wakes; the preempted
 * task resumes where it was. */
static void test_preemption(void)
{
    t_kernel(0, 0, 0);
    t_spawn("L", worker, (void *)(uintptr_t)10, 5);
    t_spawn("H", sleeper, (void *)(uintptr_t)3, 2);
    cr_sim_run(30);
    CHECK_STR(t_logbuf, "H+3 H@5 L@12 ");
    CHECK_STR(t_switches(), "H@0 L@0 H@3 L@5");
}

static cr_tick wakes[8];
static void periodic(void *arg)
{
    (void)arg;
    cr_tick prev = cr_now();
    for (int i = 0; i < 4; i++) {
        cr_work(3);
        CHECK_EQ(cr_delay_until(&prev, 7), CR_OK);
        wakes[i] = cr_now();
    }
    cr_tick before = cr_now();
    CHECK_EQ(cr_delay(20), CR_OK);
    wakes[4] = cr_now() - before;
    wakes[5] = cr_now();
}

/* The tick counter starts 16 ticks before it wraps to zero. */
static void test_delay_until_wraparound(void)
{
    t_kernel(0, 0, 0xFFFFFFF0u);
    t_spawn("P", periodic, NULL, 3);
    cr_sim_run(80);
    CHECK_EQ(wakes[0], 0xFFFFFFF7u);
    CHECK_EQ(wakes[1], 0xFFFFFFFEu);
    CHECK_EQ(wakes[2], 0x5u);
    CHECK_EQ(wakes[3], 0xCu);
    CHECK_EQ(wakes[4], 20);
    CHECK_EQ(wakes[5], 0x20u);
}

static void late(void *arg)
{
    (void)arg;
    cr_tick prev = cr_now();
    cr_work_ticks(5);
    CHECK_EQ(cr_delay_until(&prev, 3), CR_TIMEOUT); /* already passed: no sleep */
    CHECK_EQ(cr_now(), 5);
    CHECK_EQ(prev, 3);
}

static void test_delay_until_overrun(void)
{
    t_kernel(0, 0, 0);
    t_spawn("late", late, NULL, 3);
    cr_sim_run(10);
}

static void spinner(void *arg)
{
    (void)arg;
    cr_work_ticks(9);
}

/* Equal priorities share the CPU in slices of 3 ticks. */
static void test_round_robin(void)
{
    t_kernel(3, 0, 0);
    t_spawn("A", spinner, NULL, 5);
    t_spawn("B", spinner, NULL, 5);
    t_spawn("C", spinner, NULL, 5);
    cr_sim_run(40);
    CHECK_STR(t_switches(), "A@0 B@3 C@6 A@9 B@12 C@15 A@18 B@21 C@24");
}

static void blip(void *arg)
{
    (void)arg;
    cr_delay(2);
    cr_work_ticks(1);
}

/* A task preempted in the middle of its slice gets a full slice when it
 * resumes (slices restart on every switch-in). */
static void test_slice_reset_after_preemption(void)
{
    t_kernel(4, 0, 0);
    t_spawn("A", spinner, NULL, 5);
    t_spawn("B", spinner, NULL, 5);
    t_spawn("H", blip, NULL, 1);
    cr_sim_run(30);
    CHECK_STR(t_switches(), "H@0 A@0 H@2 A@3 B@7 A@11 B@14");
}

static void yielder(void *arg)
{
    for (int i = 0; i < 3; i++) {
        t_log("%s%d", (const char *)arg, i);
        cr_yield();
    }
}

static void test_yield(void)
{
    t_kernel(0, 0, 0);
    t_spawn("x", yielder, "x", 4);
    t_spawn("y", yielder, "y", 4);
    cr_sim_run(5);
    CHECK_STR(t_logbuf, "x0 y0 x1 y1 x2 y2 ");
}

/* Tickless idle wakes tasks at the same simulated times as periodic ticks,
 * with far fewer tick interrupts. */
static const char *tickless_cfg = "ticks 600\nsubticks 10\nsem s 0 4\n"
                                  "task a prio 2 period 37 : work 3, give s\n"
                                  "task b prio 3 period 101 offset 5 : work 7, delay 13, work 1\n"
                                  "task c prio 4 jobs 8 : take s 90, work 2\n"
                                  "irq at 3 every 53 : give s\n";

static uint64_t schedule_hash(void)
{
    uint64_t h = 1469598103934665603ull;
    const cr_trace_event *ev = cr_trace_events();
    for (size_t i = 0; i < cr_trace_count(); i++) {
        if (ev[i].type == CR_TR_IRQ)
            continue;
        h = (h ^ (ev[i].time * 131 + ev[i].type * 7 + ev[i].task)) * 1099511628211ull;
    }
    return h;
}

static void test_tickless_equivalence(void)
{
    static sc_scenario sc;
    static sc_result r1, r2;
    static cr_trace_event ev[1 << 14];
    char err[200];
    CHECK_EQ(sc_parse(tickless_cfg, &sc, err, sizeof err), 0);
    sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &r1);
    uint64_t h1 = schedule_hash();
    sc.tickless = 1;
    sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &r2);
    uint64_t h2 = schedule_hash();
    CHECK(h1 == h2);
    for (unsigned i = 0; i < sc.ntasks; i++) {
        CHECK_EQ(r1.stats[i].completed, r2.stats[i].completed);
        CHECK_EQ(r1.stats[i].max_response, r2.stats[i].max_response);
    }
    CHECK_EQ(r1.kstats.ticks, r2.kstats.ticks);
    CHECK_EQ(r1.kstats.tick_irqs, 600);
    CHECK(r2.kstats.tick_irqs * 3 < r1.kstats.tick_irqs);
}

static cr_sem isr_sem;
static uint64_t woke_at;
static void waiter(void *arg)
{
    (void)arg;
    CHECK_EQ(cr_sem_take(&isr_sem, CR_FOREVER), CR_OK);
    woke_at = cr_sim_now();
}
static void give_isr(void *arg)
{
    (void)arg;
    CHECK(cr_port_in_isr());
    CHECK_EQ(cr_sem_give(&isr_sem), CR_OK);
}

/* An interrupt at subtick 47 wakes the waiting task right there: the
 * running low-priority task is preempted mid-tick. */
static void test_isr_preempts_mid_tick(void)
{
    t_kernel(0, 0, 0);
    cr_sem_init(&isr_sem, "isr", 0, 1);
    t_spawn("low", spinner, NULL, 6);
    t_spawn("waiter", waiter, NULL, 2);
    cr_sim_irq_at(47, give_isr, NULL);
    cr_sim_run(20);
    CHECK_EQ(woke_at, 47);
}

static uint64_t isr_ran_at;
static void note_isr(void *arg)
{
    (void)arg;
    isr_ran_at = cr_sim_now();
}
static cr_tick tick_in_critical, tick_after;
static void critical_worker(void *arg)
{
    (void)arg;
    cr_enter_critical();
    cr_work(25); /* interrupts are masked: ticks 1 and 2 are held back */
    tick_in_critical = cr_now();
    cr_exit_critical();
    tick_after = cr_now();
}

static void test_critical_defers_interrupts(void)
{
    t_kernel(0, 0, 0);
    t_spawn("crit", critical_worker, NULL, 3);
    cr_sim_irq_at(5, note_isr, NULL);
    cr_sim_run(10);
    CHECK_EQ(tick_in_critical, 0);
    CHECK_EQ(tick_after, 2);
    CHECK_EQ(isr_ran_at, 25);
}

static void blocker_in_critical(void *arg)
{
    (void)arg;
    cr_enter_critical();
    CHECK_EQ(cr_delay(3), CR_EPERM);
    CHECK_EQ(cr_sem_take(&isr_sem, 5), CR_EPERM);
    CHECK_EQ(cr_sem_take(&isr_sem, CR_NO_WAIT), CR_WOULDBLOCK);
    cr_exit_critical();
}

static void test_no_blocking_in_critical(void)
{
    t_kernel(0, 0, 0);
    cr_sem_init(&isr_sem, "s", 0, 1);
    t_spawn("b", blocker_in_critical, NULL, 3);
    cr_sim_run(5);
}

static void test_create_errors(void)
{
    t_kernel(0, 0, 0);
    static cr_task t;
    static unsigned char small[256];
    size_t size;
    void *stack = sc_stack(0, &size);
    CHECK_EQ(cr_task_create(&t, "x", spinner, NULL, 32, stack, size), CR_EINVAL);
    CHECK_EQ(cr_task_create(&t, "x", spinner, NULL, 3, small, sizeof small), CR_EINVAL);
    CHECK_EQ(cr_task_create(&t, "x", NULL, NULL, 3, stack, size), CR_EINVAL);
}

const t_case kernel_cases[] = {
    {"kernel/lowest-bit", test_lowest_bit},
    {"kernel/preemption", test_preemption},
    {"kernel/delay-until-wraparound", test_delay_until_wraparound},
    {"kernel/delay-until-overrun", test_delay_until_overrun},
    {"kernel/round-robin", test_round_robin},
    {"kernel/slice-reset-after-preemption", test_slice_reset_after_preemption},
    {"kernel/yield", test_yield},
    {"kernel/tickless-equivalence", test_tickless_equivalence},
    {"kernel/isr-preempts-mid-tick", test_isr_preempts_mid_tick},
    {"kernel/critical-defers-interrupts", test_critical_defers_interrupts},
    {"kernel/no-blocking-in-critical", test_no_blocking_in_critical},
    {"kernel/create-errors", test_create_errors},
    {NULL, NULL},
};
