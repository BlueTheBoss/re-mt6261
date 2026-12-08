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
    return torch_state;
}

void torch_toggle(void) {
    torch_set(torch_state ? 0u : 1u);
}
