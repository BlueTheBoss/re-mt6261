/*
 * Host unit test for Phase 1 widgets (services/widgets.c) and
 * priority popup queue (services/popup.c).
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "services/widgets.h"
#include "services/popup.h"

/* ---------------- ui_core.h host stubs ---------------- */
static int g_draw_calls = 0;

uint16_t ui_text_width(uint8_t font, const char *s)
{
    uint16_t adv = (font == FONT_MICRO) ? UI_FONT_MICRO_ADV : UI_FONT_BODY_ADV;
    if (!s) return 0u;
    return (uint16_t)(strlen(s) * adv);
}

void ui_fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t col)
{
    (void)x; (void)y; (void)w; (void)h; (void)col;
    g_draw_calls++;
}

void ui_draw_box_border(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t col)
{
    (void)x; (void)y; (void)w; (void)h; (void)col;
    g_draw_calls++;
}

void ui_draw_card_nb(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t fill, bool shadow)
{
    (void)x; (void)y; (void)w; (void)h; (void)fill; (void)shadow;
    g_draw_calls++;
}

void ui_draw_text(int16_t x, int16_t y, uint8_t font_id, const char *str, uint16_t col, int16_t max_w)
{
    (void)x; (void)y; (void)font_id; (void)str; (void)col; (void)max_w;
    g_draw_calls++;
}

void ui_draw_progress_bar(int16_t x, int16_t y, int16_t w, int16_t h,
                          uint16_t pct_times10, uint16_t fill, uint16_t track, uint16_t border)
{
    (void)x; (void)y; (void)w; (void)h; (void)pct_times10; (void)fill; (void)track; (void)border;
    g_draw_calls++;
}

/* ---------------- test harness ---------------- */
static int failures = 0;

static void check(const char *what, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static void test_row_cb(uint16_t idx, char *buf, uint16_t cap,
                        char *val_buf, uint16_t val_cap, void *ctx)
{
    (void)ctx;
    snprintf(buf, cap, "Item %u", (unsigned)idx);
    snprintf(val_buf, val_cap, "%u", (unsigned)(idx * 10u));
}

static void test_widgets(void)
{
    widget_list_t list;
    ui_theme_t th;
    ui_rect_t rect = { 0, UI_VIEW_Y, UI_W, UI_VIEW_H };

    memset(&th, 0, sizeof(th));
    th.bg = 0x0000u;
    th.surface = 0x1082u;
    th.fg = 0xFFFFu;
    th.accent = 0xFD20u;
    th.accent_fg = 0x0000u;
    th.ink = 0x0000u;
    th.ok = 0x07E0u;

    widget_list_init(&list, 10u, UI_ROW_STD_H, 5u);
    check("list init cursor/scroll", list.cursor == 0u && list.scroll == 0u);

    /* Wrap backwards from 0 -> 9, scroll -> 5 */
    widget_list_move(&list, -1);
    check("list wrap backward to end", list.cursor == 9u && list.scroll == 5u);

    /* Wrap forward from 9 -> 0, scroll -> 0 */
    widget_list_move(&list, 1);
    check("list wrap forward to start", list.cursor == 0u && list.scroll == 0u);

    /* Move down within visible window: no scroll yet */
    widget_list_move(&list, 4);
    check("list move within window", list.cursor == 4u && list.scroll == 0u);

    /* Move 1 more: scrolls down by 1 */
    widget_list_move(&list, 1);
    check("list scroll down", list.cursor == 5u && list.scroll == 1u);

    /* Move back up above scroll: scrolls up */
    widget_list_move(&list, -5);
    check("list scroll up to top", list.cursor == 0u && list.scroll == 0u);

    /* Draw smoke tests */
    g_draw_calls = 0;
    widget_list_draw(&list, rect, &th, test_row_cb, NULL);
    widget_check_row(0, 20, 128, 20, "WiFi", true, true, &th);
    widget_progress_bar(8, 50, 112, 10, 75u, &th);
    widget_text_field(8, 70, 112, 18, "hello", 3u, true, &th);
    check("widget draw calls invoked", g_draw_calls > 0);
}

static void test_popup_queue(void)
{
    const popup_entry_t *p;
    ui_theme_t th;

    memset(&th, 0, sizeof(th));

    popup_init();
    check("empty queue has no active popup", popup_active(100u, 0u) == NULL);

    /* Priority ordering & FIFO tie-break */
    check("push low", popup_push(POPUP_PRIO_LOW, POPUP_ALLOW_ALL, "Low", "low msg", 5000u, 100u));
    check("push normal 1", popup_push(POPUP_PRIO_NORMAL, POPUP_ALLOW_ALL, "N1", "norm 1", 5000u, 101u));
    check("push normal 2", popup_push(POPUP_PRIO_NORMAL, POPUP_ALLOW_ALL, "N2", "norm 2", 5000u, 102u));
    check("push critical", popup_push(POPUP_PRIO_CRITICAL, POPUP_ALLOW_ALL, "Crit", "crit msg", 0u, 103u));

    p = popup_active(105u, 0u);
    check("highest prio active (critical)", p != NULL && strcmp(p->title, "Crit") == 0);

    popup_dismiss();
    p = popup_active(106u, 0u);
    check("next active is oldest normal (N1)", p != NULL && strcmp(p->title, "N1") == 0);

    popup_dismiss();
    p = popup_active(107u, 0u);
    check("next active is N2", p != NULL && strcmp(p->title, "N2") == 0);

    popup_dismiss();
    p = popup_active(108u, 0u);
    check("last active is Low", p != NULL && strcmp(p->title, "Low") == 0);

    popup_dismiss();
    check("queue empty after all dismissed", popup_active(109u, 0u) == NULL);

    /* State filtering: DND and LOCKED suppression */
    popup_init();
    popup_push(POPUP_PRIO_NORMAL, POPUP_ALLOW_NONE, "NormalOnly", "suppressed in DND", 2000u, 1000u);
    popup_push(POPUP_PRIO_HIGH, POPUP_ALLOW_LOCKED, "LockMsg", "allowed when locked", 2000u, 1000u);
    popup_push(POPUP_PRIO_LOW, POPUP_ALLOW_DND | POPUP_ALLOW_LOCKED, "DndMsg", "allowed in DND", 2000u, 1000u);

    p = popup_active(1100u, POPUP_ALLOW_DND);
    check("DND suppresses NormalOnly and LockMsg", p != NULL && strcmp(p->title, "DndMsg") == 0);

    p = popup_active(1100u, POPUP_ALLOW_LOCKED);
    check("LOCKED allows LockMsg (higher prio than DndMsg)", p != NULL && strcmp(p->title, "LockMsg") == 0);

    /* Expiry */
    check("popup_tick true before expiry", popup_tick(2999u, 0u));
    check("popup_tick false after 2000ms expiry", !popup_tick(3000u, 0u));

    /* Capacity 8 & eviction */
    popup_init();
    for (int i = 0; i < 8; i++) {
        char t[16];
        snprintf(t, sizeof(t), "M%d", i);
        check("fill queue slot", popup_push(POPUP_PRIO_NORMAL, POPUP_ALLOW_ALL, t, "b", 5000u, 100u));
    }
    check("9th normal rejected when full",
          !popup_push(POPUP_PRIO_NORMAL, POPUP_ALLOW_ALL, "M8", "b", 5000u, 100u));
    check("high prio evicts oldest normal",
          popup_push(POPUP_PRIO_HIGH, POPUP_ALLOW_ALL, "High", "b", 5000u, 100u));
    p = popup_active(101u, 0u);
    check("high prio is now active", p != NULL && strcmp(p->title, "High") == 0);

    g_draw_calls = 0;
    popup_draw(&th, 101u);
    check("popup_draw invokes ui_core", g_draw_calls > 0);
}

int main(void)
{
    test_widgets();
    test_popup_queue();

    if (failures != 0) {
        printf("WIDGETS/POPUP TEST FAILED (%d failures)\n", failures);
        return 1;
    }
    printf("WIDGETS/POPUP TEST OK (0 failures)\n");
    return 0;
}
