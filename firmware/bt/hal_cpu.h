#ifndef HAL_CPU_H
#define HAL_CPU_H

#ifdef __cplusplus
extern "C" {
#endif

/* Nesting-safe critical sections for the BTstack run loop (implemented in
 * hal_cpu.c via hal_irq_save/hal_irq_restore). */
void hal_cpu_disable_irqs(void);
void hal_cpu_enable_irqs(void);
void hal_cpu_enable_irqs_and_sleep(void);

#ifdef __cplusplus
}
#endif

#endif /* HAL_CPU_H */
