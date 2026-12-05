/* Minimal test harness shared by the test files. */
#ifndef COBBLEREST_T_H
#define COBBLEREST_T_H

#include <stdio.h>
#include <string.h>

#include "kernel.h"
#include "sim.h"

extern int t_failures, t_checks;
extern const char *t_root;

#define CHECK(c)                                                                                                   \
    do {                                                                                                           \
        t_checks++;                                                                                                \
        if (!(c)) {                                                                                                \
            t_failures++;                                                                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                    \
        }                                                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                                             \
    do {                                                                                                           \
        long long t_a_ = (long long)(a), t_b_ = (long long)(b);                                                    \
        t_checks++;                                                                                                \
        if (t_a_ != t_b_) {                                                                                        \
            t_failures++;                                                                                          \
            printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, t_a_, t_b_);               \
        }                                                                                                          \
    } while (0)

#define CHECK_STR(a, b)                                                                                            \
    do {                                                                                                           \
        t_checks++;                                                                                                \
        if (strcmp((a), (b)) != 0) {                                                                               \
            t_failures++;                                                                                          \
            printf("FAIL %s:%d: %s\n  got:      \"%s\"\n  expected: \"%s\"\n  switches: %s\n", __FILE__,     \
                   __LINE__, #a, (a), (b), t_switches());                                                          \
        }                                                                                                          \
    } while (0)

/* Fresh kernel with 10 subticks per tick, invariant checks on, trace on. */
void t_kernel(unsigned slice, int tickless, cr_tick start_tick);
cr_task *t_spawn(const char *name, cr_task_fn fn, void *arg, unsigned prio);
/* Appends "text " to the log. */
void t_log(const char *fmt, ...);
extern char t_logbuf[8192];
/* "name@tick name@tick" for every switch to a user task (idle and timers skipped). */
const char *t_switches(void);

typedef struct {
    const char *name;
    void (*fn)(void);
} t_case;

#endif
