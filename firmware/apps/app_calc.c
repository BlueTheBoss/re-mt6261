/* Calculator app: owns SCENE_CALC's state, drawing and key handling.
 * Moved out of ui_shell.c through the scene contract (services/scene.h;
 * shell internals via services/ui_internal.h). Registers through the app
 * manifest (apps/apps.c). */
#include <stddef.h>

#include "apps/app_calc.h"
#include "services/scene.h"
#include "services/ui_internal.h"

/* Kernel port provides memcpy/memset (kernel/port/mem.S); this
 * toolchain ships no libc headers, declare directly. */
void *memset(void *dst, int v, size_t n);

#define CALC_LIMIT   999999
#define CALC_F_EDIT  0x01u /* entry[] is being typed (not a result) */
#define CALC_F_JUSTEQ 0x02u /* showing an '=' result (repeat armed) */
#define CALC_F_PCT   0x04u /* last action was '#': note PCT in expr */
#define CALC_F_ERRDIV 0x08u /* error latched: division by zero */
#define CALC_F_ERROVF 0x10u /* error latched: overflow */

typedef struct {
    int32_t  acc;        /* left operand, or last result when shown */
    int32_t  left;       /* 'a' in the displayed "a op b =" after '=' */
    int32_t  last_opnd;  /* 'b' of the last '=' (repeat-last-op) */
    uint32_t change_ms;  /* last display change / error start (ms) */
    char     entry[8];   /* "-123456": sign + up to 6 digits + NUL */
    uint8_t  op;         /* pending operator ASCII, 0 = none */
    uint8_t  last_op;    /* operator of the last '=' for repeat */
    uint8_t  flags;      /* CALC_F_* bits */
} calc_state_t;

/* SRAM .bss on purpose (not .psram_bss): the struct is 28 B padded,
 * and .bss is zeroed by start.S before main, so the all-zero state is
 * a safe known state (entry[0] == 0 is the lazy-init guard used at
 * the top of draw_calc/key_calc). A .psram_bss struct would be
 * NOLOAD garbage with no trustworthy first-read flag, and an SRAM
 * init flag would cost as much as it saves at this size. This is
 * well inside the 1024 B SRAM margin; calc_reset() (called from
 * on_scene_enter by the integrator) sets the canonical state. */
/* PSRAM (integrator): 28 B here buys back SVC margin; entry is
 * only read after calc_reset() in on_scene_enter, and the lazy
 * guards re-reset on the zero byte. SRAM magic gates first use
 * exactly like Input Lab (g_lab_magic_sram pattern). */

static calc_state_t g_calc __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_calc_magic_sram = 0u;

static void calc_reset(void)
{
    memset(&g_calc, 0, sizeof(g_calc));
    g_calc.entry[0] = '0';
    g_calc.flags = CALC_F_EDIT;
    g_calc_magic_sram = 0x43414C43u; /* "CALC" */
}

static uint8_t calc_fmt_i32(char *dst, uint8_t cap, int32_t v)
{
    uint8_t n = 0u;
    uint32_t mag;
    if (dst == NULL || cap == 0u) return 0u;
    if (v < 0) {
        if (cap > 1u) dst[n++] = '-';
        mag = (uint32_t)(-(v + 1)) + 1u;
    } else {
        mag = (uint32_t)v;
    }
    n = (uint8_t)(n + ui_fmt_u32(dst + n, (uint8_t)(cap - n), mag));
    return n;
}

static void calc_set_entry_i32(int32_t v)
{
    calc_fmt_i32(g_calc.entry, (uint8_t)sizeof(g_calc.entry), v);
}

/* entry invariant: digits only after an optional '-'; ""/"-" parse 0 */
static int32_t calc_parse_entry(const char *s)
{
    int32_t v = 0;
    uint8_t neg = 0u, i = 0u;
    if (s == NULL) return 0;
    if (s[0] == '-') { neg = 1u; i = 1u; }
    while (s[i] >= '0' && s[i] <= '9') {
        v = (int32_t)(v * 10 + (s[i] - '0'));
        i++;
    }
    return neg ? (int32_t)-v : v;
}

static uint8_t calc_digit_count(const char *s)
{
    uint8_t n = 0u, i = 0u;
    if (s == NULL) return 0u;
    while (s[i] != '\0') {
        if (s[i] >= '0' && s[i] <= '9') n++;
        i++;
    }
    return n;
}

/* MICRO/BODY have no multiply/divide glyphs (non-ASCII falls back to
 * '?'), so multiply is shown as 'X' and divide as '/' everywhere. */
static char calc_op_char(uint8_t op)
{
    return (op == (uint8_t)'*') ? 'X' : (char)op;
}

/* Returns 0 ok, 1 div-by-zero, 2 overflow. Inputs are bounded to
 * +/-CALC_LIMIT by the entry clamp and this range check, so the
 * multiply is pre-checked by division and cannot wrap int32. */
static uint8_t calc_apply(uint8_t op, int32_t a, int32_t b, int32_t *out)
{
    int32_t r;
    if (op == (uint8_t)'+') {
        r = a + b;
    } else if (op == (uint8_t)'-') {
        r = a - b;
    } else if (op == (uint8_t)'*') {
        int32_t aa = (a < 0) ? (int32_t)-a : a;
        int32_t bb = (b < 0) ? (int32_t)-b : b;
        if (aa != 0 && bb > CALC_LIMIT / aa) return 2u;
        r = aa * bb;
        if ((a < 0) != (b < 0)) r = (int32_t)-r;
    } else if (op == (uint8_t)'/') {
        if (b == 0) return 1u;
        r = a / b; /* C truncation toward zero */
    } else {
        return 2u;
    }
    if (r > CALC_LIMIT || r < -CALC_LIMIT) return 2u;
    *out = r;
    return 0u;
}

static void calc_enter_error(uint8_t code, uint32_t now)
{
    g_calc.flags = (code == 1u) ? CALC_F_ERRDIV : CALC_F_ERROVF;
    g_calc.op = 0u;
    g_calc.change_ms = now;
    ui_feedback(FB_BUMP);
}

static void calc_finish_eq(int32_t a_old, uint8_t used_op, int32_t b,
                           int32_t r, uint32_t now)
{
    g_calc.left = a_old;
    g_calc.last_op = used_op;
    g_calc.last_opnd = b;
    g_calc.acc = r;
    g_calc.op = 0u;
    calc_set_entry_i32(r);
    g_calc.flags = (uint8_t)((g_calc.flags | CALC_F_JUSTEQ) &
                             ~(CALC_F_EDIT | CALC_F_PCT));
    g_calc.change_ms = now;
}

static void draw_calc(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    char expr[24];
    char res[16];
    char num[16];
    char tmp[2];
    const char *disp;
    uint8_t errdiv = (g_calc.flags & CALC_F_ERRDIV) ? 1u : 0u;
    uint8_t errovf = (g_calc.flags & CALC_F_ERROVF) ? 1u : 0u;
    uint8_t armed, i;
    int16_t hero_y = 33;

    (void)cfg;
    if (g_calc_magic_sram != 0x43414C43u || g_calc.entry[0] == '\0') calc_reset();

    ui_draw_card_elev(4, 18, 120, 58, th->surface);

    /* expression line (MICRO, muted, right-aligned to x=116 inside
     * the card; max_w 108 = content box 8..116, still 18 MICRO
     * glyphs as before) */
    expr[0] = '\0';
    if (errdiv) {
        ui_scopy(expr, (uint8_t)sizeof(expr), "DIV BY ZERO");
    } else if (errovf) {
        ui_scopy(expr, (uint8_t)sizeof(expr), "OVERFLOW");
    } else {
        if ((g_calc.flags & CALC_F_EDIT) && g_calc.op != 0u) {
            calc_fmt_i32(num, (uint8_t)sizeof(num), g_calc.acc);
            ui_scopy(expr, (uint8_t)sizeof(expr), num);
            ui_scat(expr, (uint8_t)sizeof(expr), " ");
            tmp[0] = calc_op_char(g_calc.op); tmp[1] = '\0';
            ui_scat(expr, (uint8_t)sizeof(expr), tmp);
            ui_scat(expr, (uint8_t)sizeof(expr), " ");
            ui_scat(expr, (uint8_t)sizeof(expr), g_calc.entry);
        } else if (g_calc.op != 0u) {
            calc_fmt_i32(num, (uint8_t)sizeof(num), g_calc.acc);
            ui_scopy(expr, (uint8_t)sizeof(expr), num);
            ui_scat(expr, (uint8_t)sizeof(expr), " ");
            tmp[0] = calc_op_char(g_calc.op); tmp[1] = '\0';
            ui_scat(expr, (uint8_t)sizeof(expr), tmp);
        } else if ((g_calc.flags & CALC_F_JUSTEQ) && g_calc.last_op != 0u) {
            calc_fmt_i32(num, (uint8_t)sizeof(num), g_calc.left);
            ui_scopy(expr, (uint8_t)sizeof(expr), num);
            ui_scat(expr, (uint8_t)sizeof(expr), " ");
            tmp[0] = calc_op_char(g_calc.last_op); tmp[1] = '\0';
            ui_scat(expr, (uint8_t)sizeof(expr), tmp);
            ui_scat(expr, (uint8_t)sizeof(expr), " ");
            calc_fmt_i32(num, (uint8_t)sizeof(num), g_calc.last_opnd);
            ui_scat(expr, (uint8_t)sizeof(expr), num);
            ui_scat(expr, (uint8_t)sizeof(expr), " =");
        }
        if (g_calc.flags & CALC_F_PCT) {
            if (expr[0] != '\0') ui_scat(expr, (uint8_t)sizeof(expr), " PCT");
            else ui_scopy(expr, (uint8_t)sizeof(expr), "PCT");
        }
    }
    ui_txt_right(116, 24, FONT_MICRO, expr,
              (errdiv || errovf) ? th->err : th->muted, 108);

    /* result (HERO, right-aligned to x=116; values are clamped to
     * 7 glyphs = 112px at 16px advance, so max_w 112 is the exact
     * fit check, with a defensive last-7 scroll-left beyond that) */
    if (errdiv || errovf) {
        /* FONT_HERO has no E/R/O glyphs and ignores its colour arg,
         * so ERROR is drawn in FONT_BODY (bold by 1px overdraw) in
         * the error colour for the first 600 ms, then in fg; the
         * error stays latched until a digit (or LSK) clears it. */
        uint32_t el = (uint32_t)(now - g_calc.change_ms);
        uint16_t ecol = (el < 600u) ? th->err : th->fg;
        if (el < 600u) ui_request_redraw(); /* repaint once at flash end */
        ui_txt_right(116, 40, FONT_BODY, "ERROR", ecol, 60);
        ui_txt_right(115, 40, FONT_BODY, "ERROR", ecol, 60);
        ui_fill_rect(76, 52, 40, 2, ecol);
    } else {
        uint16_t dur = ui_anim_ms(120u);
        uint8_t len;
        if (g_calc.flags & CALC_F_EDIT) {
            ui_scopy(res, (uint8_t)sizeof(res), g_calc.entry);
        } else {
            calc_fmt_i32(res, (uint8_t)sizeof(res), g_calc.acc);
        }
        disp = res;
        len = ui_slen(res);
        if (len > 7u) disp = res + (len - 7u); /* scroll-left */
        if (dur > 0u) {
            uint32_t el = (uint32_t)(now - g_calc.change_ms);
            if (el < (uint32_t)dur) {
                /* +2px pop decaying to 0 over the anim duration */
                hero_y = (int16_t)(33 +
                    (int16_t)(((dur - el) * 2u + dur / 2u) / dur));
                ui_request_redraw(); /* repaint until settled (idle rule) */
            }
        }
        ui_txt_right(116, hero_y, FONT_HERO, disp, th->fg, 112);
    }

    /* operator chips inside the card bottom (5 chips of 20x12,
     * 3px gaps, spanning the 8..120 content box, clear below the
     * hero result); active operator = accent fill, '=' = accent2
     * fill while an equals would act */
    {
        static const char *const lbl[5] = { "+", "-", "X", "/", "=" };
        static const uint8_t opof[5] = { '+', '-', '*', '/', 0 };
        armed = (!(errdiv || errovf) &&
                 (g_calc.op != 0u ||
                  ((g_calc.flags & CALC_F_JUSTEQ) && g_calc.last_op != 0u)))
                    ? 1u : 0u;
        for (i = 0u; i < 5u; i++) {
            int16_t cx = (int16_t)(8 + (int16_t)i * 23);
            uint16_t fill = th->surface;
            uint16_t tcol = th->fg;
            if (i < 4u && g_calc.op == opof[i] && !(errdiv || errovf)) {
                fill = th->accent;
                tcol = th->accent_fg;
            } else if (i == 4u && armed) {
                fill = th->accent2;
                tcol = th->accent_fg;
            }
            ui_draw_card_nb(cx, 62, 20, 12, fill, false);
            ui_txt_cx((int16_t)(cx + 10), 63, FONT_BODY, lbl[i], tcol, 18);
        }
    }

    /* hint line; the spec text with separators is 27 MICRO chars
     * (162px) and cannot fit 128px, so separators are dropped */
    ui_txt_cx(64, 86, FONT_MICRO, "ARROW OPS *SIGN #PCT", th->muted, 120);
}

static void key_calc(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    uint8_t err, n, i;

    if (g_calc_magic_sram != 0x43414C43u || g_calc.entry[0] == '\0') calc_reset();
    if (ev == EV_RELEASE) { ui_request_redraw(); return; }
    if (ev == EV_REPEAT) return; /* repeats ignored (spec section 1) */
    if (ev == EV_LONG) {
        if (key == KEY_RSK) { /* long-press clear-all */
            calc_reset();
            ui_feedback(FB_CLICK);
            ui_request_redraw();
        }
        return;
    }
    if (ev != EV_PRESS) return;

    err = (g_calc.flags & (CALC_F_ERRDIV | CALC_F_ERROVF)) ? 1u : 0u;

    /* digits 0-9 */
    if (key >= KEY_0 && key <= KEY_9) {
        char d = (char)('0' + (key - KEY_0));
        if (err) { /* any digit clears an error to a fresh entry */
            calc_reset();
            g_calc.entry[0] = d;
            g_calc.entry[1] = '\0';
            g_calc.change_ms = now;
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
        if (!(g_calc.flags & CALC_F_EDIT)) {
            if (g_calc.flags & CALC_F_JUSTEQ) {
                /* digit after '=' starts a fresh entry */
                g_calc.acc = 0;
                g_calc.left = 0;
                g_calc.last_opnd = 0;
                g_calc.op = 0u;
                g_calc.last_op = 0u;
                g_calc.entry[0] = d;
                g_calc.entry[1] = '\0';
                g_calc.flags = CALC_F_EDIT;
                g_calc.change_ms = now;
                ui_feedback(FB_NAV);
                ui_request_redraw();
                return;
            }
            if (g_calc.op == 0u) { /* defensive: unreachable post-reset */
                g_calc.entry[0] = d;
                g_calc.entry[1] = '\0';
                g_calc.flags = CALC_F_EDIT;
                g_calc.change_ms = now;
                ui_feedback(FB_NAV);
                ui_request_redraw();
                return;
            }
            /* pending operator, awaiting operand: begin editing it */
            g_calc.flags = (uint8_t)((g_calc.flags | CALC_F_EDIT) &
                                     ~CALC_F_PCT);
        }
        n = ui_slen(g_calc.entry);
        if (calc_digit_count(g_calc.entry) >= 6u) {
            ui_feedback(FB_BUMP); /* clamp: once per extra digit */
            ui_request_redraw();
            return;
        }
        if (n == 1u && g_calc.entry[0] == '0') {
            g_calc.entry[0] = d; /* leading-zero collapse */
        } else if (n == 2u && g_calc.entry[0] == '-' &&
                   g_calc.entry[1] == '0') {
            g_calc.entry[1] = d; /* "-0" collapse */
        } else if (n < 7u) {
            g_calc.entry[n] = d;
            g_calc.entry[n + 1u] = '\0';
        } else {
            ui_feedback(FB_BUMP);
            ui_request_redraw();
            return;
        }
        g_calc.flags = (uint8_t)(g_calc.flags & ~CALC_F_PCT);
        g_calc.change_ms = now;
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }

    /* operator keys: UP=+, DOWN=-, LEFT=x, RIGHT=/ */
    if (key == KEY_UP || key == KEY_DOWN ||
        key == KEY_LEFT || key == KEY_RIGHT) {
        uint8_t nop = (key == KEY_UP) ? (uint8_t)'+' :
                      (key == KEY_DOWN) ? (uint8_t)'-' :
                      (key == KEY_LEFT) ? (uint8_t)'*' : (uint8_t)'/';
        if (err) {
            ui_feedback(FB_BUMP);
            ui_request_redraw();
            return;
        }
        if (!(g_calc.flags & CALC_F_EDIT)) {
            if (g_calc.flags & CALC_F_JUSTEQ) {
                /* chain from the displayed result */
                g_calc.op = nop;
                g_calc.last_op = 0u;
                g_calc.last_opnd = 0;
                g_calc.flags = (uint8_t)(g_calc.flags &
                                         ~(CALC_F_JUSTEQ | CALC_F_PCT));
                g_calc.entry[0] = '0';
                g_calc.entry[1] = '\0';
                ui_feedback(FB_NAV);
                ui_request_redraw();
                return;
            }
            /* operator pressed twice in a row: replace it */
            g_calc.op = nop;
            g_calc.flags = (uint8_t)(g_calc.flags & ~CALC_F_PCT);
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
        {
            int32_t val = calc_parse_entry(g_calc.entry); /* "-" = 0 */
            if (g_calc.op != 0u) {
                int32_t r;
                uint8_t e = calc_apply(g_calc.op, g_calc.acc, val, &r);
                if (e != 0u) { /* chained eval overflow/div0 */
                    calc_enter_error(e, now);
                    ui_request_redraw();
                    return;
                }
                g_calc.acc = r;
            } else {
                g_calc.acc = val;
            }
            g_calc.op = nop;
            g_calc.flags = (uint8_t)(g_calc.flags &
                                     ~(CALC_F_EDIT | CALC_F_JUSTEQ |
                                       CALC_F_PCT));
            g_calc.entry[0] = '0'; /* placeholder awaiting operand */
            g_calc.entry[1] = '\0';
            g_calc.change_ms = now;
            ui_feedback(FB_NAV);
            ui_request_redraw();
            return;
        }
    }

    /* equals: OK / CALL */
    if (key == KEY_OK || key == KEY_CALL) {
        int32_t b, r;
        uint8_t e, uop;
        if (err) {
            ui_feedback(FB_BUMP);
        } else if (g_calc.flags & CALC_F_EDIT) {
            if (g_calc.op == 0u) {
                ui_feedback(FB_BUMP); /* equals with no operator */
            } else {
                b = calc_parse_entry(g_calc.entry);
                uop = g_calc.op;
                e = calc_apply(uop, g_calc.acc, b, &r);
                if (e != 0u) calc_enter_error(e, now);
                else {
                    calc_finish_eq(g_calc.acc, uop, b, r, now);
                    ui_feedback(FB_CLICK);
                }
            }
        } else if (g_calc.op != 0u) {
            /* awaiting an operand: acc is used as both operands */
            b = g_calc.acc;
            uop = g_calc.op;
            e = calc_apply(uop, g_calc.acc, b, &r);
            if (e != 0u) calc_enter_error(e, now);
            else {
                calc_finish_eq(g_calc.acc, uop, b, r, now);
                ui_feedback(FB_CLICK);
            }
        } else if ((g_calc.flags & CALC_F_JUSTEQ) &&
                   g_calc.last_op != 0u) {
            /* repeat the last operation */
            uop = g_calc.last_op;
            b = g_calc.last_opnd;
            e = calc_apply(uop, g_calc.acc, b, &r);
            if (e != 0u) calc_enter_error(e, now);
            else {
                calc_finish_eq(g_calc.acc, uop, b, r, now);
                ui_feedback(FB_CLICK);
            }
        } else {
            ui_feedback(FB_BUMP); /* nothing to evaluate */
        }
        ui_request_redraw();
        return;
    }

    /* '*' sign toggle */
    if (key == KEY_STAR) {
        if (err) {
            ui_feedback(FB_BUMP);
        } else if (g_calc.flags & CALC_F_EDIT) {
            n = ui_slen(g_calc.entry);
            if (g_calc.entry[0] == '-') {
                for (i = 0u; i < n; i++) g_calc.entry[i] = g_calc.entry[i + 1u];
                if (g_calc.entry[0] == '\0') { /* "-" toggled back */
                    g_calc.entry[0] = '0';
                    g_calc.entry[1] = '\0';
                }
            } else {
                for (i = n; i > 0u; i--) g_calc.entry[i] = g_calc.entry[i - 1u];
                g_calc.entry[0] = '-';
                g_calc.entry[n + 1u] = '\0';
            }
            g_calc.flags = (uint8_t)(g_calc.flags & ~CALC_F_PCT);
            g_calc.change_ms = now;
            ui_feedback(FB_NAV);
        } else if (g_calc.flags & CALC_F_JUSTEQ) {
            g_calc.acc = (int32_t)-g_calc.acc;
            calc_set_entry_i32(g_calc.acc);
            g_calc.last_op = 0u;
            g_calc.last_opnd = 0;
            g_calc.flags = (uint8_t)((g_calc.flags &
                                      ~(CALC_F_JUSTEQ | CALC_F_PCT)) |
                                     CALC_F_EDIT);
            g_calc.change_ms = now;
            ui_feedback(FB_NAV);
        } else if (g_calc.op != 0u) {
            /* awaiting an operand: begin a negative entry */
            g_calc.entry[0] = '-';
            g_calc.entry[1] = '0';
            g_calc.entry[2] = '\0';
            g_calc.flags = (uint8_t)((g_calc.flags | CALC_F_EDIT) &
                                     ~CALC_F_PCT);
            g_calc.change_ms = now;
            ui_feedback(FB_NAV);
        } else {
            ui_feedback(FB_BUMP);
        }
        ui_request_redraw();
        return;
    }

    /* '#' percent: integer v/100 truncating toward zero, noted PCT */
    if (key == KEY_HASH) {
        if (err) {
            ui_feedback(FB_BUMP);
        } else if (g_calc.flags & CALC_F_EDIT) {
            if (g_calc.entry[0] == '\0' ||
                (g_calc.entry[0] == '-' && g_calc.entry[1] == '\0')) {
                ui_feedback(FB_BUMP); /* percent on empty entry */
            } else {
                calc_set_entry_i32((int32_t)(calc_parse_entry(g_calc.entry) / 100));
                g_calc.flags = (uint8_t)(g_calc.flags | CALC_F_PCT);
                g_calc.change_ms = now;
                ui_feedback(FB_NAV);
            }
        } else if (g_calc.flags & CALC_F_JUSTEQ) {
            g_calc.acc = (int32_t)(g_calc.acc / 100);
            calc_set_entry_i32(g_calc.acc);
            g_calc.flags = (uint8_t)(g_calc.flags | CALC_F_PCT);
            g_calc.change_ms = now;
            ui_feedback(FB_NAV);
        } else if (g_calc.op != 0u) {
            calc_set_entry_i32((int32_t)(g_calc.acc / 100));
            g_calc.flags = (uint8_t)((g_calc.flags | CALC_F_EDIT) |
                                     CALC_F_PCT);
            g_calc.change_ms = now;
            ui_feedback(FB_NAV);
        } else {
            ui_feedback(FB_BUMP);
        }
        ui_request_redraw();
        return;
    }

    /* LSK clear-entry */
    if (key == KEY_LSK) {
        if (err) {
            calc_reset(); /* clear-entry also clears a latched error */
        } else if (g_calc.flags & CALC_F_EDIT) {
            g_calc.entry[0] = '0';
            g_calc.entry[1] = '\0';
            g_calc.flags = (uint8_t)(g_calc.flags & ~CALC_F_PCT);
            g_calc.change_ms = now;
        } else if (g_calc.flags & CALC_F_JUSTEQ) {
            calc_reset();
            g_calc.change_ms = now;
        } else if (g_calc.op != 0u) {
            g_calc.entry[0] = '0';
            g_calc.entry[1] = '\0';
            g_calc.flags = (uint8_t)((g_calc.flags | CALC_F_EDIT) &
                                     ~CALC_F_PCT);
            g_calc.change_ms = now;
        } else {
            ui_feedback(FB_BUMP);
            ui_request_redraw();
            return;
        }
        ui_feedback(FB_CLICK);
        ui_request_redraw();
        return;
    }

    /* RSK PRESS backspace (LONG clear-all handled at the top) */
    if (key == KEY_RSK) {
        if (err) {
            ui_feedback(FB_BUMP);
        } else if (g_calc.flags & CALC_F_EDIT) {
            n = ui_slen(g_calc.entry);
            if (n == 1u && g_calc.entry[0] == '0') {
                ui_feedback(FB_BUMP); /* nothing to delete */
            } else if (n <= 1u) {
                g_calc.entry[0] = '0'; /* "-" or single digit -> "0" */
                g_calc.entry[1] = '\0';
                g_calc.flags = (uint8_t)(g_calc.flags & ~CALC_F_PCT);
                g_calc.change_ms = now;
                ui_feedback(FB_NAV);
            } else {
                g_calc.entry[n - 1u] = '\0'; /* "-5" -> "-", "-0" -> "-" */
                g_calc.flags = (uint8_t)(g_calc.flags & ~CALC_F_PCT);
                g_calc.change_ms = now;
                ui_feedback(FB_NAV);
            }
        } else {
            ui_feedback(FB_BUMP); /* result / awaiting operand */
        }
        ui_request_redraw();
        return;
    }
    /* all other keys (incl. END, handled globally as go-home): ignore */
}

static const char *calc_soft(uint8_t which)
{
    return (which == 0u) ? "CLR" : (which == 1u) ? "=" : "BKSP";
}

static void calc_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    calc_reset();
}

static const scene_ops_t CALC_SCENE = {
    SCENE_CALC, "Calculator", calc_enter, NULL, draw_calc, key_calc, calc_soft
};

const scene_ops_t *app_calc_scene(void)
{
    return &CALC_SCENE;
}
