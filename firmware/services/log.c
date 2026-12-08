#include <stdarg.h>
#include "services/log.h"
#include "hal/mt6261.h"
#include "hal/usb_serial.h"

static char log_buf[OS_LOG_CAP][OS_LOG_LEN];
static uint16_t log_head = 0u;  /* next write slot */
static uint16_t log_cnt = 0u;   /* total stored (<= OS_LOG_CAP) */
static uint32_t log_seq_next = 0u;   /* monotonic sequence (host gap detect) */
static uint32_t log_t0 = 0u;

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

static void out_uint(log_out_t *o, uint32_t val, uint32_t base, int width, char pad, int upper) {
    char tmp[16];
    const char *digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    do {
        tmp[n++] = digs[val % base];
        val /= base;
    } while (val != 0u && n < (int)sizeof(tmp));
    for (int i = n; i < width; i++) out_ch(o, pad);
    while (n > 0) out_ch(o, tmp[--n]);
}

void os_log_init(void) {
    log_t0 = GPT4_DAT;
    log_head = 0u;
    log_cnt = 0u;
}

void os_log_clear(void) {
    log_head = 0u;
    log_cnt = 0u;
}

void os_log(const char *tag, const char *fmt, ...) {
    /* NOTE: IRQ-off critical section (audit P8.3) tried here and
     * reverted for boot-wedge bisect — suspected of hanging the
     * boot at the first os_log call. Re-add via portENTER_CRITICAL
     * (kernel) once diagnosed. */
    char *slot = log_buf[log_head];
    log_out_t o = { slot, 0u, OS_LOG_LEN };

    /* Timestamp in tenths of a second since boot */
    uint32_t dt_ms = (uint32_t)(GPT4_DAT - log_t0) / GPT4_TICKS_MS;
    uint32_t sec = dt_ms / 1000u;
    uint32_t tenth = (dt_ms % 1000u) / 100u;
    out_uint(&o, sec % 1000u, 10u, 3, '0', 0);
    out_ch(&o, '.');
    out_ch(&o, (char)('0' + tenth));
    out_ch(&o, ' ');
    if (tag) {
        out_str(&o, tag);
        out_ch(&o, ':');
    }

    va_list ap;
    va_start(ap, fmt);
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
            width = width * 10 + (*fmt - '0');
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
                out_ch(&o, '-');
                out_uint(&o, (uint32_t)(-(v + 1)) + 1u, 10u, width > 0 ? width - 1 : 0, pad, 0);
            } else {
                out_uint(&o, (uint32_t)v, 10u, width, pad, 0);
            }
            break;
        }
        case 'u':
            out_uint(&o, va_arg(ap, uint32_t), 10u, width, pad, 0);
            break;
        case 'x':
            out_uint(&o, va_arg(ap, uint32_t), 16u, width, pad, 0);
            break;
        case 'X':
            out_uint(&o, va_arg(ap, uint32_t), 16u, width, pad, 1);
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
    va_end(ap);
    slot[o.pos] = '\0';

    log_head = (uint16_t)((log_head + 1u) % OS_LOG_CAP);
    if (log_cnt < OS_LOG_CAP) log_cnt++;
    log_seq_next++;

    if (usb_is_connected()) {
        usb_printf("[%s]\n", slot);
    }
}

uint16_t os_log_count(void) {
    return log_cnt;
}

uint32_t os_log_seq_next(void) {
    return log_seq_next;
}

uint32_t os_log_oldest_seq(void) {
    return log_seq_next - (uint32_t)log_cnt;
}

const char *os_log_line(uint16_t idx_from_oldest) {
    if (idx_from_oldest >= log_cnt) return "";
    uint16_t start = (log_cnt < OS_LOG_CAP) ? 0u : log_head;
    uint16_t pos = (uint16_t)((start + idx_from_oldest) % OS_LOG_CAP);
    return log_buf[pos];
}

void os_log_dump_usb(void) {
    usb_printf("--- OS LOG (%u lines) ---\n", (uint32_t)log_cnt);
    for (uint16_t i = 0u; i < log_cnt; i++) {
        usb_printf("%s\n", os_log_line(i));
    }
}
