/* Host test for the OS log (services/log.c): retained ring across a
 * simulated reset, severity levels, per-module overrides and the SD
 * flush header/content. The HAL/USB/SD calls are stubbed here.
 * Build/run:  make -C firmware test-log */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "services/log.h"
#include "hal/mt6261.h"
#include "hal/sd.h"
#include "hal/usb_serial.h"

static int failures = 0;

static void check(const char *what, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ---------------- stubs ---------------- */
static uint32_t now_ms;
uint32_t gpt4_now_ms(void) { return now_ms; }
uint32_t hal_irq_save(void) { return 0u; }
void hal_irq_restore(uint32_t cpsr) { (void)cpsr; }
int usb_is_connected(void) { return 0; }
void usb_printf(const char *fmt, ...) { (void)fmt; }

static char flush_name[16];
static char flush_text[4096];
static uint32_t flush_len;
static uint32_t flush_dir;
int sd_create_file(uint32_t dir_clus, const char *name, const uint8_t *data,
                   uint32_t len, sd_file_t *out)
{
    (void)out;
    flush_dir = dir_clus;
    snprintf(flush_name, sizeof(flush_name), "%s", name);
    if (len > sizeof(flush_text) - 1u) len = sizeof(flush_text) - 1u;
    memcpy(flush_text, data, len);
    flush_text[len] = '\0';
    flush_len = len;
    return 0;
}

static int text_has(const char *needle) { return strstr(flush_text, needle) != NULL; }

int main(void)
{
    /* ---- ring + retention across a reset ---- */
    os_log_init();
    os_log_clear();
    now_ms = 1000u;
    os_log("T", "first");
    os_log("T", "second");
    check("two lines stored", os_log_count() == 2u);
    check("oldest line readable", strcmp(os_log_line(0u), "001.0 T:first") == 0);
    check("sequence advances", os_log_seq_next() == 2u && os_log_oldest_seq() == 0u);

    /* "reset": statics keep their contents (no re-init of the store),
     * the next boot calls os_log_init again and must retain history. */
    now_ms = 0u;
    os_log_init();
    check("reset keeps previous lines", os_log_count() == 2u);
    now_ms = 500u;
    os_log("T", "after-reset");
    check("appends after reset", os_log_count() == 3u);
    check("timestamps rebased after reset",
          strcmp(os_log_line(2u), "000.5 T:after-reset") == 0);

    /* ---- severity levels ---- */
    os_log_clear();
    check("default level is INFO", os_log_level() == OS_LOG_INFO);
    os_log_set_level(OS_LOG_WARN);
    os_log("A", "info-drop");
    os_log_lvl(OS_LOG_ERR, "A", "err-keep");
    os_log_lvl(OS_LOG_DBG, "A", "dbg-drop");
    check("global WARN filters INFO/DBG", os_log_count() == 1u);
    check("ERR kept", strstr(os_log_line(0u), "err-keep") != NULL);

    /* module override: SD at DBG while global stays WARN */
    os_log_set_module_level("SD", OS_LOG_DBG);
    os_log_lvl(OS_LOG_DBG, "SD", "sd-dbg-keep");
    os_log_lvl(OS_LOG_DBG, "KPD", "kpd-dbg-drop");
    check("module override lets SD debug through", os_log_count() == 2u);
    check("module override query", os_log_module_level("SD") == OS_LOG_DBG);
    check("other tags keep global", os_log_module_level("KPD") == 0xFFu);
    os_log_set_module_level("SD", 0xFFu);
    check("module override removed", os_log_module_level("SD") == 0xFFu);
    os_log_set_level(OS_LOG_INFO);

    /* ---- SD flush ---- */
    flush_name[0] = '\0';
    check("flush succeeds", os_log_flush_sd(42u, "CRASH.TXT", "crash", "MAIN") == 0);
    check("file name passed", strcmp(flush_name, "CRASH.TXT") == 0);
    check("dir cluster passed", flush_dir == 42u);
    check("header has build id and reason",
          text_has("KOZO OS ") && text_has("reason=crash") && text_has("task=MAIN"));
    check("all lines written", text_has("err-keep") && text_has("sd-dbg-keep"));
    check("filtered lines absent", !text_has("info-drop") && !text_has("kpd-dbg-drop"));
    check("flush length matches lines", flush_len > 40u);

    if (failures != 0) {
        printf("LOG TEST FAILED (%d failures)\n", failures);
        return 1;
    }
    printf("LOG TEST OK (0 failures)\n");
    return 0;
}
