/* PSRAM history dumper (one-shot HW probe, see docs/STOCK_RE.md §14).
 *
 * Flash this payload via the normal unsigned-GFH slot (0xA000). EXT
 * scatter-loads the stock RAM image (including the LZMA preset-dict
 * history buffer) before jumping to this entry point, and this payload
 * replaces MAUI init, so the history is still pristine when we read it.
 * Do NOT RAM-boot this via simple_da: that path skips EXT scatter-load
 * and the history would not exist.
 *
 * Protocol over USB CDC (host: firmware/tools/psram_capture.py):
 *   -> "HISTREADY remap=%04X\n"          (device, waits for sync byte)
   <- 'G'                                (host go)
 *   -> "HIST1 len=0017F8E0\n" + raw bytes + "\nHISTEND fnv=%08X\n"
 *   -> "SCRATCH1\n" + 256 raw bytes @0x1024C800 + "\nSCRATCHEND\n"
 */
#include <stdint.h>
#include "hal/mt6261.h"
#include "hal/usb_serial.h"

/* start.S fault path stores into crash_rec (.noinit, as in main.c). */
struct {
    uint32_t magic;
    uint32_t spsr;
    uint32_t lr;
    uint32_t pc;
    uint32_t sp;
} crash_rec __attribute__((section(".noinit"), used));

void delay_ms(uint32_t ms) {
    if ((GPT4_CON & 1u) == 0u) {
        GPT4_CON = 1u;
    }
    while (ms > 0u) {
        uint32_t chunk = (ms > 60000u) ? 60000u : ms;
        uint32_t start = GPT4_DAT;
        uint32_t ticks = chunk * GPT4_TICKS_MS;
        uint32_t guard = chunk * (DELAY_LOOPS_PER_MS * 2u) + 4096u;
        while ((uint32_t)(GPT4_DAT - start) < ticks && guard--) {
        }
        ms -= chunk;
    }
}

static void rtc_commit_wait(void) {
    RTC_WRTGR = 1u;
    uint32_t guard = 50000u;
    while ((RTC_BBPU & 0x0040u) && guard--) {
    }
}

/* Proven battery-hold sequence (same as main.c rtc_latch_power). */
static void rtc_latch_power(void) {
    for (uint32_t t = 0; t < 16u; t++) {
        RTC_BBPU |= 0x430Cu;
        rtc_commit_wait();
        if (RTC_BBPU & 0x0004u) {
            break;
        }
    }
    REG16(RTC_BASE + 0x0058u) &= (uint16_t)~0x000Eu;   /* RTC_PDN1 */
    rtc_commit_wait();
    REG16(RTC_BASE + 0x0050u) = 0xA357u;               /* POWERKEY1 */
    rtc_commit_wait();
    REG16(RTC_BASE + 0x0054u) = 0x67D2u;               /* POWERKEY2 */
    rtc_commit_wait();
    REG16(RTC_BASE + 0x004Cu) = 0x040Fu;               /* OSC32CON */
    rtc_commit_wait();
}

#define HIST_ADDR 0xF00E8BECu   /* PSRAM mirror VA (agent-6 §8) */
#define HIST_LEN  0x17F8E0u     /* preset-dict size */
#define SCRATCH_ADDR 0x1024C800u /* LZMA scratch segment-2 (XIP mirror) */

int main(void) {
    ANALOG_CG_CLR0 = ANALOG_CG_PMU_F26M;
    rtc_latch_power();

    usb_serial_init();

    /* Wait for enumeration, servicing EP0 meanwhile. */
    for (uint32_t t = 0; t < 20000u; t++) {
        usb_service();
        if (USB_CTRL_FADDR != 0u) {
            break;
        }
        delay_ms(1u);
    }

    /* Repeat HISTREADY until the host syncs with 'G'. The kernel
     * cdc_acm driver may buffer (and discard on detach) the first
     * print before the capture script claims the interface. */
    for (;;) {
        usb_printf("HISTREADY remap=%04X bbpu=%04X\n",
                   (uint32_t)EMI_REMAP, (uint32_t)RTC_BBPU);
        usb_flush();
        uint8_t got = 0u;
        for (uint32_t t = 0; t < 500u; t++) {
            usb_service();
            if (usb_available()) {
                got = (uint8_t)usb_getc();
                break;
            }
            delay_ms(1u);
        }
        if (got == (uint8_t)'G') {
            break;
        }
    }

    const volatile uint8_t *hist = (const volatile uint8_t *)HIST_ADDR;
    uint32_t fnv = 2166136261u;
    usb_printf("HIST1 len=%08X\n", (uint32_t)HIST_LEN);
    usb_flush();
    for (uint32_t off = 0; off < HIST_LEN; off += 1024u) {
        uint8_t buf[1024];
        uint32_t n = HIST_LEN - off;
        if (n > 1024u) n = 1024u;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t b = hist[off + i];
            buf[i] = b;
            fnv = (fnv ^ b) * 16777619u;
        }
        usb_write_raw(buf, n);
        if ((off & 0xFFFFu) == 0u) {
            usb_service();
        }
    }
    usb_printf("\nHISTEND fnv=%08X\n", (uint32_t)fnv);

    const volatile uint8_t *scr = (const volatile uint8_t *)SCRATCH_ADDR;
    uint8_t sbuf[256];
    for (uint32_t i = 0; i < 256u; i++) {
        sbuf[i] = scr[i];
    }
    usb_printf("SCRATCH1\n");
    usb_write_raw(sbuf, 256u);
    usb_printf("\nSCRATCHEND\n");

    for (;;) {
        usb_service();
    }
    return 0;
}
