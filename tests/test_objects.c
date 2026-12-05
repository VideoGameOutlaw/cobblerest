/* Semaphores, queues, event groups and software timers. */
#include "t.h"

static cr_sem sem;

static void sem_basics(void *arg)
{
    (void)arg;
    CHECK_EQ(cr_sem_take(&sem, CR_NO_WAIT), CR_OK);
    CHECK_EQ(cr_sem_take(&sem, CR_NO_WAIT), CR_OK);
    CHECK_EQ(cr_sem_take(&sem, CR_NO_WAIT), CR_WOULDBLOCK);
    CHECK_EQ(cr_sem_give(&sem), CR_OK);
    CHECK_EQ(cr_sem_give(&sem), CR_OK);
    CHECK_EQ(cr_sem_give(&sem), CR_OK);
    CHECK_EQ(cr_sem_give(&sem), CR_EFULL); /* max 3 */
    CHECK_EQ(sem.count, 3);
    cr_tick t0 = cr_now();
    static cr_sem s2;
    cr_sem_init(&s2, "empty", 0, 1);
    CHECK_EQ(cr_sem_take(&s2, 7), CR_TIMEOUT);
    CHECK_EQ(cr_now() - t0, 7);
}

static void test_sem_counting(void)
{
    t_kernel(0, 0, 0);
    cr_sem_init(&sem, "s", 2, 3);
    t_spawn("t", sem_basics, NULL, 3);
    cr_sim_run(20);
}

static void sem_waiter(void *arg)
{
    (void)arg;
    int rc = cr_sem_take(&sem, CR_FOREVER);
    t_log("%s:%d", cr_task_self()->name, rc);
}

static void giver(void *arg)
{
    (void)arg;
    cr_delay(5); /* every waiter is blocked by now */
    for (int i = 0; i < 5; i++)
        cr_sem_give(&sem);
}

/* Waiters are served by priority, FIFO among equal priorities. */
static void test_sem_wake_order(void)
{
    t_kernel(0, 0, 0);
    cr_sem_init(&sem, "s", 0, 10);
    t_spawn("p6", sem_waiter, NULL, 6);
    t_spawn("p3a", sem_waiter, NULL, 3);
    t_spawn("p8", sem_waiter, NULL, 8);
    t_spawn("p3b", sem_waiter, NULL, 3);
    t_spawn("p2", sem_waiter, NULL, 2);
    t_spawn("giver", giver, NULL, 1);
    cr_sim_run(20);
    CHECK_STR(t_logbuf, "p2:0 p3a:0 p3b:0 p6:0 p8:0 ");
}

static cr_queue q;
static uint32_t qbuf[4];

static void receiver(void *arg)
{
    (void)arg;
    uint32_t v = 0;
    int rc = cr_queue_recv(&q, &v, CR_FOREVER);
    t_log("%s<%u:%d", cr_task_self()->name, v, rc);
}

static void sender_burst(void *arg)
{
    (void)arg;
    cr_delay(3);
    for (uint32_t v = 10; v < 15; v++)
        CHECK_EQ(cr_queue_send(&q, &v, CR_NO_WAIT), CR_OK);
}

/* Blocked receivers get messages in priority order, FIFO within a priority. */
static void test_queue_receivers_by_priority(void)
{
    t_kernel(0, 0, 0);
    cr_queue_init(&q, "q", qbuf, sizeof(uint32_t), 4);
    t_spawn("r5", receiver, NULL, 5);
    t_spawn("r4a", receiver, NULL, 4);
    t_spawn("r7", receiver, NULL, 7);
    t_spawn("r4b", receiver, NULL, 4);
    t_spawn("r2", receiver, NULL, 2);
    t_spawn("send", sender_burst, NULL, 1);
    cr_sim_run(20);
    CHECK_STR(t_logbuf, "r2<10:0 r4a<11:0 r4b<12:0 r5<13:0 r7<14:0 ");
}

static void sender(void *arg)
{
    uint32_t v = (uint32_t)(uintptr_t)arg;
    int rc = cr_queue_send(&q, &v, CR_FOREVER);
    t_log("%s>%u:%d", cr_task_self()->name, v, rc);
}

static void drainer(void *arg)
{
    (void)arg;
    uint32_t v;
    for (uint32_t i = 0; i < 4; i++) {
        v = 100 + i;
        CHECK_EQ(cr_queue_send(&q, &v, CR_NO_WAIT), CR_OK);
    }
    v = 999;
    CHECK_EQ(cr_queue_send(&q, &v, CR_NO_WAIT), CR_EFULL);
    cr_delay(4); /* the senders block on the full queue */
    for (int i = 0; i < 8; i++) {
        CHECK_EQ(cr_queue_recv(&q, &v, CR_NO_WAIT), CR_OK);
        t_log("got%u", v);
    }
    CHECK_EQ(cr_queue_recv(&q, &v, 2), CR_TIMEOUT);
}

/* Blocked senders enter a full queue in priority order, FIFO within a priority. */
static void test_queue_senders_by_priority(void)
{
    t_kernel(0, 0, 0);
    cr_queue_init(&q, "q", qbuf, sizeof(uint32_t), 4);
    t_spawn("drain", drainer, NULL, 6);
    cr_sim_run(1);
    t_spawn("s5", sender, (void *)(uintptr_t)5, 5);
    t_spawn("s3a", sender, (void *)(uintptr_t)31, 3);
    t_spawn("s3b", sender, (void *)(uintptr_t)32, 3);
    t_spawn("s4", sender, (void *)(uintptr_t)4, 4);
    cr_sim_run(20);
    /* Each receive frees a slot that the best waiting sender fills at once; the
     * woken sender preempts the drainer before it logs. */
    CHECK_STR(t_logbuf, "s3a>31:0 got100 s3b>32:0 got101 s4>4:0 got102 s5>5:0 got103 got31 got32 got4 got5 ");
}

static void rendezvous_recv(void *arg)
{
    (void)arg;
    uint32_t v = 0;
    cr_delay(2);
    CHECK_EQ(cr_queue_recv(&q, &v, CR_FOREVER), CR_OK);
    CHECK_EQ(v, 77);
}

static void test_queue_zero_capacity(void)
{
    t_kernel(0, 0, 0);
    cr_queue_init(&q, "rv", NULL, sizeof(uint32_t), 0);
    t_spawn("s", sender, (void *)(uintptr_t)77, 3);
    t_spawn("r", rendezvous_recv, NULL, 4);
    cr_sim_run(10);
    CHECK_STR(t_logbuf, "s>77:0 ");
}

/* A give that lands on the same tick as the timeout: the tick interrupt is
 * delivered first, so the waiter times out and the unit stays in the
 * semaphore. One subtick earlier, the give wins. Neither loses a unit. */
static int race_rc;
static uint64_t race_at;
static void race_waiter(void *arg)
{
    (void)arg;
    race_rc = cr_sem_take(&sem, 5);
    race_at = cr_sim_now();
}
static void race_give(void *arg)
{
    (void)arg;
    cr_sem_give(&sem);
}

static void test_timeout_races_give(void)
{
    t_kernel(0, 0, 0);
    cr_sem_init(&sem, "s", 0, 1);
    t_spawn("w", race_waiter, NULL, 3);
    cr_sim_irq_at(50, race_give, NULL);
    cr_sim_run(10);
    CHECK_EQ(race_rc, CR_TIMEOUT);
    CHECK_EQ(race_at, 50);
    CHECK_EQ(sem.count, 1);

    t_kernel(0, 0, 0);
    cr_sem_init(&sem, "s", 0, 1);
    t_spawn("w", race_waiter, NULL, 3);
    cr_sim_irq_at(49, race_give, NULL);
    cr_sim_run(10);
    CHECK_EQ(race_rc, CR_OK);
    CHECK_EQ(race_at, 49);
    CHECK_EQ(sem.count, 0);
}

static cr_event ev;

static void ev_waiter(void *arg)
{
    const uint32_t *spec = arg; /* bits, opts, timeout */
    uint32_t got = 0;
    int rc = cr_event_wait(&ev, spec[0], spec[1], spec[2], &got);
    t_log("%s:%d:%x@%u", cr_task_self()->name, rc, got, cr_now());
}

static void ev_setter(void *arg)
{
    (void)arg;
    cr_delay(2);
    cr_event_set(&ev, 0x1);
    cr_delay(2);
    cr_event_set(&ev, 0x2);
    cr_delay(2);
    cr_event_set(&ev, 0x4);
    cr_delay(2);
    cr_event_set(&ev, 0x1);
}

/* ALL waits for every bit; ANY wakes on one; CLEAR clears only after every
 * waiter satisfied by the same set has been woken. */
static void test_event_groups(void)
{
    static const uint32_t all12[] = {0x3, CR_EV_ALL, CR_FOREVER};
    static const uint32_t any1clr[] = {0x1, CR_EV_CLEAR, CR_FOREVER};
    static const uint32_t any1[] = {0x1, 0, CR_FOREVER};
    static const uint32_t bit8[] = {0x8, 0, 5};
    t_kernel(0, 0, 0);
    cr_event_init(&ev, "ev");
    t_spawn("all", ev_waiter, (void *)all12, 4);
    t_spawn("clr", ev_waiter, (void *)any1clr, 5);
    t_spawn("any", ev_waiter, (void *)any1, 6);
    t_spawn("bit8", ev_waiter, (void *)bit8, 7);
    t_spawn("set", ev_setter, NULL, 2);
    cr_sim_run(20);
    CHECK_STR(t_logbuf, "clr:0:1@2 any:0:1@2 bit8:-1:2@5 all:0:7@8 ");
    CHECK_EQ(ev.bits, 0x7);
}

static cr_timer tm_once, tm_periodic;
static cr_tick fired_at[8];
static unsigned nfired;
static void on_timer(cr_timer *t, void *arg)
{
    (void)arg;
    CHECK(cr_task_self() == cr_timer_task());
    if (nfired < 8)
        fired_at[nfired++] = cr_now();
    if (t == &tm_periodic && t->fired == 4)
        cr_timer_stop(t);
}

static void timer_user(void *arg)
{
    (void)arg;
    cr_timer_start(&tm_once, 7, 0);
    cr_timer_start(&tm_periodic, 10, 10);
    cr_work_ticks(25); /* busy: callbacks still run on time (timer task has priority 0) */
}

/* One-shot and periodic timers fire on exact ticks, also across the tick
 * counter wrapping to zero; a periodic timer stops itself after 4 runs. */
static void test_timers(void)
{
    for (int wrap = 0; wrap < 2; wrap++) {
        cr_tick base = wrap ? 0xFFFFFFF8u : 0;
        t_kernel(0, 0, base);
        nfired = 0;
        cr_timer_init(&tm_once, "once", on_timer, NULL);
        cr_timer_init(&tm_periodic, "periodic", on_timer, NULL);
        t_spawn("user", timer_user, NULL, 5);
        cr_sim_run(80);
        CHECK_EQ(nfired, 5);
        CHECK_EQ(fired_at[0], base + 7);
        CHECK_EQ(fired_at[1], base + 10);
        CHECK_EQ(fired_at[2], base + 20);
        CHECK_EQ(fired_at[3], base + 30);
        CHECK_EQ(fired_at[4], base + 40);
        CHECK_EQ(tm_periodic.active, 0);
    }
}

const t_case object_cases[] = {
    {"objects/sem-counting", test_sem_counting},
    {"objects/sem-wake-order", test_sem_wake_order},
    {"objects/queue-receivers-by-priority", test_queue_receivers_by_priority},
    {"objects/queue-senders-by-priority", test_queue_senders_by_priority},
    {"objects/queue-zero-capacity", test_queue_zero_capacity},
    {"objects/timeout-races-give", test_timeout_races_give},
    {"objects/event-groups", test_event_groups},
    {"objects/timers", test_timers},
    {NULL, NULL},
};
