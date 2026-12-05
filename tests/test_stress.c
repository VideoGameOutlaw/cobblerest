/* Randomized stress: many tasks performing random kernel operations under
 * random simulated interrupts, with the full invariant check after every
 * operation (cfg.checks), across a tick-counter wraparound. */
#include "t.h"

#define NT 14
#define NM 3
#define NS 2

static struct {
    cr_mutex m[NM];
    cr_sem s[NS];
    cr_queue q;
    uint32_t qbuf[3];
    cr_event e;
    cr_rng rng[NT], irq_rng;
    uint32_t seq[NT + 1];
    uint32_t last_seen[NT][NT + 1];
    uint32_t gives[NS], takes[NS], in_take[NS], in_give[NS], in_send, in_recv;
    uint64_t ops, sent, received, timeouts;
    int order_errors;
} S;

static cr_tick pick_timeout(cr_rng *r)
{
    uint32_t k = cr_rng_below(r, 10);
    return k == 0 ? CR_NO_WAIT : k < 8 ? 1 + cr_rng_below(r, 12) : CR_FOREVER;
}

static void stress_task(void *arg)
{
    unsigned me = (unsigned)(uintptr_t)arg;
    cr_rng *r = &S.rng[me];
    for (;;) {
        uint32_t op = cr_rng_below(r, 9);
        int rc;
        switch (op) {
        case 0:
            cr_work(1 + cr_rng_below(r, 15));
            break;
        case 1: { /* nested locking in a fixed global order: no deadlock */
            uint32_t mask = 1 + cr_rng_below(r, (1u << NM) - 1), held = 0;
            for (unsigned i = 0; i < NM; i++) {
                if (!(mask & (1u << i)))
                    continue;
                if (cr_mutex_lock(&S.m[i], pick_timeout(r)) != CR_OK) {
                    S.timeouts++;
                    break;
                }
                held |= 1u << i;
            }
            cr_work(1 + cr_rng_below(r, 20));
            for (int i = NM - 1; i >= 0; i--)
                if (held & (1u << i))
                    CHECK_EQ(cr_mutex_unlock(&S.m[i]), CR_OK);
            break;
        }
        case 2: {
            unsigned k = cr_rng_below(r, NS);
            S.in_take[k]++;
            rc = cr_sem_take(&S.s[k], pick_timeout(r));
            S.in_take[k]--;
            if (rc == CR_OK)
                S.takes[k]++;
            break;
        }
        case 3: {
            unsigned k = cr_rng_below(r, NS);
            S.in_give[k]++;
            rc = cr_sem_give(&S.s[k]); /* the woken taker may run before this returns */
            S.in_give[k]--;
            if (rc == CR_OK)
                S.gives[k]++;
            break;
        }
        case 4: {
            uint32_t v = (me << 16) | ((S.seq[me] + 1) & 0xFFFFu);
            S.in_send++;
            rc = cr_queue_send(&S.q, &v, pick_timeout(r));
            S.in_send--;
            if (rc == CR_OK) {
                S.seq[me]++;
                S.sent++;
            }
            break;
        }
        case 5: {
            uint32_t v;
            S.in_recv++;
            rc = cr_queue_recv(&S.q, &v, pick_timeout(r));
            S.in_recv--;
            if (rc == CR_OK) {
                unsigned from = v >> 16, seq = v & 0xFFFFu;
                S.received++;
                if (from > NT || seq <= S.last_seen[me][from])
                    S.order_errors++;
                else
                    S.last_seen[me][from] = seq;
            }
            break;
        }
        case 6: {
            uint32_t bits = 1 + cr_rng_below(r, 15), got;
            uint32_t all = cr_rng_below(r, 2); /* one draw per statement: the order must not depend on the compiler */
            uint32_t clear = cr_rng_below(r, 2);
            uint32_t opts = (all ? CR_EV_ALL : 0u) | (clear ? CR_EV_CLEAR : 0u);
            cr_event_wait(&S.e, bits, opts, cr_rng_below(r, 20), &got);
            break;
        }
        case 7:
            cr_event_set(&S.e, 1u << cr_rng_below(r, 4));
            break;
        default:
            cr_delay(cr_rng_below(r, 4));
            break;
        }
        S.ops++;
    }
}

static void stress_isr(void *arg)
{
    (void)arg;
    cr_rng *r = &S.irq_rng;
    switch (cr_rng_below(r, 4)) {
    case 0: {
        unsigned k = cr_rng_below(r, NS);
        if (cr_sem_give(&S.s[k]) == CR_OK)
            S.gives[k]++;
        break;
    }
    case 1: {
        uint32_t v = ((uint32_t)NT << 16) | ((S.seq[NT] + 1) & 0xFFFFu);
        if (cr_queue_send(&S.q, &v, CR_NO_WAIT) == CR_OK) {
            S.seq[NT]++;
            S.sent++;
        }
        break;
    }
    case 2:
        cr_event_set(&S.e, 1u << cr_rng_below(r, 4));
        break;
    default:
        cr_event_clear(&S.e, 1u << cr_rng_below(r, 4));
        break;
    }
}

static uint64_t stress_run(uint64_t seed, uint32_t ticks)
{
    memset(&S, 0, sizeof S);
    t_kernel(2, (int)(seed & 1), 0xFFFFF800u); /* wraps after 2048 ticks; odd seeds tickless */
    cr_mutex_init(&S.m[0], "m0", CR_MUTEX_INHERIT, 0);
    cr_mutex_init(&S.m[1], "m1", CR_MUTEX_INHERIT, 0);
    cr_mutex_init(&S.m[2], "m2", CR_MUTEX_CEILING, 2);
    cr_sem_init(&S.s[0], "s0", 1, 4);
    cr_sem_init(&S.s[1], "s1", 0, 1);
    cr_queue_init(&S.q, "q", S.qbuf, sizeof(uint32_t), 3);
    cr_event_init(&S.e, "e");
    for (unsigned i = 0; i < NT; i++) {
        S.rng[i].s = seed * 1000003u + i;
        t_spawn("stress", stress_task, (void *)(uintptr_t)i, 2 + i % 4);
    }
    S.irq_rng.s = seed ^ 0xA5A5A5A5u;
    cr_sim_random_irq(23, seed, stress_isr, NULL);
    cr_sim_run(ticks);
    return cr_trace_hash();
}

static void test_stress(void)
{
    static const uint32_t initial[NS] = {1, 0};
    uint64_t hashes[4];
    for (uint64_t seed = 1; seed <= 4; seed++) {
        hashes[seed - 1] = stress_run(seed, 12000);
        printf("  seed %llu: %llu operations, %llu messages, %zu trace events\n", (unsigned long long)seed,
               (unsigned long long)S.ops, (unsigned long long)S.sent, cr_trace_count());
        CHECK(S.ops > 50000);
        CHECK_EQ(S.order_errors, 0);
        /* Items still being handed over are the only slack in the accounting. */
        CHECK(S.received + S.q.count <= S.sent + S.in_send);
        CHECK(S.sent <= S.received + S.q.count + S.in_recv);
        for (unsigned k = 0; k < NS; k++) {
            uint64_t supply = initial[k] + S.gives[k];
            CHECK(S.takes[k] + S.s[k].count <= supply + S.in_give[k]);
            CHECK(supply <= S.takes[k] + S.s[k].count + S.in_take[k]);
        }
        CHECK(cr_trace_dropped() == 0);
        CHECK(cr_now() - 0xFFFFF800u == 12000);
    }
    CHECK(hashes[0] != hashes[1] && hashes[1] != hashes[2] && hashes[2] != hashes[3]);
    /* Same seed, same run, event for event. */
    CHECK(stress_run(3, 12000) == hashes[2]);
    CHECK(stress_run(1, 12000) == hashes[0]);
}

const t_case stress_cases[] = {
    {"stress/random-operations", test_stress},
    {NULL, NULL},
};
