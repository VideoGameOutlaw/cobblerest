/* ARMv7-M port (Cortex-M3/M4 without FPU context) for the Cobblerest kernel.
 *
 * Status: compiled with arm-none-eabi-gcc; never run on hardware or in an
 * emulator. Critical sections mask interrupts with PRIMASK, the context
 * switch runs in PendSV at the lowest exception priority, and SysTick drives
 * the tick. Tickless idle is not implemented here (the idle task sleeps with
 * WFI between ticks); cfg.tickless is ignored. Tasks run on the process stack
 * (PSP); exceptions use the main stack. */
#include "kernel.h"

#define REG(addr) (*(volatile uint32_t *)(addr))
#define SCB_ICSR REG(0xE000ED04u)
#define SCB_SHPR3 REG(0xE000ED20u)
#define SYST_CSR REG(0xE000E010u)
#define SYST_RVR REG(0xE000E014u)
#define SYST_CVR REG(0xE000E018u)
#define ICSR_PENDSVSET (1u << 28)

static volatile unsigned nesting;

void cr_port_init(void) { nesting = 0; }

void cr_port_enter_critical(void)
{
    __asm volatile("cpsid i" ::: "memory");
    nesting++;
}

void cr_port_exit_critical(void)
{
    if (--nesting == 0)
        __asm volatile("cpsie i" ::: "memory");
}

unsigned cr_port_nesting(void) { return nesting; }

int cr_port_in_isr(void)
{
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    return ipsr != 0;
}

void cr_port_pend_switch(void) { SCB_ICSR = ICSR_PENDSVSET; }
int cr_port_switch_pending(void) { return (SCB_ICSR & ICSR_PENDSVSET) != 0; }
uint64_t cr_port_timestamp(void) { return cr__k.tick; }

static void trampoline(void)
{
    cr_task *t = cr_task_self();
    t->entry(t->arg);
    cr_task_exit();
}

/* Hardware frame (r0-r3, r12, lr, pc, xpsr) below eight software-saved
 * registers (r4-r11). */
void cr_port_init_stack(cr_task *t)
{
    uint32_t *sp = (uint32_t *)(((uintptr_t)t->stack + t->stack_size) & ~(uintptr_t)7);
    *--sp = 0x01000000u;                              /* xPSR: Thumb */
    *--sp = (uint32_t)(uintptr_t)trampoline & ~1u;    /* pc */
    *--sp = (uint32_t)(uintptr_t)cr_task_exit;        /* lr */
    for (int i = 0; i < 5; i++)
        *--sp = 0;                                    /* r12, r3, r2, r1, r0 */
    for (int i = 0; i < 8; i++)
        *--sp = 0;                                    /* r11..r4 */
    t->sp = sp;
}

void cr_port_task_exit(void)
{
    cr__resched();
    nesting = 0;
    __asm volatile("cpsie i" ::: "memory");
    for (;;)
        __asm volatile("wfi");
}

void cr_port_idle(void) { __asm volatile("wfi"); }

/* Called from PendSV with interrupts masked: stores the outgoing stack
 * pointer and returns the incoming one. */
void *cr_cm_switch(void *sp)
{
    if (cr__k.current)
        cr__k.current->sp = sp;
    return cr__switch_context()->sp;
}

__attribute__((naked)) void PendSV_Handler(void)
{
    __asm volatile("cpsid i\n"
                   "mrs r0, psp\n"
                   "stmdb r0!, {r4-r11}\n"
                   "push {r3, lr}\n"
                   "bl cr_cm_switch\n"
                   "pop {r3, lr}\n"
                   "ldmia r0!, {r4-r11}\n"
                   "msr psp, r0\n"
                   "isb\n"
                   "cpsie i\n"
                   "bx lr\n");
}

/* SysTick has the lowest interrupt priority above PendSV, so the tick runs
 * with interrupts masked: a handler that calls the kernel must not preempt
 * it in the middle of a list update. */
void SysTick_Handler(void)
{
    cr_port_enter_critical();
    cr__k.stats.tick_irqs++;
    cr__tick_announce(1);
    cr_port_exit_critical();
}

/* Starts the scheduler; does not return. The first PendSV saves nothing
 * because no task is current yet. */
void cr_cm_start(uint32_t core_hz, uint32_t tick_hz)
{
    static uint32_t boot_psp[32];
    SCB_SHPR3 |= 0xFFu << 16;  /* PendSV: lowest priority */
    SCB_SHPR3 |= 0xFEu << 24;  /* SysTick: just above it */
    SYST_RVR = core_hz / tick_hz - 1u;
    SYST_CVR = 0;
    SYST_CSR = 7u; /* processor clock, interrupt, enable */
    cr__k.started = 1;
    __asm volatile("msr psp, %0\n"
                   "mov r0, #2\n"
                   "msr control, r0\n" /* thread mode uses PSP */
                   "isb\n" ::"r"(&boot_psp[32])
                   : "r0", "memory");
    cr_port_pend_switch();
    nesting = 0;
    __asm volatile("cpsie i" ::: "memory");
    for (;;)
        __asm volatile("wfi");
}
