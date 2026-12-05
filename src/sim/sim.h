/* Scenario files, the scenario runner, response-time analysis and random task sets. */
#ifndef COBBLEREST_SIMLIB_H
#define COBBLEREST_SIMLIB_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "cobblerest.h"
#include "cobblerest_sim.h"
#include "cobblerest_trace.h"

#define SC_MAX_TASKS 24
#define SC_MAX_OPS 32
#define SC_MAX_OBJS 16
#define SC_MAX_IRQS 8
#define SC_NAME 24

enum sc_op_kind { SC_WORK, SC_LOCK, SC_UNLOCK, SC_TAKE, SC_GIVE, SC_SEND, SC_RECV, SC_DELAY, SC_SET, SC_CLEAR, SC_WAIT };
enum sc_obj_kind { SC_MUTEX, SC_SEM, SC_QUEUE, SC_EVENT };

typedef struct sc_op {
    uint8_t kind, obj, all, clear;
    uint32_t n, n2; /* work range in ticks, delay, or event mask */
    cr_tick timeout;
} sc_op;

typedef struct sc_task {
    char name[SC_NAME];
    unsigned prio;
    uint32_t period, offset, deadline, jobs;
    sc_op ops[SC_MAX_OPS];
    unsigned nops;
} sc_task;

typedef struct sc_object {
    char name[SC_NAME];
    unsigned kind, protocol, ceiling;
    int ceiling_set;
    uint32_t init, max, cap;
} sc_object;

typedef struct sc_irq {
    uint32_t at, every; /* ticks; every 0 = once; at 0 with random = random */
    uint32_t random_gap; /* subticks, for random interrupts */
    sc_op ops[8];
    unsigned nops;
} sc_irq;

typedef struct sc_scenario {
    char name[64];
    uint32_t ticks, spt, slice;
    int tickless;
    cr_tick start_tick;
    sc_task tasks[SC_MAX_TASKS];
    unsigned ntasks;
    sc_object objs[SC_MAX_OBJS];
    unsigned nobjs;
    sc_irq irqs[SC_MAX_IRQS];
    unsigned nirqs;
} sc_scenario;

typedef struct sc_result {
    cr_job_stats stats[SC_MAX_TASKS];
    unsigned task_id[SC_MAX_TASKS];
    uint32_t timeouts[SC_MAX_TASKS];
    uint64_t hash;
    size_t events, dropped;
    cr_kernel_stats kstats;
} sc_result;

int sc_parse(const char *text, sc_scenario *out, char *err, size_t errlen);
int sc_parse_file(const char *path, sc_scenario *out, char *err, size_t errlen);
/* Runs the scenario on the host port; the seed drives work ranges and random interrupts. */
void sc_run(const sc_scenario *sc, uint64_t seed, cr_trace_event *buf, size_t cap, sc_result *res);
/* A static 64 KiB stack for task slot i (i < SC_MAX_TASKS). */
void *sc_stack(unsigned i, size_t *size);

/* Response-time analysis. */
typedef struct rta_task {
    uint32_t C, T, D, B;
    unsigned prio;
} rta_task;

#define RTA_UNBOUNDED 0xFFFFFFFFu

/* Joseph & Pandya iteration: R = C + B + sum over higher-or-equal priority
 * tasks of ceil(R / Tj) * Cj. R[i] = 0 when the iteration passes D. */
void rta_analyse(const rta_task *t, unsigned n, uint64_t *R);
/* Liu & Layland bound n (2^(1/n) - 1), computed without libm. */
double rta_ll_bound(unsigned n);

typedef struct sc_rta {
    int periodic;
    int self_suspends;
    int applicable; /* 0 if this task or one at higher or equal priority self-suspends or is aperiodic */
    rta_task task;
    uint64_t R;
} sc_rta;
/* Derives C (largest work), T, D and the blocking term B of every periodic task. */
void sc_analyse(const sc_scenario *sc, sc_rta *out);

void sc_write_json(FILE *f, const sc_scenario *sc, const sc_result *res, const sc_rta *rta,
                   const cr_trace_event *ev, size_t n, uint64_t seed);

/* Random periodic task sets with implicit deadlines and rate-monotonic priorities. */
void rs_generate(cr_rng *rng, unsigned n, uint32_t util_permille, rta_task *out);
uint32_t rs_util_permille(const rta_task *t, unsigned n);
/* Simulates a synchronous release for `horizon` ticks; fills the first and
 * worst observed response time (ticks) and deadline misses per task. */
void rs_simulate(const rta_task *t, unsigned n, uint32_t horizon, uint64_t *first, uint64_t *worst,
                 uint32_t *misses);

#endif
