/* OS log: fixed ring of short lines, severity-filtered, retained across
 * resets (.noinit) and flushable to SD as text.
 *
 * The ring survives a crash/reset because the MT6261 SRAM is not cleared
 * by a warm reset and start.S only clears the .bss span. os_log_init()
 * keeps valid history and rebases the timestamp clock; main.c flushes it
 * to CRASH.TXT on the boot after a crash, the shell flushes LOG.TXT at
 * clean shutdown. */
#include <stdarg.h>
#include <stddef.h>
#include "services/log.h"
#include "hal/mt6261.h"
#include "hal/usb_serial.h"
#include "hal/sd.h"
#include "version.h"

#define LOG_MAGIC 0x4C4F4731u /* "LOG1": store holds a valid ring */

typedef struct {
    uint32_t magic;
    uint32_t seq_next; /* monotonic line sequence (host gap detect) */
    uint32_t t0;       /* ms epoch the timestamps are relative to */
    uint16_t head;     /* next write slot */
    uint16_t cnt;      /* stored lines (<= OS_LOG_CAP) */
    char lines[OS_LOG_CAP][OS_LOG_LEN];
} log_store_t;

/* NOLOAD, not zeroed by start.S: retained across warm resets. */
static log_store_t g_log __attribute__((section(".noinit"), used));

/* Severity filter: global level plus per-tag overrides (runtime only,
 * deliberately not persisted). Tags are copied: console tokens point
 * into a reused line buffer. */
static uint8_t g_level = OS_LOG_INFO;
typedef struct {
    char tag[12];
    uint8_t level;
    uint8_t used;
} log_mod_t;
#define LOG_MODULES 8u
static log_mod_t g_modules[LOG_MODULES];

typedef struct {
    char *dst;
    uint16_t pos;
    uint16_t max;
} log_out_t;

static void out_ch(log_out_t *o, char c) {
    if (o->pos + 1u < o->max) {
        o->dst[o->pos++] = c;
    }
}

static void out_str(log_out_t *o, const char *s) {
    if (!s) s = "(null)";
    while (*s) out_ch(o, *s++);
}

static void out_uint(log_out_t *o, uint32_t val, uint32_t base, int width, char pad, int upper, int neg) {
    char tmp[16];
    const char *digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    do {
        tmp[n++] = digs[val % base];
        val /= base;
    } while (val != 0u && n < (int)sizeof(tmp));
    int total = n + (neg ? 1 : 0);
    if (neg && pad == '0') out_ch(o, '-');
    for (int i = total; i < width; i++) out_ch(o, pad);
    if (neg && pad != '0') out_ch(o, '-');
    while (n > 0) out_ch(o, tmp[--n]);
}

static uint8_t tag_eq(const char *a, const char *b) {
    if (a == NULL || b == NULL) return 0u;
    while (*a != '\0' && *a == *b) { a++; b++; }
    return (*a == '\0' && *b == '\0') ? 1u : 0u;
}

static uint8_t effective_level(const char *tag) {
    for (uint8_t i = 0u; i < LOG_MODULES; i++) {
        if (g_modules[i].used != 0u && tag_eq(g_modules[i].tag, tag)) {
            return g_modules[i].level;
        }
    }
    return g_level;
}

void os_log_init(void) {
    uint32_t cpsr = hal_irq_save();
    /* .noinit survives warm resets, but a random/corrupted retained
     * head or count must never be used as a ring index. */
    if (g_log.magic != LOG_MAGIC || g_log.head >= OS_LOG_CAP ||
        g_log.cnt > OS_LOG_CAP) {
        g_log.magic = LOG_MAGIC;
        g_log.seq_next = 0u;
        g_log.head = 0u;
        g_log.cnt = 0u;
    }
    /* Rebase the clock every boot: retained lines keep their baked
     * timestamps, new lines count from this boot. */
    g_log.t0 = gpt4_now_ms();
    hal_irq_restore(cpsr);
}

void os_log_clear(void) {
    uint32_t cpsr = hal_irq_save();
    g_log.head = 0u;
    g_log.cnt = 0u;
    hal_irq_restore(cpsr);
}

void os_log_set_level(uint8_t level) { g_level = level; }
uint8_t os_log_level(void) { return g_level; }

void os_log_set_module_level(const char *tag, uint8_t level) {
    uint8_t free_slot = LOG_MODULES;
    if (tag == NULL) return;
    for (uint8_t i = 0u; i < LOG_MODULES; i++) {
        if (g_modules[i].used != 0u && tag_eq(g_modules[i].tag, tag)) {
            if (level == 0xFFu) g_modules[i].used = 0u;
            else g_modules[i].level = level;
            return;
        }
        if (g_modules[i].used == 0u && free_slot == LOG_MODULES) free_slot = i;
    }
    if (level != 0xFFu && free_slot < LOG_MODULES) {
        uint8_t n = 0u;
        while (tag[n] != '\0' && n < (uint8_t)(sizeof(g_modules[0].tag) - 1u)) {
            g_modules[free_slot].tag[n] = tag[n];
            n++;
        }
        g_modules[free_slot].tag[n] = '\0';
        g_modules[free_slot].level = level;
        g_modules[free_slot].used = 1u;
    }
}

uint8_t os_log_module_level(const char *tag) {
    for (uint8_t i = 0u; i < LOG_MODULES; i++) {
        if (g_modules[i].used != 0u && tag_eq(g_modules[i].tag, tag)) {
            return g_modules[i].level;
        }
    }
    return 0xFFu;
}

static void log_v(uint8_t level, const char *tag, const char *fmt, va_list ap) {
    char tmp_line[OS_LOG_LEN];
    log_out_t o = { tmp_line, 0u, OS_LOG_LEN };

    if (level > effective_level(tag)) return;

    /* Timestamp in tenths of a second since boot (wrap-safe gpt4_now_ms) */
    uint32_t dt_ms = (uint32_t)(gpt4_now_ms() - g_log.t0);
    uint32_t sec = dt_ms / 1000u;
    uint32_t tenth = (dt_ms % 1000u) / 100u;
    out_uint(&o, sec % 1000u, 10u, 3, '0', 0, 0);
    out_ch(&o, '.');
    out_ch(&o, (char)('0' + tenth));
    out_ch(&o, ' ');
    if (tag) {
        out_str(&o, tag);
        out_ch(&o, ':');
    }

    while (*fmt) {
        if (*fmt != '%') {
            out_ch(&o, *fmt++);
            continue;
        }
        fmt++;
        char pad = ' ';
        int width = 0;
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') {
            if (width < 32) width = width * 10 + (*fmt - '0');
            fmt++;
        }
        switch (*fmt) {
        case 'c':
            out_ch(&o, (char)va_arg(ap, int));
            break;
        case 's':
            out_str(&o, va_arg(ap, const char *));
            break;
        case 'd': {
            int32_t v = va_arg(ap, int32_t);
            if (v < 0) {
                out_uint(&o, (uint32_t)(-(v + 1)) + 1u, 10u, width, pad, 0, 1);
            } else {
                out_uint(&o, (uint32_t)v, 10u, width, pad, 0, 0);
            }
            break;
        }
        case 'u':
            out_uint(&o, va_arg(ap, uint32_t), 10u, width, pad, 0, 0);
            break;
        case 'x':
            out_uint(&o, va_arg(ap, uint32_t), 16u, width, pad, 0, 0);
            break;
        case 'X':
            out_uint(&o, va_arg(ap, uint32_t), 16u, width, pad, 1, 0);
            break;
        case '%':
            out_ch(&o, '%');
            break;
        case '\0':
            fmt--;
            break;
        default:
            out_ch(&o, '%');
            out_ch(&o, *fmt);
            break;
        }
        fmt++;
    }
    tmp_line[o.pos] = '\0';

    uint32_t cpsr = hal_irq_save();
    char *slot = g_log.lines[g_log.head];
    for (uint16_t i = 0u; i <= o.pos; i++) {
        slot[i] = tmp_line[i];
    }
    g_log.head = (uint16_t)((g_log.head + 1u) % OS_LOG_CAP);
    if (g_log.cnt < OS_LOG_CAP) g_log.cnt++;
    g_log.seq_next++;
    hal_irq_restore(cpsr);

    if (usb_is_connected()) {
        usb_printf("[%s]\n", tmp_line);
    }
}

void os_log(const char *tag, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_v(OS_LOG_INFO, tag, fmt, ap);
    va_end(ap);
}

void os_log_lvl(uint8_t level, const char *tag, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_v(level, tag, fmt, ap);
    va_end(ap);
}

uint16_t os_log_count(void) {
    return g_log.cnt;
}

uint32_t os_log_seq_next(void) {
    return g_log.seq_next;
}

uint32_t os_log_oldest_seq(void) {
    return g_log.seq_next - (uint32_t)g_log.cnt;
}

const char *os_log_line(uint16_t idx_from_oldest) {
    if (idx_from_oldest >= g_log.cnt) return "";
    uint16_t start = (g_log.cnt < OS_LOG_CAP) ? 0u : g_log.head;
    uint16_t pos = (uint16_t)((start + idx_from_oldest) % OS_LOG_CAP);
    return g_log.lines[pos];
}

void os_log_dump_usb(void) {
    usb_printf("--- OS LOG (%u lines) ---\n", (uint32_t)g_log.cnt);
    for (uint16_t i = 0u; i < g_log.cnt; i++) {
        usb_printf("%s\n", os_log_line(i));
    }
}

/* PSRAM: the assembled file is ~3 KB and callers run on the USB task
 * (84 B stack headroom) or the UI task at shutdown. */
static uint8_t g_flush_buf[OS_LOG_CAP * OS_LOG_LEN + 80u]
    __attribute__((section(".psram_bss"), aligned(4)));

int os_log_flush_sd(uint32_t dir_clus, const char *name,
                    const char *reason, const char *task) {
    log_out_t o = { (char *)g_flush_buf, 0u, (uint16_t)sizeof(g_flush_buf) };

    out_str(&o, "KOZO OS " GIT_HASH " " BUILD_DATE " reason=");
    out_str(&o, reason ? reason : "?");
    out_str(&o, " task=");
    out_str(&o, task ? task : "?");
    out_ch(&o, '\n');
    uint16_t n = g_log.cnt;
    for (uint16_t i = 0u; i < n; i++) {
        out_str(&o, os_log_line(i));
        out_ch(&o, '\n');
    }
    return sd_create_file(dir_clus, name, g_flush_buf, o.pos, NULL);
}
