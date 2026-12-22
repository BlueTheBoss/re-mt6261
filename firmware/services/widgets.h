#ifndef WIDGETS_H
#define WIDGETS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "services/ui_core.h"

/*
 * Phase 1 reusable UI widgets for the Lava A3 firmware (128x160).
 * Pure freestanding C99 on top of services/ui_core.h primitives.
 */

/* Scrollable list state. Rows are formatted lazily by widget_row_cb_t. */
typedef struct {
    uint16_t count;
    uint16_t cursor;
    uint16_t scroll;
    uint8_t  row_h;
    uint8_t  visible_rows;
} widget_list_t;

/* Lazy row formatter:
 *   idx     - item index [0 .. count-1]
 *   buf     - primary label output buffer (capacity cap bytes)
 *   val_buf - optional right-aligned value buffer (capacity val_cap bytes)
 *   ctx     - caller-supplied context pointer
 */
typedef void (*widget_row_cb_t)(uint16_t idx,
                                char *buf, uint16_t cap,
                                char *val_buf, uint16_t val_cap,
                                void *ctx);

/* Initialize a widget_list_t with cursor=0, scroll=0. */
void widget_list_init(widget_list_t *list, uint16_t count,
                      uint8_t row_h, uint8_t visible_rows);

/* Move cursor by delta (wrapping around [0 .. count-1]) and adjust scroll. */
void widget_list_move(widget_list_t *list, int16_t delta);

/* Draw visible rows of list inside rect using get_row_cb. */
void widget_list_draw(const widget_list_t *list, ui_rect_t rect,
                      const ui_theme_t *th,
                      widget_row_cb_t get_row_cb, void *ctx);

/* Draw a label + optional right-aligned value row. */
void widget_value_row(int16_t x, int16_t y, int16_t w, int16_t h,
                      const char *label, const char *value,
                      bool focused, const ui_theme_t *th);

/* Draw a label + checkbox row. */
void widget_check_row(int16_t x, int16_t y, int16_t w, int16_t h,
                      const char *label, bool checked,
                      bool focused, const ui_theme_t *th);

/* Draw a segmented progress bar (pct clamped to 0..100). */
void widget_progress_bar(int16_t x, int16_t y, int16_t w, int16_t h,
                         uint8_t pct, const ui_theme_t *th);

/* Draw a single-line text input field with cursor indicator when focused. */
void widget_text_field(int16_t x, int16_t y, int16_t w, int16_t h,
                       const char *text, uint16_t cursor_pos,
                       bool focused, const ui_theme_t *th);

#endif /* WIDGETS_H */
