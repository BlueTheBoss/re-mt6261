#include "hal/headset.h"
#include "hal/mt6261.h"

int headset_present(void) {
    /* DIN1 bit20: idle high, pulled low by headset insertion. */
    return (GPIO_DIN(52u) & (1u << 20)) == 0u ? 1 : 0;
}
