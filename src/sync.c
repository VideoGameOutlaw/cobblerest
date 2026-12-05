/* Counting/binary semaphores and event groups. */
#include "kernel.h"

#include <string.h>

void cr_sem_init(cr_sem *s, const char *name, uint32_t initial, uint32_t max)
{
    memset(s, 0, sizeof *s);
    cr__list_init(&s->waiters);
    s->name = name;
    s->max = max ? max : 1;
    s->count = initial > s->max ? s->max : initial;
    cr__enter();
    s->id = cr__k.next_obj_id++;
    s->next_all = cr__k.all_sems;
    cr__k.all_sems = s;
    cr__exit();
}

int cr_sem_take(cr_sem *s, cr_tick timeout)
{
    if (!cr__may_block(timeout))
        return CR_EPERM;
    cr__enter();
    if (s->count > 0) {
        s->count--;
        cr__exit();
        return CR_OK;
    }
    if (timeout == CR_NO_WAIT) {
        cr__exit();
        return CR_WOULDBLOCK;
    }
    cr_task *cur = cr__k.current;
    cr__block_current(&s->waiters, timeout, CR_OBJ_SEM, s->id);
    cr__exit();
    return cur->wait_result;
}

/* Safe from simulated interrupts. A waiting task receives the unit directly. */
int cr_sem_give(cr_sem *s)
{
    int rc = CR_OK;
    cr__enter();
    if (!cr__list_empty(&s->waiters)) {
        cr__wake(CR_LINK_TASK(s->waiters.head.next), CR_OK);
        cr__resched();
    } else if (s->count < s->max) {
        s->count++;
    } else {
        rc = CR_EFULL;
    }
    cr__exit();
    return rc;
}

void cr_event_init(cr_event *e, const char *name)
{
    memset(e, 0, sizeof *e);
    cr__list_init(&e->waiters);
    e->name = name;
    cr__enter();
    e->id = cr__k.next_obj_id++;
    e->next_all = cr__k.all_events;
    cr__k.all_events = e;
    cr__exit();
}

static int satisfied(uint32_t have, uint32_t want, uint32_t opts)
{
    return (opts & CR_EV_ALL) ? (have & want) == want : (have & want) != 0;
}

/* Wakes every waiter the new bits satisfy, in priority order; bits that
 * waiters asked to clear are cleared only after all waiters were checked. */
int cr_event_set(cr_event *e, uint32_t bits)
{
    cr__enter();
    e->bits |= bits;
    uint32_t clear = 0;
    cr_node *n = e->waiters.head.next;
    while (n != &e->waiters.head) {
        cr_node *next = n->next;
        cr_task *t = CR_LINK_TASK(n);
        if (satisfied(e->bits, t->ev_bits, t->ev_opts)) {
            t->ev_result = e->bits;
            if (t->ev_opts & CR_EV_CLEAR)
                clear |= t->ev_bits;
            cr__wake(t, CR_OK);
        }
        n = next;
    }
    e->bits &= ~clear;
    cr__resched();
    cr__exit();
    return CR_OK;
}

int cr_event_clear(cr_event *e, uint32_t bits)
{
    cr__enter();
    e->bits &= ~bits;
    cr__exit();
    return CR_OK;
}

int cr_event_wait(cr_event *e, uint32_t bits, uint32_t opts, cr_tick timeout, uint32_t *out)
{
    if (bits == 0)
        return CR_EINVAL;
    if (!cr__may_block(timeout))
        return CR_EPERM;
    cr__enter();
    if (satisfied(e->bits, bits, opts)) {
        if (out)
            *out = e->bits;
        if (opts & CR_EV_CLEAR)
            e->bits &= ~bits;
        cr__exit();
        return CR_OK;
    }
    if (timeout == CR_NO_WAIT) {
        if (out)
            *out = e->bits;
        cr__exit();
        return CR_WOULDBLOCK;
    }
    cr_task *cur = cr__k.current;
    cur->ev_bits = bits;
    cur->ev_opts = opts;
    cur->ev_result = 0;
    cr__block_current(&e->waiters, timeout, CR_OBJ_EVENT, e->id);
    cr__exit();
    if (out)
        *out = cur->wait_result == CR_OK ? cur->ev_result : e->bits;
    return cur->wait_result;
}
