/* cobblerest-bench [--quick]: host-port costs (wall clock) and simulated
 * schedulability of random task sets. */
#define _POSIX_C_SOURCE 199309L

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "sim.h"

static double now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static unsigned iterations = 1000000;
static double result_ns[8];
static cr_task tcb[4];
static cr_sem sem, ping, pong;
static cr_mutex mtx;
static cr_queue q;
static uint32_t qbuf[8];
static cr_event ev;

static void yielder(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < iterations; i++)
        cr_yield();
}

static void ops(void *arg)
{
    (void)arg;
    uint32_t v = 1;
    double t0 = now_ns();
    for (unsigned i = 0; i < iterations; i++) {
        cr_sem_give(&sem);
        cr_sem_take(&sem, CR_NO_WAIT);
    }
    double t1 = now_ns();
    for (unsigned i = 0; i < iterations; i++) {
        cr_mutex_lock(&mtx, CR_FOREVER);
        cr_mutex_unlock(&mtx);
    }
    double t2 = now_ns();
    for (unsigned i = 0; i < iterations; i++) {
        cr_queue_send(&q, &v, CR_NO_WAIT);
        cr_queue_recv(&q, &v, CR_NO_WAIT);
    }
    double t3 = now_ns();
    for (unsigned i = 0; i < iterations; i++) {
        cr_event_set(&ev, 1);
        cr_event_clear(&ev, 1);
    }
    double t4 = now_ns();
    result_ns[1] = (t1 - t0) / iterations;
    result_ns[2] = (t2 - t1) / iterations;
    result_ns[3] = (t3 - t2) / iterations;
    result_ns[4] = (t4 - t3) / iterations;
}

static void pinger(void *arg)
{
    (void)arg;
    double t0 = now_ns();
    for (unsigned i = 0; i < iterations; i++) {
        cr_sem_give(&ping);
        cr_sem_take(&pong, CR_FOREVER);
    }
    result_ns[5] = (now_ns() - t0) / iterations;
}

static void ponger(void *arg)
{
    (void)arg;
    for (;;) {
        cr_sem_take(&ping, CR_FOREVER);
        cr_sem_give(&pong);
    }
}

/* Fetch the stack before passing its size: argument evaluation order is unspecified,
 * and gcc reads the size first. */
static void spawn(cr_task *t, const char *name, void (*fn)(void *), unsigned prio, unsigned slot)
{
    size_t size;
    void *stack = sc_stack(slot, &size);
    cr_task_create(t, name, fn, NULL, prio, stack, size);
}

static void host_costs(void)
{
    cr_config cfg;
    cr_config_default(&cfg);

    cr_kernel_init(&cfg);
    spawn(&tcb[0], "y0", yielder, 5, 0);
    spawn(&tcb[1], "y1", yielder, 5, 1);
    double t0 = now_ns();
    cr_sim_run(1);
    double t1 = now_ns();
    uint64_t switches = cr_kernel_get_stats().switches;
    result_ns[0] = (t1 - t0) / (double)switches;

    cr_kernel_init(&cfg);
    cr_sem_init(&sem, "s", 0, 1);
    cr_mutex_init(&mtx, "m", CR_MUTEX_INHERIT, 0);
    cr_queue_init(&q, "q", qbuf, sizeof(uint32_t), 8);
    cr_event_init(&ev, "e");
    spawn(&tcb[0], "ops", ops, 5, 0);
    cr_sim_run(1);

    cr_kernel_init(&cfg);
    cr_sem_init(&ping, "ping", 0, 1);
    cr_sem_init(&pong, "pong", 0, 1);
    spawn(&tcb[0], "pinger", pinger, 5, 0);
    spawn(&tcb[1], "ponger", ponger, 4, 1);
    cr_sim_run(1);

    printf("## Host port costs (%s, %u iterations, wall clock)\n\n", cr_sim_switch_method(), iterations);
    printf("| operation | ns |\n|---|---:|\n");
    printf("| context switch (yield between two tasks, per switch) | %.1f |\n", result_ns[0]);
    printf("| semaphore give + take, uncontended | %.1f |\n", result_ns[1]);
    printf("| mutex lock + unlock (inheritance), uncontended | %.1f |\n", result_ns[2]);
    printf("| queue send + receive, 4-byte item | %.1f |\n", result_ns[3]);
    printf("| event set + clear | %.1f |\n", result_ns[4]);
    printf("| semaphore ping-pong round trip (2 blocking handoffs, 2 switches) | %.1f |\n\n", result_ns[5]);
}

static void schedulability(unsigned sets)
{
    printf("## Schedulability of random task sets (%u sets per point)\n\n", sets);
    printf("Periods from {10, 20, 25, 40, 50, 100, 200}, utilisations uniform on the simplex, "
           "implicit deadlines, rate-monotonic priorities.\n\n");
    printf("| n | target U | mean U | Liu & Layland test | RTA schedulable | simulation: no miss |\n");
    printf("|---:|---:|---:|---:|---:|---:|\n");
    static const unsigned ns[] = {5, 10};
    for (unsigned a = 0; a < 2; a++) {
        unsigned n = ns[a];
        double ll = rta_ll_bound(n);
        cr_rng rng = {1000 + n};
        for (uint32_t u = 500; u <= 1000; u += 50) {
            unsigned ll_ok = 0, rta_ok = 0, sim_ok = 0;
            uint64_t usum = 0;
            for (unsigned k = 0; k < sets; k++) {
                rta_task t[SC_MAX_TASKS];
                uint64_t R[SC_MAX_TASKS], first[SC_MAX_TASKS], worst[SC_MAX_TASKS];
                uint32_t misses[SC_MAX_TASKS];
                rs_generate(&rng, n, u, t);
                uint32_t actual = rs_util_permille(t, n);
                usum += actual;
                ll_ok += actual <= (uint32_t)(ll * 1000.0);
                rta_analyse(t, n, R);
                int ok = 1, sok = 1;
                for (unsigned i = 0; i < n; i++)
                    ok &= R[i] != 0;
                rs_simulate(t, n, 201, first, worst, misses);
                for (unsigned i = 0; i < n; i++)
                    sok &= misses[i] == 0;
                rta_ok += ok;
                sim_ok += sok;
            }
            printf("| %u | %.2f | %.3f | %.3f | %.3f | %.3f |\n", n, u / 1000.0, usum / 1000.0 / sets,
                   (double)ll_ok / sets, (double)rta_ok / sets, (double)sim_ok / sets);
        }
        printf("\nLiu & Layland bound for n = %u: %.4f\n\n", n, ll);
    }
}

int main(int argc, char **argv)
{
    unsigned sets = 400;
    if (argc > 1 && strcmp(argv[1], "--quick") == 0) {
        iterations = 100000;
        sets = 60;
    }
    host_costs();
    schedulability(sets);
    return 0;
}
