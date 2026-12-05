/* Response-time analysis against textbook values and against simulation. */
#include "t.h"

#include <stdlib.h>

/* Burns & Wellings, Real-Time Systems and Programming Languages: tasks
 * (T, C) = (7, 3), (12, 3), (20, 5) have response times 3, 6 and 20. */
static void test_textbook(void)
{
    rta_task t[3] = {{3, 7, 7, 0, 1}, {3, 12, 12, 0, 2}, {5, 20, 20, 0, 3}};
    uint64_t R[3];
    rta_analyse(t, 3, R);
    CHECK_EQ(R[0], 3);
    CHECK_EQ(R[1], 6);
    CHECK_EQ(R[2], 20);
    t[2].D = 19; /* one tick tighter: no longer guaranteed */
    rta_analyse(t, 3, R);
    CHECK_EQ(R[2], 0);
    t[2].D = 20;
    t[2].B = 1; /* blocking pushes it past the deadline */
    rta_analyse(t, 3, R);
    CHECK_EQ(R[2], 0);
    t[1].B = 1;
    rta_analyse(t, 3, R);
    CHECK_EQ(R[1], 7);
}

static void test_ll_bound(void)
{
    CHECK(rta_ll_bound(1) > 0.999999 && rta_ll_bound(1) < 1.000001);
    CHECK(rta_ll_bound(2) > 0.828426 && rta_ll_bound(2) < 0.828428);
    CHECK(rta_ll_bound(3) > 0.779762 && rta_ll_bound(3) < 0.779764);
    CHECK(rta_ll_bound(1000) > 0.6931 && rta_ll_bound(1000) < 0.6934);
}

/* For a synchronous release (the critical instant) with exact execution
 * times, the first job of every task whose iteration converges completes
 * exactly at R, no later job takes longer, and the set is schedulable by RTA
 * exactly when the simulation over the hyperperiod has no miss. */
static void test_random_sets_match_simulation(void)
{
    cr_rng rng = {12345};
    unsigned sets = 0, exact = 0, agree = 0;
    for (unsigned k = 0; k < 160; k++) {
        unsigned n = 3 + cr_rng_below(&rng, 6);
        rta_task t[SC_MAX_TASKS];
        rs_generate(&rng, n, 500 + cr_rng_below(&rng, 600), t);
        uint64_t R[SC_MAX_TASKS], first[SC_MAX_TASKS], worst[SC_MAX_TASKS];
        uint32_t misses[SC_MAX_TASKS];
        rta_analyse(t, n, R);
        rs_simulate(t, n, 201, first, worst, misses);
        int rta_ok = 1, sim_ok = 1;
        for (unsigned i = 0; i < n; i++) {
            if (R[i]) {
                CHECK_EQ(first[i], R[i]);
                CHECK(worst[i] <= R[i]);
                exact += first[i] == R[i];
            } else {
                rta_ok = 0;
            }
            if (misses[i])
                sim_ok = 0;
        }
        CHECK_EQ(rta_ok, sim_ok);
        agree += rta_ok == sim_ok;
        sets++;
    }
    CHECK_EQ(agree, sets);
    CHECK(exact > 300);
}

static void test_generator(void)
{
    cr_rng rng = {7};
    for (int k = 0; k < 200; k++) {
        rta_task t[8];
        uint32_t u = 100 + cr_rng_below(&rng, 900);
        rs_generate(&rng, 8, u, t);
        uint32_t got = rs_util_permille(t, 8);
        /* Rounding each C to whole ticks moves U by at most n * 0.5 / 10. */
        CHECK(got + 400 >= u && got <= u + 400);
        for (int i = 0; i < 8; i++)
            CHECK(t[i].C >= 1 && t[i].prio >= 1 && t[i].prio <= 8);
    }
}

/* Blocking terms from a scenario: the ceiling protocol charges one critical
 * section, inheritance may charge one per lower task. */
static void test_scenario_blocking(void)
{
    static sc_scenario sc;
    static sc_rta r[SC_MAX_TASKS];
    char err[200];
    const char *cfg = "mutex a inherit\nmutex b inherit\n"
                      "task hi prio 1 period 100 : lock a, work 1, unlock a, lock b, work 1, unlock b\n"
                      "task mid prio 2 period 100 : lock a, work 3, unlock a\n"
                      "task lo prio 3 period 100 : lock b, work 5, unlock b\n";
    CHECK_EQ(sc_parse(cfg, &sc, err, sizeof err), 0);
    sc_analyse(&sc, r);
    CHECK_EQ(r[0].task.C, 2);
    CHECK_EQ(r[0].task.B, 8); /* a (3) from mid plus b (5) from lo */
    CHECK_EQ(r[1].task.B, 5); /* lo can hold b, whose ceiling is 1 */
    CHECK_EQ(r[2].task.B, 0);
    sc.objs[0].protocol = sc.objs[1].protocol = CR_MUTEX_CEILING;
    sc_analyse(&sc, r);
    CHECK_EQ(r[0].task.B, 5);
    CHECK_EQ(r[1].task.B, 5);
    CHECK_EQ(r[0].R, 7);
}

/* Nested locking under inheritance: top holds a while it waits for b, mid
 * holds b while it waits for c, so low's section on c can block top. */
static void test_transitive_blocking(void)
{
    static sc_scenario sc;
    static sc_rta r[SC_MAX_TASKS];
    char err[200];
    char path[1024];
    snprintf(path, sizeof path, "%s/examples/transitive.cfg", t_root);
    CHECK_EQ(sc_parse_file(path, &sc, err, sizeof err), 0);
    sc_analyse(&sc, r);
    CHECK_EQ(r[2].task.B, 11); /* top: b from mid (1) + c from low (10) */
    CHECK_EQ(r[3].task.B, 12); /* noise: a from top, b, c */
    CHECK_EQ(r[2].R, 43);
    for (unsigned i = 0; i < sc.ntasks; i++)
        CHECK(r[i].applicable);
}

static void test_parse_errors(void)
{
    static sc_scenario sc;
    char err[200];
    CHECK(sc_parse("task a prio 1 : work x\n", &sc, err, sizeof err) != 0);
    CHECK(strstr(err, "line 1") != NULL);
    CHECK(sc_parse("task a prio 1 : lock nothing\n", &sc, err, sizeof err) != 0);
    CHECK(strstr(err, "unknown object") != NULL);
    CHECK(sc_parse("sem s 0 1\nirq at 3 : take s\ntask a prio 2 : work 1\n", &sc, err, sizeof err) != 0);
    CHECK(strstr(err, "line 2") != NULL);
    CHECK(sc_parse("ticks 10\n", &sc, err, sizeof err) != 0);
}

/* Every example file parses and runs; same seed, same trace. */
static void test_examples(void)
{
    static const char *const names[] = {"pathfinder.cfg", "transitive.cfg", "roundrobin.cfg", "sensors.cfg",
                                        "rm-ceiling.cfg"};
    static sc_scenario sc;
    static sc_result r1, r2;
    static cr_trace_event ev[1 << 16];
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char path[1024], err[200];
        snprintf(path, sizeof path, "%s/examples/%s", t_root, names[i]);
        int rc = sc_parse_file(path, &sc, err, sizeof err);
        if (rc)
            printf("  %s: %s\n", path, err);
        CHECK_EQ(rc, 0);
        if (rc)
            continue;
        sc_run(&sc, 42, ev, sizeof ev / sizeof ev[0], &r1);
        sc_run(&sc, 42, ev, sizeof ev / sizeof ev[0], &r2);
        CHECK(r1.hash == r2.hash);
        CHECK(r1.events > 10 && r1.dropped == 0);
        /* Wherever the analysis applies, no observed response exceeds it. */
        static sc_rta rta[SC_MAX_TASKS];
        sc_analyse(&sc, rta);
        for (unsigned t = 0; t < sc.ntasks; t++)
            if (rta[t].applicable && rta[t].R) {
                if (r1.stats[t].max_response > rta[t].R * sc.spt)
                    printf("  %s %s: observed %llu > R %llu\n", names[i], sc.tasks[t].name,
                           (unsigned long long)r1.stats[t].max_response, (unsigned long long)rta[t].R * sc.spt);
                CHECK(r1.stats[t].max_response <= rta[t].R * sc.spt);
            }
    }
}

const t_case rta_cases[] = {
    {"rta/textbook", test_textbook},
    {"rta/liu-layland-bound", test_ll_bound},
    {"rta/random-sets-match-simulation", test_random_sets_match_simulation},
    {"rta/generator", test_generator},
    {"rta/scenario-blocking", test_scenario_blocking},
    {"rta/transitive-blocking", test_transitive_blocking},
    {"rta/parse-errors", test_parse_errors},
    {"rta/examples", test_examples},
    {NULL, NULL},
};
