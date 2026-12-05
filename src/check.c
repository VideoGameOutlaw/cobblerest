/* Kernel invariant checker. It recomputes everything from first principles
 * and never trusts cached state. */
#include "kernel.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int fail(char *msg, size_t len, const char *fmt, ...)
{
    if (msg && len) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(msg, len, fmt, ap);
        va_end(ap);
    }
    return -1;
}

/* Counts list membership per task id and checks list links. */
static int scan_list(const cr_list *l, unsigned char *seen, int sorted_by_prio, const char *what, char *msg,
                     size_t len)
{
    const cr_node *n = l->head.next;
    int last = -1;
    unsigned guard = 0;
    while (n != &l->head) {
        if (!n || n->prev->next != n || n->next->prev != n)
            return fail(msg, len, "%s: broken links", what);
        const cr_task *t = CR_LINK_TASK(n);
        if (t->id >= CR_MAX_TASKS)
            return fail(msg, len, "%s: bad task id", what);
        seen[t->id]++;
        if (sorted_by_prio && (int)t->prio < last)
            return fail(msg, len, "%s: waiter %s (prio %u) after prio %d", what, t->name, t->prio, last);
        last = t->prio;
        if (++guard > CR_MAX_TASKS)
            return fail(msg, len, "%s: cycle", what);
        n = n->next;
    }
    return 0;
}

static int check_waitlist(const cr_list *l, const void *owner_list, unsigned char *seen, const char *what,
                          char *msg, size_t len)
{
    if (scan_list(l, seen, 1, what, msg, len))
        return -1;
    for (const cr_node *n = l->head.next; n != &l->head; n = n->next) {
        const cr_task *t = CR_LINK_TASK(n);
        if (t->state != CR_TASK_BLOCKED || t->wait_list != owner_list)
            return fail(msg, len, "%s: %s is listed but not blocked on it", what, t->name);
    }
    return 0;
}

int cr_check_invariants(char *msg, size_t len)
{
    const cr_kernel *k = &cr__k;
    unsigned char seen[CR_MAX_TASKS];
    memset(seen, 0, sizeof seen);

    /* Ready queue: bitmap matches the lists, tasks sit at their priority. */
    for (unsigned p = 0; p < CR_NUM_PRIO; p++) {
        int nonempty = !cr__list_empty(&k->ready[p]);
        if (nonempty != (int)((k->bitmap >> p) & 1u))
            return fail(msg, len, "bitmap bit %u is %u but list is %s", p, (k->bitmap >> p) & 1u,
                        nonempty ? "non-empty" : "empty");
        if (scan_list(&k->ready[p], seen, 0, "ready", msg, len))
            return -1;
        for (const cr_node *n = k->ready[p].head.next; n != &k->ready[p].head; n = n->next) {
            const cr_task *t = CR_LINK_TASK(n);
            if (t->state != CR_TASK_READY || t->prio != p)
                return fail(msg, len, "ready[%u] holds %s with state %u prio %u", p, t->name, t->state, t->prio);
        }
    }

    /* Wait lists of every object, sorted by priority. */
    for (const cr_mutex *m = k->all_mutexes; m; m = m->next_all) {
        if (check_waitlist(&m->waiters, &m->waiters, seen, "mutex", msg, len))
            return -1;
        if (!m->owner && (m->depth || !cr__list_empty(&m->waiters)))
            return fail(msg, len, "mutex %s: free but has depth or waiters", m->name);
        if (m->owner) {
            int found = 0;
            for (const cr_mutex *h = m->owner->held; h; h = h->next_held)
                found += h == m;
            if (found != 1)
                return fail(msg, len, "mutex %s: owner %s holds it %d times", m->name, m->owner->name, found);
            if (m->owner->state == CR_TASK_DEAD)
                return fail(msg, len, "mutex %s: owner is dead", m->name);
        }
        for (const cr_node *n = m->waiters.head.next; n != &m->waiters.head; n = n->next)
            if (CR_LINK_TASK(n)->wait_mutex != m)
                return fail(msg, len, "mutex %s: waiter without wait_mutex", m->name);
    }
    for (const cr_sem *s = k->all_sems; s; s = s->next_all) {
        if (check_waitlist(&s->waiters, &s->waiters, seen, "semaphore", msg, len))
            return -1;
        if (s->count > s->max || (s->count > 0 && !cr__list_empty(&s->waiters)))
            return fail(msg, len, "semaphore %s: count %u with waiters", s->name, s->count);
    }
    for (const cr_queue *q = k->all_queues; q; q = q->next_all) {
        if (check_waitlist(&q->senders, &q->senders, seen, "queue senders", msg, len) ||
            check_waitlist(&q->receivers, &q->receivers, seen, "queue receivers", msg, len))
            return -1;
        if (q->count > q->cap || (q->count > 0 && !cr__list_empty(&q->receivers)) ||
            (q->count < q->cap && !cr__list_empty(&q->senders)))
            return fail(msg, len, "queue %s: count %u/%u inconsistent with waiters", q->name, q->count, q->cap);
    }
    for (const cr_event *e = k->all_events; e; e = e->next_all) {
        if (check_waitlist(&e->waiters, &e->waiters, seen, "event", msg, len))
            return -1;
        for (const cr_node *n = e->waiters.head.next; n != &e->waiters.head; n = n->next) {
            const cr_task *t = CR_LINK_TASK(n);
            uint32_t have = e->bits & t->ev_bits;
            if ((t->ev_opts & CR_EV_ALL) ? have == t->ev_bits : have != 0)
                return fail(msg, len, "event %s: waiter %s is satisfied but still waiting", e->name, t->name);
        }
    }

    /* Timeout list: sorted by distance from now, holds exactly the timed tasks. */
    unsigned char timed[CR_MAX_TASKS];
    memset(timed, 0, sizeof timed);
    cr_tick last = 0;
    for (const cr_node *n = k->timeouts.head.next; n != &k->timeouts.head; n = n->next) {
        const cr_task *t = CR_TLINK_TASK(n);
        cr_tick d = cr__ticks_until(k->tick, t->wake_tick);
        if (d >= 0x80000000u || d < last)
            return fail(msg, len, "timeout list out of order at %s", t->name);
        last = d;
        timed[t->id]++;
    }

    /* Every task: exactly one list that matches its state; priority correct. */
    for (const cr_task *t = k->all_tasks; t; t = t->next_all) {
        unsigned want = t->state == CR_TASK_READY || t->state == CR_TASK_BLOCKED;
        if (seen[t->id] != want)
            return fail(msg, len, "task %s (state %u) is on %u lists", t->name, t->state, seen[t->id]);
        if (timed[t->id] != t->timed)
            return fail(msg, len, "task %s: timed flag %u but on timeout list %u times", t->name, t->timed,
                        timed[t->id]);
        if (t->state == CR_TASK_DELAYED && !t->timed)
            return fail(msg, len, "task %s delayed without a timeout", t->name);
        if (t->state != CR_TASK_BLOCKED && (t->wait_list || t->wait_mutex))
            return fail(msg, len, "task %s not blocked but has a wait list", t->name);
        uint8_t eff = t->base_prio;
        for (const cr_mutex *m = t->held; m; m = m->next_held) {
            if (m->owner != t)
                return fail(msg, len, "task %s lists mutex %s it does not own", t->name, m->name);
            if (m->protocol == CR_MUTEX_CEILING && m->ceiling < eff)
                eff = m->ceiling;
            if (m->protocol == CR_MUTEX_INHERIT)
                for (const cr_node *n = m->waiters.head.next; n != &m->waiters.head; n = n->next)
                    if (CR_LINK_TASK(n)->prio < eff)
                        eff = CR_LINK_TASK(n)->prio;
        }
        if (t->state != CR_TASK_DEAD && eff != t->prio)
            return fail(msg, len, "task %s has priority %u, expected %u", t->name, t->prio, eff);
    }

    /* The running task is the first of the highest non-empty priority level. */
    if (k->started && cr_port_nesting() == 0 && !cr_port_in_isr() && !cr_port_switch_pending() &&
        k->current != cr__highest())
        return fail(msg, len, "running %s but %s should run", k->current ? k->current->name : "none",
                    cr__highest() ? cr__highest()->name : "none");
    return 0;
}
