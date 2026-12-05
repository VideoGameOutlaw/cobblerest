/* Mutexes: priority inheritance (direct, transitive, partial release,
 * timeouts), priority ceiling, deadlock, and the Mars Pathfinder scenario. */
#include "t.h"

static cr_mutex ma, mb, mc;
static unsigned seen_prio[8];

static void hold_a(void *arg)
{
    (void)arg;
    CHECK_EQ(cr_mutex_lock(&ma, CR_FOREVER), CR_OK);
    cr_work_ticks(4);
    seen_prio[0] = cr_task_self()->prio; /* inherited from H */
    CHECK_EQ(cr_mutex_unlock(&ma), CR_OK);
    seen_prio[1] = cr_task_self()->prio;
    t_log("L@%u", cr_now());
}

static void want_a(void *arg)
{
    (void)arg;
    cr_delay(1);
    CHECK_EQ(cr_mutex_lock(&ma, CR_FOREVER), CR_OK);
    t_log("H@%u", cr_now());
    CHECK(ma.owner == cr_task_self());
    cr_mutex_unlock(&ma);
}

static void hog(void *arg)
{
    (void)arg;
    cr_delay(2);
    cr_work_ticks(20);
    t_log("M@%u", cr_now());
}

static void run_inversion(unsigned protocol)
{
    t_kernel(0, 0, 0);
    cr_mutex_init(&ma, "a", protocol, 2);
    t_spawn("L", hold_a, NULL, 6);
    t_spawn("M", hog, NULL, 4);
    t_spawn("H", want_a, NULL, 2);
    cr_sim_run(60);
}

/* Without a protocol the medium task runs while H waits; with inheritance
 * L runs at H's priority until it releases the mutex. */
static void test_inheritance_basic(void)
{
    run_inversion(CR_MUTEX_NONE);
    CHECK_STR(t_logbuf, "M@22 H@24 L@24 ");
    run_inversion(CR_MUTEX_INHERIT); /* L drops back to 6 on unlock, so M runs before L logs */
    CHECK_STR(t_logbuf, "H@4 M@24 L@24 ");
    CHECK_EQ(seen_prio[0], 2);
    CHECK_EQ(seen_prio[1], 6);
    run_inversion(CR_MUTEX_CEILING); /* L runs at the ceiling (2) from the moment it locks */
    CHECK_STR(t_logbuf, "H@4 M@24 L@24 ");
    CHECK_STR(t_switches(), "H@0 M@0 L@0 H@4 M@4 L@24");
}

/* chain: low holds c; mid holds b and waits for c; top holds a and waits
 * for b; high waits for a. Each owner must run at high's priority. */
static unsigned chain_prio_low, chain_prio_mid, chain_prio_top;
static cr_task *t_low, *t_mid, *t_top;

static void chain_low(void *arg)
{
    (void)arg;
    cr_mutex_lock(&mc, CR_FOREVER);
    cr_work_ticks(10);
    chain_prio_low = cr_task_self()->prio;
    chain_prio_mid = t_mid->prio;
    chain_prio_top = t_top->prio;
    cr_mutex_unlock(&mc);
    t_log("low@%u:%u", cr_now(), cr_task_self()->prio);
}

static void chain_mid(void *arg)
{
    (void)arg;
    cr_delay(1);
    cr_mutex_lock(&mb, CR_FOREVER);
    cr_mutex_lock(&mc, CR_FOREVER);
    cr_work_ticks(1);
    cr_mutex_unlock(&mc);
    cr_mutex_unlock(&mb);
    t_log("mid@%u:%u", cr_now(), cr_task_self()->prio);
}

static void chain_top(void *arg)
{
    (void)arg;
    cr_delay(2);
    cr_mutex_lock(&ma, CR_FOREVER);
    cr_mutex_lock(&mb, CR_FOREVER);
    cr_work_ticks(1);
    cr_mutex_unlock(&mb);
    cr_mutex_unlock(&ma);
    t_log("top@%u:%u", cr_now(), cr_task_self()->prio);
}

static void chain_high(void *arg)
{
    (void)arg;
    cr_delay(3);
    cr_mutex_lock(&ma, CR_FOREVER);
    cr_work_ticks(1);
    cr_mutex_unlock(&ma);
    t_log("high@%u", cr_now());
}

static void noise(void *arg)
{
    (void)arg;
    cr_delay(4);
    cr_work_ticks(30);
    t_log("noise@%u", cr_now());
}

static void test_transitive_inheritance(void)
{
    t_kernel(0, 0, 0);
    cr_mutex_init(&ma, "a", CR_MUTEX_INHERIT, 0);
    cr_mutex_init(&mb, "b", CR_MUTEX_INHERIT, 0);
    cr_mutex_init(&mc, "c", CR_MUTEX_INHERIT, 0);
    t_low = t_spawn("low", chain_low, NULL, 9);
    t_mid = t_spawn("mid", chain_mid, NULL, 8);
    t_top = t_spawn("top", chain_top, NULL, 7);
    t_spawn("noise", noise, NULL, 5);
    t_spawn("high", chain_high, NULL, 2);
    cr_sim_run(80);
    CHECK_EQ(chain_prio_low, 2);
    CHECK_EQ(chain_prio_mid, 2);
    CHECK_EQ(chain_prio_top, 2);
    /* The chain unwinds at 10, 11 and 12; high completes at 13; noise then
     * runs for 30 ticks before the chain members, back at their own
     * priorities, get to log. */
    CHECK_STR(t_logbuf, "high@13 noise@43 top@43:7 mid@43:8 low@43:9 ");
    CHECK_STR(t_switches(), "high@0 noise@0 top@0 mid@0 low@0 mid@1 low@1 top@2 low@2 high@3 low@3 mid@10 top@11 "
                            "high@12 noise@13 top@43 mid@43 low@43");
}

/* Releasing one mutex keeps the priority inherited through another one. */
static unsigned prio_after_b;
static void hold_two(void *arg)
{
    (void)arg;
    cr_mutex_lock(&ma, CR_FOREVER);
    cr_mutex_lock(&mb, CR_FOREVER);
    cr_work_ticks(3);
    cr_mutex_unlock(&mb); /* H still waits for a */
    prio_after_b = cr_task_self()->prio;
    cr_work_ticks(2);
    cr_mutex_unlock(&ma);
    t_log("L@%u", cr_now());
}

static void test_partial_release_keeps_priority(void)
{
    t_kernel(0, 0, 0);
    cr_mutex_init(&ma, "a", CR_MUTEX_INHERIT, 0);
    cr_mutex_init(&mb, "b", CR_MUTEX_INHERIT, 0);
    t_spawn("L", hold_two, NULL, 6);
    t_spawn("M", hog, NULL, 4);
    t_spawn("H", want_a, NULL, 2);
    cr_sim_run(60);
    CHECK_EQ(prio_after_b, 2);
    CHECK_STR(t_logbuf, "H@5 M@25 L@25 ");
}

/* A waiter that times out stops donating its priority. */
static unsigned prio_before, prio_after;
static void long_holder(void *arg)
{
    (void)arg;
    cr_mutex_lock(&ma, CR_FOREVER);
    cr_work_ticks(3);
    prio_before = cr_task_self()->prio;
    cr_work_ticks(5);
    prio_after = cr_task_self()->prio;
    cr_mutex_unlock(&ma);
}
static void impatient(void *arg)
{
    (void)arg;
    cr_delay(1);
    CHECK_EQ(cr_mutex_lock(&ma, 3), CR_TIMEOUT);
    t_log("gave-up@%u", cr_now());
}

static void test_timeout_drops_inheritance(void)
{
    t_kernel(0, 0, 0);
    cr_mutex_init(&ma, "a", CR_MUTEX_INHERIT, 0);
    t_spawn("L", long_holder, NULL, 6);
    t_spawn("H", impatient, NULL, 2);
    cr_sim_run(30);
    CHECK_EQ(prio_before, 2);
    CHECK_EQ(prio_after, 6);
    CHECK_STR(t_logbuf, "gave-up@4 ");
}

/* Two tasks take two mutexes in opposite order. With inheritance the second
 * lock would close a cycle and is refused with CR_EDEADLK; with the
 * immediate ceiling protocol the first task runs at the ceiling, so the
 * second never starts while a mutex is held and both finish. */
static int deadlock_rc;
static void ab(void *arg)
{
    (void)arg;
    cr_mutex_lock(&ma, CR_FOREVER);
    cr_work_ticks(2);
    deadlock_rc = cr_mutex_lock(&mb, CR_FOREVER);
    if (deadlock_rc == CR_OK)
        cr_mutex_unlock(&mb);
    cr_mutex_unlock(&ma);
    t_log("ab@%u", cr_now());
}
static void ba(void *arg)
{
    (void)arg;
    cr_delay(1);
    cr_mutex_lock(&mb, CR_FOREVER);
    cr_work_ticks(2);
    CHECK_EQ(cr_mutex_lock(&ma, CR_FOREVER), CR_OK);
    cr_mutex_unlock(&ma);
    cr_mutex_unlock(&mb);
    t_log("ba@%u", cr_now());
}

static void test_deadlock_inherit_vs_ceiling(void)
{
    t_kernel(0, 0, 0);
    cr_mutex_init(&ma, "a", CR_MUTEX_INHERIT, 0);
    cr_mutex_init(&mb, "b", CR_MUTEX_INHERIT, 0);
    t_spawn("ab", ab, NULL, 5);
    t_spawn("ba", ba, NULL, 3);
    cr_sim_run(30);
    CHECK_EQ(deadlock_rc, CR_EDEADLK);
    CHECK_STR(t_switches(), "ba@0 ab@0 ba@1 ab@3 ba@4 ab@4");

    t_kernel(0, 0, 0);
    cr_mutex_init(&ma, "a", CR_MUTEX_CEILING, 3);
    cr_mutex_init(&mb, "b", CR_MUTEX_CEILING, 3);
    t_spawn("ab", ab, NULL, 5);
    t_spawn("ba", ba, NULL, 3);
    cr_sim_run(30);
    CHECK_EQ(deadlock_rc, CR_OK);
    CHECK_STR(t_switches(), "ba@0 ab@0 ba@2 ab@4"); /* ba cannot start while ab holds a mutex */
}

static void ceiling_rules(void *arg)
{
    (void)arg;
    CHECK_EQ(cr_mutex_lock(&ma, CR_FOREVER), CR_ECEILING); /* base priority 1 is above ceiling 3 */
    CHECK_EQ(cr_mutex_unlock(&mb), CR_EPERM);               /* not the owner */
    CHECK_EQ(cr_mutex_lock(&mb, CR_FOREVER), CR_OK);
    CHECK_EQ(cr_mutex_lock(&mb, CR_FOREVER), CR_OK); /* recursive */
    CHECK_EQ(mb.depth, 2);
    CHECK_EQ(cr_mutex_unlock(&mb), CR_OK);
    CHECK(mb.owner == cr_task_self());
    CHECK_EQ(cr_mutex_unlock(&mb), CR_OK);
    CHECK(mb.owner == NULL);
}

static void test_mutex_rules(void)
{
    t_kernel(0, 0, 0);
    cr_mutex_init(&ma, "a", CR_MUTEX_CEILING, 3);
    cr_mutex_init(&mb, "b", CR_MUTEX_INHERIT, 0);
    t_spawn("t", ceiling_rules, NULL, 1);
    cr_sim_run(5);
}

/* Mars Pathfinder (1997): the bus management task bc_dist (high) shares the
 * information bus with the meteorological task asi_met (low) while the
 * communications task (medium) runs for a long time. */
static const char *pathfinder = "name pathfinder\nticks 300\nsubticks 10\nmutex bus none\n"
                                "task bc_dist prio 1 period 50 offset 3 : work 1, lock bus, work 2, unlock bus, work 1\n"
                                "task comms prio 2 period 200 offset 5 : work 60\n"
                                "task asi_met prio 3 period 100 : work 1, lock bus, work 4, unlock bus, work 1\n";

static void test_pathfinder(void)
{
    static sc_scenario sc;
    static sc_result res;
    static sc_rta rta[SC_MAX_TASKS];
    static cr_trace_event ev[1 << 14];
    char err[200];
    CHECK_EQ(sc_parse(pathfinder, &sc, err, sizeof err), 0);
    sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &res);
    /* asi_met holds the bus from tick 1; bc_dist blocks at 4; comms runs
     * 5..65; asi_met releases at 66; bc_dist completes at 69. */
    CHECK_EQ(res.stats[0].first_response, 66 * 10);
    CHECK(res.stats[0].misses >= 1);
    sc_analyse(&sc, rta);
    CHECK_EQ(rta[0].task.B, RTA_UNBOUNDED);

    sc.objs[0].protocol = CR_MUTEX_INHERIT;
    sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &res);
    CHECK_EQ(res.stats[0].first_response, 6 * 10);
    CHECK_EQ(res.stats[0].misses, 0);
    sc_analyse(&sc, rta);
    CHECK_EQ(rta[0].task.B, 4);
    CHECK_EQ(rta[0].R, 8);
    for (unsigned i = 0; i < 3; i++) {
        CHECK(rta[i].R != 0);
        CHECK(res.stats[i].max_response <= rta[i].R * 10);
    }

    sc.objs[0].protocol = CR_MUTEX_CEILING;
    sc_run(&sc, 1, ev, sizeof ev / sizeof ev[0], &res);
    CHECK_EQ(res.stats[0].misses, 0);
    sc_analyse(&sc, rta);
    CHECK_EQ(rta[0].task.B, 4);
    for (unsigned i = 0; i < 3; i++)
        CHECK(res.stats[i].max_response <= rta[i].R * 10);
}

const t_case mutex_cases[] = {
    {"mutex/inheritance-basic", test_inheritance_basic},
    {"mutex/transitive-inheritance", test_transitive_inheritance},
    {"mutex/partial-release-keeps-priority", test_partial_release_keeps_priority},
    {"mutex/timeout-drops-inheritance", test_timeout_drops_inheritance},
    {"mutex/deadlock-inherit-vs-ceiling", test_deadlock_inherit_vs_ceiling},
    {"mutex/rules", test_mutex_rules},
    {"mutex/pathfinder", test_pathfinder},
    {NULL, NULL},
};
