/* Scheduler core: O(1) ready queue, tasks, ticks, delays and time slicing. */
#include "kernel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

cr_kernel cr__k;

static cr_task idle_tcb, timer_tcb;
#ifndef CR_SYSTEM_STACK_SIZE
#define CR_SYSTEM_STACK_SIZE (64 * 1024) /* idle and timer tasks; small targets override it */
#endif
static _Alignas(16) unsigned char idle_stack[CR_SYSTEM_STACK_SIZE];
static _Alignas(16) unsigned char timer_stack[CR_SYSTEM_STACK_SIZE];
static void (*check_failure_hook)(const char *msg);

static void idle_main(void *arg)
{
    (void)arg;
    for (;;)
        cr_port_idle();
}

void cr_config_default(cr_config *cfg)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->time_slice = 0;
    cfg->tickless = 0;
    cfg->start_tick = 0;
    cfg->subticks_per_tick = 10;
    cfg->timer_prio = 0;
    cfg->checks = 0;
}

void cr_kernel_init(const cr_config *cfg)
{
    memset(&cr__k, 0, sizeof cr__k);
    if (cfg)
        cr__k.cfg = *cfg;
    else
        cr_config_default(&cr__k.cfg);
    if (cr__k.cfg.subticks_per_tick == 0)
        cr__k.cfg.subticks_per_tick = 1;
    for (unsigned p = 0; p < CR_NUM_PRIO; p++)
        cr__list_init(&cr__k.ready[p]);
    cr__list_init(&cr__k.timeouts);
    cr__list_init(&cr__k.timers);
    cr__k.tick = cr__k.cfg.start_tick;
    cr__timers_reset();
    cr_port_init();
    cr_sem_init(&cr__k.timer_wakeup, "timer-wakeup", 0, 1);
    cr_task_create(&idle_tcb, "idle", idle_main, NULL, CR_PRIO_IDLE, idle_stack, sizeof idle_stack);
    cr_task_create(&timer_tcb, "timers", cr__timer_service, NULL, cr__k.cfg.timer_prio, timer_stack,
                   sizeof timer_stack);
}

const cr_config *cr_kernel_config(void) { return &cr__k.cfg; }
cr_kernel_stats cr_kernel_get_stats(void) { return cr__k.stats; }
cr_task *cr_idle_task(void) { return &idle_tcb; }
cr_task *cr_timer_task(void) { return &timer_tcb; }
cr_task *cr_task_self(void) { return cr__k.current; }
cr_tick cr_now(void) { return cr__k.tick; }

cr_task *cr_task_by_id(unsigned id)
{
    for (cr_task *t = cr__k.all_tasks; t; t = t->next_all)
        if (t->id == id)
            return t;
    return NULL;
}

void cr_set_check_failure_hook(void (*hook)(const char *msg)) { check_failure_hook = hook; }

void cr__enter(void) { cr_port_enter_critical(); }

void cr__exit(void)
{
    cr_port_exit_critical();
    if (cr_port_nesting() == 0 && !cr_port_in_isr()) {
        cr__k.stats.operations++;
        if (cr__k.cfg.checks) {
            char msg[256];
            if (cr_check_invariants(msg, sizeof msg) != 0) {
                if (check_failure_hook)
                    check_failure_hook(msg);
                else {
                    fprintf(stderr, "cobblerest: invariant violated: %s\n", msg);
                    abort();
                }
            }
        }
    }
}

void cr_enter_critical(void) { cr__enter(); }
void cr_exit_critical(void) { cr__exit(); }

cr_tick cr__ticks_until(cr_tick now, cr_tick deadline)
{
    return (cr_tick)(deadline - now); /* modular: correct across wraparound */
}

void cr__ready_add(cr_task *t, int front)
{
    t->state = CR_TASK_READY;
    if (front)
        cr__push_front(&cr__k.ready[t->prio], &t->link);
    else
        cr__push_back(&cr__k.ready[t->prio], &t->link);
    cr__k.bitmap |= 1u << t->prio;
}

void cr__ready_remove(cr_task *t)
{
    cr__unlink(&t->link);
    if (cr__list_empty(&cr__k.ready[t->prio]))
        cr__k.bitmap &= ~(1u << t->prio);
}

cr_task *cr__highest(void)
{
    if (cr__k.bitmap == 0)
        return NULL;
    return CR_LINK_TASK(cr__k.ready[cr__lowest_bit(cr__k.bitmap)].head.next);
}

void cr__resched(void)
{
    if (cr__k.started && cr__highest() != cr__k.current)
        cr_port_pend_switch();
}

cr_task *cr__switch_context(void)
{
    cr_task *next = cr__highest();
    cr_task *prev = cr__k.current;
    if (next != prev) {
        next->slice_left = cr__k.cfg.time_slice; /* fresh slice on every switch-in */
        next->switches_in++;
        cr__k.stats.switches++;
        cr__trace(CR_TR_SWITCH, next->id, prev ? prev->id : 0xFFFFu, 0);
        cr__k.current = next;
    }
    return next;
}

int cr_task_create(cr_task *t, const char *name, cr_task_fn fn, void *arg, unsigned prio, void *stack,
                   size_t stack_size)
{
    if (!t || !fn || prio >= CR_NUM_PRIO || !stack || stack_size < 512 || cr__k.next_task_id >= CR_MAX_TASKS)
        return CR_EINVAL;
    memset(t, 0, sizeof *t);
    t->name = name;
    t->entry = fn;
    t->arg = arg;
    t->stack = stack;
    t->stack_size = stack_size;
    t->prio = t->base_prio = (uint8_t)prio;
    t->slice_left = cr__k.cfg.time_slice;
    cr__enter();
    t->id = cr__k.next_task_id++;
    cr_task **tail = &cr__k.all_tasks;
    while (*tail)
        tail = &(*tail)->next_all;
    *tail = t;
    cr_port_init_stack(t);
    cr__ready_add(t, 0);
    cr__trace(CR_TR_READY, t->id, 0, 0);
    cr__resched();
    cr__exit();
    return CR_OK;
}

void cr_task_exit(void)
{
    cr_task *cur = cr__k.current;
    cr__enter();
    cr__ready_remove(cur);
    cur->state = CR_TASK_DEAD;
    cr__trace(CR_TR_BLOCK, cur->id, CR_OBJ_NONE, 0);
    cr_port_task_exit(); /* does not return */
}

void cr_yield(void)
{
    cr_task *cur = cr__k.current;
    cr__enter();
    cr__unlink(&cur->link);
    cr__push_back(&cr__k.ready[cur->prio], &cur->link);
    cr__resched();
    cr__exit();
}

int cr__may_block(cr_tick timeout)
{
    if (timeout == CR_NO_WAIT)
        return 1;
    return !cr_port_in_isr() && cr_port_nesting() == 0 && cr__k.current && cr__k.current != &idle_tcb;
}

/* Priority order, FIFO among equal priorities. */
void cr__wait_insert(cr_list *wl, cr_task *t)
{
    cr_node *n = wl->head.next;
    while (n != &wl->head && CR_LINK_TASK(n)->prio <= t->prio)
        n = n->next;
    cr__insert_before(n, &t->link);
}

static void timeout_insert(cr_task *t, cr_tick wake)
{
    cr_tick dist = cr__ticks_until(cr__k.tick, wake);
    cr_node *n = cr__k.timeouts.head.next;
    while (n != &cr__k.timeouts.head && cr__ticks_until(cr__k.tick, CR_TLINK_TASK(n)->wake_tick) <= dist)
        n = n->next;
    t->wake_tick = wake;
    t->timed = 1;
    cr__insert_before(n, &t->tlink);
}

void cr__block_current(cr_list *wl, cr_tick timeout, unsigned kind, unsigned obj_id)
{
    cr_task *cur = cr__k.current;
    cr__ready_remove(cur);
    cur->state = wl ? CR_TASK_BLOCKED : CR_TASK_DELAYED;
    cur->wait_list = wl;
    cur->wait_result = CR_TIMEOUT;
    if (wl)
        cr__wait_insert(wl, cur);
    /* A wake tick 2^31 or more ahead would look like one in the past. A
     * delay has no other way to wake up, so it is always timed. */
    if (timeout > CR_MAX_TIMEOUT && (timeout != CR_FOREVER || !wl))
        timeout = CR_MAX_TIMEOUT;
    if (timeout != CR_FOREVER)
        timeout_insert(cur, cr__k.tick + timeout);
    cr__trace(CR_TR_BLOCK, cur->id, kind, obj_id);
    cr__resched();
}

void cr__wake(cr_task *t, int result)
{
    if (t->wait_list) {
        cr__unlink(&t->link);
        t->wait_list = NULL;
    }
    if (t->timed) {
        cr__unlink(&t->tlink);
        t->timed = 0;
    }
    t->wait_mutex = NULL;
    t->wait_result = result;
    cr__ready_add(t, 0);
    cr__trace(CR_TR_READY, t->id, (uint32_t)result, 0);
}

static void timeout_expire(cr_task *t)
{
    cr_mutex *m = t->wait_mutex;
    cr__wake(t, t->state == CR_TASK_DELAYED ? CR_OK : CR_TIMEOUT);
    if (m && m->owner)
        cr__prio_update(m->owner); /* the waiter that left may have been the donor */
}

void cr__tick_announce(uint32_t n)
{
    for (uint32_t i = 0; i < n;) {
        /* Ticks in which nothing can happen are taken in one step: with no
         * slice to count down (always the case in tickless idle), that is
         * every tick before the next wake-up. */
        uint32_t step = 1;
        cr_task *running = cr__k.current;
        if (!(cr__k.cfg.time_slice && running && running != &idle_tcb)) {
            cr_tick d = cr__ticks_to_next_wake();
            step = d == CR_FOREVER || d > n - i ? n - i : d ? d : 1;
        }
        i += step;
        cr__k.tick += step;
        cr__k.stats.ticks += step;
        while (!cr__list_empty(&cr__k.timeouts)) {
            cr_task *t = CR_TLINK_TASK(cr__k.timeouts.head.next);
            if (!cr__tick_reached(cr__k.tick, t->wake_tick))
                break;
            timeout_expire(t);
        }
        cr_task *cur = cr__k.current;
        if (cr__k.cfg.time_slice && cur && cur != &idle_tcb && cur->state == CR_TASK_READY) {
            if (cur->slice_left > 0)
                cur->slice_left--;
            if (cur->slice_left == 0) {
                cur->slice_left = cr__k.cfg.time_slice;
                cr_list *l = &cr__k.ready[cur->prio];
                if (l->head.next != l->head.prev) {
                    cr__unlink(&cur->link);
                    cr__push_back(l, &cur->link);
                }
            }
        }
    }
    cr__resched();
}

cr_tick cr__ticks_to_next_wake(void)
{
    if (cr__list_empty(&cr__k.timeouts))
        return CR_FOREVER;
    cr_tick d = cr__ticks_until(cr__k.tick, CR_TLINK_TASK(cr__k.timeouts.head.next)->wake_tick);
    return d >= 0x80000000u ? 0 : d;
}

int cr_delay(cr_tick ticks)
{
    if (ticks == 0) {
        cr_yield();
        return CR_OK;
    }
    if (!cr__may_block(ticks))
        return CR_EPERM;
    cr__enter();
    cr__block_current(NULL, ticks, CR_OBJ_DELAY, 0);
    cr__exit();
    return cr__k.current->wait_result;
}

int cr_delay_until(cr_tick *prev, cr_tick period)
{
    if (!cr__may_block(1))
        return CR_EPERM;
    cr__enter();
    cr_tick next = *prev + period;
    *prev = next;
    cr_tick d = cr__ticks_until(cr__k.tick, next);
    if (d == 0 || d >= 0x80000000u) {
        cr__exit();
        return d == 0 ? CR_OK : CR_TIMEOUT;
    }
    cr__block_current(NULL, d, CR_OBJ_DELAY, 0);
    cr__exit();
    return CR_OK;
}
