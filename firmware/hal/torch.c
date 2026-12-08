#include "hal/torch.h"
#include "hal/mt6261.h"

static uint8_t torch_state = 0u;

void torch_set(uint8_t on) {
    GPIO_MODE(0u) &= ~(0xFu << 4);            /* pin1 mode0 = GPIO */
    GPIO_DIR_SET(1u) = (1u << GPIO_TORCH_PIN);
    if (on) {
        GPIO_DOUT_SET(1u) = (1u << GPIO_TORCH_PIN);
    } else {
        GPIO_DOUT_CLR(1u) = (1u << GPIO_TORCH_PIN);
    }
    torch_state = on ? 1u : 0u;
}

uint8_t torch_get(void) {
    /* HW truth (DOUT bit), not the shadow: lcd_setup_gpio() can clear
     * GPIO1 behind our back, desyncing torch_state (audit round 3). */
    return (uint8_t)((GPIO_DOUT(0u) >> GPIO_TORCH_PIN) & 1u);
}

void torch_toggle(void) {
    torch_set(torch_get() ? 0u : 1u);
}
