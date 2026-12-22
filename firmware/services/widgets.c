/*
 * Phase 1 reusable UI widgets (services/widgets.h).
 * Freestanding C99: no libc string/stdio/stdlib headers.
 */
#include "services/widgets.h"

static void clamp_scroll(widget_list_t *list)
{
    uint16_t vis = list->visible_rows;
    if (list->count == 0u || vis == 0u) {
        list->scroll = 0u;
        return;
    }
    if (list->cursor >= list->count) {
        list->cursor = (uint16_t)(list->count - 1u);
    }
    if (list->cursor < list->scroll) {
        list->scroll = list->cursor;
    } else if ((uint32_t)list->cursor >= (uint32_t)list->scroll + vis) {
        list->scroll = (uint16_t)(list->cursor - vis + 1u);
    }
    if (list->count <= vis) {
        list->scroll = 0u;
    } else if (list->scroll > (uint16_t)(list->count - vis)) {
        list->scroll = (uint16_t)(list->count - vis);
    }
}

void widget_list_init(widget_list_t *list, uint16_t count,
                      uint8_t row_h, uint8_t visible_rows)
{
    if (list == NULL) {
        return;
    }
    list->count = count;
    list->cursor = 0u;
    list->scroll = 0u;
    list->row_h = (row_h == 0u) ? UI_ROW_STD_H : row_h;
    list->visible_rows = visible_rows;
}

void widget_list_move(widget_list_t *list, int16_t delta)
{
    int32_t n;
    int32_t c;

    if (list == NULL || list->count == 0u) {
        if (list != NULL) {
            list->cursor = 0u;
            list->scroll = 0u;
        }
        return;
    }
    n = (int32_t)list->count;
    c = ((int32_t)list->cursor + (int32_t)delta) % n;
    if (c < 0) {
        c += n;
    }
    list->cursor = (uint16_t)c;
    clamp_scroll(list);
}

void widget_list_draw(const widget_list_t *list, ui_rect_t rect,
                      const ui_theme_t *th,
                      widget_row_cb_t get_row_cb, void *ctx)
{
    uint8_t row_h;
    uint8_t vis;
    int16_t content_w;

    if (list == NULL || th == NULL || get_row_cb == NULL) {
        return;
    }
    if (rect.w <= 0 || rect.h <= 0) {
        return;
    }

    ui_fill_rect(rect.x, rect.y, rect.w, rect.h, th->bg);
    if (list->count == 0u) {
        return;
    }

    row_h = (list->row_h == 0u) ? UI_ROW_STD_H : list->row_h;
    vis = (list->visible_rows == 0u) ? (uint8_t)(rect.h / (int16_t)row_h) : list->visible_rows;
    if (vis == 0u) {
        return;
    }

    content_w = (list->count > vis && rect.w > 6) ? (int16_t)(rect.w - 3) : rect.w;

    for (uint8_t r = 0u; r < vis; r++) {
        uint16_t idx = (uint16_t)(list->scroll + r);
        int16_t ry;
        char label[48];
        char val[24];

        if (idx >= list->count) {
            break;
        }
        ry = (int16_t)(rect.y + (int16_t)r * (int16_t)row_h);
        if (ry >= (int16_t)(rect.y + rect.h)) {
            break;
        }
        label[0] = '\0';
        val[0] = '\0';
        get_row_cb(idx, label, (uint16_t)sizeof(label),
                   val, (uint16_t)sizeof(val), ctx);
        widget_value_row(rect.x, ry, content_w, (int16_t)row_h,
                         label, (val[0] != '\0') ? val : NULL,
                         (idx == list->cursor), th);
    }

    if (list->count > vis && rect.w > 6) {
        int32_t track_h = rect.h;
        int32_t thumb_h = (track_h * (int32_t)vis) / (int32_t)list->count;
        int32_t max_scroll = (int32_t)list->count - (int32_t)vis;
        int32_t thumb_y;
        if (thumb_h < 6) {
            thumb_h = 6;
        }
        if (thumb_h > track_h) {
            thumb_h = track_h;
        }
        thumb_y = rect.y;
        if (max_scroll > 0) {
            thumb_y += ((track_h - thumb_h) * (int32_t)list->scroll) / max_scroll;
        }
        ui_fill_rect((int16_t)(rect.x + rect.w - 2), rect.y, 2, rect.h, th->surface);
        ui_fill_rect((int16_t)(rect.x + rect.w - 2), (int16_t)thumb_y, 2, (int16_t)thumb_h, th->accent);
    }
}

void widget_value_row(int16_t x, int16_t y, int16_t w, int16_t h,
                      const char *label, const char *value,
                      bool focused, const ui_theme_t *th)
{
    uint8_t font;
    int16_t lh;
    int16_t ty;
    uint16_t bg;
    uint16_t fg;
    uint16_t val_col;

    if (th == NULL || w <= 0 || h <= 0) {
        return;
    }

    font = (h <= 14) ? FONT_MICRO : FONT_BODY;
    lh = (font == FONT_MICRO) ? UI_FONT_MICRO_LH : UI_FONT_BODY_LH;
    ty = (h > lh) ? (int16_t)(y + (h - lh) / 2) : y;

    bg = focused ? th->accent : th->bg;
    fg = focused ? th->accent_fg : th->fg;
    val_col = focused ? th->accent_fg : th->accent2;

    ui_fill_rect(x, y, w, h, bg);
    if (focused) {
        ui_draw_box_border(x, y, w, h, th->ink);
    }

    if (value != NULL && value[0] != '\0') {
        uint16_t vw = ui_text_width(font, value);
        int16_t vx = (int16_t)(x + w - 4 - (int16_t)vw);
        int16_t max_lw;
        if (vx < (int16_t)(x + 4)) {
            vx = (int16_t)(x + 4);
        }
        ui_draw_text(vx, ty, font, value, val_col, (int16_t)(x + w - 4 - vx));
        max_lw = (int16_t)(vx - (x + 4) - 4);
        if (label != NULL && label[0] != '\0' && max_lw > 0) {
            ui_draw_text((int16_t)(x + 4), ty, font, label, fg, max_lw);
        }
    } else if (label != NULL && label[0] != '\0' && w > 8) {
        ui_draw_text((int16_t)(x + 4), ty, font, label, fg, (int16_t)(w - 8));
    }
}

void widget_check_row(int16_t x, int16_t y, int16_t w, int16_t h,
                      const char *label, bool checked,
                      bool focused, const ui_theme_t *th)
{
    uint8_t font;
    int16_t lh;
    int16_t ty;
    uint16_t bg;
    uint16_t fg;
    int16_t box_sz = 10;
    int16_t bx;
    int16_t by;
    int16_t max_lw;

    if (th == NULL || w <= 0 || h <= 0) {
        return;
    }

    font = (h <= 14) ? FONT_MICRO : FONT_BODY;
    lh = (font == FONT_MICRO) ? UI_FONT_MICRO_LH : UI_FONT_BODY_LH;
    ty = (h > lh) ? (int16_t)(y + (h - lh) / 2) : y;

    bg = focused ? th->accent : th->bg;
    fg = focused ? th->accent_fg : th->fg;

    ui_fill_rect(x, y, w, h, bg);
    if (focused) {
        ui_draw_box_border(x, y, w, h, th->ink);
    }

    if (h < 12) {
        box_sz = (int16_t)(h - 2);
        if (box_sz < 4) {
            box_sz = 4;
        }
    }
    bx = (int16_t)(x + w - box_sz - 4);
    by = (int16_t)(y + (h - box_sz) / 2);

    ui_draw_box_border(bx, by, box_sz, box_sz, focused ? th->accent_fg : th->ink);
    if (checked && box_sz >= 6) {
        ui_fill_rect((int16_t)(bx + 2), (int16_t)(by + 2),
                     (int16_t)(box_sz - 4), (int16_t)(box_sz - 4),
                     focused ? th->accent_fg : th->ok);
    }

    max_lw = (int16_t)(bx - (x + 4) - 4);
    if (label != NULL && label[0] != '\0' && max_lw > 0) {
        ui_draw_text((int16_t)(x + 4), ty, font, label, fg, max_lw);
    }
}

void widget_progress_bar(int16_t x, int16_t y, int16_t w, int16_t h,
                         uint8_t pct, const ui_theme_t *th)
{
    uint16_t pct10;

    if (th == NULL || w <= 0 || h <= 0) {
        return;
    }
    if (pct > 100u) {
        pct = 100u;
    }
    pct10 = (uint16_t)pct * 10u;
    ui_draw_progress_bar(x, y, w, h, pct10, th->accent, th->surface, th->ink);
}

void widget_text_field(int16_t x, int16_t y, int16_t w, int16_t h,
                       const char *text, uint16_t cursor_pos,
                       bool focused, const ui_theme_t *th)
{
    uint8_t font;
    int16_t lh;
    int16_t adv;
    int16_t ty;
    int16_t tx;
    int16_t max_w;

    if (th == NULL || w <= 0 || h <= 0) {
        return;
    }

    font = (h <= 14) ? FONT_MICRO : FONT_BODY;
    lh = (font == FONT_MICRO) ? UI_FONT_MICRO_LH : UI_FONT_BODY_LH;
    adv = (font == FONT_MICRO) ? UI_FONT_MICRO_ADV : UI_FONT_BODY_ADV;
    ty = (h > lh) ? (int16_t)(y + (h - lh) / 2) : y;
    tx = (int16_t)(x + 4);
    max_w = (int16_t)(w - 8);

    ui_fill_rect(x, y, w, h, th->surface);
    ui_draw_box_border(x, y, w, h, focused ? th->accent : th->border);

    if (text != NULL && text[0] != '\0' && max_w > 0) {
        ui_draw_text(tx, ty, font, text, th->fg, max_w);
    }

    if (focused && w > 8 && h > 4) {
        int32_t cx = (int32_t)tx + (int32_t)cursor_pos * (int32_t)adv;
        int32_t max_cx = (int32_t)x + (int32_t)w - 4;
        int16_t ch = (h > lh) ? lh : (int16_t)(h - 4);
        if (cx > max_cx) {
            cx = max_cx;
        }
        ui_fill_rect((int16_t)cx, ty, 1, ch, th->accent);
    }
}
