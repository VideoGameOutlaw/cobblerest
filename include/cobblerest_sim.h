/* Host port: runs the kernel inside one process on simulated time. */
#ifndef COBBLEREST_SIM_H
#define COBBLEREST_SIM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*cr_isr_fn)(void *arg);

/* Runs the simulation until simulated time reaches `ticks` ticks from the
 * start. Can be called again with a larger value to continue. */
void cr_sim_run(uint64_t ticks);
/* Simulated time in subticks since cr_kernel_init. */
uint64_t cr_sim_now(void);
/* Consumes CPU time. Every subtick is an interrupt point. */
void cr_work(uint32_t subticks);
void cr_work_ticks(uint32_t ticks);
/* One-shot simulated interrupt at an absolute subtick (up to 64 pending). */
int cr_sim_irq_at(uint64_t subtick, cr_isr_fn fn, void *arg);
/* Random interrupts with gaps drawn uniformly from 1..2*mean_gap-1 subticks,
 * from a seeded generator. mean_gap 0 turns them off. */
void cr_sim_random_irq(uint32_t mean_gap, uint64_t seed, cr_isr_fn fn, void *arg);
/* "ucontext" or "asm-x86_64" or "asm-arm64". */
const char *cr_sim_switch_method(void);

/* Deterministic generator shared by tests, tools and the simulator. */
typedef struct cr_rng {
    uint64_t s;
} cr_rng;
static inline uint64_t cr_rng_next(cr_rng *r)
{
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
/* Uniform in [0, n) for n > 0 (bias below 2^-32 for the small n used here). */
static inline uint32_t cr_rng_below(cr_rng *r, uint32_t n) { return (uint32_t)((cr_rng_next(r) >> 32) % n); }

#ifdef __cplusplus
}
#endif
#endif
