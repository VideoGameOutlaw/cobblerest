/* Independent verification: the scheduler against a reference model written
 * without any kernel code, response-time analysis against further hand-worked
 * task sets and against observed worst cases with blocking, and edge cases of
 * the mutex and timeout rules. */
#include "t.h"

/* ---- scheduler against an independent reference model ---- */

#define RM_MAX 6
#define RM_JOBS 64
#define RM_SPT 4

static struct {
    unsigned n;
    uint32_t C[RM_MAX], T[RM_MAX], off[RM_MAX], prio[RM_MAX];
    uint32_t done[RM_MAX][RM_JOBS];
    unsigned ndone[RM_MAX];
} RM;

static void rm_task(void *arg)
{
    unsigned i = (unsigned)(uintptr_t)arg;
    cr_tick prev = 0;
    if (RM.off[i])
        cr_delay_until(&prev, RM.off[i]);
    for (;;) {
        cr_work_ticks(RM.C[i]);
        if (RM.ndone[i] < RM_JOBS)
            RM.done[i][RM.ndone[i]++] = (uint32_t)(cr_sim_now() / RM_SPT);
        cr_delay_until(&prev, RM.T[i]);
    }
}

static void rm_start(int tickless)
{
    cr_config cfg;
    cr_config_default(&cfg);
    cfg.subticks_per_tick = RM_SPT;
    cfg.tickless = tickless;
    cfg.checks = 1;
    cr_kernel_init(&cfg);
    memset(RM.done, 0, sizeof RM.done);
    memset(RM.ndone, 0, sizeof RM.ndone);
    static cr_task tcb[RM_MAX];
    for (unsigned i = 0; i < RM.n; i++) {
        size_t size;
        void *stack = sc_stack(i, &size);
        cr_task_create(&tcb[i], "rm", rm_task, (void *)(uintptr_t)i, RM.prio[i], stack, size);
    }
}

/* Preemptive fixed-priority scheduling of periodic jobs, one tick at a time:
 * a job released at tick t can run in [t, t+1); jobs of one task queue up. */
static void rm_reference(uint32_t horizon, uint32_t done[RM_MAX][RM_JOBS], unsigned *ndone)
{
    uint32_t rem[RM_MAX] = {0}, backlog[RM_MAX] = {0};
    for (unsigned i = 0; i < RM.n; i++)
        ndone[i] = 0;
    for (uint32_t t = 0; t < horizon; t++) {
        int run = -1;
        for (unsigned i = 0; i < RM.n; i++) {
            if (t >= RM.off[i] && (t - RM.off[i]) % RM.T[i] == 0)
                backlog[i]++;
            if (rem[i] == 0 && backlog[i] > 0) {
                backlog[i]--;
                rem[i] = RM.C[i];
            }
            if (rem[i] > 0 && (run < 0 || RM.prio[i] < RM.prio[run]))
                run = (int)i;
        }
        if (run >= 0 && --rem[run] == 0 && ndone[run] < RM_JOBS)
            done[run][ndone[run]++] = t + 1;
    }
}

static void rm_random(cr_rng *rng)
{
    static const uint32_t periods[] = {5, 8, 10, 12, 20};
    RM.n = 2 + cr_rng_below(rng, RM_MAX - 1);
    for (unsigned i = 0; i < RM.n; i++) {
        RM.T[i] = periods[cr_rng_below(rng, 5)];
        RM.C[i] = 1 + cr_rng_below(rng, 4);
        RM.off[i] = cr_rng_below(rng, RM.T[i]);
        RM.prio[i] = 1 + i;
    }
    for (unsigned i = RM.n - 1; i > 0; i--) { /* random priority order */
        unsigned j = cr_rng_below(rng, i + 1);
        uint32_t tmp = RM.prio[i];
        RM.prio[i] = RM.prio[j];
        RM.prio[j] = tmp;
    }
}

/* Every job of 300 random task sets (random offsets and priorities, many of
 * them overloaded) completes at exactly the tick the reference model gives,
 * with and without tickless idle. */
static void test_reference_model(void)
{
    cr_rng rng = {2026};
    unsigned jobs = 0, overloaded = 0;
    for (unsigned k = 0; k < 300; k++) {
        rm_random(&rng);
        static uint32_t want[RM_MAX][RM_JOBS];
        unsigned nwant[RM_MAX];
        rm_reference(240, want, nwant);
        rm_start((int)(k & 1));
        cr_sim_run(240);
        uint64_t demand = 0;
        for (unsigned i = 0; i < RM.n; i++) {
            demand += (uint64_t)RM.C[i] * 1000u / RM.T[i];
            CHECK_EQ(RM.ndone[i], nwant[i]);
            int same = RM.ndone[i] == nwant[i] && memcmp(RM.done[i], want[i], nwant[i] * sizeof(uint32_t)) == 0;
            if (!same)
                printf("  set %u task %u (C %u T %u offset %u prio %u) differs from the reference\n", k, i,
                       RM.C[i], RM.T[i], RM.off[i], RM.prio[i]);
            CHECK(same);
            jobs += nwant[i];
        }
        overloaded += demand > 1000;
    }
    printf("  %u job completions compared, %u of 300 sets overloaded\n", jobs, overloaded);
    CHECK(jobs > 20000);
    CHECK(overloaded > 30 && overloaded < 270);
}

/* Stopping the simulation and continuing it gives the same run. */
static void test_run_in_pieces(void)
{
    cr_rng rng = {99};
    static cr_trace_event ev[1 << 14];
    for (unsigned k = 0; k < 20; k++) {
        rm_random(&rng);
        static uint32_t whole[RM_MAX][RM_JOBS];
        rm_start(0);
        cr_trace_start(ev, sizeof ev / sizeof ev[0]);
        cr_sim_run(200);
        uint64_t hash = cr_trace_hash();
        memcpy(whole, RM.done, sizeof whole);
        rm_start(0);
        cr_trace_start(ev, sizeof ev / sizeof ev[0]);
        cr_sim_run(37);
        CHECK_EQ(cr_sim_now(), 37 * RM_SPT);
        cr_sim_run(37); /* no time left: nothing happens */
        cr_sim_run(121);
        cr_sim_run(200);
        CHECK(cr_trace_hash() == hash);
        CHECK(cr_trace_dropped() == 0);
        CHECK(memcmp(whole, RM.done, sizeof whole) == 0);
    }
}

/* ---- response-time analysis: more hand-worked sets ---- */

static void check_set(const rta_task *t, unsigned n, const uint64_t *want)
{
    uint64_t R[SC_MAX_TASKS], first[SC_MAX_TASKS], worst[SC_MAX_TASKS];
    uint32_t misses[SC_MAX_TASKS], horizon = 1;
    rta_analyse(t, n, R);
    for (unsigned i = 0; i < n; i++) {
        uint32_t a = horizon, b = t[i].T;
        while (b) { /* hyperperiod */
            uint32_t r = a % b;
            a = b;
            b = r;
        }
        horizon = horizon / a * t[i].T;
    }
    rs_simulate(t, n, horizon + 1, first, worst, misses);
    for (unsigned i = 0; i < n; i++) {
        CHECK_EQ(R[i], want[i]);
        if (want[i]) { /* the critical instant is the synchronous release */
            CHECK_EQ(first[i], want[i]);
            CHECK_EQ(worst[i], want[i]);
            CHECK_EQ(misses[i], 0);
        }
    }
    if (want[n - 1] == 0)
        CHECK(misses[n - 1] > 0);
}

static void test_textbook_sets(void)
{
    /* Burns & Wellings: (T, C) = (20, 5), (40, 10), (80, 40). Utilisation is
     * exactly 1, far above the Liu & Layland bound, and the set is harmonic:
     * R = 5, 15, and 40 + 2*10 + 4*5 = 80. */
    const rta_task bw[3] = {{5, 20, 20, 0, 1}, {10, 40, 40, 0, 2}, {40, 80, 80, 0, 3}};
    const uint64_t bw_r[3] = {5, 15, 80};
    check_set(bw, 3, bw_r);
    CHECK_EQ(rs_util_permille(bw, 3), 1000);
    CHECK(1.0 > rta_ll_bound(3));

    /* Lehoczky, Sha & Ding: (C, T) = (20, 100), (40, 150), (100, 350).
     * R3: 100 -> 160 -> 220 -> 240 -> 240 (3*20 + 2*40 of interference). */
    const rta_task lsd[3] = {{20, 100, 100, 0, 1}, {40, 150, 150, 0, 2}, {100, 350, 350, 0, 3}};
    const uint64_t lsd_r[3] = {20, 60, 240};
    check_set(lsd, 3, lsd_r);

    /* (C, T) = (1, 4), (2, 6), (3, 12): R3 goes 3 -> 6 -> 7 -> 9 -> 10 -> 10. */
    const rta_task s3[3] = {{1, 4, 4, 0, 1}, {2, 6, 6, 0, 2}, {3, 12, 12, 0, 3}};
    const uint64_t s3_r[3] = {1, 3, 10};
    check_set(s3, 3, s3_r);

    /* Two tasks above the Liu & Layland bound of 0.828: (1, 2) and (2, 5)
     * have U = 0.9 and R2 = 2 -> 3 -> 4 -> 4. With C2 = 3 the iteration
     * passes the deadline (3 -> 5 -> 6) and the simulation misses. */
    rta_task two[2] = {{1, 2, 2, 0, 1}, {2, 5, 5, 0, 2}};
    const uint64_t two_r[2] = {1, 4}, two_fail[2] = {1, 0};
    check_set(two, 2, two_r);
    CHECK(0.9 > rta_ll_bound(2));
    two[1].C = 3;
    check_set(two, 2, two_fail);

    /* Liu & Layland's theorem itself: any set at or below the bound passes
     * the exact test. (C, T) = (2, 5), (4, 10): U = 0.8 < 0.828. */
    const rta_task ll[2] = {{2, 5, 5, 0, 1}, {4, 10, 10, 0, 2}};
    const uint64_t ll_r[2] = {2, 8};
    check_set(ll, 2, ll_r);
}

/* ---- blocking bounds against observed worst cases ---- */

/* The low task locks at tick 1, the instant the high task is released, so
 * the high task is blocked for the whole critical section: the observed
 * response equals the bound C + B under both protocols. */
static void test_blocking_bound_is_reached(void)
{
    static sc_scenario sc;
    static sc_result res;
    static sc_rta rta[SC_MAX_TASKS];
    static cr_trace_event ev[1 << 12];
    char err[200];
    const char *cfg = "ticks 100\nsubticks 10\nmutex m inherit\n"
                      "task hi prio 1 period 50 offset 1 : lock m, work 2, unlock m\n"
                      "task lo prio 3 period 100 : work 1, lock m, work 5, unlock m\n";
    CHECK_EQ(sc_parse(cfg, &sc, err, sizeof err), 0);
    for (unsigned protocol = CR_MUTEX_INHERIT; protocol <= CR_MUTEX_CEILING; protocol++) {
        sc.objs[0].protocol = protocol;
        sc_analyse(&sc, rta);
        CHECK_EQ(rta[0].task.B, 5);
        CHECK_EQ(rta[0].R, 7);
        sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &res);
        CHECK_EQ(res.stats[0].max_response, 7 * 10);
        CHECK_EQ(res.stats[0].misses, 0);
    }
}

static void add_op(sc_task *t, unsigned kind, unsigned obj, uint32_t n)
{
    sc_op *op = &t->ops[t->nops++];
    memset(op, 0, sizeof *op);
    op->kind = (uint8_t)kind;
    op->obj = (uint8_t)obj;
    op->n = op->n2 = n;
    op->timeout = CR_FOREVER;
}

/* Random periodic tasks with random offsets that share up to three mutexes
 * (nested in a fixed order): all with inheritance, all with ceilings, or a
 * mix that includes unprotected ones. Whenever the analysis gives a bound
 * for a task and for every task above it, no job may exceed it. */
static void test_random_blocking_bounds(void)
{
    static const uint32_t periods[] = {20, 40, 50, 100, 200};
    static sc_scenario sc;
    static sc_result res;
    static sc_rta rta[SC_MAX_TASKS];
    static cr_trace_event ev[1 << 15];
    cr_rng rng = {4242};
    unsigned bounded = 0, reached = 0, blocked = 0;
    for (unsigned k = 0; k < 400; k++) {
        memset(&sc, 0, sizeof sc);
        sc.ticks = 600;
        sc.spt = 2;
        sc.nobjs = 1 + cr_rng_below(&rng, 3);
        unsigned mode = cr_rng_below(&rng, 3); /* all inheritance, all ceiling, or mixed with unprotected */
        for (unsigned m = 0; m < sc.nobjs; m++) {
            sc.objs[m].kind = SC_MUTEX;
            sc.objs[m].protocol = mode == 0 ? CR_MUTEX_INHERIT : mode == 1 ? CR_MUTEX_CEILING : cr_rng_below(&rng, 3);
            snprintf(sc.objs[m].name, sizeof sc.objs[m].name, "m%u", m);
        }
        sc.ntasks = 3 + cr_rng_below(&rng, 3);
        for (unsigned i = 0; i < sc.ntasks; i++) {
            sc_task *t = &sc.tasks[i];
            snprintf(t->name, sizeof t->name, "t%u", i);
            t->prio = 1 + i;
            t->period = t->deadline = periods[cr_rng_below(&rng, 5)];
            t->offset = cr_rng_below(&rng, t->period);
            add_op(t, SC_WORK, 0, 1 + cr_rng_below(&rng, 2));
            if (cr_rng_below(&rng, 4) != 0) {
                unsigned x = cr_rng_below(&rng, sc.nobjs);
                add_op(t, SC_LOCK, x, 0);
                add_op(t, SC_WORK, 0, 1 + cr_rng_below(&rng, 3));
                if (x + 1 < sc.nobjs && cr_rng_below(&rng, 2)) {
                    unsigned y = x + 1 + cr_rng_below(&rng, sc.nobjs - x - 1);
                    add_op(t, SC_LOCK, y, 0);
                    add_op(t, SC_WORK, 0, 1 + cr_rng_below(&rng, 2));
                    add_op(t, SC_UNLOCK, y, 0);
                }
                add_op(t, SC_UNLOCK, x, 0);
            }
            if (cr_rng_below(&rng, 2))
                add_op(t, SC_WORK, 0, 1);
        }
        sc_analyse(&sc, rta);
        sc_run(&sc, k, ev, sizeof ev / sizeof ev[0], &res);
        CHECK(res.dropped == 0);
        int above_ok = 1;
        for (unsigned i = 0; i < sc.ntasks; i++) { /* tasks are in priority order */
            CHECK(rta[i].applicable);
            if (!rta[i].R)
                above_ok = 0;
            if (!above_ok)
                continue;
            bounded++;
            blocked += rta[i].task.B > 0;
            reached += res.stats[i].max_response == rta[i].R * sc.spt;
            if (res.stats[i].max_response > rta[i].R * sc.spt)
                printf("  scenario %u task %u: observed %llu subticks, bound %llu ticks\n", k, i,
                       (unsigned long long)res.stats[i].max_response, (unsigned long long)rta[i].R);
            CHECK(res.stats[i].max_response <= rta[i].R * sc.spt);
            CHECK_EQ(res.stats[i].misses, 0);
            CHECK(res.stats[i].completed >= 2);
        }
    }
    CHECK(bounded > 1000);
    CHECK(blocked > 300);
    printf("  %u bounded tasks, %u with blocking, %u reached the bound exactly\n", bounded, blocked, reached);
    CHECK(reached > 100); /* the bound is not vacuous: many tasks hit it exactly */
}

/* An unprotected mutex held by one of two equal-priority tasks that share
 * the CPU in slices: the other one runs while the high task waits, so there
 * is no bound of one critical section, and the analysis must not claim one. */
static void test_unprotected_mutex_equal_priority(void)
{
    static sc_scenario sc;
    static sc_result res;
    static sc_rta rta[SC_MAX_TASKS];
    static cr_trace_event ev[1 << 12];
    char err[200];
    const char *cfg = "ticks 100\nsubticks 10\nslice 2\nmutex m none\n"
                      "task hi prio 1 period 100 offset 2 : lock m, work 1, unlock m\n"
                      "task lo_a prio 3 period 100 : work 1, lock m, work 4, unlock m\n"
                      "task lo_b prio 3 period 100 : work 30\n";
    CHECK_EQ(sc_parse(cfg, &sc, err, sizeof err), 0);
    sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &res);
    /* lo_a 0..2 (locks at 1), hi blocks at 2, then lo_b 2..4, lo_a 4..6,
     * lo_b 6..8, lo_a 8..9 unlocks, hi 9..10: response 8, not 1 + 4. */
    CHECK_EQ(res.stats[0].max_response, 8 * 10);
    sc_analyse(&sc, rta);
    CHECK_EQ(rta[0].task.B, RTA_UNBOUNDED);
    CHECK_EQ(rta[0].R, 0);
    sc.objs[0].protocol = CR_MUTEX_INHERIT;
    sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &res);
    sc_analyse(&sc, rta);
    CHECK_EQ(rta[0].R, 5);
    CHECK_EQ(res.stats[0].max_response, 4 * 10); /* lo_a 2..5 at priority 1, hi 5..6 */
}

/* ---- mutex and timeout edge cases ---- */

static cr_mutex mc;
static cr_sem slow;
static int high_rc, long_rc;
static cr_tick high_at, long_at, sleep_until;

static void ceil_low(void *arg)
{
    (void)arg;
    CHECK_EQ(cr_mutex_lock(&mc, CR_FOREVER), CR_OK);
    cr_work_ticks(4);
    CHECK_EQ(cr_mutex_unlock(&mc), CR_OK);
}

static void ceil_high(void *arg)
{
    (void)arg;
    cr_delay(1);
    high_rc = cr_mutex_lock(&mc, CR_FOREVER);
    high_at = cr_now();
    if (high_rc == CR_OK)
        cr_mutex_unlock(&mc);
}

/* A task above the ceiling is refused whether or not the mutex is free: it
 * must not queue up and be handed a mutex whose ceiling it violates. */
static void test_ceiling_violation_while_owned(void)
{
    t_kernel(0, 0, 0);
    cr_mutex_init(&mc, "c", CR_MUTEX_CEILING, 3);
    high_rc = 99;
    t_spawn("low", ceil_low, NULL, 5);
    t_spawn("high", ceil_high, NULL, 1);
    cr_sim_run(20);
    CHECK_EQ(high_rc, CR_ECEILING);
    CHECK_EQ(high_at, 1);
    CHECK(mc.owner == NULL);
}

static void long_waiter(void *arg)
{
    (void)arg;
    long_rc = cr_sem_take(&slow, 0x90000000u);
    long_at = cr_now();
}

static void long_sleeper(void *arg)
{
    (void)arg;
    cr_delay(CR_FOREVER);
    sleep_until = cr_now();
}

static void late_giver(void *arg)
{
    (void)arg;
    cr_delay(5);
    cr_sem_give(&slow);
}

/* Timeouts and delays beyond half the tick range are clamped to
 * CR_MAX_TIMEOUT instead of being mistaken for a time in the past. */
static void test_long_timeouts(void)
{
    t_kernel(0, 1, 0xFFFFFFF0u);
    cr_sem_init(&slow, "slow", 0, 1);
    long_rc = 99;
    sleep_until = 0;
    t_spawn("waiter", long_waiter, NULL, 2);
    t_spawn("sleeper", long_sleeper, NULL, 3);
    t_spawn("giver", late_giver, NULL, 4);
    cr_sim_run(40);
    CHECK_EQ(long_rc, CR_OK);
    CHECK_EQ(long_at, (cr_tick)(0xFFFFFFF0u + 5));
    CHECK_EQ(sleep_until, 0); /* still asleep */

    t_kernel(0, 1, 0);
    cr_sem_init(&slow, "slow", 0, 1);
    long_rc = 99;
    t_spawn("waiter", long_waiter, NULL, 2);
    cr_sim_run(0x80000010u); /* tickless idle jumps the whole way */
    CHECK_EQ(long_rc, CR_TIMEOUT);
    CHECK_EQ(long_at, CR_MAX_TIMEOUT);
}

/* The Pathfinder trace itself: without a protocol nobody's priority ever
 * changes and comms runs for 60 ticks while bc_dist waits for the bus; with
 * inheritance asi_met is raised to priority 1 the moment bc_dist blocks. */
static void test_pathfinder_trace(void)
{
    static sc_scenario sc;
    static sc_result res;
    static cr_trace_event ev[1 << 12];
    char path[1024], err[200];
    snprintf(path, sizeof path, "%s/examples/pathfinder.cfg", t_root);
    CHECK_EQ(sc_parse_file(path, &sc, err, sizeof err), 0);
    for (unsigned protocol = CR_MUTEX_NONE; protocol <= CR_MUTEX_INHERIT; protocol++) {
        sc.objs[0].protocol = protocol;
        sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &res);
        unsigned bc = res.task_id[0], comms = res.task_id[1], met = res.task_id[2];
        uint64_t blocked_at = 0, locked_at = 0, comms_ran = 0, raised_at = 0, last = 0;
        unsigned running = 0xFFFFu, prio_events = 0;
        for (size_t i = 0; i < res.events && !locked_at; i++) {
            const cr_trace_event *e = &ev[i];
            if (blocked_at && running == comms)
                comms_ran += e->time - last;
            last = e->time;
            if (e->type == CR_TR_SWITCH)
                running = e->task;
            if (e->type == CR_TR_BLOCK && e->task == bc && e->a == 1 && !blocked_at)
                blocked_at = e->time;
            if (e->type == CR_TR_LOCK && e->task == bc)
                locked_at = e->time;
            if (e->type == CR_TR_PRIO) {
                prio_events++;
                if (e->task == met && e->a == 3 && e->b == 1 && !raised_at)
                    raised_at = e->time;
            }
        }
        CHECK_EQ(blocked_at, 4 * 10);
        if (protocol == CR_MUTEX_NONE) {
            CHECK_EQ(prio_events, 0);
            CHECK_EQ(comms_ran, 60 * 10); /* the unbounded part of the inversion */
            CHECK_EQ(locked_at, 66 * 10);
            CHECK_EQ(res.stats[0].misses, 2);
        } else {
            CHECK_EQ(raised_at, 4 * 10);
            CHECK_EQ(comms_ran, 0);
            CHECK_EQ(locked_at, 6 * 10);
            CHECK_EQ(res.stats[0].misses, 0);
            CHECK_EQ(res.stats[0].max_response, 6 * 10);
        }
    }
}

/* ---- timers, unprotected mutexes and absolute delays under load ---- */

#define VT 8

static struct {
    cr_mutex plain;
    cr_sem sem;
    cr_timer beat, shot[2];
    cr_rng rng[VT];
    uint32_t shots_started, shots_stopped, in_critical;
    uint64_t ops;
    cr_tick beat_last;
    int beat_errors, exclusion_errors;
} V;

static void beat_fn(cr_timer *t, void *arg)
{
    (void)t;
    (void)arg;
    if (V.beat.fired > 1 && cr_now() - V.beat_last != 7)
        V.beat_errors++;
    V.beat_last = cr_now();
}

static void shot_fn(cr_timer *t, void *arg)
{
    (void)t;
    (void)arg;
    cr_sem_give(&V.sem);
}

static void verify_task(void *arg)
{
    unsigned me = (unsigned)(uintptr_t)arg;
    cr_rng *r = &V.rng[me];
    cr_tick prev = cr_now();
    for (;;) {
        switch (cr_rng_below(r, 7)) {
        case 0:
            cr_work(1 + cr_rng_below(r, 25));
            break;
        case 1:
            if (cr_mutex_lock(&V.plain, 1 + cr_rng_below(r, 9)) == CR_OK) {
                if (V.in_critical++)
                    V.exclusion_errors++;
                cr_work(1 + cr_rng_below(r, 30)); /* preempted and time-sliced while holding it */
                V.in_critical--;
                CHECK_EQ(cr_mutex_unlock(&V.plain), CR_OK);
            }
            break;
        case 2: {
            unsigned k = cr_rng_below(r, 2);
            cr_tick delay = cr_rng_below(r, 6);
            if (cr_timer_start(&V.shot[k], delay, 0) == CR_OK)
                V.shots_started++;
            break;
        }
        case 3:
            cr_timer_stop(&V.shot[cr_rng_below(r, 2)]);
            V.shots_stopped++;
            break;
        case 4:
            cr_sem_take(&V.sem, cr_rng_below(r, 5));
            break;
        case 5:
            cr_delay_until(&prev, 1 + cr_rng_below(r, 5));
            break;
        default:
            cr_yield();
            break;
        }
        V.ops++;
    }
}

static void test_timers_under_load(void)
{
    for (uint64_t seed = 1; seed <= 4; seed++) {
        memset(&V, 0, sizeof V);
        t_kernel(3, (int)(seed & 1), 0xFFFFFC00u); /* wraps after 1024 ticks */
        cr_mutex_init(&V.plain, "plain", CR_MUTEX_NONE, 0);
        cr_sem_init(&V.sem, "sem", 0, 3);
        cr_timer_init(&V.beat, "beat", beat_fn, NULL);
        cr_timer_init(&V.shot[0], "shot0", shot_fn, NULL);
        cr_timer_init(&V.shot[1], "shot1", shot_fn, NULL);
        CHECK_EQ(cr_timer_start(&V.beat, 7, 7), CR_OK);
        for (unsigned i = 0; i < VT; i++) {
            V.rng[i].s = seed * 7919u + i;
            t_spawn("verify", verify_task, (void *)(uintptr_t)i, 2 + i % 3);
        }
        cr_sim_run(5000);
        CHECK(V.ops > 5000);
        CHECK_EQ(V.exclusion_errors, 0);
        /* The timer task has the highest priority, so the periodic timer
         * fires on every multiple of 7 ticks, without drift, across the wrap. */
        CHECK_EQ(V.beat.fired, 5000 / 7);
        CHECK_EQ(V.beat_errors, 0);
        CHECK_EQ(V.beat_last, (cr_tick)(0xFFFFFC00u + 5000 / 7 * 7));
        CHECK(V.shot[0].fired + V.shot[1].fired <= V.shots_started);
        CHECK(V.shot[0].fired + V.shot[1].fired > 100);
        CHECK(cr_trace_dropped() == 0);
    }
}

const t_case verify_cases[] = {
    {"verify/scheduler-matches-reference-model", test_reference_model},
    {"verify/run-in-pieces", test_run_in_pieces},
    {"verify/textbook-sets", test_textbook_sets},
    {"verify/blocking-bound-is-reached", test_blocking_bound_is_reached},
    {"verify/random-blocking-bounds", test_random_blocking_bounds},
    {"verify/unprotected-mutex-equal-priority", test_unprotected_mutex_equal_priority},
    {"verify/ceiling-violation-while-owned", test_ceiling_violation_while_owned},
    {"verify/long-timeouts", test_long_timeouts},
    {"verify/pathfinder-trace", test_pathfinder_trace},
    {"verify/timers-under-load", test_timers_under_load},
    {NULL, NULL},
};
