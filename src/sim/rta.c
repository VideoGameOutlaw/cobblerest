/* Rate-monotonic response-time analysis and random task sets. */
#include "sim.h"

#include <string.h>

void rta_analyse(const rta_task *t, unsigned n, uint64_t *R)
{
    for (unsigned i = 0; i < n; i++) {
        R[i] = 0;
        if (t[i].B == RTA_UNBOUNDED)
            continue;
        uint64_t r = (uint64_t)t[i].C + t[i].B;
        for (;;) {
            uint64_t next = (uint64_t)t[i].C + t[i].B;
            for (unsigned j = 0; j < n; j++)
                if (j != i && t[j].prio <= t[i].prio)
                    next += (r + t[j].T - 1) / t[j].T * t[j].C;
            if (next > t[i].D)
                break;
            if (next == r) {
                R[i] = r;
                break;
            }
            r = next;
        }
    }
}

/* x = 2^(1/n) is the root of x^n = 2 in [1, 2]; bisection with plain
 * multiplication keeps the result independent of the platform's libm. */
double rta_ll_bound(unsigned n)
{
    if (n == 0)
        return 1.0;
    double lo = 1.0, hi = 2.0;
    for (int it = 0; it < 64; it++) {
        double mid = 0.5 * (lo + hi), p = 1.0;
        for (unsigned k = 0; k < n && p <= 2.0; k++)
            p *= mid;
        if (p > 2.0)
            hi = mid;
        else
            lo = mid;
    }
    return n * (0.5 * (lo + hi) - 1.0);
}

/* ---- scenario analysis ---- */

static unsigned direct_ceiling(const sc_scenario *sc, unsigned m)
{
    if (sc->objs[m].ceiling_set)
        return sc->objs[m].ceiling;
    unsigned c = CR_PRIO_IDLE;
    for (unsigned t = 0; t < sc->ntasks; t++)
        for (unsigned k = 0; k < sc->tasks[t].nops; k++)
            if (sc->tasks[t].ops[k].kind == SC_LOCK && sc->tasks[t].ops[k].obj == m && sc->tasks[t].prio < c)
                c = sc->tasks[t].prio;
    return c;
}

/* The highest priority that can reach the holder of each mutex. Under the
 * ceiling protocol that is the ceiling itself. Under inheritance a task that
 * locks Y while holding X can be pushed by any waiter of X, so the analysis
 * ceiling of Y is lowered to that of X, transitively (fixed point). */
static void analysis_ceilings(const sc_scenario *sc, unsigned *ceil)
{
    for (unsigned m = 0; m < sc->nobjs; m++)
        ceil[m] = direct_ceiling(sc, m);
    for (int changed = 1; changed;) {
        changed = 0;
        for (unsigned t = 0; t < sc->ntasks; t++) {
            int held[SC_MAX_OBJS] = {0};
            for (unsigned k = 0; k < sc->tasks[t].nops; k++) {
                const sc_op *op = &sc->tasks[t].ops[k];
                if (op->kind == SC_UNLOCK && held[op->obj] > 0)
                    held[op->obj]--;
                if (op->kind != SC_LOCK)
                    continue;
                for (unsigned x = 0; x < sc->nobjs; x++)
                    if (held[x] && x != op->obj && sc->objs[op->obj].protocol != CR_MUTEX_CEILING &&
                        ceil[x] < ceil[op->obj]) {
                        ceil[op->obj] = ceil[x];
                        changed = 1;
                    }
                held[op->obj]++;
            }
        }
    }
}

void sc_analyse(const sc_scenario *sc, sc_rta *out)
{
    uint32_t cs[SC_MAX_TASKS][SC_MAX_OBJS];
    memset(cs, 0, sizeof cs);
    memset(out, 0, sizeof(sc_rta) * sc->ntasks);
    for (unsigned i = 0; i < sc->ntasks; i++) {
        const sc_task *tk = &sc->tasks[i];
        uint32_t acc = 0, start[SC_MAX_OBJS] = {0};
        int held[SC_MAX_OBJS] = {0};
        for (unsigned k = 0; k < tk->nops; k++) {
            const sc_op *op = &tk->ops[k];
            if (op->kind == SC_WORK)
                acc += op->n2;
            else if (op->kind == SC_LOCK && held[op->obj]++ == 0)
                start[op->obj] = acc;
            else if (op->kind == SC_UNLOCK && held[op->obj] > 0 && --held[op->obj] == 0 &&
                     acc - start[op->obj] > cs[i][op->obj])
                cs[i][op->obj] = acc - start[op->obj];
            else if (op->kind == SC_TAKE || op->kind == SC_RECV || op->kind == SC_DELAY || op->kind == SC_WAIT ||
                     (op->kind == SC_SEND && op->timeout != CR_NO_WAIT))
                out[i].self_suspends = 1;
        }
        out[i].periodic = tk->period > 0;
        out[i].task.C = acc;
        out[i].task.T = tk->period ? tk->period : 0xFFFFFFFu;
        out[i].task.D = tk->deadline ? tk->deadline : out[i].task.T;
        out[i].task.prio = tk->prio;
    }
    unsigned ceil[SC_MAX_OBJS];
    analysis_ceilings(sc, ceil);
    for (unsigned i = 0; i < sc->ntasks; i++) {
        unsigned pi = sc->tasks[i].prio;
        uint32_t ceil_max = 0, sum_per_mutex = 0, sum_per_task = 0;
        int unbounded = 0, any_inherit_or_none = 0;
        for (unsigned m = 0; m < sc->nobjs; m++) {
            if (sc->objs[m].kind != SC_MUTEX || ceil[m] > pi)
                continue;
            uint32_t worst = 0;
            for (unsigned j = 0; j < sc->ntasks; j++) {
                if (sc->tasks[j].prio <= pi || !cs[j][m])
                    continue;
                if (cs[j][m] > worst)
                    worst = cs[j][m];
                if (sc->objs[m].protocol == CR_MUTEX_NONE)
                    for (unsigned k = 0; k < sc->ntasks; k++)
                        if (k != j && sc->tasks[k].prio > pi && sc->tasks[k].prio <= sc->tasks[j].prio)
                            unbounded = 1; /* a medium task can preempt the holder for as long as it
                                              likes, and one of the holder's priority can take slices */
            }
            if (sc->objs[m].protocol == CR_MUTEX_CEILING) {
                if (worst > ceil_max)
                    ceil_max = worst;
            } else {
                any_inherit_or_none = 1;
            }
            sum_per_mutex += worst;
        }
        for (unsigned j = 0; j < sc->ntasks; j++) {
            if (sc->tasks[j].prio <= pi)
                continue;
            uint32_t worst = 0;
            for (unsigned m = 0; m < sc->nobjs; m++)
                if (sc->objs[m].kind == SC_MUTEX && ceil[m] <= pi && cs[j][m] > worst)
                    worst = cs[j][m];
            sum_per_task += worst;
        }
        if (unbounded)
            out[i].task.B = RTA_UNBOUNDED;
        else if (!any_inherit_or_none)
            out[i].task.B = ceil_max; /* ceiling: at most one critical section of one lower task */
        else
            out[i].task.B = sum_per_mutex < sum_per_task ? sum_per_mutex : sum_per_task;
    }
    for (unsigned i = 0; i < sc->ntasks; i++) {
        out[i].applicable = out[i].periodic && !out[i].self_suspends;
        for (unsigned j = 0; j < sc->ntasks; j++)
            if (j != i && sc->tasks[j].prio <= sc->tasks[i].prio && (!out[j].periodic || out[j].self_suspends))
                out[i].applicable = 0;
    }
    rta_task tasks[SC_MAX_TASKS] = {0};
    uint64_t R[SC_MAX_TASKS] = {0};
    unsigned map[SC_MAX_TASKS], n = 0;
    for (unsigned i = 0; i < sc->ntasks; i++)
        if (out[i].periodic) {
            map[n] = i;
            tasks[n++] = out[i].task;
        }
    rta_analyse(tasks, n, R);
    for (unsigned k = 0; k < n; k++)
        out[map[k]].R = R[k];
}

/* ---- random task sets ---- */

static const uint32_t periods[] = {10, 20, 25, 40, 50, 100, 200};

/* Utilisations uniform on the simplex: sorted cut points of [0, U]. */
void rs_generate(cr_rng *rng, unsigned n, uint32_t util_permille, rta_task *out)
{
    uint32_t cut[SC_MAX_TASKS + 1];
    uint32_t total = util_permille * 1000u; /* parts per million */
    cut[0] = 0;
    for (unsigned i = 1; i < n; i++)
        cut[i] = cr_rng_below(rng, total + 1);
    cut[n] = total;
    for (unsigned i = 1; i < n; i++) /* insertion sort of the n-1 cut points */
        for (unsigned k = i; k > 1 && cut[k] < cut[k - 1]; k--) {
            uint32_t tmp = cut[k];
            cut[k] = cut[k - 1];
            cut[k - 1] = tmp;
        }
    for (unsigned i = 0; i < n; i++) {
        uint32_t T = periods[cr_rng_below(rng, sizeof periods / sizeof periods[0])];
        uint64_t u = cut[i + 1] - cut[i];
        uint32_t C = (uint32_t)((u * T + 500000u) / 1000000u);
        out[i].C = C ? C : 1;
        out[i].T = out[i].D = T;
        out[i].B = 0;
    }
    /* Rate-monotonic priorities 1..n, ties broken by index. */
    for (unsigned i = 0; i < n; i++) {
        unsigned rank = 1;
        for (unsigned j = 0; j < n; j++)
            if (out[j].T < out[i].T || (out[j].T == out[i].T && j < i))
                rank++;
        out[i].prio = rank;
    }
}

uint32_t rs_util_permille(const rta_task *t, unsigned n)
{
    uint64_t ppm = 0;
    for (unsigned i = 0; i < n; i++)
        ppm += (uint64_t)t[i].C * 1000000u / t[i].T;
    return (uint32_t)(ppm / 1000u);
}

static struct {
    const rta_task *t;
    cr_task tcb[SC_MAX_TASKS];
} RS;

static void rs_task(void *arg)
{
    unsigned i = (unsigned)(uintptr_t)arg;
    cr_tick prev = 0;
    for (uint32_t job = 0;; job++) {
        cr_trace_release(prev, job);
        cr_work_ticks(RS.t[i].C);
        cr_trace_done(job);
        cr_delay_until(&prev, RS.t[i].T);
    }
}

void rs_simulate(const rta_task *t, unsigned n, uint32_t horizon, uint64_t *first, uint64_t *worst, uint32_t *misses)
{
    static cr_trace_event ev[1 << 16];
    cr_config cfg;
    cr_config_default(&cfg);
    cfg.subticks_per_tick = 1;
    cr_kernel_init(&cfg);
    cr_trace_start(ev, sizeof ev / sizeof ev[0]);
    RS.t = t;
    uint64_t deadlines[CR_MAX_TASKS] = {0};
    for (unsigned i = 0; i < n; i++) {
        size_t size;
        void *stack = sc_stack(i, &size);
        cr_task_create(&RS.tcb[i], "rs", rs_task, (void *)(uintptr_t)i, t[i].prio, stack, size);
        deadlines[RS.tcb[i].id] = t[i].D;
    }
    cr_sim_run(horizon);
    cr_job_stats st[CR_MAX_TASKS];
    cr_analyse_jobs(cr_trace_events(), cr_trace_count(), deadlines, st, CR_MAX_TASKS);
    for (unsigned i = 0; i < n; i++) {
        const cr_job_stats *s = &st[RS.tcb[i].id];
        first[i] = s->first_response;
        worst[i] = s->max_response;
        /* Jobs whose deadline lies before the horizon but that never
         * completed (or never even started) are misses too. */
        uint32_t due = horizon > t[i].D ? (horizon - t[i].D - 1) / t[i].T + 1 : 0;
        misses[i] = s->misses + (s->completed < due ? due - s->completed : 0);
    }
    cr_trace_stop();
}
