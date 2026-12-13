#include "hal/torch.h"
#include "hal/mt6261.h"

void torch_set(uint8_t on) {
    uint32_t cpsr = hal_irq_save();
    GPIO_MODE(0u) &= ~(0xFu << 4);            /* pin1 mode0 = GPIO */
    GPIO_DIR_SET(1u) = (1u << GPIO_TORCH_PIN);
    if (on) {
        GPIO_DOUT_SET(1u) = (1u << GPIO_TORCH_PIN);
    } else {
        GPIO_DOUT_CLR(1u) = (1u << GPIO_TORCH_PIN);
    }
    hal_irq_restore(cpsr);
}

uint8_t torch_get(void) {
    /* HW truth (DOUT bit) */
    return (uint8_t)((GPIO_DOUT(0u) >> GPIO_TORCH_PIN) & 1u);
}

void torch_toggle(void) {
    uint32_t cpsr = hal_irq_save();
    uint8_t next = torch_get() ? 0u : 1u;
    GPIO_MODE(0u) &= ~(0xFu << 4);
    GPIO_DIR_SET(1u) = (1u << GPIO_TORCH_PIN);
    if (next) {
        GPIO_DOUT_SET(1u) = (1u << GPIO_TORCH_PIN);
    } else {
        GPIO_DOUT_CLR(1u) = (1u << GPIO_TORCH_PIN);
    }
    hal_irq_restore(cpsr);
}
