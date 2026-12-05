/* Scenario file parser and runner. See the files in examples/ for the format. */
#include "sim.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

static _Alignas(16) unsigned char stacks[SC_MAX_TASKS][64 * 1024];

void *sc_stack(unsigned i, size_t *size)
{
    *size = sizeof stacks[0];
    return stacks[i % SC_MAX_TASKS];
}

/* ---- parser ---- */

typedef struct {
    char *tok[48];
    int n;
} toks;

static void split(char *s, toks *t)
{
    t->n = 0;
    while (*s && t->n < 48) {
        while (*s && isspace((unsigned char)*s))
            s++;
        if (!*s)
            break;
        t->tok[t->n++] = s;
        while (*s && !isspace((unsigned char)*s))
            s++;
        if (*s)
            *s++ = '\0';
    }
}

static int perr(char *err, size_t len, int line, const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    snprintf(err, len, "line %d: %s", line, buf);
    return -1;
}

static int num(const char *s, uint32_t *out)
{
    char *end;
    unsigned long long v = strtoull(s, &end, 0);
    if (end == s || *end || v > 0xFFFFFFFFull)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

static int find_obj(const sc_scenario *sc, const char *name, unsigned kind)
{
    for (unsigned i = 0; i < sc->nobjs; i++)
        if (sc->objs[i].kind == kind && strcmp(sc->objs[i].name, name) == 0)
            return (int)i;
    return -1;
}

static int parse_op(sc_scenario *sc, char *text, sc_op *op, int isr, char *err, size_t len, int line)
{
    static const char *const names[] = {"work", "lock", "unlock", "take", "give", "send",
                                        "recv", "delay", "set", "clear", "wait"};
    static const int objkind[] = {-1, SC_MUTEX, SC_MUTEX, SC_SEM, SC_SEM, SC_QUEUE,
                                  SC_QUEUE, -1, SC_EVENT, SC_EVENT, SC_EVENT};
    toks t;
    split(text, &t);
    if (t.n == 0)
        return perr(err, len, line, "empty operation");
    memset(op, 0, sizeof *op);
    op->timeout = CR_FOREVER;
    int k = -1;
    for (int i = 0; i < 11; i++)
        if (strcmp(t.tok[0], names[i]) == 0)
            k = i;
    if (k < 0)
        return perr(err, len, line, "unknown operation '%s'", t.tok[0]);
    op->kind = (uint8_t)k;
    if (isr && k != SC_GIVE && k != SC_SEND && k != SC_SET && k != SC_CLEAR)
        return perr(err, len, line, "'%s' is not allowed in an interrupt", t.tok[0]);
    int a = 1;
    if (objkind[k] >= 0) {
        if (t.n < 2)
            return perr(err, len, line, "'%s' needs an object", t.tok[0]);
        int o = find_obj(sc, t.tok[1], (unsigned)objkind[k]);
        if (o < 0)
            return perr(err, len, line, "unknown object '%s'", t.tok[1]);
        op->obj = (uint8_t)o;
        a = 2;
    }
    if (k == SC_WORK || k == SC_DELAY || k == SC_SET || k == SC_CLEAR || k == SC_WAIT) {
        if (a >= t.n)
            return perr(err, len, line, "'%s' needs a number", t.tok[0]);
        char *dash = k == SC_WORK ? strchr(t.tok[a], '-') : NULL;
        if (dash)
            *dash = '\0';
        if (num(t.tok[a], &op->n) || (dash && num(dash + 1, &op->n2)))
            return perr(err, len, line, "bad number");
        if (!dash)
            op->n2 = op->n;
        if (op->n2 < op->n)
            return perr(err, len, line, "empty work range");
        a++;
    }
    for (; a < t.n; a++) {
        if (k == SC_WAIT && strcmp(t.tok[a], "all") == 0)
            op->all = 1;
        else if (k == SC_WAIT && strcmp(t.tok[a], "any") == 0)
            op->all = 0;
        else if (k == SC_WAIT && strcmp(t.tok[a], "clear") == 0)
            op->clear = 1;
        else if ((k == SC_LOCK || k == SC_TAKE || k == SC_SEND || k == SC_RECV || k == SC_WAIT) &&
                 num(t.tok[a], &op->timeout) == 0)
            ;
        else
            return perr(err, len, line, "unexpected '%s'", t.tok[a]);
    }
    if (isr)
        op->timeout = CR_NO_WAIT;
    return 0;
}

static int parse_ops(sc_scenario *sc, char *text, sc_op *ops, unsigned *nops, unsigned max, int isr, char *err,
                     size_t len, int line)
{
    *nops = 0;
    char *save = text;
    while (save) {
        char *comma = strchr(save, ',');
        if (comma)
            *comma = '\0';
        if (*nops >= max)
            return perr(err, len, line, "too many operations");
        if (parse_op(sc, save, &ops[*nops], isr, err, len, line))
            return -1;
        (*nops)++;
        save = comma ? comma + 1 : NULL;
    }
    return 0;
}

int sc_parse(const char *text, sc_scenario *sc, char *err, size_t len)
{
    memset(sc, 0, sizeof *sc);
    strcpy(sc->name, "scenario");
    sc->ticks = 200;
    sc->spt = 10;
    char linebuf[1024];
    int line = 0;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t l = nl ? (size_t)(nl - p) : strlen(p);
        line++;
        if (l >= sizeof linebuf)
            return perr(err, len, line, "line too long");
        memcpy(linebuf, p, l);
        linebuf[l] = '\0';
        p += l + (nl ? 1 : 0);
        char *hash = strchr(linebuf, '#');
        if (hash)
            *hash = '\0';
        char *colon = strchr(linebuf, ':');
        if (colon)
            *colon++ = '\0';
        toks t;
        split(linebuf, &t);
        if (t.n == 0)
            continue;
        const char *kw = t.tok[0];
        uint32_t v = 0;
        if (!strcmp(kw, "name") && t.n == 2) {
            snprintf(sc->name, sizeof sc->name, "%s", t.tok[1]);
        } else if ((!strcmp(kw, "ticks") || !strcmp(kw, "subticks") || !strcmp(kw, "slice") ||
                    !strcmp(kw, "start_tick")) && t.n == 2) {
            if (num(t.tok[1], &v))
                return perr(err, len, line, "bad number '%s'", t.tok[1]);
            if (!strcmp(kw, "ticks"))
                sc->ticks = v;
            else if (!strcmp(kw, "subticks"))
                sc->spt = v ? v : 1;
            else if (!strcmp(kw, "slice"))
                sc->slice = v;
            else
                sc->start_tick = v;
        } else if (!strcmp(kw, "tickless") && t.n == 2) {
            sc->tickless = !strcmp(t.tok[1], "on");
        } else if (!strcmp(kw, "mutex") || !strcmp(kw, "sem") || !strcmp(kw, "queue") || !strcmp(kw, "event")) {
            if (sc->nobjs >= SC_MAX_OBJS || t.n < 2 || strlen(t.tok[1]) >= SC_NAME)
                return perr(err, len, line, "bad object declaration");
            sc_object *o = &sc->objs[sc->nobjs];
            snprintf(o->name, sizeof o->name, "%s", t.tok[1]);
            if (!strcmp(kw, "mutex")) {
                o->kind = SC_MUTEX;
                const char *proto = t.n > 2 ? t.tok[2] : "inherit";
                o->protocol = !strcmp(proto, "none") ? CR_MUTEX_NONE
                              : !strcmp(proto, "ceiling") ? CR_MUTEX_CEILING
                              : !strcmp(proto, "inherit") ? CR_MUTEX_INHERIT
                                                          : 99;
                if (o->protocol == 99)
                    return perr(err, len, line, "protocol must be none, inherit or ceiling");
                if (t.n > 3) {
                    if (num(t.tok[3], &v) || v >= CR_NUM_PRIO)
                        return perr(err, len, line, "bad ceiling");
                    o->ceiling = v;
                    o->ceiling_set = 1;
                }
            } else if (!strcmp(kw, "sem")) {
                o->kind = SC_SEM;
                if (t.n != 4 || num(t.tok[2], &o->init) || num(t.tok[3], &o->max))
                    return perr(err, len, line, "sem NAME INITIAL MAX");
            } else if (!strcmp(kw, "queue")) {
                o->kind = SC_QUEUE;
                if (t.n != 3 || num(t.tok[2], &o->cap) || o->cap > 64)
                    return perr(err, len, line, "queue NAME CAPACITY (at most 64)");
            } else {
                o->kind = SC_EVENT;
            }
            sc->nobjs++;
        } else if (!strcmp(kw, "task")) {
            if (sc->ntasks >= SC_MAX_TASKS || t.n < 2 || !colon || strlen(t.tok[1]) >= SC_NAME)
                return perr(err, len, line, "task NAME prio P [period T] [offset O] [deadline D] [jobs N] : ops");
            sc_task *tk = &sc->tasks[sc->ntasks];
            snprintf(tk->name, sizeof tk->name, "%s", t.tok[1]);
            tk->prio = 1000;
            for (int a = 2; a + 1 < t.n; a += 2) {
                if (num(t.tok[a + 1], &v))
                    return perr(err, len, line, "bad number '%s'", t.tok[a + 1]);
                if (!strcmp(t.tok[a], "prio"))
                    tk->prio = v;
                else if (!strcmp(t.tok[a], "period"))
                    tk->period = v;
                else if (!strcmp(t.tok[a], "offset"))
                    tk->offset = v;
                else if (!strcmp(t.tok[a], "deadline"))
                    tk->deadline = v;
                else if (!strcmp(t.tok[a], "jobs"))
                    tk->jobs = v;
                else
                    return perr(err, len, line, "unknown task field '%s'", t.tok[a]);
            }
            if (t.n % 2)
                return perr(err, len, line, "task fields come in pairs");
            if (tk->prio == 0 || tk->prio >= CR_PRIO_IDLE)
                return perr(err, len, line, "prio must be 1..30 (0 is the timer task)");
            if (!tk->deadline)
                tk->deadline = tk->period;
            if (parse_ops(sc, colon, tk->ops, &tk->nops, SC_MAX_OPS, 0, err, len, line))
                return -1;
            sc->ntasks++;
        } else if (!strcmp(kw, "irq") || !strcmp(kw, "random_irq")) {
            if (sc->nirqs >= SC_MAX_IRQS || !colon)
                return perr(err, len, line, "irq at T [every P] : ops   or   random_irq GAP : ops");
            sc_irq *q = &sc->irqs[sc->nirqs];
            if (!strcmp(kw, "random_irq")) {
                if (t.n != 2 || num(t.tok[1], &q->random_gap) || !q->random_gap)
                    return perr(err, len, line, "random_irq MEAN_GAP_SUBTICKS : ops");
            } else {
                for (int a = 1; a + 1 < t.n; a += 2) {
                    if (num(t.tok[a + 1], &v))
                        return perr(err, len, line, "bad number");
                    if (!strcmp(t.tok[a], "at"))
                        q->at = v;
                    else if (!strcmp(t.tok[a], "every"))
                        q->every = v;
                    else
                        return perr(err, len, line, "unknown irq field '%s'", t.tok[a]);
                }
            }
            if (parse_ops(sc, colon, q->ops, &q->nops, 8, 1, err, len, line))
                return -1;
            sc->nirqs++;
        } else {
            return perr(err, len, line, "unknown or malformed line '%s'", kw);
        }
    }
    if (sc->ntasks == 0)
        return perr(err, len, line, "no tasks");
    return 0;
}

int sc_parse_file(const char *path, sc_scenario *out, char *err, size_t len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err, len, "cannot open %s", path);
        return -1;
    }
    static char text[65536];
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = '\0';
    return sc_parse(text, out, err, len);
}

/* ---- runner ---- */

static struct {
    const sc_scenario *sc;
    sc_result *res;
    cr_task tasks[SC_MAX_TASKS];
    cr_mutex mutex[SC_MAX_OBJS];
    cr_sem sem[SC_MAX_OBJS];
    cr_queue queue[SC_MAX_OBJS];
    cr_event event[SC_MAX_OBJS];
    uint32_t qbuf[SC_MAX_OBJS][64];
    cr_rng rng[SC_MAX_TASKS + 1]; /* the last slot belongs to interrupts */
    uint32_t irq_value;
} R;

static void exec_op(unsigned slot, const sc_op *op, uint32_t job)
{
    int rc = CR_OK;
    uint32_t value = job, got;
    switch (op->kind) {
    case SC_WORK: {
        uint32_t w = op->n;
        if (op->n2 > op->n)
            w += cr_rng_below(&R.rng[slot], op->n2 - op->n + 1);
        cr_work_ticks(w);
        break;
    }
    case SC_LOCK: rc = cr_mutex_lock(&R.mutex[op->obj], op->timeout); break;
    case SC_UNLOCK: rc = cr_mutex_unlock(&R.mutex[op->obj]); break;
    case SC_TAKE: rc = cr_sem_take(&R.sem[op->obj], op->timeout); break;
    case SC_GIVE: rc = cr_sem_give(&R.sem[op->obj]); break;
    case SC_SEND: rc = cr_queue_send(&R.queue[op->obj], &value, op->timeout); break;
    case SC_RECV: rc = cr_queue_recv(&R.queue[op->obj], &got, op->timeout); break;
    case SC_DELAY: rc = cr_delay(op->n); break;
    case SC_SET: rc = cr_event_set(&R.event[op->obj], op->n); break;
    case SC_CLEAR: rc = cr_event_clear(&R.event[op->obj], op->n); break;
    case SC_WAIT:
        rc = cr_event_wait(&R.event[op->obj], op->n, (op->all ? CR_EV_ALL : 0u) | (op->clear ? CR_EV_CLEAR : 0u),
                           op->timeout, &got);
        break;
    default: break;
    }
    if (rc == CR_TIMEOUT && slot < SC_MAX_TASKS)
        R.res->timeouts[slot]++;
}

static void task_main(void *arg)
{
    unsigned slot = (unsigned)(uintptr_t)arg;
    const sc_task *tk = &R.sc->tasks[slot];
    cr_tick prev = R.sc->start_tick;
    if (tk->offset)
        cr_delay_until(&prev, tk->offset);
    /* Periodic tasks run `jobs` jobs (0 = forever); others run `jobs` jobs
     * back to back (default 1), each released when it starts. */
    for (uint32_t job = 0;; job++) {
        cr_trace_release(tk->period ? prev : cr_now(), job);
        for (unsigned i = 0; i < tk->nops; i++)
            exec_op(slot, &tk->ops[i], job);
        cr_trace_done(job);
        if (tk->period ? (tk->jobs && job + 1 >= tk->jobs) : job + 1 >= (tk->jobs ? tk->jobs : 1))
            break;
        if (tk->period)
            cr_delay_until(&prev, tk->period);
    }
}

static void irq_main(void *arg)
{
    const sc_irq *q = arg;
    for (unsigned i = 0; i < q->nops; i++)
        exec_op(SC_MAX_TASKS, &q->ops[i], R.irq_value++);
    if (q->every && !q->random_gap)
        cr_sim_irq_at(cr_sim_now() + (uint64_t)q->every * R.sc->spt, irq_main, arg);
}

void sc_run(const sc_scenario *sc, uint64_t seed, cr_trace_event *buf, size_t cap, sc_result *res)
{
    memset(&R, 0, sizeof R);
    memset(res, 0, sizeof *res);
    R.sc = sc;
    R.res = res;
    cr_config cfg;
    cr_config_default(&cfg);
    cfg.subticks_per_tick = sc->spt;
    cfg.time_slice = sc->slice;
    cfg.tickless = sc->tickless;
    cfg.start_tick = sc->start_tick;
    cr_kernel_init(&cfg);
    cr_trace_start(buf, cap);
    for (unsigned i = 0; i < sc->nobjs; i++) {
        const sc_object *o = &sc->objs[i];
        if (o->kind == SC_MUTEX) {
            unsigned ceiling = o->ceiling;
            if (!o->ceiling_set) {
                ceiling = CR_PRIO_IDLE;
                for (unsigned t = 0; t < sc->ntasks; t++)
                    for (unsigned k = 0; k < sc->tasks[t].nops; k++)
                        if (sc->tasks[t].ops[k].kind == SC_LOCK && sc->tasks[t].ops[k].obj == i &&
                            sc->tasks[t].prio < ceiling)
                            ceiling = sc->tasks[t].prio;
            }
            cr_mutex_init(&R.mutex[i], o->name, o->protocol, ceiling);
        } else if (o->kind == SC_SEM) {
            cr_sem_init(&R.sem[i], o->name, o->init, o->max);
        } else if (o->kind == SC_QUEUE) {
            cr_queue_init(&R.queue[i], o->name, R.qbuf[i], sizeof(uint32_t), o->cap);
        } else {
            cr_event_init(&R.event[i], o->name);
        }
    }
    for (unsigned i = 0; i < sc->ntasks; i++) {
        size_t size;
        void *stack = sc_stack(i, &size);
        R.rng[i].s = seed * 0x100000001b3ull + i;
        cr_task_create(&R.tasks[i], sc->tasks[i].name, task_main, (void *)(uintptr_t)i, sc->tasks[i].prio, stack,
                       size);
        res->task_id[i] = R.tasks[i].id;
    }
    for (unsigned i = 0; i < sc->nirqs; i++) {
        const sc_irq *q = &sc->irqs[i];
        if (q->random_gap)
            cr_sim_random_irq(q->random_gap, seed ^ 0x5DEECE66Dull, irq_main, (void *)(uintptr_t)q);
        else
            cr_sim_irq_at((uint64_t)q->at * sc->spt, irq_main, (void *)(uintptr_t)q);
    }
    cr_sim_run(sc->ticks);
    cr_trace_stop();
    uint64_t deadlines[CR_MAX_TASKS] = {0};
    for (unsigned i = 0; i < sc->ntasks; i++)
        deadlines[res->task_id[i]] = (uint64_t)sc->tasks[i].deadline * sc->spt;
    cr_job_stats all[CR_MAX_TASKS];
    cr_analyse_jobs(cr_trace_events(), cr_trace_count(), deadlines, all, CR_MAX_TASKS);
    for (unsigned i = 0; i < sc->ntasks; i++)
        res->stats[i] = all[res->task_id[i]];
    res->hash = cr_trace_hash();
    res->events = cr_trace_count();
    res->dropped = cr_trace_dropped();
    res->kstats = cr_kernel_get_stats();
}
