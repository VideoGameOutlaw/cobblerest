/* Cobblerest: a small fixed-priority preemptive real-time kernel.
 *
 * Priority 0 is the highest priority, CR_PRIO_IDLE (31) the lowest. All
 * kernel objects are allocated by the caller (static allocation); the
 * structures are public only so that they can be declared statically. Their
 * fields are private to the kernel.
 */
#ifndef COBBLEREST_H
#define COBBLEREST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CR_NUM_PRIO 32u
#define CR_PRIO_IDLE 31u
#define CR_MAX_TASKS 64u
#define CR_FOREVER 0xFFFFFFFFu
#define CR_NO_WAIT 0u
/* Longest finite timeout or delay; larger values (and cr_delay(CR_FOREVER))
 * are clamped to it, because tick arithmetic is modulo 2^32. */
#define CR_MAX_TIMEOUT 0x7FFFFFFFu

typedef uint32_t cr_tick;

enum cr_status {
    CR_OK = 0,
    CR_TIMEOUT = -1,
    CR_WOULDBLOCK = -2,
    CR_EFULL = -3,
    CR_EPERM = -4,
    CR_EINVAL = -5,
    CR_EDEADLK = -6,
    CR_ECEILING = -7
};

typedef struct cr_node {
    struct cr_node *next, *prev;
} cr_node;

typedef struct cr_list {
    cr_node head;
} cr_list;

typedef void (*cr_task_fn)(void *arg);

enum cr_task_state {
    CR_TASK_READY = 1,
    CR_TASK_BLOCKED = 2,
    CR_TASK_DELAYED = 3,
    CR_TASK_DEAD = 4
};

struct cr_mutex;

typedef struct cr_task {
    cr_node link;  /* ready list or wait list */
    cr_node tlink; /* timeout list */
    struct cr_task *next_all;
    const char *name;
    cr_task_fn entry;
    void *arg;
    void *stack;
    size_t stack_size;
    void *sp; /* saved stack pointer, owned by the port */
    uint16_t id;
    uint8_t prio;      /* effective priority */
    uint8_t base_prio; /* assigned priority */
    uint8_t state;
    uint8_t timed;     /* 1 while on the timeout list */
    int wait_result;
    cr_list *wait_list;
    struct cr_mutex *wait_mutex;
    struct cr_mutex *held; /* mutexes held, newest first */
    cr_tick wake_tick;
    uint32_t slice_left;
    void *xfer; /* message buffer during a queue wait */
    uint32_t ev_bits, ev_opts, ev_result;
    uint64_t run_subticks;
    uint32_t switches_in;
} cr_task;

enum cr_mutex_protocol {
    CR_MUTEX_NONE = 0,    /* plain mutex, unbounded priority inversion */
    CR_MUTEX_INHERIT = 1, /* transitive priority inheritance */
    CR_MUTEX_CEILING = 2  /* immediate priority ceiling (highest locker) */
};

typedef struct cr_mutex {
    cr_list waiters;
    cr_task *owner;
    struct cr_mutex *next_held;
    struct cr_mutex *next_all;
    const char *name;
    uint32_t depth;
    uint16_t id;
    uint8_t protocol;
    uint8_t ceiling;
} cr_mutex;

typedef struct cr_sem {
    cr_list waiters;
    uint32_t count, max;
    struct cr_sem *next_all;
    const char *name;
    uint16_t id;
} cr_sem;

typedef struct cr_queue {
    cr_list senders, receivers;
    unsigned char *buf;
    size_t item_size;
    uint32_t cap, head, count;
    struct cr_queue *next_all;
    const char *name;
    uint16_t id;
} cr_queue;

#define CR_EV_ANY 0u
#define CR_EV_ALL 1u   /* wait until every requested bit is set */
#define CR_EV_CLEAR 2u /* clear the requested bits when the wait succeeds */

typedef struct cr_event {
    cr_list waiters;
    uint32_t bits;
    struct cr_event *next_all;
    const char *name;
    uint16_t id;
} cr_event;

struct cr_timer;
typedef void (*cr_timer_fn)(struct cr_timer *timer, void *arg);

typedef struct cr_timer {
    cr_node link;
    cr_tick expiry;
    uint32_t period; /* 0 = one-shot */
    cr_timer_fn fn;
    void *arg;
    const char *name;
    uint32_t fired;
    uint8_t active;
} cr_timer;

typedef struct cr_config {
    uint32_t time_slice;        /* ticks per round-robin slice, 0 = no slicing */
    int tickless;               /* 1 = suppress ticks while idle */
    cr_tick start_tick;         /* initial tick count (wraparound testing) */
    uint32_t subticks_per_tick; /* host port: work units per tick */
    uint8_t timer_prio;         /* priority of the timer service task */
    int checks;                 /* 1 = check invariants after every operation */
} cr_config;

typedef struct cr_kernel_stats {
    uint64_t ticks;       /* ticks counted by the kernel */
    uint64_t tick_irqs;   /* tick interrupts taken (fewer in tickless mode) */
    uint64_t switches;    /* context switches */
    uint64_t operations;  /* kernel API calls that completed */
} cr_kernel_stats;

void cr_config_default(cr_config *cfg);
/* Resets the whole kernel and creates the idle and timer service tasks. */
void cr_kernel_init(const cr_config *cfg);
const cr_config *cr_kernel_config(void);
cr_kernel_stats cr_kernel_get_stats(void);

int cr_task_create(cr_task *t, const char *name, cr_task_fn fn, void *arg,
                   unsigned prio, void *stack, size_t stack_size);
cr_task *cr_task_self(void);
void cr_task_exit(void);
void cr_yield(void);
cr_task *cr_idle_task(void);
cr_task *cr_timer_task(void);
cr_task *cr_task_by_id(unsigned id);

cr_tick cr_now(void);
int cr_delay(cr_tick ticks);
/* Sleeps until *prev + period and advances *prev by period. Returns CR_OK
 * after sleeping, CR_TIMEOUT if the wake-up time had already passed. */
int cr_delay_until(cr_tick *prev, cr_tick period);

void cr_enter_critical(void);
void cr_exit_critical(void);

void cr_mutex_init(cr_mutex *m, const char *name, unsigned protocol, unsigned ceiling);
int cr_mutex_lock(cr_mutex *m, cr_tick timeout);
int cr_mutex_unlock(cr_mutex *m);

void cr_sem_init(cr_sem *s, const char *name, uint32_t initial, uint32_t max);
int cr_sem_take(cr_sem *s, cr_tick timeout);
int cr_sem_give(cr_sem *s);

void cr_queue_init(cr_queue *q, const char *name, void *buf, size_t item_size, uint32_t cap);
int cr_queue_send(cr_queue *q, const void *item, cr_tick timeout);
int cr_queue_recv(cr_queue *q, void *item, cr_tick timeout);

void cr_event_init(cr_event *e, const char *name);
int cr_event_set(cr_event *e, uint32_t bits);
int cr_event_clear(cr_event *e, uint32_t bits);
int cr_event_wait(cr_event *e, uint32_t bits, uint32_t opts, cr_tick timeout, uint32_t *out);

void cr_timer_init(cr_timer *t, const char *name, cr_timer_fn fn, void *arg);
int cr_timer_start(cr_timer *t, cr_tick delay, uint32_t period);
int cr_timer_stop(cr_timer *t);

/* Walks every kernel structure. Returns 0 when consistent, otherwise -1 and
 * a description in msg. */
int cr_check_invariants(char *msg, size_t len);
/* Called when an automatic check (cfg.checks) fails; the default aborts. */
void cr_set_check_failure_hook(void (*hook)(const char *msg));

#ifdef __cplusplus
}
#endif
#endif
