#include "hal_cpu.h"
#include "hal/mt6261.h"

/* Nesting-safe critical section for the BTstack run loop. */
static uint32_t hal_cpu_saved_cpsr;
static uint32_t hal_cpu_nest;

void hal_cpu_disable_irqs(void) {
    uint32_t cpsr = hal_irq_save();
    if (hal_cpu_nest++ == 0u) {
        hal_cpu_saved_cpsr = cpsr;
    }
}

void hal_cpu_enable_irqs(void) {
    if (hal_cpu_nest > 0u && --hal_cpu_nest == 0u) {
        hal_irq_restore(hal_cpu_saved_cpsr);
    }
}

void hal_cpu_enable_irqs_and_sleep(void) {
    /* No low-power entry in this port: the cooperative scheduler decides
     * when to idle; BTstack must not block the UI task. */
    hal_cpu_enable_irqs();
}
