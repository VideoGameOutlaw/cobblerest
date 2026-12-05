/* Internal kernel interface shared by the kernel sources and the ports. */
#ifndef COBBLEREST_KERNEL_H
#define COBBLEREST_KERNEL_H

#include "cobblerest.h"
#include "cobblerest_trace.h"

#define CR_CONTAINER(p, type, member) ((type *)(void *)((char *)(p) - offsetof(type, member)))
#define CR_LINK_TASK(n) CR_CONTAINER((n), cr_task, link)
#define CR_TLINK_TASK(n) CR_CONTAINER((n), cr_task, tlink)

static inline void cr__list_init(cr_list *l) { l->head.next = l->head.prev = &l->head; }
static inline int cr__list_empty(const cr_list *l) { return l->head.next == &l->head; }
static inline void cr__insert_before(cr_node *pos, cr_node *n)
{
    n->next = pos;
    n->prev = pos->prev;
    pos->prev->next = n;
    pos->prev = n;
}
static inline void cr__push_back(cr_list *l, cr_node *n) { cr__insert_before(&l->head, n); }
static inline void cr__push_front(cr_list *l, cr_node *n) { cr__insert_before(l->head.next, n); }
static inline void cr__unlink(cr_node *n)
{
    n->prev->next = n->next;
    n->next->prev = n->prev;
    n->next = n->prev = NULL;
}

enum { CR_OBJ_NONE = 0, CR_OBJ_MUTEX, CR_OBJ_SEM, CR_OBJ_QUEUE_SEND, CR_OBJ_QUEUE_RECV, CR_OBJ_EVENT, CR_OBJ_DELAY };

typedef struct cr_kernel {
    cr_list ready[CR_NUM_PRIO];
    uint32_t bitmap; /* bit p set iff ready[p] is not empty */
    cr_task *current;
    cr_list timeouts; /* sorted by wake tick, nearest first */
    cr_list timers;   /* software timers, sorted by expiry */
    cr_tick tick;
    cr_config cfg;
    cr_task *all_tasks;
    cr_mutex *all_mutexes;
    cr_sem *all_sems;
    cr_queue *all_queues;
    cr_event *all_events;
    uint16_t next_task_id, next_obj_id;
    int started;
    cr_kernel_stats stats;
    cr_sem timer_wakeup;
} cr_kernel;

extern cr_kernel cr__k;

/* Index of the lowest set bit (the highest priority) without compiler builtins. */
static inline unsigned cr__lowest_bit(uint32_t v)
{
    static const unsigned char debruijn[32] = {0,  1,  28, 2,  29, 14, 24, 3,  30, 22, 20,
                                               15, 25, 17, 4,  8,  31, 27, 13, 23, 21, 19,
                                               16, 7,  26, 12, 18, 6,  11, 5,  10, 9};
    return debruijn[((v & (0u - v)) * 0x077CB531u) >> 27];
}

/* Wraparound-safe tick arithmetic: t is reached when it is at most 2^31-1 ticks behind now. */
static inline int cr__tick_reached(cr_tick now, cr_tick t) { return (uint32_t)(now - t) < 0x80000000u; }
cr_tick cr__ticks_until(cr_tick now, cr_tick deadline);

void cr__enter(void);
void cr__exit(void);
void cr__ready_add(cr_task *t, int front);
void cr__ready_remove(cr_task *t);
cr_task *cr__highest(void);
void cr__resched(void);
void cr__wait_insert(cr_list *wl, cr_task *t);
void cr__block_current(cr_list *wl, cr_tick timeout, unsigned kind, unsigned obj_id);
void cr__wake(cr_task *t, int result);
uint8_t cr__effective_prio(const cr_task *t);
void cr__set_prio(cr_task *t, uint8_t p);
void cr__prio_update(cr_task *t);
int cr__may_block(cr_tick timeout);
void cr__timer_service(void *arg);
void cr__timers_reset(void);

/* Called by the port. */
cr_task *cr__switch_context(void); /* picks the next task and makes it current */
void cr__tick_announce(uint32_t n); /* ISR context */
cr_tick cr__ticks_to_next_wake(void); /* CR_FOREVER when nothing is waiting */

/* Implemented by the port. */
void cr_port_init(void);
void cr_port_enter_critical(void);
void cr_port_exit_critical(void);
unsigned cr_port_nesting(void);
int cr_port_in_isr(void);
void cr_port_pend_switch(void);
int cr_port_switch_pending(void);
void cr_port_init_stack(cr_task *t);
void cr_port_task_exit(void);
void cr_port_idle(void);
uint64_t cr_port_timestamp(void);

void cr__trace(unsigned type, unsigned task, uint32_t a, uint32_t b);

#endif
