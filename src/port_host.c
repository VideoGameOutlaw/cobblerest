/* Host port: every task runs on its own static stack inside one OS thread.
 *
 * Context switching uses a 15-instruction assembly routine on x86-64 and
 * arm64 that saves the callee-saved registers on the old stack and loads
 * them from the new one. Other targets (or -DCOBBLEREST_UCONTEXT) fall back
 * to POSIX ucontext, which macOS marks deprecated and which saves the signal
 * mask with a system call on every switch.
 *
 * Time is simulated: cr_work() advances a subtick counter, and every subtick
 * boundary outside a critical section is an interrupt point where pending
 * tick and simulated interrupts run, followed by any pending context switch.
 * Nothing depends on the wall clock, so a run is a pure function of its
 * inputs and seed. */
#if !defined(COBBLEREST_UCONTEXT) && defined(__x86_64__)
#define CR_SWITCH_X86_64 1
#elif !defined(COBBLEREST_UCONTEXT) && defined(__aarch64__)
#define CR_SWITCH_ARM64 1
#else
#define CR_SWITCH_UCONTEXT 1
#if !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#endif

#include "cobblerest_sim.h"
#include "kernel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef CR_SWITCH_UCONTEXT
#include <ucontext.h>
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
static ucontext_t uc_task[CR_MAX_TASKS], uc_main;
#endif

#if defined(__SANITIZE_ADDRESS__)
#define CR_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define CR_ASAN 1
#endif
#endif
#ifdef CR_ASAN
#include <sanitizer/asan_interface.h>
#include <sanitizer/common_interface_defs.h>
static const void *main_stack_lo;
static size_t main_stack_size;
static int switching_from_main;
#endif

#if defined(__APPLE__)
#define CR_SYM(x) "_" #x
#define CR_FUNC_TYPE(x) ""
#else
#define CR_SYM(x) #x
#define CR_FUNC_TYPE(x) ".type " #x ",@function\n"
#endif

void cr_ctx_swap(void **save_sp, void *load_sp);

#ifdef CR_SWITCH_X86_64
__asm__(".text\n"
        ".globl " CR_SYM(cr_ctx_swap) "\n" CR_FUNC_TYPE(cr_ctx_swap) ".p2align 4\n" CR_SYM(cr_ctx_swap) ":\n"
        "  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
        "  movq %rsp, (%rdi)\n"
        "  movq %rsi, %rsp\n"
        "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n"
        "  ret\n");
#endif

#ifdef CR_SWITCH_ARM64
__asm__(".text\n"
        ".globl " CR_SYM(cr_ctx_swap) "\n" CR_FUNC_TYPE(cr_ctx_swap) ".p2align 4\n" CR_SYM(cr_ctx_swap) ":\n"
        "  sub sp, sp, #160\n"
        "  stp x19, x20, [sp, #0]\n  stp x21, x22, [sp, #16]\n  stp x23, x24, [sp, #32]\n"
        "  stp x25, x26, [sp, #48]\n  stp x27, x28, [sp, #64]\n  stp x29, x30, [sp, #80]\n"
        "  stp d8, d9, [sp, #96]\n  stp d10, d11, [sp, #112]\n  stp d12, d13, [sp, #128]\n"
        "  stp d14, d15, [sp, #144]\n"
        "  mov x9, sp\n  str x9, [x0]\n  mov sp, x1\n"
        "  ldp x19, x20, [sp, #0]\n  ldp x21, x22, [sp, #16]\n  ldp x23, x24, [sp, #32]\n"
        "  ldp x25, x26, [sp, #48]\n  ldp x27, x28, [sp, #64]\n  ldp x29, x30, [sp, #80]\n"
        "  ldp d8, d9, [sp, #96]\n  ldp d10, d11, [sp, #112]\n  ldp d12, d13, [sp, #128]\n"
        "  ldp d14, d15, [sp, #144]\n"
        "  add sp, sp, #160\n"
        "  ret\n");
#endif

#define MAX_IRQS 64

static struct {
    unsigned nesting;
    int in_isr;
    int in_sim; /* 0 while cr_sim_run's caller runs */
    int switch_pending;
    uint64_t now;     /* subticks */
    uint64_t stop;    /* subticks */
    uint64_t ticks;   /* tick boundaries delivered to the kernel */
    void *main_sp;
    struct {
        uint64_t at;
        cr_isr_fn fn;
        void *arg;
    } irq[MAX_IRQS];
    unsigned nirq;
    uint32_t rand_gap;
    cr_rng rand;
    uint64_t rand_next;
    cr_isr_fn rand_fn;
    void *rand_arg;
} P;

const char *cr_sim_switch_method(void)
{
#if defined(CR_SWITCH_X86_64)
    return "asm-x86_64";
#elif defined(CR_SWITCH_ARM64)
    return "asm-arm64";
#else
    return "ucontext";
#endif
}

/* from == NULL or to == NULL stands for the context of cr_sim_run's caller. */
static void switch_between(cr_task *from, cr_task *to, int from_dying)
{
#ifdef CR_ASAN
    void *fake = NULL;
    switching_from_main = from == NULL;
    __sanitizer_start_switch_fiber(from_dying ? NULL : &fake, to ? to->stack : main_stack_lo,
                                   to ? to->stack_size : main_stack_size);
#else
    (void)from_dying;
#endif
#ifdef CR_SWITCH_UCONTEXT
    swapcontext(from ? &uc_task[from->id] : &uc_main, to ? &uc_task[to->id] : &uc_main);
#else
    cr_ctx_swap(from ? &from->sp : &P.main_sp, to ? to->sp : P.main_sp);
#endif
#ifdef CR_ASAN
    const void *lo;
    size_t size;
    int from_main = switching_from_main;
    __sanitizer_finish_switch_fiber(fake, &lo, &size);
    if (from_main) {
        main_stack_lo = lo;
        main_stack_size = size;
    }
#endif
}

static void trampoline(void)
{
#ifdef CR_ASAN
    const void *lo;
    size_t size;
    int from_main = switching_from_main;
    __sanitizer_finish_switch_fiber(NULL, &lo, &size);
    if (from_main) {
        main_stack_lo = lo;
        main_stack_size = size;
    }
#endif
    cr_task *t = cr_task_self();
    t->entry(t->arg);
    cr_task_exit();
}

void cr_port_init_stack(cr_task *t)
{
#ifdef CR_ASAN
    __asan_unpoison_memory_region(t->stack, t->stack_size);
#endif
#ifdef CR_SWITCH_UCONTEXT
    ucontext_t *uc = &uc_task[t->id];
    getcontext(uc);
    uc->uc_stack.ss_sp = t->stack;
    uc->uc_stack.ss_size = t->stack_size;
    uc->uc_link = NULL;
    makecontext(uc, trampoline, 0);
#else
    uintptr_t top = ((uintptr_t)t->stack + t->stack_size) & ~(uintptr_t)15;
    uintptr_t *sp = (uintptr_t *)top;
#if defined(CR_SWITCH_X86_64)
    *--sp = 0;                      /* fake return address: trampoline sees rsp % 16 == 8 */
    *--sp = (uintptr_t)trampoline;  /* popped by ret */
    for (int i = 0; i < 6; i++)
        *--sp = 0;                  /* rbp rbx r12 r13 r14 r15 */
#else
    sp -= 20;                       /* x19..x30 and d8..d15, 160 bytes */
    memset(sp, 0, 160);
    sp[11] = (uintptr_t)trampoline; /* x30 at offset 88 */
#endif
    t->sp = sp;
#endif
}

void cr_port_init(void)
{
    memset(&P, 0, sizeof P);
}

unsigned cr_port_nesting(void) { return P.nesting; }
int cr_port_switch_pending(void) { return P.switch_pending; }
int cr_port_in_isr(void) { return P.in_isr; }
uint64_t cr_port_timestamp(void) { return P.now; }
uint64_t cr_sim_now(void) { return P.now; }

static void do_switch(void)
{
    P.switch_pending = 0;
    cr_task *from = cr__k.current;
    cr_task *to = cr__switch_context();
    if (to != from)
        switch_between(from, to, from->state == CR_TASK_DEAD);
}

static void run_isr(cr_isr_fn fn, void *arg)
{
    P.in_isr = 1;
    P.nesting++;
    fn(arg);
    P.nesting--;
    P.in_isr = 0;
}

static void tick_isr(void *arg)
{
    uint32_t n = (uint32_t)(uintptr_t)arg;
    cr__k.stats.tick_irqs++;
    if (n > 1)
        cr__trace(CR_TR_IRQ, cr__k.current->id, 0, n);
    cr__tick_announce(n);
}

static int next_external(uint64_t *at)
{
    int best = -1;
    for (unsigned i = 0; i < P.nirq; i++)
        if (best < 0 || P.irq[i].at < P.irq[best].at)
            best = (int)i;
    if (best >= 0)
        *at = P.irq[best].at;
    return best;
}

/* An interrupt point: deliver due interrupts, then switch if needed. */
static void poll(void)
{
    if (P.nesting || P.in_isr || !P.in_sim)
        return;
    for (;;) {
        uint32_t spt = cr__k.cfg.subticks_per_tick;
        uint64_t at;
        if (P.now >= (P.ticks + 1) * spt) {
            P.ticks++;
            run_isr(tick_isr, (void *)(uintptr_t)1);
            continue;
        }
        int i = next_external(&at);
        if (i >= 0 && at <= P.now) {
            cr_isr_fn fn = P.irq[i].fn;
            void *arg = P.irq[i].arg;
            P.irq[i] = P.irq[--P.nirq];
            cr__trace(CR_TR_IRQ, cr__k.current->id, 1, 0);
            run_isr(fn, arg);
            continue;
        }
        if (P.rand_gap && P.rand_next <= P.now) {
            P.rand_next = P.now + 1 + cr_rng_below(&P.rand, 2 * P.rand_gap - 1);
            cr__trace(CR_TR_IRQ, cr__k.current->id, 1, 0);
            run_isr(P.rand_fn, P.rand_arg);
            continue;
        }
        if (P.now >= P.stop) {
            switch_between(cr__k.current, NULL, 0); /* back to cr_sim_run's caller */
            continue;
        }
        if (P.switch_pending) {
            do_switch();
            continue;
        }
        return;
    }
}

void cr_port_enter_critical(void) { P.nesting++; }

void cr_port_exit_critical(void)
{
    if (P.nesting == 0) {
        fprintf(stderr, "cobblerest: unbalanced critical section\n");
        abort();
    }
    if (--P.nesting == 0 && !P.in_isr)
        poll();
}

void cr_port_pend_switch(void)
{
    P.switch_pending = 1;
    if (P.nesting == 0 && !P.in_isr)
        poll();
}

void cr_port_task_exit(void)
{
    P.nesting = 0;
    do_switch();
    fprintf(stderr, "cobblerest: dead task resumed\n");
    abort();
}

void cr_work(uint32_t subticks)
{
    /* The interrupt point is at the start of each subtick, so work that ends
     * on a tick boundary is complete before that tick's interrupt runs. */
    for (uint32_t i = 0; i < subticks; i++) {
        poll();
        P.now++;
        if (cr__k.current)
            cr__k.current->run_subticks++;
    }
    /* Keep cr_now() current: deliver a tick that falls due exactly as the
     * work ends, but leave any preemption it causes to the next interrupt
     * point (which comes before simulated time advances again). */
    if (!P.nesting && !P.in_isr && P.in_sim)
        while (P.now >= (P.ticks + 1) * cr__k.cfg.subticks_per_tick) {
            P.ticks++;
            run_isr(tick_isr, (void *)(uintptr_t)1);
        }
}

void cr_work_ticks(uint32_t ticks) { cr_work(ticks * cr__k.cfg.subticks_per_tick); }

/* Tickless idle: jump straight to the next event and announce all elapsed
 * ticks with one interrupt. With ticks on, idle burns one subtick at a time. */
void cr_port_idle(void)
{
    if (cr__k.cfg.tickless) {
        uint32_t spt = cr__k.cfg.subticks_per_tick;
        uint64_t target = P.stop, at;
        cr_tick d = cr__ticks_to_next_wake();
        if (d != CR_FOREVER && (P.ticks + d) * spt < target)
            target = (P.ticks + d) * spt;
        if (next_external(&at) >= 0 && at < target)
            target = at;
        if (P.rand_gap && P.rand_next < target)
            target = P.rand_next;
        if (target > P.now + 1) {
            cr__k.current->run_subticks += target - P.now;
            P.now = target;
            uint64_t due = P.now / spt;
            if (due > P.ticks) {
                uint32_t n = (uint32_t)(due - P.ticks);
                P.ticks = due;
                run_isr(tick_isr, (void *)(uintptr_t)n);
            }
            poll();
            return;
        }
    }
    cr_work(1);
}

int cr_sim_irq_at(uint64_t subtick, cr_isr_fn fn, void *arg)
{
    if (P.nirq >= MAX_IRQS || !fn)
        return CR_EFULL;
    P.irq[P.nirq].at = subtick;
    P.irq[P.nirq].fn = fn;
    P.irq[P.nirq].arg = arg;
    P.nirq++;
    return CR_OK;
}

void cr_sim_random_irq(uint32_t mean_gap, uint64_t seed, cr_isr_fn fn, void *arg)
{
    P.rand_gap = fn ? mean_gap : 0;
    P.rand.s = seed;
    P.rand_fn = fn;
    P.rand_arg = arg;
    if (P.rand_gap)
        P.rand_next = P.now + 1 + cr_rng_below(&P.rand, 2 * P.rand_gap - 1);
}

void cr_sim_run(uint64_t ticks)
{
    P.stop = ticks * cr__k.cfg.subticks_per_tick;
    P.in_sim = 1;
    if (!cr__k.started) {
        cr__k.started = 1;
        switch_between(NULL, cr__switch_context(), 0);
    } else if (P.now < P.stop) {
        if (P.switch_pending) /* tasks created between runs */
            cr__switch_context();
        P.switch_pending = 0;
        switch_between(NULL, cr__k.current, 0);
    }
    P.in_sim = 0;
}
