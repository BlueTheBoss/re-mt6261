/* Notes app: owns SCENE_NOTES on the record store.
 *
 * Title list (widget_list_t) -> body view -> delete with confirm;
 * add/edit via the shared ui_text T9 engine (services/ui_input.h,
 * same pattern as app_files). Edit pre-fills title+body and replaces
 * the record by id via store_put (see app_notes.h); a cancelled edit
 * leaves the original intact. Mutations persist store_put/delete +
 * store_save().
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_notes.h"
#include "services/scene.h"
#include "services/store.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"
#include "services/widgets.h"

void *memset(void *dst, int v, size_t n);

#ifdef FLASH_BUILD
#define NT_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define NT_PSRAM_BSS
#endif

#define NT_MAGIC_VAL   0x4E4F5445u /* "NOTE" */
#define NT_ROW_H       18u
#define NT_VISIBLE     6u
#define NT_BODY_COLS   19u
#define NT_BODY_LINES  6u

enum {
    NT_VIEW_LIST = 0,
    NT_VIEW_VIEW,
    NT_VIEW_CONFIRM,
    NT_VIEW_ADD_TITLE,
    NT_VIEW_ADD_BODY
};

typedef struct {
    uint8_t         view;
    uint8_t         editing;
    widget_list_t   list;
    uint16_t        ids[STORE_MAX_RECORDS];
    uint16_t        sel_id;
    uint16_t        edit_id;
    ui_text_input_t t9;
    char            draft_title[NT_TITLE_MAX];
    char            draft_body[NT_BODY_MAX];
    char            disp[28];
    char            line[32];
    char            tmp[12];
    store_record_t  rec;
    nt_note_t       note;
} nt_state_t;

static nt_state_t g_nt NT_PSRAM_BSS;
static uint32_t g_nt_magic_sram = 0u;

/* ---- helpers ---- */

static void nt_decode(const store_record_t *rec, nt_note_t *out)
{
    uint8_t i;
    for (i = 0u; i < NT_TITLE_MAX; i++) out->title[i] = (char)rec->data[i];
    for (i = 0u; i < NT_BODY_MAX; i++) out->body[i] = (char)rec->data[NT_TITLE_MAX + i];
    out->title[NT_TITLE_MAX - 1u] = '\0';
    out->body[NT_BODY_MAX - 1u] = '\0';
}

static void nt_encode(uint16_t id, const char *title, const char *body,
                      store_record_t *out)
{
    uint8_t i;
    memset(out, 0, sizeof(*out));
    out->type = STORE_TYPE_NOTE;
    out->version = 1u;
    out->id = id;
    for (i = 0u; i < NT_TITLE_MAX - 1u && title[i] != '\0'; i++) {
        out->data[i] = (uint8_t)title[i];
    }
    for (i = 0u; i < NT_BODY_MAX - 1u && body[i] != '\0'; i++) {
        out->data[NT_TITLE_MAX + i] = (uint8_t)body[i];
    }
}

static void nt_clamp_list(void)
{
    widget_list_t *l = &g_nt.list;
    if (l->count == 0u) {
        l->cursor = 0u;
        l->scroll = 0u;
        return;
    }
    if (l->cursor >= l->count) l->cursor = (uint16_t)(l->count - 1u);
    if (l->scroll > l->cursor) l->scroll = l->cursor;
    if (l->visible_rows > 0u &&
        (uint32_t)l->cursor >= (uint32_t)l->scroll + l->visible_rows) {
        l->scroll = (uint16_t)(l->cursor - l->visible_rows + 1u);
    }
    if (l->count <= l->visible_rows) {
        l->scroll = 0u;
    } else if (l->scroll > (uint16_t)(l->count - l->visible_rows)) {
        l->scroll = (uint16_t)(l->count - l->visible_rows);
    }
}

static void nt_refresh(void)
{
    uint16_t total = store_count(STORE_TYPE_NOTE);
    uint16_t n = 0u;
    uint16_t i;

    for (i = 0u; i < total && n < STORE_MAX_RECORDS; i++) {
        if (!store_get(STORE_TYPE_NOTE, i, &g_nt.rec)) continue;
        if (g_nt.rec.id == 0u) continue;
        g_nt.ids[n++] = g_nt.rec.id;
    }
    g_nt.list.count = n;
    g_nt.list.row_h = NT_ROW_H;
    g_nt.list.visible_rows = NT_VISIBLE;
    nt_clamp_list();
}

static void nt_ensure_init(void)
{
    if (g_nt_magic_sram == NT_MAGIC_VAL) return;
    memset(&g_nt, 0, sizeof(g_nt));
    widget_list_init(&g_nt.list, 0u, NT_ROW_H, NT_VISIBLE);
    g_nt.view = NT_VIEW_LIST;
    g_nt_magic_sram = NT_MAGIC_VAL;
}

static uint16_t nt_selected_id(void)
{
    if (g_nt.list.count == 0u || g_nt.list.cursor >= g_nt.list.count) return 0u;
    return g_nt.ids[g_nt.list.cursor];
}

static void nt_copy_bounded(char *dst, uint16_t cap, const char *src)
{
    uint16_t i = 0u;
    if (cap == 0u) return;
    while (src[i] != '\0' && (uint32_t)i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* ---- list row callback ---- */

static void nt_row_cb(uint16_t idx, char *buf, uint16_t cap,
                      char *val_buf, uint16_t val_cap, void *ctx)
{
    (void)ctx;
    if (cap > 0u) buf[0] = '\0';
    if (val_cap > 0u) val_buf[0] = '\0';
    if (idx >= g_nt.list.count) return;
    if (!store_find(STORE_TYPE_NOTE, g_nt.ids[idx], &g_nt.rec)) return;
    nt_decode(&g_nt.rec, &g_nt.note);
    if (g_nt.note.title[0] != '\0') {
        nt_copy_bounded(buf, cap, g_nt.note.title);
    } else {
        nt_copy_bounded(buf, cap, "(UNTITLED)");
    }
}

/* ---- drawing ---- */

static void nt_draw_list(const ui_theme_t *th)
{
    ui_rect_t rect;

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_fill_rect(0, UI_VIEW_Y, UI_W, 16, th->surface);
    ui_scopy(g_nt.line, (uint8_t)sizeof(g_nt.line), "NOTES ");
    ui_fmt_u32(g_nt.tmp, (uint8_t)sizeof(g_nt.tmp), g_nt.list.count);
    ui_scat(g_nt.line, (uint8_t)sizeof(g_nt.line), g_nt.tmp);
    ui_txt(4, UI_VIEW_Y + 3, FONT_MICRO, g_nt.line, th->accent2, 120);
    ui_fill_rect(0, UI_VIEW_Y + 15, UI_W, 1, th->border);

    rect.x = 0;
    rect.y = (int16_t)(UI_VIEW_Y + 18);
    rect.w = UI_W;
    rect.h = 110;
    widget_list_draw(&g_nt.list, rect, th, nt_row_cb, NULL);
    if (g_nt.list.count == 0u) {
        ui_txt_cx(64, 68, FONT_BODY, "NO NOTES", th->fg, 100);
        ui_txt_cx(64, 88, FONT_MICRO, "LSK ADD", th->muted, 80);
    }
}

static void nt_draw_view(const ui_theme_t *th)
{
    uint8_t i;
    uint8_t pos;

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    if (!store_find(STORE_TYPE_NOTE, g_nt.sel_id, &g_nt.rec)) {
        ui_txt_cx(64, 70, FONT_BODY, "NOT FOUND", th->fg, 100);
        return;
    }
    nt_decode(&g_nt.rec, &g_nt.note);

    ui_draw_card_nb(4, 20, 120, 96, th->surface, false);
    ui_txt(10, 26, FONT_BODY,
           (g_nt.note.title[0] != '\0') ? g_nt.note.title : "(UNTITLED)",
           th->accent, 108);
    ui_fill_rect(10, 44, 108, 1, th->border);

    if (g_nt.note.body[0] == '\0') {
        ui_txt(10, 52, FONT_MICRO, "(EMPTY)", th->muted, 100);
    } else {
        pos = 0u;
        for (i = 0u; i < NT_BODY_LINES && g_nt.note.body[pos] != '\0'; i++) {
            uint8_t n = 0u;
            while (n < NT_BODY_COLS &&
                   g_nt.note.body[pos + n] != '\0' &&
                   pos + n < NT_BODY_MAX - 1u) {
                g_nt.line[n] = g_nt.note.body[pos + n];
                n++;
            }
            g_nt.line[n] = '\0';
            ui_txt(10, (int16_t)(52 + (int16_t)i * 10), FONT_MICRO,
                   g_nt.line, th->fg, 108);
            pos = (uint8_t)(pos + n);
        }
    }
    ui_txt_cx(64, 124, FONT_MICRO, "LSK:DEL  OK:EDIT", th->muted, 116);
}

static void nt_draw_confirm(const ui_theme_t *th)
{
    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(10, 42, 108, 70, th->surface);
    ui_txt_cx(64, 50, FONT_BODY, "DELETE NOTE?", th->err, 100);
    if (store_find(STORE_TYPE_NOTE, g_nt.sel_id, &g_nt.rec)) {
        nt_decode(&g_nt.rec, &g_nt.note);
        ui_txt_cx(64, 70, FONT_MICRO,
                  (g_nt.note.title[0] != '\0') ? g_nt.note.title : "(UNTITLED)",
                  th->fg, 96);
    }
    ui_txt_cx(64, 90, FONT_MICRO, "OK: YES   RSK: NO", th->muted, 98);
}

static void nt_draw_entry(uint32_t now, const ui_theme_t *th, const char *title)
{
    static const char *const modes[4] = { "abc", "Abc", "ABC", "123" };
    const char *val;
    char pend;
    uint8_t len;
    uint8_t pos;

    ui_text_tick(&g_nt.t9, now);
    if (g_nt.t9.pending_key != UI_TEXT_PENDING_NONE) ui_request_redraw();

    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(8, 36, 112, 80, th->surface);
    ui_txt(14, 42, FONT_BODY, title, th->accent, 72);
    ui_txt_right(114, 44, FONT_MICRO, modes[ui_text_mode(&g_nt.t9) & 3u],
                 th->accent2, 30);

    ui_draw_box_border(14, 60, 100, 18, th->border);
    val = ui_text_value(&g_nt.t9);
    pend = ui_text_pending_char(&g_nt.t9);
    ui_scopy(g_nt.disp, (uint8_t)sizeof(g_nt.disp), val);
    len = ui_slen(g_nt.disp);
    if (pend != '\0' && (uint32_t)len + 2u < sizeof(g_nt.disp)) {
        g_nt.disp[len++] = pend;
        g_nt.disp[len] = '\0';
    }
    pos = (len > 15u) ? (uint8_t)(len - 15u) : 0u;
    ui_txt(18, 65, FONT_MICRO, g_nt.disp + pos, th->fg, 92);

    ui_txt(14, 86, FONT_MICRO, "HA:MODE *:SYM", th->muted, 100);
    ui_txt(14, 98, FONT_MICRO, "OK:NEXT END:CANCEL", th->muted, 100);
}

static void nt_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    nt_ensure_init();
    nt_refresh();
    switch (g_nt.view) {
    case NT_VIEW_VIEW:
        nt_draw_view(th);
        break;
    case NT_VIEW_CONFIRM:
        nt_draw_confirm(th);
        break;
    case NT_VIEW_ADD_TITLE:
        nt_draw_entry(now, th, g_nt.editing ? "EDIT TITLE" : "NOTE TITLE");
        break;
    case NT_VIEW_ADD_BODY:
        nt_draw_entry(now, th, g_nt.editing ? "EDIT BODY" : "NOTE BODY");
        break;
    case NT_VIEW_LIST:
    default:
        nt_draw_list(th);
        break;
    }
}

/* ---- mutations ---- */

static void nt_save(void)
{
    uint16_t id;
    nt_encode(g_nt.editing ? g_nt.edit_id : 0u,
              g_nt.draft_title, g_nt.draft_body, &g_nt.rec);
    id = store_put(STORE_TYPE_NOTE, &g_nt.rec);
    if (id != 0u) {
        int ok = (store_save() == 0);
        g_nt.sel_id = id;
        ui_toast(ok ? "SAVED" : "SD SAVE ERR", 1100u);
        ui_feedback(ok ? FB_CLICK : FB_BUMP);
        g_nt.view = NT_VIEW_VIEW;
    } else {
        ui_toast("STORE FULL", 1100u);
        ui_feedback(FB_BUMP);
        g_nt.view = NT_VIEW_LIST;
    }
    g_nt.editing = 0u;
    g_nt.edit_id = 0u;
}

static void nt_start_add(void)
{
    g_nt.editing = 0u;
    g_nt.edit_id = 0u;
    g_nt.draft_title[0] = '\0';
    g_nt.draft_body[0] = '\0';
    g_nt.view = NT_VIEW_ADD_TITLE;
    ui_text_begin(&g_nt.t9, "", NT_TITLE_MAX - 1u);
    ui_feedback(FB_CLICK);
}

static void nt_start_edit(void)
{
    if (!store_find(STORE_TYPE_NOTE, g_nt.sel_id, &g_nt.rec)) {
        ui_feedback(FB_BUMP);
        return;
    }
    nt_decode(&g_nt.rec, &g_nt.note);
    ui_scopy(g_nt.draft_title, (uint8_t)sizeof(g_nt.draft_title), g_nt.note.title);
    ui_scopy(g_nt.draft_body, (uint8_t)sizeof(g_nt.draft_body), g_nt.note.body);
    g_nt.editing = 1u;
    g_nt.edit_id = g_nt.sel_id;
    g_nt.view = NT_VIEW_ADD_TITLE;
    ui_text_begin(&g_nt.t9, g_nt.draft_title, NT_TITLE_MAX - 1u);
    ui_feedback(FB_CLICK);
}

/* ---- scene hooks ---- */

static void nt_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    nt_ensure_init();
    g_nt.view = NT_VIEW_LIST;
    g_nt.editing = 0u;
    g_nt.edit_id = 0u;
    widget_list_init(&g_nt.list, 0u, NT_ROW_H, NT_VISIBLE);
    nt_refresh();
    ui_request_redraw();
}

static void nt_key_entry(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    (void)now;
    if (!ui_text_key(&g_nt.t9, key, ev, now)) {
        ui_request_redraw();
        return;
    }
    if (g_nt.t9.submitted) {
        const char *v = ui_text_value(&g_nt.t9);
        if (g_nt.view == NT_VIEW_ADD_TITLE) {
            if (v[0] == '\0') {
                ui_feedback(FB_BUMP);
                ui_text_begin(&g_nt.t9, g_nt.draft_title, NT_TITLE_MAX - 1u);
                ui_request_redraw();
                return;
            }
            ui_scopy(g_nt.draft_title, (uint8_t)sizeof(g_nt.draft_title), v);
            g_nt.view = NT_VIEW_ADD_BODY;
            ui_text_begin(&g_nt.t9,
                          g_nt.editing ? g_nt.draft_body : "",
                          NT_BODY_MAX - 1u);
            ui_feedback(FB_CLICK);
        } else { /* ADD_BODY: empty body is allowed */
            ui_scopy(g_nt.draft_body, (uint8_t)sizeof(g_nt.draft_body), v);
            nt_save();
        }
    } else { /* cancelled with END: original intact when editing */
        g_nt.view = (g_nt.editing && g_nt.sel_id != 0u) ? NT_VIEW_VIEW : NT_VIEW_LIST;
        g_nt.editing = 0u;
        g_nt.edit_id = 0u;
        ui_feedback(FB_BACK);
    }
    nt_refresh();
    ui_request_redraw();
}

static void nt_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    nt_ensure_init();

    if (g_nt.view == NT_VIEW_ADD_TITLE || g_nt.view == NT_VIEW_ADD_BODY) {
        nt_key_entry(key, ev, now);
        return;
    }
    if (ev == EV_RELEASE) {
        ui_request_redraw();
        return;
    }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (g_nt.view == NT_VIEW_CONFIRM) {
        if (ev != EV_PRESS) return;
        if (key == KEY_OK || key == KEY_LSK || key == KEY_CALL) {
            if (g_nt.sel_id != 0u && store_delete(STORE_TYPE_NOTE, g_nt.sel_id)) {
                int ok = (store_save() == 0);
                ui_toast(ok ? "DELETED" : "SD SAVE ERR", 1100u);
                ui_feedback(ok ? FB_CLICK : FB_BUMP);
            } else {
                ui_feedback(FB_BUMP);
            }
            g_nt.view = NT_VIEW_LIST;
            nt_refresh();
        } else if (key == KEY_RSK || key == KEY_END) {
            g_nt.view = NT_VIEW_VIEW;
            ui_feedback(FB_BACK);
        }
        ui_request_redraw();
        return;
    }

    if (g_nt.view == NT_VIEW_VIEW) {
        if (ev != EV_PRESS) return;
        if (key == KEY_RSK || key == KEY_END) {
            g_nt.view = NT_VIEW_LIST;
            ui_feedback(FB_BACK);
        } else if (key == KEY_LSK) {
            g_nt.view = NT_VIEW_CONFIRM;
            ui_feedback(FB_CLICK);
        } else if (key == KEY_OK || key == KEY_CALL) {
            nt_start_edit();
        }
        ui_request_redraw();
        return;
    }

    /* NT_VIEW_LIST */
    if (key == KEY_UP) {
        if (g_nt.list.count > 0u) {
            widget_list_move(&g_nt.list, -1);
            ui_feedback(FB_NAV);
        }
    } else if (key == KEY_DOWN) {
        if (g_nt.list.count > 0u) {
            widget_list_move(&g_nt.list, 1);
            ui_feedback(FB_NAV);
        }
    } else if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
        uint16_t id = nt_selected_id();
        if (id != 0u) {
            g_nt.sel_id = id;
            g_nt.view = NT_VIEW_VIEW;
            ui_feedback(FB_CLICK);
        } else {
            ui_feedback(FB_BUMP);
        }
    } else if (ev == EV_PRESS && key == KEY_LSK) {
        nt_start_add();
    } else if (ev == EV_PRESS && key == KEY_RSK) {
        ui_scene_pop(now);
        return;
    }
    ui_request_redraw();
}

static const char *nt_soft(uint8_t which)
{
    nt_ensure_init();
    if (g_nt.view == NT_VIEW_VIEW) {
        if (which == 0u) return "DEL";
        if (which == 1u) return "EDIT";
        if (which == 2u) return "BACK";
        return NULL;
    }
    if (g_nt.view == NT_VIEW_CONFIRM) {
        if (which == 1u) return "YES";
        if (which == 2u) return "NO";
        return NULL;
    }
    if (g_nt.view == NT_VIEW_ADD_TITLE || g_nt.view == NT_VIEW_ADD_BODY) {
        if (which == 0u) return "OK";
        if (which == 1u) return "OK";
        if (which == 2u) return "DEL";
        return NULL;
    }
    if (which == 0u) return "ADD";
    if (which == 1u) return "OPEN";
    if (which == 2u) return "BACK";
    return NULL;
}

static const scene_ops_t NT_SCENE = {
    SCENE_NOTES, "Notes", nt_enter, NULL, nt_draw, nt_key, nt_soft, NULL
};

const scene_ops_t *app_notes_scene(void)
{
    return &NT_SCENE;
}
