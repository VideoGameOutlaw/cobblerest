/* Minimal Cortex-M4 image: two tasks sharing a semaphore. It exists to prove
 * that the kernel and the port link into a bare-metal binary (see
 * scripts/build_cortex_m.sh); it has not been run on hardware. */
#include <stdint.h>

#include "cobblerest.h"

void cr_cm_start(uint32_t core_hz, uint32_t tick_hz);
void PendSV_Handler(void);
void SysTick_Handler(void);
int main(void);

static cr_task producer, consumer;
static cr_sem sem;
static _Alignas(8) unsigned char stack_a[4096], stack_b[4096];
volatile uint32_t consumed;

static void produce(void *arg)
{
    (void)arg;
    for (;;) {
        cr_sem_give(&sem);
        cr_delay(10);
    }
}

static void consume(void *arg)
{
    (void)arg;
    for (;;)
        if (cr_sem_take(&sem, CR_FOREVER) == CR_OK)
            consumed++;
}

extern uint32_t _estack, _sidata, _sdata, _edata, _sbss, _ebss;
static void reset(void)
{
    const uint32_t *src = &_sidata;
    for (uint32_t *p = &_sdata; p < &_edata;)
        *p++ = *src++; /* initialised data from flash */
    for (uint32_t *p = &_sbss; p < &_ebss;)
        *p++ = 0;
    main();
}
static void hang(void) { for (;;) {} }

__attribute__((section(".isr_vector"), used)) void (*const vectors[16])(void) = {
    (void (*)(void))&_estack, reset, hang, hang, hang, hang, hang, 0, 0, 0, 0,
    hang, hang, 0, PendSV_Handler, SysTick_Handler,
};

int main(void)
{
    cr_config cfg;
    cr_config_default(&cfg);
    cr_kernel_init(&cfg);
    cr_sem_init(&sem, "sem", 0, 4);
    cr_task_create(&producer, "producer", produce, 0, 3, stack_a, sizeof stack_a);
    cr_task_create(&consumer, "consumer", consume, 0, 2, stack_b, sizeof stack_b);
    cr_cm_start(16000000u, 1000u);
    return 0;
}
