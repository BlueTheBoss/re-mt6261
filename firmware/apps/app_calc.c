/* Advanced Scientific Calculator app: owns SCENE_CALC.
 * Supports expression evaluation with precedence, trig (DEG/RAD/GRAD),
 * inverse/hyperbolic trig, logs/roots/powers/factorial, physical constants,
 * memory (M+/M-/MR/MC), history, and programmer base conversion (DEC/HEX/OCT/BIN). */
#include <stddef.h>

#include "apps/app_calc.h"
#include "services/scene.h"
#include "services/sci_math.h"
#include "services/ui_internal.h"

void *memset(void *dst, int v, size_t n);

#define CALC_EXPR_CAP 96u
#define CALC_HIST_MAX 8u
#define CALC_MAGIC    0x43414C32u /* "CAL2" */

typedef enum {
    CALC_VIEW_MAIN = 0,
    CALC_VIEW_FN   = 1,
    CALC_VIEW_HIST = 2,
    CALC_VIEW_BASE = 3
} calc_view_t;

typedef struct {
    char   expr[48];
    char   res_str[20];
    double val;
} calc_hist_t;

typedef struct {
    double      ans;
    double      mem;
    uint32_t    change_ms;
    char        expr[CALC_EXPR_CAP];
    char        disp_expr[CALC_EXPR_CAP];
    char        res_str[24];
    calc_hist_t hist[CALC_HIST_MAX];
    uint8_t     hist_cnt;
    uint8_t     hist_sel;
    uint8_t     ang;       /* sci_angle_t */
    uint8_t     fmt_mode;  /* sci_fmt_t */
    uint8_t     view;      /* calc_view_t */
    uint8_t     fn_tab;    /* 0..3 */
    uint8_t     fn_sel;    /* 0..8 */
    uint8_t     just_eq;
    uint8_t     err;       /* sci_err_t */
} calc_state_t;

static calc_state_t g_calc __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t g_calc_magic_sram = 0u;

static void calc_clear_entry(uint32_t now)
{
    g_calc.expr[0] = '0';
    g_calc.expr[1] = '\0';
    g_calc.disp_expr[0] = '\0';
    ui_scopy(g_calc.res_str, (uint8_t)sizeof(g_calc.res_str), "0");
    g_calc.just_eq = 0u;
    g_calc.err = SCI_OK;
    g_calc.change_ms = now;
}

static void calc_reset_all(void)
{
    memset(&g_calc, 0, sizeof(g_calc));
    calc_clear_entry(0u);
    g_calc_magic_sram = CALC_MAGIC;
}

static void calc_ensure_init(void)
{
    if (g_calc_magic_sram != CALC_MAGIC || g_calc.expr[0] == '\0') {
        calc_reset_all();
    }
}

static int calc_is_op(char c)
{
    return (c == '+' || c == '-' || c == '*' || c == '/' || c == '^');
}

static int calc_is_digit_or_dot(char c)
{
    return (c >= '0' && c <= '9') || c == '.';
}

static int calc_is_value_end(char c)
{
    return (c >= '0' && c <= '9') || c == ')' || c == '!' || c == '%' ||
           c == 'i' || c == 'e' || c == 's' || c == 'c' || c == 'g' ||
           c == 'a' || c == 'h' || c == 'B' || c == 'R';
}

static uint8_t calc_paren_balance(const char *s)
{
    int16_t bal = 0;
    while (*s) {
        if (*s == '(') bal++;
        else if (*s == ')' && bal > 0) bal--;
        s++;
    }
    return (bal > 0) ? (uint8_t)bal : 0u;
}

static const char *calc_err_str(sci_err_t e)
{
    switch (e) {
    case SCI_ERR_DIV0:     return "DIV BY ZERO";
    case SCI_ERR_DOMAIN:   return "MATH DOMAIN";
    case SCI_ERR_OVERFLOW: return "OVERFLOW";
    case SCI_ERR_PAREN:    return "PAREN ERR";
    default:               return "SYNTAX ERR";
    }
}

static const char *calc_ang_str(uint8_t ang)
{
    if (ang == SCI_ANG_RAD)  return "RAD";
    if (ang == SCI_ANG_GRAD) return "GRD";
    return "DEG";
}

static void calc_append_str(const char *tok, uint32_t now)
{
    uint8_t cur = ui_slen(g_calc.expr);
    uint8_t tlen = ui_slen(tok);
    if (cur + tlen >= CALC_EXPR_CAP) {
        ui_feedback(FB_BUMP);
        return;
    }
    if (g_calc.err != SCI_OK || g_calc.just_eq) {
        g_calc.expr[0] = '\0';
        g_calc.just_eq = 0u;
        g_calc.err = SCI_OK;
        cur = 0u;
    } else if (cur == 1u && g_calc.expr[0] == '0' &&
               tok[0] != '.' && !calc_is_op(tok[0]) &&
               tok[0] != '!' && tok[0] != '%' && tok[0] != ')') {
        g_calc.expr[0] = '\0';
        cur = 0u;
    }
    ui_scat(g_calc.expr, CALC_EXPR_CAP, tok);
    g_calc.change_ms = now;
    ui_feedback(FB_NAV);
}

static void calc_append_op(char op, uint32_t now)
{
    uint8_t len;
    if (g_calc.err != SCI_OK) {
        ui_feedback(FB_BUMP);
        return;
    }
    if (g_calc.just_eq) {
        char abuf[24];
        sci_fmt(g_calc.ans, (sci_fmt_t)g_calc.fmt_mode, abuf, (uint8_t)sizeof(abuf));
        ui_scopy(g_calc.expr, CALC_EXPR_CAP, abuf);
        g_calc.just_eq = 0u;
    }
    len = ui_slen(g_calc.expr);
    if (len > 0u && calc_is_op(g_calc.expr[len - 1u])) {
        if (op == '-' && g_calc.expr[len - 1u] != '-') {
            calc_append_str("-", now); /* allow e.g. 5*-3 or 2^-1 */
            return;
        }
        g_calc.expr[len - 1u] = op;
        g_calc.change_ms = now;
        ui_feedback(FB_NAV);
        return;
    }
    {
        char tmp[2];
        tmp[0] = op; tmp[1] = '\0';
        calc_append_str(tmp, now);
    }
}

static void calc_backspace(uint32_t now)
{
    static const char *const toks[] = {
        "sinh(", "cosh(", "tanh(", "asin(", "acos(", "atan(",
        "sqrt(", "cbrt(", "log2(", "floor(", "ceil(", "fact(",
        "sin(", "cos(", "tan(", "exp(", "abs(", "inv(", "log(",
        "ln(", "ans", "phi", "pi"
    };
    uint8_t len, i;
    if (g_calc.err != SCI_OK || g_calc.just_eq) {
        calc_clear_entry(now);
        ui_feedback(FB_NAV);
        return;
    }
    len = ui_slen(g_calc.expr);
    if (len <= 1u) {
        if (g_calc.expr[0] == '0') { ui_feedback(FB_BUMP); return; }
        g_calc.expr[0] = '0';
        g_calc.expr[1] = '\0';
        g_calc.change_ms = now;
        ui_feedback(FB_NAV);
        return;
    }
    for (i = 0u; i < (uint8_t)(sizeof(toks) / sizeof(toks[0])); i++) {
        uint8_t tl = ui_slen(toks[i]);
        if (len >= tl) {
            uint8_t j, match = 1u;
            for (j = 0u; j < tl; j++) {
                if (g_calc.expr[len - tl + j] != toks[i][j]) { match = 0u; break; }
            }
            if (match) {
                if (len == tl) {
                    g_calc.expr[0] = '0';
                    g_calc.expr[1] = '\0';
                } else {
                    g_calc.expr[len - tl] = '\0';
                }
                g_calc.change_ms = now;
                ui_feedback(FB_NAV);
                return;
            }
        }
    }
    g_calc.expr[len - 1u] = '\0';
    g_calc.change_ms = now;
    ui_feedback(FB_NAV);
}

static void calc_toggle_sign(uint32_t now)
{
    uint8_t len, pos;
    if (g_calc.err != SCI_OK) { ui_feedback(FB_BUMP); return; }
    if (g_calc.just_eq) {
        g_calc.ans = -g_calc.ans;
        sci_fmt(g_calc.ans, (sci_fmt_t)g_calc.fmt_mode,
                g_calc.res_str, (uint8_t)sizeof(g_calc.res_str));
        ui_scopy(g_calc.expr, CALC_EXPR_CAP, g_calc.res_str);
        g_calc.just_eq = 0u;
        g_calc.change_ms = now;
        ui_feedback(FB_NAV);
        return;
    }
    len = ui_slen(g_calc.expr);
    if (len == 1u && g_calc.expr[0] == '0') {
        ui_scopy(g_calc.expr, CALC_EXPR_CAP, "-0");
        g_calc.change_ms = now;
        ui_feedback(FB_NAV);
        return;
    }
    pos = len;
    while (pos > 0u && calc_is_digit_or_dot(g_calc.expr[pos - 1u])) pos--;
    if (pos > 0u && g_calc.expr[pos - 1u] == '-' &&
        (pos == 1u || calc_is_op(g_calc.expr[pos - 2u]) || g_calc.expr[pos - 2u] == '(')) {
        uint8_t i;
        for (i = (uint8_t)(pos - 1u); i < len; i++) g_calc.expr[i] = g_calc.expr[i + 1u];
        if (g_calc.expr[0] == '\0') { g_calc.expr[0] = '0'; g_calc.expr[1] = '\0'; }
    } else if (len + 1u < CALC_EXPR_CAP) {
        uint8_t i;
        for (i = (uint8_t)(len + 1u); i > pos; i--) g_calc.expr[i] = g_calc.expr[i - 1u];
        g_calc.expr[pos] = '-';
    } else {
        ui_feedback(FB_BUMP);
        return;
    }
    g_calc.change_ms = now;
    ui_feedback(FB_NAV);
}

static void calc_push_history(const char *expr, const char *res, double val)
{
    uint8_t i, top;
    if (g_calc.hist_cnt < CALC_HIST_MAX) g_calc.hist_cnt++;
    top = (uint8_t)(g_calc.hist_cnt - 1u);
    for (i = top; i > 0u; i--) g_calc.hist[i] = g_calc.hist[i - 1u];
    ui_scopy(g_calc.hist[0].expr, (uint8_t)sizeof(g_calc.hist[0].expr), expr);
    ui_scopy(g_calc.hist[0].res_str, (uint8_t)sizeof(g_calc.hist[0].res_str), res);
    g_calc.hist[0].val = val;
}

static void calc_evaluate(uint32_t now)
{
    double res = 0.0;
    sci_err_t e;
    if (g_calc.err != SCI_OK) { ui_feedback(FB_BUMP); return; }
    e = sci_eval(g_calc.expr, (sci_angle_t)g_calc.ang, g_calc.ans, &res);
    if (e != SCI_OK) {
        g_calc.err = (uint8_t)e;
        g_calc.change_ms = now;
        ui_feedback(FB_BUMP);
        return;
    }
    g_calc.ans = res;
    sci_fmt(res, (sci_fmt_t)g_calc.fmt_mode, g_calc.res_str,
            (uint8_t)sizeof(g_calc.res_str));
    ui_scopy(g_calc.disp_expr, CALC_EXPR_CAP, g_calc.expr);
    calc_push_history(g_calc.expr, g_calc.res_str, res);
    g_calc.just_eq = 1u;
    g_calc.change_ms = now;
    ui_feedback(FB_CLICK);
}

/* ---- Function Palette Definitions (4 tabs x 9 items) ---- */

typedef struct {
    const char *label;
    const char *insert;
    uint8_t     action; /* 0=insert text, 1..9=special action */
} fn_item_t;

enum {
    FN_ACT_INSERT = 0,
    FN_ACT_MPLUS  = 1,
    FN_ACT_MMINUS = 2,
    FN_ACT_MR     = 3,
    FN_ACT_MC     = 4,
    FN_ACT_SCI    = 5,
    FN_ACT_HIST   = 6,
    FN_ACT_BASE   = 7,
    FN_ACT_SIGN   = 8
};

static const fn_item_t g_fn_tabs[4][9] = {
    /* Tab 0: TRIG */
    {
        { "sin",  "sin(",  FN_ACT_INSERT }, { "cos",  "cos(",  FN_ACT_INSERT }, { "tan",  "tan(",  FN_ACT_INSERT },
        { "asin", "asin(", FN_ACT_INSERT }, { "acos", "acos(", FN_ACT_INSERT }, { "atan", "atan(", FN_ACT_INSERT },
        { "sinh", "sinh(", FN_ACT_INSERT }, { "cosh", "cosh(", FN_ACT_INSERT }, { "tanh", "tanh(", FN_ACT_INSERT }
    },
    /* Tab 1: ALG */
    {
        { "sqrt", "sqrt(", FN_ACT_INSERT }, { "cbrt", "cbrt(", FN_ACT_INSERT }, { "x^y",  "^",     FN_ACT_INSERT },
        { "x^2",  "^2",    FN_ACT_INSERT }, { "1/x",  "inv(",  FN_ACT_INSERT }, { "n!",   "!",     FN_ACT_INSERT },
        { "ln",   "ln(",   FN_ACT_INSERT }, { "log",  "log(",  FN_ACT_INSERT }, { "exp",  "exp(",  FN_ACT_INSERT }
    },
    /* Tab 2: MEM & TOOLS */
    {
        { "(",    "(",     FN_ACT_INSERT }, { ")",    ")",     FN_ACT_INSERT }, { "ANS",  "ans",   FN_ACT_INSERT },
        { "M+",   NULL,    FN_ACT_MPLUS  }, { "M-",   NULL,    FN_ACT_MMINUS }, { "MR",   NULL,    FN_ACT_MR     },
        { "SCI",  NULL,    FN_ACT_SCI    }, { "HIST", NULL,    FN_ACT_HIST   }, { "BASE", NULL,    FN_ACT_BASE   }
    },
    /* Tab 3: CONSTANTS */
    {
        { "pi",   "pi",    FN_ACT_INSERT }, { "e",    "e",     FN_ACT_INSERT }, { "phi",  "phi",   FN_ACT_INSERT },
        { "c",    "c",     FN_ACT_INSERT }, { "g",    "g",     FN_ACT_INSERT }, { "Na",   "Na",    FN_ACT_INSERT },
        { "h",    "h",     FN_ACT_INSERT }, { "kB",   "kB",    FN_ACT_INSERT }, { "R",    "R",     FN_ACT_INSERT }
    }
};

static const char *const g_fn_tab_names[4] = { "TRIG", "ALG", "MEM", "CNST" };

static void calc_exec_fn(uint8_t idx, uint32_t now)
{
    const fn_item_t *it = &g_fn_tabs[g_calc.fn_tab][idx % 9u];
    switch (it->action) {
    case FN_ACT_INSERT:
        if (it->insert != NULL) {
            if (it->insert[0] == '^') {
                calc_append_op('^', now);
            } else {
                calc_append_str(it->insert, now);
            }
        }
        g_calc.view = CALC_VIEW_MAIN;
        break;
    case FN_ACT_MPLUS:
    case FN_ACT_MMINUS: {
        double v = g_calc.ans;
        if (!g_calc.just_eq) {
            double ev = 0.0;
            if (sci_eval(g_calc.expr, (sci_angle_t)g_calc.ang, g_calc.ans, &ev) == SCI_OK) v = ev;
        }
        g_calc.mem = (it->action == FN_ACT_MPLUS) ? (g_calc.mem + v) : (g_calc.mem - v);
        ui_toast((it->action == FN_ACT_MPLUS) ? "M+" : "M-", 700u);
        ui_feedback(FB_CLICK);
        g_calc.view = CALC_VIEW_MAIN;
        break;
    }
    case FN_ACT_MR: {
        char mbuf[24];
        sci_fmt(g_calc.mem, (sci_fmt_t)g_calc.fmt_mode, mbuf, (uint8_t)sizeof(mbuf));
        calc_append_str(mbuf, now);
        g_calc.view = CALC_VIEW_MAIN;
        break;
    }
    case FN_ACT_MC:
        g_calc.mem = 0.0;
        ui_toast("MC", 600u);
        g_calc.view = CALC_VIEW_MAIN;
        break;
    case FN_ACT_SCI:
        g_calc.fmt_mode = (g_calc.fmt_mode == SCI_FMT_AUTO) ? SCI_FMT_SCI : SCI_FMT_AUTO;
        sci_fmt(g_calc.ans, (sci_fmt_t)g_calc.fmt_mode,
                g_calc.res_str, (uint8_t)sizeof(g_calc.res_str));
        ui_toast((g_calc.fmt_mode == SCI_FMT_SCI) ? "SCI FMT" : "NORM FMT", 700u);
        ui_feedback(FB_CLICK);
        g_calc.view = CALC_VIEW_MAIN;
        break;
    case FN_ACT_HIST:
        g_calc.hist_sel = 0u;
        g_calc.view = CALC_VIEW_HIST;
        ui_feedback(FB_NAV);
        break;
    case FN_ACT_BASE:
        g_calc.view = CALC_VIEW_BASE;
        ui_feedback(FB_NAV);
        break;
    case FN_ACT_SIGN:
        calc_toggle_sign(now);
        g_calc.view = CALC_VIEW_MAIN;
        break;
    default:
        g_calc.view = CALC_VIEW_MAIN;
        break;
    }
}

/* ---- Drawing ---- */

static void draw_calc_main(uint32_t now, const ui_theme_t *th)
{
    char top_expr[CALC_EXPR_CAP + 4u];
    char main_txt[28];
    char live_buf[24];
    const char *disp;
    uint8_t err = (g_calc.err != SCI_OK) ? 1u : 0u;
    uint8_t has_live = 0u;
    int16_t hero_y = 48;

    /* 1. Status Strip (y=17..28) */
    ui_fill_rect(4, 17, 26, 11, th->accent);
    ui_txt_cx(17, 19, FONT_MICRO, calc_ang_str(g_calc.ang), th->accent_fg, 24);
    if (g_calc.fmt_mode == SCI_FMT_SCI) {
        ui_fill_rect(32, 17, 24, 11, th->surface);
        ui_txt_cx(44, 19, FONT_MICRO, "SCI", th->accent2, 22);
    }
    if (sci_fabs(g_calc.mem) > 1e-13) {
        ui_fill_rect(58, 17, 14, 11, th->accent2);
        ui_txt_cx(65, 19, FONT_MICRO, "M", th->accent_fg, 12);
    }
    if (g_calc.hist_cnt > 0u) {
        char hbuf[16];
        ui_scopy(hbuf, (uint8_t)sizeof(hbuf), "ANS:");
        sci_fmt(g_calc.ans, (sci_fmt_t)g_calc.fmt_mode, live_buf, (uint8_t)sizeof(live_buf));
        ui_scat(hbuf, (uint8_t)sizeof(hbuf), live_buf);
        ui_txt_right(124, 19, FONT_MICRO, hbuf, th->muted, 50);
    } else {
        ui_txt_right(124, 19, FONT_MICRO, "SCI CALC", th->muted, 50);
    }

    /* 2. Elevated Display Card (y=30..76) */
    ui_draw_card_elev(4, 30, 120, 46, th->surface);
    ui_fill_rect(4, 30, 2, 46, err ? th->err : th->accent);

    if (err) {
        ui_scopy(top_expr, (uint8_t)sizeof(top_expr), calc_err_str((sci_err_t)g_calc.err));
    } else if (g_calc.just_eq) {
        ui_scopy(top_expr, (uint8_t)sizeof(top_expr), g_calc.disp_expr);
        ui_scat(top_expr, (uint8_t)sizeof(top_expr), " =");
    } else {
        double lv = 0.0;
        ui_scopy(top_expr, (uint8_t)sizeof(top_expr), g_calc.expr);
        if (sci_eval(g_calc.expr, (sci_angle_t)g_calc.ang, g_calc.ans, &lv) == SCI_OK) {
            sci_fmt(lv, (sci_fmt_t)g_calc.fmt_mode, live_buf, (uint8_t)sizeof(live_buf));
            has_live = 1u;
        }
    }

    {
        uint8_t tlen = ui_slen(top_expr);
        const char *ts = (tlen > 19u) ? (top_expr + (tlen - 19u)) : top_expr;
        ui_txt_right(120, 34, FONT_MICRO, ts, err ? th->err : th->muted, 112);
    }
    ui_fill_rect(10, 44, 108, 1, th->border);

    if (err) {
        uint32_t el = (uint32_t)(now - g_calc.change_ms);
        uint16_t ecol = (el < 600u) ? th->err : th->fg;
        if (el < 600u) ui_request_redraw();
        ui_txt_right(120, 52, FONT_BODY, "ERROR", ecol, 108);
    } else {
        uint16_t dur = ui_anim_ms(120u);
        uint8_t mlen;
        if (g_calc.just_eq) {
            ui_scopy(main_txt, (uint8_t)sizeof(main_txt), g_calc.res_str);
        } else {
            ui_scopy(main_txt, (uint8_t)sizeof(main_txt), g_calc.expr);
        }
        mlen = ui_slen(main_txt);
        disp = main_txt;
        if (mlen > 14u) disp = main_txt + (mlen - 14u);
        if (dur > 0u) {
            uint32_t el = (uint32_t)(now - g_calc.change_ms);
            if (el < (uint32_t)dur) {
                hero_y = (int16_t)(48 + (int16_t)(((dur - el) * 2u + dur / 2u) / dur));
                ui_request_redraw();
            }
        }
        {
            uint8_t hero_ok = (ui_slen(disp) <= 7u) ? 1u : 0u;
            const char *p = disp;
            while (hero_ok && *p) {
                char c = *p++;
                if (!((c >= '0' && c <= '9') || c == '-' || c == '.')) hero_ok = 0u;
            }
            if (hero_ok) {
                ui_txt_right(120, hero_y, FONT_HERO, disp, th->fg, 112);
            } else {
                ui_txt_right(120, (int16_t)(hero_y + 4), FONT_BODY, disp, th->fg, 112);
            }
        }
        if (!g_calc.just_eq && has_live) {
            char pv[24];
            ui_scopy(pv, (uint8_t)sizeof(pv), "=");
            ui_scat(pv, (uint8_t)sizeof(pv), live_buf);
            ui_txt(9, 64, FONT_MICRO, pv, th->accent2, 60);
        }
    }

    /* 3. D-Pad Operator Cross (left, y=79..135) */
    {
        static const struct {
            int16_t x, y, w, h;
            const char *lbl;
            char op;
        } pads[5] = {
            { 25,  79, 22, 16, "+", '+' },
            {  4,  97, 20, 16, "X", '*' },
            { 26,  97, 20, 16, "=",  0  },
            { 48,  97, 20, 16, "/", '/' },
            { 25, 115, 22, 16, "-", '-' }
        };
        uint8_t len = ui_slen(g_calc.expr);
        char tail_op = (len > 0u && !g_calc.just_eq) ? g_calc.expr[len - 1u] : 0;
        uint8_t i;
        for (i = 0u; i < 5u; i++) {
            bool active = (i != 2u && tail_op == pads[i].op && !err);
            bool eq_hot = (i == 2u && has_live && !g_calc.just_eq && !err);
            uint16_t fill = active ? th->accent : (eq_hot ? th->accent2 : th->surface);
            uint16_t tcol = (active || eq_hot) ? th->accent_fg : th->fg;
            ui_draw_card_nb(pads[i].x, pads[i].y, pads[i].w, pads[i].h,
                            fill, !(active || eq_hot));
            ui_txt_cx((int16_t)(pads[i].x + pads[i].w / 2),
                      (int16_t)(pads[i].y + 3), FONT_BODY, pads[i].lbl, tcol, 16);
        }
    }

    /* 4. Right Quick Reference Card (x=72..124, y=79..135) */
    ui_draw_card_nb(72, 79, 52, 52, th->surface, true);
    ui_txt(76,  83, FONT_MICRO, "* . /-", th->fg, 44);
    ui_txt(76,  95, FONT_MICRO, "# () ^", th->fg, 44);
    ui_txt(76, 107, FONT_MICRO, "FN:SCI", th->accent2, 44);
    ui_txt(76, 119, FONT_MICRO, "AC:HLD", th->muted, 44);
}

static void draw_calc_fn(const ui_theme_t *th)
{
    uint8_t i;
    /* Tab bar y=17..29 */
    for (i = 0u; i < 4u; i++) {
        int16_t tx = (int16_t)(4 + i * 30);
        bool sel = (i == g_calc.fn_tab);
        ui_fill_rect(tx, 17, 29, 12, sel ? th->accent : th->surface);
        ui_txt_cx((int16_t)(tx + 14), 19, FONT_MICRO, g_fn_tab_names[i],
                  sel ? th->accent_fg : th->muted, 27);
    }

    /* 3x3 Function Grid y=33..126 */
    for (i = 0u; i < 9u; i++) {
        uint8_t r = (uint8_t)(i / 3u), c = (uint8_t)(i % 3u);
        int16_t gx = (int16_t)(4 + c * 41);
        int16_t gy = (int16_t)(33 + r * 30);
        bool sel = (i == g_calc.fn_sel);
        uint16_t fill = sel ? th->accent : th->surface;
        uint16_t tcol = sel ? th->accent_fg : th->fg;
        char knum[2];
        knum[0] = (char)('1' + i); knum[1] = '\0';
        ui_draw_card_nb(gx, gy, 38, 27, fill, !sel);
        ui_txt((int16_t)(gx + 3), (int16_t)(gy + 2), FONT_MICRO, knum,
               sel ? th->accent_fg : th->muted, 8);
        ui_txt_cx((int16_t)(gx + 19), (int16_t)(gy + 11), FONT_BODY,
                  g_fn_tabs[g_calc.fn_tab][i].label, tcol, 34);
    }
    ui_txt_cx(64, 126, FONT_MICRO, "1-9 QUICK INSERT", th->muted, 120);
}

static void draw_calc_hdr(const char *title, const char *sub, const ui_theme_t *th)
{
    ui_fill_rect(4, 17, 120, 14, th->surface);
    ui_fill_rect(4, 17, 2, 14, th->accent);
    ui_txt(9, 19, FONT_MICRO, title, th->fg, 54);
    ui_txt_right(121, 19, FONT_MICRO, sub, th->muted, 62);
}

static void draw_calc_hist(const ui_theme_t *th)
{
    uint8_t i;
    draw_calc_hdr("HISTORY", "OK:ANS LSK:EXP", th);
    if (g_calc.hist_cnt == 0u) {
        ui_draw_card_elev(10, 56, 108, 36, th->surface);
        ui_txt_cx(64, 68, FONT_BODY, "NO HISTORY", th->muted, 96);
        return;
    }
    for (i = 0u; i < 4u && i < g_calc.hist_cnt; i++) {
        uint8_t idx = (uint8_t)((g_calc.hist_sel >= 4u ? (g_calc.hist_sel - 3u) : 0u) + i);
        int16_t y;
        bool sel;
        if (idx >= g_calc.hist_cnt) break;
        y = (int16_t)(34 + i * 26);
        sel = (idx == g_calc.hist_sel);
        ui_draw_card_nb(4, y, 120, 24, sel ? th->accent : th->surface, !sel);
        ui_txt(8, (int16_t)(y + 2), FONT_MICRO, g_calc.hist[idx].expr,
               sel ? th->accent_fg : th->muted, 112);
        ui_txt_right(120, (int16_t)(y + 12), FONT_MICRO, g_calc.hist[idx].res_str,
                     sel ? th->accent_fg : th->fg, 112);
    }
}

static void draw_calc_base(const ui_theme_t *th)
{
    int32_t iv = (int32_t)g_calc.ans;
    uint32_t uv = (uint32_t)iv;
    char buf[36];
    uint8_t i;

    draw_calc_hdr("BASE CONV", "INT OF ANS", th);

    /* DEC */
    ui_draw_card_nb(4, 34, 120, 22, th->surface, true);
    ui_txt(8, 41, FONT_MICRO, "DEC", th->accent2, 24);
    {
        char db[16];
        uint8_t pos = 0u;
        if (iv < 0) {
            db[pos++] = '-';
            ui_fmt_u32(db + pos, (uint8_t)(sizeof(db) - pos), (uint32_t)(-(iv + 1)) + 1u);
        } else {
            ui_fmt_u32(db, (uint8_t)sizeof(db), (uint32_t)iv);
        }
        ui_txt_right(120, 39, FONT_BODY, db, th->fg, 88);
    }

    /* HEX */
    ui_draw_card_nb(4, 58, 120, 22, th->surface, true);
    ui_txt(8, 65, FONT_MICRO, "HEX", th->accent2, 24);
    {
        static const char hx[] = "0123456789ABCDEF";
        uint8_t d;
        buf[0] = '0'; buf[1] = 'x';
        for (d = 0u; d < 8u; d++) {
            buf[2u + d] = hx[(uv >> ((7u - d) * 4u)) & 0xFu];
        }
        buf[10] = '\0';
    }
    ui_txt_right(120, 63, FONT_BODY, buf, th->fg, 88);

    /* OCT */
    ui_draw_card_nb(4, 82, 120, 22, th->surface, true);
    ui_txt(8, 89, FONT_MICRO, "OCT", th->accent2, 24);
    {
        uint32_t t = uv;
        char ob[14];
        uint8_t ol = 0u, p = 0u;
        if (t == 0u) ob[ol++] = '0';
        while (t > 0u && ol < 12u) { ob[ol++] = (char)('0' + (t & 7u)); t >>= 3u; }
        buf[p++] = '0'; buf[p++] = 'o';
        while (ol > 0u) buf[p++] = ob[--ol];
        buf[p] = '\0';
        ui_txt_right(120, 87, FONT_BODY, buf, th->fg, 88);
    }

    /* BIN (lower 16 bits) */
    ui_draw_card_nb(4, 106, 120, 28, th->surface, true);
    ui_txt(8, 110, FONT_MICRO, "BIN16", th->accent2, 30);
    for (i = 0u; i < 16u; i++) {
        buf[i] = ((uv >> (15u - i)) & 1u) ? '1' : '0';
    }
    buf[16] = '\0';
    ui_txt_right(120, 121, FONT_MICRO, buf, th->fg, 112);
}

static void draw_calc(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    calc_ensure_init();
    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    switch (g_calc.view) {
    case CALC_VIEW_FN:   draw_calc_fn(th); break;
    case CALC_VIEW_HIST: draw_calc_hist(th); break;
    case CALC_VIEW_BASE: draw_calc_base(th); break;
    default:             draw_calc_main(now, th); break;
    }
}

/* ---- Key Handling ---- */

static void key_calc_fn(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS) return;
    if (key == KEY_RSK || key == KEY_END) {
        g_calc.view = CALC_VIEW_MAIN;
        ui_feedback(FB_BACK);
        ui_request_redraw();
        return;
    }
    if (key == KEY_LSK) {
        g_calc.fn_tab = (uint8_t)((g_calc.fn_tab + 1u) % 4u);
        ui_feedback(FB_NAV);
        ui_request_redraw();
        return;
    }
    if (key >= KEY_1 && key <= KEY_9) {
        calc_exec_fn((uint8_t)(key - KEY_1), now);
        ui_request_redraw();
        return;
    }
    if (key == KEY_OK) {
        calc_exec_fn(g_calc.fn_sel, now);
        ui_request_redraw();
        return;
    }
    if (key == KEY_LEFT)  { g_calc.fn_sel = (uint8_t)((g_calc.fn_sel + 8u) % 9u); ui_feedback(FB_NAV); }
    if (key == KEY_RIGHT) { g_calc.fn_sel = (uint8_t)((g_calc.fn_sel + 1u) % 9u); ui_feedback(FB_NAV); }
    if (key == KEY_UP)    { g_calc.fn_sel = (uint8_t)((g_calc.fn_sel + 6u) % 9u); ui_feedback(FB_NAV); }
    if (key == KEY_DOWN)  { g_calc.fn_sel = (uint8_t)((g_calc.fn_sel + 3u) % 9u); ui_feedback(FB_NAV); }
    ui_request_redraw();
}

static void key_calc_hist(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (ev != EV_PRESS) return;
    if (key == KEY_RSK || key == KEY_END) {
        g_calc.view = CALC_VIEW_MAIN;
        ui_feedback(FB_BACK);
        ui_request_redraw();
        return;
    }
    if (g_calc.hist_cnt == 0u) return;
    if (key == KEY_UP) {
        g_calc.hist_sel = (g_calc.hist_sel == 0u) ? (uint8_t)(g_calc.hist_cnt - 1u)
                                                  : (uint8_t)(g_calc.hist_sel - 1u);
        ui_feedback(FB_NAV);
    } else if (key == KEY_DOWN) {
        g_calc.hist_sel = (uint8_t)((g_calc.hist_sel + 1u) % g_calc.hist_cnt);
        ui_feedback(FB_NAV);
    } else if (key == KEY_OK) {
        calc_append_str(g_calc.hist[g_calc.hist_sel].res_str, now);
        g_calc.view = CALC_VIEW_MAIN;
    } else if (key == KEY_LSK) {
        ui_scopy(g_calc.expr, CALC_EXPR_CAP, g_calc.hist[g_calc.hist_sel].expr);
        g_calc.just_eq = 0u;
        g_calc.err = SCI_OK;
        g_calc.view = CALC_VIEW_MAIN;
        ui_feedback(FB_CLICK);
    }
    ui_request_redraw();
}

static void key_calc(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    calc_ensure_init();
    if (ev == EV_RELEASE) { ui_request_redraw(); return; }
    if (ev == EV_REPEAT) return;

    if (g_calc.view == CALC_VIEW_FN)   { key_calc_fn(key, ev, now); return; }
    if (g_calc.view == CALC_VIEW_HIST) { key_calc_hist(key, ev, now); return; }
    if (g_calc.view == CALC_VIEW_BASE) {
        if (ev == EV_PRESS && (key == KEY_RSK || key == KEY_END || key == KEY_OK)) {
            g_calc.view = CALC_VIEW_MAIN;
            ui_feedback(FB_BACK);
            ui_request_redraw();
        }
        return;
    }

    if (ev == EV_LONG) {
        if (key == KEY_RSK) {
            calc_clear_entry(now);
            ui_toast("AC", 500u);
            ui_feedback(FB_CLICK);
            ui_request_redraw();
        } else if (key == KEY_STAR) {
            calc_toggle_sign(now);
            ui_request_redraw();
        } else if (key == KEY_HASH) {
            calc_append_op('^', now);
            ui_request_redraw();
        }
        return;
    }
    if (ev != EV_PRESS) return;

    if (key >= KEY_0 && key <= KEY_9) {
        char tmp[2];
        tmp[0] = (char)('0' + (key - KEY_0)); tmp[1] = '\0';
        calc_append_str(tmp, now);
    } else if (key == KEY_UP)    { calc_append_op('+', now);
    } else if (key == KEY_DOWN)  { calc_append_op('-', now);
    } else if (key == KEY_LEFT)  { calc_append_op('*', now);
    } else if (key == KEY_RIGHT) { calc_append_op('/', now);
    } else if (key == KEY_OK)    { calc_evaluate(now);
    } else if (key == KEY_CALL)  {
        g_calc.ang = (uint8_t)((g_calc.ang + 1u) % 3u);
        ui_toast(calc_ang_str(g_calc.ang), 600u);
        ui_feedback(FB_CLICK);
    } else if (key == KEY_STAR) {
        /* Insert decimal point '.' (unless current number already has one) */
        uint8_t len = ui_slen(g_calc.expr), p = len, has_dot = 0u;
        if (g_calc.just_eq || g_calc.err != SCI_OK) {
            calc_append_str("0.", now);
        } else {
            while (p > 0u && calc_is_digit_or_dot(g_calc.expr[p - 1u])) {
                if (g_calc.expr[p - 1u] == '.') has_dot = 1u;
                p--;
            }
            if (has_dot) ui_feedback(FB_BUMP);
            else if (p == len) calc_append_str("0.", now);
            else calc_append_str(".", now);
        }
    } else if (key == KEY_HASH) {
        uint8_t len = ui_slen(g_calc.expr);
        uint8_t bal = calc_paren_balance(g_calc.expr);
        if (bal > 0u && len > 0u && calc_is_value_end(g_calc.expr[len - 1u])) {
            calc_append_str(")", now);
        } else {
            calc_append_str("(", now);
        }
    } else if (key == KEY_LSK) {
        g_calc.view = CALC_VIEW_FN;
        ui_feedback(FB_NAV);
    } else if (key == KEY_RSK) {
        calc_backspace(now);
    } else if (key == KEY_END) {
        ui_scene_pop(now);
        return;
    }
    ui_request_redraw();
}

static const char *calc_soft(uint8_t which)
{
    calc_ensure_init();
    if (g_calc.view == CALC_VIEW_FN) {
        return (which == 0u) ? "TAB" : (which == 1u) ? "INS" : "BACK";
    }
    if (g_calc.view == CALC_VIEW_HIST) {
        return (which == 0u) ? "EXPR" : (which == 1u) ? "ANS" : "BACK";
    }
    if (g_calc.view == CALC_VIEW_BASE) {
        return (which == 2u) ? "BACK" : NULL;
    }
    return (which == 0u) ? "FN" : (which == 1u) ? "=" : "BKSP";
}

static void calc_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    calc_ensure_init();
    g_calc.view = CALC_VIEW_MAIN;
}

static const scene_ops_t CALC_SCENE = {
    SCENE_CALC, "Calculator", calc_enter, NULL, draw_calc, key_calc, calc_soft, NULL
};

const scene_ops_t *app_calc_scene(void)
{
    return &CALC_SCENE;
}
