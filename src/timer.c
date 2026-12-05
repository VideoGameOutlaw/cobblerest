/* Software timers. Callbacks run in the timer service task, which sleeps on
 * an internal semaphore until the nearest expiry or until the list changes. */
#include "kernel.h"

#include <string.h>

void cr__timers_reset(void) { cr__list_init(&cr__k.timers); }

void cr_timer_init(cr_timer *t, const char *name, cr_timer_fn fn, void *arg)
{
    memset(t, 0, sizeof *t);
    t->name = name;
    t->fn = fn;
    t->arg = arg;
}

static void insert(cr_timer *t)
{
    cr_tick dist = cr__ticks_until(cr__k.tick, t->expiry);
    cr_node *n = cr__k.timers.head.next;
    while (n != &cr__k.timers.head &&
           cr__ticks_until(cr__k.tick, CR_CONTAINER(n, cr_timer, link)->expiry) <= dist)
        n = n->next;
    cr__insert_before(n, &t->link);
    t->active = 1;
}

int cr_timer_start(cr_timer *t, cr_tick delay, uint32_t period)
{
    if (!t->fn || delay >= 0x80000000u || period >= 0x80000000u)
        return CR_EINVAL;
    cr__enter();
    if (t->active)
        cr__unlink(&t->link);
    t->expiry = cr__k.tick + delay;
    t->period = period;
    insert(t);
    cr__exit();
    cr_sem_give(&cr__k.timer_wakeup); /* CR_EFULL just means a wake-up is pending */
    return CR_OK;
}

int cr_timer_stop(cr_timer *t)
{
    cr__enter();
    if (t->active) {
        cr__unlink(&t->link);
        t->active = 0;
    }
    cr__exit();
    return CR_OK;
}

void cr__timer_service(void *arg)
{
    (void)arg;
    for (;;) {
        cr__enter();
        while (!cr__list_empty(&cr__k.timers)) {
            cr_timer *t = CR_CONTAINER(cr__k.timers.head.next, cr_timer, link);
            if (!cr__tick_reached(cr__k.tick, t->expiry))
                break;
            cr__unlink(&t->link);
            t->active = 0;
            if (t->period) {
                t->expiry += t->period; /* no drift: next expiry from the nominal one */
                insert(t);
            }
            t->fired++;
            cr__exit();
            t->fn(t, t->arg);
            cr__enter();
        }
        /* Sleep in the same critical section that computed the wait, so a
         * tick or a cr_timer_start from an interrupt cannot slip in between
         * and leave the task sleeping on a stale distance. */
        if (cr__k.timer_wakeup.count > 0) {
            cr__k.timer_wakeup.count--;
        } else {
            cr_tick wait = CR_FOREVER;
            if (!cr__list_empty(&cr__k.timers))
                wait = cr__ticks_until(cr__k.tick, CR_CONTAINER(cr__k.timers.head.next, cr_timer, link)->expiry);
            cr__block_current(&cr__k.timer_wakeup.waiters, wait, CR_OBJ_SEM, cr__k.timer_wakeup.id);
        }
        cr__exit();
    }
}
