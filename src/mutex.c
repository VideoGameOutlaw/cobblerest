/* Mutexes with transitive priority inheritance or the immediate priority
 * ceiling protocol. The effective priority of a task is always recomputed
 * from its base priority and the mutexes it still holds. */
#include "kernel.h"

#include <string.h>

void cr_mutex_init(cr_mutex *m, const char *name, unsigned protocol, unsigned ceiling)
{
    memset(m, 0, sizeof *m);
    cr__list_init(&m->waiters);
    m->name = name;
    m->protocol = (uint8_t)(protocol <= CR_MUTEX_CEILING ? protocol : CR_MUTEX_NONE);
    m->ceiling = (uint8_t)(ceiling < CR_NUM_PRIO ? ceiling : 0);
    cr__enter();
    m->id = cr__k.next_obj_id++;
    m->next_all = cr__k.all_mutexes;
    cr__k.all_mutexes = m;
    cr__exit();
}

uint8_t cr__effective_prio(const cr_task *t)
{
    uint8_t p = t->base_prio;
    for (const cr_mutex *m = t->held; m; m = m->next_held) {
        if (m->protocol == CR_MUTEX_CEILING) {
            if (m->ceiling < p)
                p = m->ceiling;
        } else if (m->protocol == CR_MUTEX_INHERIT && !cr__list_empty(&m->waiters)) {
            uint8_t q = CR_LINK_TASK(m->waiters.head.next)->prio;
            if (q < p)
                p = q;
        }
    }
    return p;
}

void cr__set_prio(cr_task *t, uint8_t p)
{
    if (t->prio == p)
        return;
    cr__trace(CR_TR_PRIO, t->id, t->prio, p);
    if (t->state == CR_TASK_READY) {
        cr__ready_remove(t);
        t->prio = p;
        cr__ready_add(t, t == cr__k.current);
    } else if (t->state == CR_TASK_BLOCKED && t->wait_list) {
        cr__unlink(&t->link);
        t->prio = p;
        cr__wait_insert(t->wait_list, t);
    } else {
        t->prio = p;
    }
}

/* Recomputes t's priority and follows the chain of mutex owners that t
 * (transitively) waits for. */
void cr__prio_update(cr_task *t)
{
    for (unsigned hops = 0; t && hops < CR_MAX_TASKS; hops++) {
        uint8_t p = cr__effective_prio(t);
        if (p == t->prio)
            break;
        cr__set_prio(t, p);
        t = (t->state == CR_TASK_BLOCKED && t->wait_mutex) ? t->wait_mutex->owner : NULL;
    }
}

static void grant(cr_mutex *m, cr_task *t)
{
    m->owner = t;
    m->depth = 1;
    m->next_held = t->held;
    t->held = m;
    cr__trace(CR_TR_LOCK, t->id, m->id, 0);
    cr__prio_update(t);
}

int cr_mutex_lock(cr_mutex *m, cr_tick timeout)
{
    if (cr_port_in_isr())
        return CR_EPERM;
    if (!cr__may_block(timeout))
        return CR_EPERM;
    cr_task *cur = cr__k.current;
    cr__enter();
    /* Checked whether or not the mutex is free: a task above the ceiling
     * must not queue up and be handed the mutex by a later unlock. */
    if (m->protocol == CR_MUTEX_CEILING && cur->base_prio < m->ceiling) {
        cr__exit();
        return CR_ECEILING;
    }
    if (!m->owner) {
        grant(m, cur);
        cr__resched();
        cr__exit();
        return CR_OK;
    }
    if (m->owner == cur) {
        m->depth++;
        cr__exit();
        return CR_OK;
    }
    if (timeout == CR_NO_WAIT) {
        cr__exit();
        return CR_WOULDBLOCK;
    }
    /* Refuse to close a cycle of owners waiting on each other. */
    cr_task *o = m->owner;
    for (unsigned hops = 0; o && hops < CR_MAX_TASKS; hops++) {
        if (o == cur) {
            cr__exit();
            return CR_EDEADLK;
        }
        o = (o->state == CR_TASK_BLOCKED && o->wait_mutex) ? o->wait_mutex->owner : NULL;
    }
    cur->wait_mutex = m;
    cr__block_current(&m->waiters, timeout, CR_OBJ_MUTEX, m->id);
    if (m->protocol == CR_MUTEX_INHERIT)
        cr__prio_update(m->owner);
    cr__exit();
    return cur->wait_result;
}

int cr_mutex_unlock(cr_mutex *m)
{
    cr_task *cur = cr__k.current;
    if (cr_port_in_isr())
        return CR_EPERM;
    cr__enter();
    if (m->owner != cur) {
        cr__exit();
        return CR_EPERM;
    }
    if (--m->depth > 0) {
        cr__exit();
        return CR_OK;
    }
    for (cr_mutex **pp = &cur->held; *pp; pp = &(*pp)->next_held) {
        if (*pp == m) {
            *pp = m->next_held;
            break;
        }
    }
    m->next_held = NULL;
    m->owner = NULL;
    cr__trace(CR_TR_UNLOCK, cur->id, m->id, 0);
    if (!cr__list_empty(&m->waiters)) {
        cr_task *w = CR_LINK_TASK(m->waiters.head.next);
        cr__wake(w, CR_OK);
        grant(m, w);
    }
    cr__prio_update(cur);
    cr__resched();
    cr__exit();
    return CR_OK;
}
