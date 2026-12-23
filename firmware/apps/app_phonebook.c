/* Phonebook app: owns SCENE_PHONEBOOK on the record store.
 *
 * List (widget_list_t, favourite '*' marker) -> detail -> delete with
 * confirm; add via the shared ui_text T9/multi-tap engine (same
 * approach as app_files rename: ui_text_begin/ui_text_key/ui_text_tick
 * from services/ui_input.h); '#' in the list starts a T9 search filter
 * (case-insensitive substring on name or number). Mutations persist
 * with store_put/store_delete + store_save().
 *
 * Softkeys: LIST LSK=ADD OK=OPEN RSK=BACK/CLEAR-FIND; DETAIL
 * LSK=DEL OK/STAR=favourite toggle RSK=BACK; entry flows submit on
 * OK/LSK/CALL (engine semantics) and cancel on END.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "apps/app_phonebook.h"
#include "services/scene.h"
#include "services/store.h"
#include "services/ui_core.h"
#include "services/ui_input.h"
#include "services/ui_internal.h"
#include "services/ui_power.h"
#include "services/widgets.h"

void *memset(void *dst, int v, size_t n);

#ifdef FLASH_BUILD
#define PB_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define PB_PSRAM_BSS
#endif

#define PB_MAGIC_VAL 0x50424F4Bu /* "PBOK" */
#define PB_ROW_H     18u
#define PB_VISIBLE   6u

enum {
    PB_VIEW_LIST = 0,
    PB_VIEW_DETAIL,
    PB_VIEW_CONFIRM,
    PB_VIEW_ADD_NAME,
    PB_VIEW_ADD_NUMBER,
    PB_VIEW_SEARCH
};

typedef struct {
    uint8_t          view;
    widget_list_t    list;
    uint16_t         ids[STORE_MAX_RECORDS]; /* filtered record ids */
    uint16_t         sel_id;
    ui_text_input_t  t9;
    char             draft_name[PB_NAME_MAX];
    char             draft_number[16];
    char             search[24];
    char             disp[28];
    char             line[32];
    char             tmp[12];
    store_record_t   rec;     /* scratch, in PSRAM state */
    pb_contact_t     contact; /* scratch decoded contact */
} pb_state_t;

static pb_state_t g_pb PB_PSRAM_BSS;
static uint32_t g_pb_magic_sram = 0u;

/* ---- helpers ---- */

static char pb_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static void pb_decode(const store_record_t *rec, pb_contact_t *out)
{
    uint8_t i;
    for (i = 0u; i < PB_NAME_MAX; i++) out->name[i] = (char)rec->data[i];
    for (i = 0u; i < PB_NUMBER_MAX; i++) out->number[i] = (char)rec->data[24u + i];
    out->flags = rec->data[39];
    out->name[PB_NAME_MAX - 1u] = '\0';
    out->number[PB_NUMBER_MAX - 1u] = '\0';
}

static void pb_encode(uint16_t id, const char *name, const char *number,
                      uint8_t flags, store_record_t *out)
{
    uint8_t i;
    memset(out, 0, sizeof(*out));
    out->type = STORE_TYPE_CONTACT;
    out->version = 1u;
    out->id = id;
    for (i = 0u; i < PB_NAME_MAX - 1u && name[i] != '\0'; i++) {
        out->data[i] = (uint8_t)name[i];
    }
    for (i = 0u; i < PB_NUMBER_MAX - 1u && number[i] != '\0'; i++) {
        out->data[24u + i] = (uint8_t)number[i];
    }
    out->data[39] = flags;
}

static uint8_t pb_contains_ci(const char *hay, const char *needle)
{
    uint32_t i;
    uint32_t j;
    if (needle[0] == '\0') return 1u;
    for (i = 0u; hay[i] != '\0'; i++) {
        for (j = 0u; needle[j] != '\0'; j++) {
            if (hay[i + j] == '\0') return 0u;
            if (pb_upper(hay[i + j]) != pb_upper(needle[j])) break;
        }
        if (needle[j] == '\0') return 1u;
    }
    return 0u;
}

static void pb_clamp_list(void)
{
    widget_list_t *l = &g_pb.list;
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

static void pb_refresh(void)
{
    uint16_t total = store_count(STORE_TYPE_CONTACT);
    uint16_t filtered = 0u;
    uint16_t i;

    for (i = 0u; i < total && filtered < STORE_MAX_RECORDS; i++) {
        if (!store_get(STORE_TYPE_CONTACT, i, &g_pb.rec)) continue;
        if (g_pb.rec.id == 0u) continue;
        pb_decode(&g_pb.rec, &g_pb.contact);
        if (g_pb.search[0] != '\0' &&
            !pb_contains_ci(g_pb.contact.name, g_pb.search) &&
            !pb_contains_ci(g_pb.contact.number, g_pb.search)) {
            continue;
        }
        g_pb.ids[filtered++] = g_pb.rec.id;
    }
    g_pb.list.count = filtered;
    g_pb.list.row_h = PB_ROW_H;
    g_pb.list.visible_rows = PB_VISIBLE;
    pb_clamp_list();
}

static void pb_ensure_init(void)
{
    if (g_pb_magic_sram == PB_MAGIC_VAL) return;
    memset(&g_pb, 0, sizeof(g_pb));
    widget_list_init(&g_pb.list, 0u, PB_ROW_H, PB_VISIBLE);
    g_pb.view = PB_VIEW_LIST;
    g_pb_magic_sram = PB_MAGIC_VAL;
}

static uint16_t pb_selected_id(void)
{
    if (g_pb.list.count == 0u || g_pb.list.cursor >= g_pb.list.count) return 0u;
    return g_pb.ids[g_pb.list.cursor];
}

static void pb_copy_bounded(char *dst, uint16_t cap, const char *src)
{
    uint16_t i = 0u;
    if (cap == 0u) return;
    while (src[i] != '\0' && (uint32_t)i + 1u < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/* ---- list row callback (widget_list_t) ---- */

static void pb_row_cb(uint16_t idx, char *buf, uint16_t cap,
                      char *val_buf, uint16_t val_cap, void *ctx)
{
    uint16_t pos = 0u;
    uint16_t i = 0u;
    (void)ctx;
    if (cap > 0u) buf[0] = '\0';
    if (val_cap > 0u) val_buf[0] = '\0';
    if (idx >= g_pb.list.count) return;
    if (!store_find(STORE_TYPE_CONTACT, g_pb.ids[idx], &g_pb.rec)) return;
    pb_decode(&g_pb.rec, &g_pb.contact);
    if ((g_pb.contact.flags & PB_FLAG_FAVOURITE) != 0u && pos + 1u < cap) {
        buf[pos++] = '*';
    }
    while (g_pb.contact.name[i] != '\0' && pos + 1u < cap) {
        buf[pos++] = g_pb.contact.name[i++];
    }
    if (cap > 0u) buf[pos] = '\0';
    pb_copy_bounded(val_buf, val_cap, g_pb.contact.number);
}

/* ---- drawing ---- */

static void pb_draw_header(const ui_theme_t *th)
{
    ui_fill_rect(0, UI_VIEW_Y, UI_W, 16, th->surface);
    if (g_pb.search[0] != '\0') {
        ui_scopy(g_pb.line, (uint8_t)sizeof(g_pb.line), "FIND:");
        ui_scat(g_pb.line, (uint8_t)sizeof(g_pb.line), g_pb.search);
    } else {
        ui_scopy(g_pb.line, (uint8_t)sizeof(g_pb.line), "CONTACTS ");
        ui_fmt_u32(g_pb.tmp, (uint8_t)sizeof(g_pb.tmp), g_pb.list.count);
        ui_scat(g_pb.line, (uint8_t)sizeof(g_pb.line), g_pb.tmp);
    }
    ui_txt(4, UI_VIEW_Y + 3, FONT_MICRO, g_pb.line, th->accent2, 120);
    ui_fill_rect(0, UI_VIEW_Y + 15, UI_W, 1, th->border);
}

static void pb_draw_list(const ui_theme_t *th)
{
    ui_rect_t rect;

    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    pb_draw_header(th);
    rect.x = 0;
    rect.y = (int16_t)(UI_VIEW_Y + 18);
    rect.w = UI_W;
    rect.h = 110;
    widget_list_draw(&g_pb.list, rect, th, pb_row_cb, NULL);
    if (g_pb.list.count == 0u) {
        ui_txt_cx(64, 68, FONT_BODY, "NO CONTACTS", th->fg, 108);
        ui_txt_cx(64, 88, FONT_MICRO,
                  (g_pb.search[0] != '\0') ? "NO MATCH - RSK CLEARS" : "LSK ADD  # FIND",
                  th->muted, 116);
    }
}

static void pb_draw_detail(const ui_theme_t *th)
{
    uint8_t fav = 0u;
    ui_fill_rect(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    if (!store_find(STORE_TYPE_CONTACT, g_pb.sel_id, &g_pb.rec)) {
        ui_txt_cx(64, 70, FONT_BODY, "NOT FOUND", th->fg, 100);
        return;
    }
    pb_decode(&g_pb.rec, &g_pb.contact);
    fav = (g_pb.contact.flags & PB_FLAG_FAVOURITE) != 0u ? 1u : 0u;

    ui_draw_card_nb(4, 20, 120, 62, th->surface, false);
    ui_txt(10, 25, FONT_MICRO, "NAME", th->muted, 60);
    ui_txt(10, 37, FONT_BODY, g_pb.contact.name, th->fg, 108);
    ui_txt(10, 55, FONT_MICRO, "NUMBER", th->muted, 60);
    ui_txt(10, 67, FONT_BODY, g_pb.contact.number, th->accent2, 108);

    ui_txt(10, 92, FONT_MICRO, "FAVOURITE:", th->muted, 60);
    ui_txt(72, 92, FONT_MICRO, fav ? "YES" : "NO", fav ? th->accent2 : th->fg, 40);
    ui_txt_cx(64, 108, FONT_MICRO, "OK/*: FAV  LSK:DEL", th->muted, 116);
}

static void pb_draw_confirm(const ui_theme_t *th)
{
    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(10, 42, 108, 70, th->surface);
    ui_txt_cx(64, 50, FONT_BODY, "DELETE?", th->err, 96);
    if (store_find(STORE_TYPE_CONTACT, g_pb.sel_id, &g_pb.rec)) {
        pb_decode(&g_pb.rec, &g_pb.contact);
        ui_txt_cx(64, 70, FONT_MICRO, g_pb.contact.name, th->fg, 96);
    }
    ui_txt_cx(64, 90, FONT_MICRO, "OK: YES   RSK: NO", th->muted, 98);
}

static void pb_draw_entry(uint32_t now, const ui_theme_t *th, const char *title)
{
    static const char *const modes[4] = { "abc", "Abc", "ABC", "123" };
    const char *val;
    char pend;
    uint8_t len;
    uint8_t pos;

    ui_text_tick(&g_pb.t9, now);
    if (g_pb.t9.pending_key != UI_TEXT_PENDING_NONE) ui_request_redraw();

    ui_dim_bayer2x2(0, UI_VIEW_Y, UI_W, UI_VIEW_H, th->bg);
    ui_draw_card_elev(8, 36, 112, 80, th->surface);
    ui_txt(14, 42, FONT_BODY, title, th->accent, 72);
    ui_txt_right(114, 44, FONT_MICRO, modes[ui_text_mode(&g_pb.t9) & 3u],
                 th->accent2, 30);

    ui_draw_box_border(14, 60, 100, 18, th->border);
    val = ui_text_value(&g_pb.t9);
    pend = ui_text_pending_char(&g_pb.t9);
    ui_scopy(g_pb.disp, (uint8_t)sizeof(g_pb.disp), val);
    len = ui_slen(g_pb.disp);
    if (pend != '\0' && (uint32_t)len + 2u < sizeof(g_pb.disp)) {
        g_pb.disp[len++] = pend;
        g_pb.disp[len] = '\0';
    }
    pos = (len > 15u) ? (uint8_t)(len - 15u) : 0u;
    ui_txt(18, 65, FONT_MICRO, g_pb.disp + pos, th->fg, 92);

    ui_txt(14, 86, FONT_MICRO, "HA:MODE *:SYM", th->muted, 100);
    ui_txt(14, 98, FONT_MICRO, "OK:SAVE END:CANCEL", th->muted, 100);
}

static void pb_draw(uint32_t now, const ui_theme_t *th, sys_cfg_t *cfg)
{
    (void)cfg;
    pb_ensure_init();
    pb_refresh();
    switch (g_pb.view) {
    case PB_VIEW_DETAIL:  pb_draw_detail(th); break;
    case PB_VIEW_CONFIRM: pb_draw_confirm(th); break;
    case PB_VIEW_ADD_NAME:
        pb_draw_entry(now, th, "ADD NAME");
        break;
    case PB_VIEW_ADD_NUMBER:
        pb_draw_entry(now, th, "ADD NUMBER");
        break;
    case PB_VIEW_SEARCH:
        pb_draw_entry(now, th, "FIND");
        break;
    case PB_VIEW_LIST:
    default:
        pb_draw_list(th);
        break;
    }
}

/* ---- mutations ---- */

static void pb_save_new(void)
{
    uint16_t id;
    pb_encode(0u, g_pb.draft_name, g_pb.draft_number, 0u, &g_pb.rec);
    id = store_put(STORE_TYPE_CONTACT, &g_pb.rec);
    if (id != 0u) {
        int ok = (store_save() == 0);
        ui_toast(ok ? "SAVED" : "SD SAVE ERR", 1100u);
        ui_feedback(ok ? FB_CLICK : FB_BUMP);
    } else {
        ui_toast("STORE FULL", 1100u);
        ui_feedback(FB_BUMP);
    }
}

static void pb_toggle_favourite(void)
{
    if (!store_find(STORE_TYPE_CONTACT, g_pb.sel_id, &g_pb.rec)) return;
    pb_decode(&g_pb.rec, &g_pb.contact);
    g_pb.contact.flags = (uint8_t)(g_pb.contact.flags ^ PB_FLAG_FAVOURITE);
    pb_encode(g_pb.sel_id, g_pb.contact.name, g_pb.contact.number,
              g_pb.contact.flags, &g_pb.rec);
    if (store_put(STORE_TYPE_CONTACT, &g_pb.rec) != 0u) {
        int ok = (store_save() == 0);
        ui_toast(ok ? "UPDATED" : "SD SAVE ERR", 1100u);
        ui_feedback(ok ? FB_CLICK : FB_BUMP);
    } else {
        ui_feedback(FB_BUMP);
    }
}

/* ---- scene hooks ---- */

static void pb_enter(uint32_t arg, uint32_t now)
{
    (void)arg;
    (void)now;
    pb_ensure_init();
    g_pb.view = PB_VIEW_LIST;
    g_pb.search[0] = '\0';
    widget_list_init(&g_pb.list, 0u, PB_ROW_H, PB_VISIBLE);
    pb_refresh();
    ui_request_redraw();
}

static void pb_key_entry(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    if (!ui_text_key(&g_pb.t9, key, ev, now)) {
        ui_request_redraw();
        return;
    }
    if (g_pb.t9.submitted) {
        const char *v = ui_text_value(&g_pb.t9);
        if (g_pb.view == PB_VIEW_SEARCH) {
            ui_scopy(g_pb.search, (uint8_t)sizeof(g_pb.search), v);
            g_pb.view = PB_VIEW_LIST;
            ui_feedback(FB_CLICK);
        } else if (g_pb.view == PB_VIEW_ADD_NAME) {
            if (v[0] == '\0') {
                ui_feedback(FB_BUMP);
                ui_text_begin(&g_pb.t9, "", PB_NAME_MAX - 1u);
                ui_request_redraw();
                return;
            }
            ui_scopy(g_pb.draft_name, (uint8_t)sizeof(g_pb.draft_name), v);
            g_pb.view = PB_VIEW_ADD_NUMBER;
            ui_text_begin(&g_pb.t9, "", PB_NUMBER_MAX - 1u);
            g_pb.t9.mode = 3u; /* start in 123 mode; '*',SYM gives '+' */
            ui_feedback(FB_CLICK);
        } else if (g_pb.view == PB_VIEW_ADD_NUMBER) {
            ui_scopy(g_pb.draft_number, (uint8_t)sizeof(g_pb.draft_number), v);
            pb_save_new();
            g_pb.view = PB_VIEW_LIST;
        }
    } else { /* cancelled with END */
        if (g_pb.view == PB_VIEW_SEARCH) {
            g_pb.search[0] = '\0';
        }
        g_pb.view = PB_VIEW_LIST;
        ui_feedback(FB_BACK);
    }
    pb_refresh();
    ui_request_redraw();
}

static void pb_key(ui_key_t key, ui_key_ev_t ev, uint32_t now)
{
    pb_ensure_init();

    if (g_pb.view == PB_VIEW_ADD_NAME || g_pb.view == PB_VIEW_ADD_NUMBER ||
        g_pb.view == PB_VIEW_SEARCH) {
        pb_key_entry(key, ev, now);
        return;
    }
    if (ev == EV_RELEASE) {
        ui_request_redraw();
        return;
    }
    if (ev != EV_PRESS && ev != EV_REPEAT) return;

    if (g_pb.view == PB_VIEW_CONFIRM) {
        if (ev != EV_PRESS) return;
        if (key == KEY_OK || key == KEY_LSK || key == KEY_CALL) {
            if (g_pb.sel_id != 0u && store_delete(STORE_TYPE_CONTACT, g_pb.sel_id)) {
                int ok = (store_save() == 0);
                ui_toast(ok ? "DELETED" : "SD SAVE ERR", 1100u);
                ui_feedback(ok ? FB_CLICK : FB_BUMP);
            } else {
                ui_feedback(FB_BUMP);
            }
            g_pb.view = PB_VIEW_LIST;
            pb_refresh();
        } else if (key == KEY_RSK || key == KEY_END) {
            g_pb.view = PB_VIEW_DETAIL;
            ui_feedback(FB_BACK);
        }
        ui_request_redraw();
        return;
    }

    if (g_pb.view == PB_VIEW_DETAIL) {
        if (ev != EV_PRESS) return;
        if (key == KEY_RSK || key == KEY_END) {
            g_pb.view = PB_VIEW_LIST;
            ui_feedback(FB_BACK);
        } else if (key == KEY_LSK) {
            g_pb.view = PB_VIEW_CONFIRM;
            ui_feedback(FB_CLICK);
        } else if (key == KEY_OK || key == KEY_CALL || key == KEY_STAR) {
            pb_toggle_favourite();
        }
        ui_request_redraw();
        return;
    }

    /* PB_VIEW_LIST */
    if (key == KEY_UP) {
        if (g_pb.list.count > 0u) {
            widget_list_move(&g_pb.list, -1);
            ui_feedback(FB_NAV);
        }
    } else if (key == KEY_DOWN) {
        if (g_pb.list.count > 0u) {
            widget_list_move(&g_pb.list, 1);
            ui_feedback(FB_NAV);
        }
    } else if (ev == EV_PRESS && (key == KEY_OK || key == KEY_CALL)) {
        uint16_t id = pb_selected_id();
        if (id != 0u) {
            g_pb.sel_id = id;
            g_pb.view = PB_VIEW_DETAIL;
            ui_feedback(FB_CLICK);
        } else {
            ui_feedback(FB_BUMP);
        }
    } else if (ev == EV_PRESS && key == KEY_LSK) {
        g_pb.draft_name[0] = '\0';
        g_pb.draft_number[0] = '\0';
        g_pb.view = PB_VIEW_ADD_NAME;
        ui_text_begin(&g_pb.t9, "", PB_NAME_MAX - 1u);
        ui_feedback(FB_CLICK);
    } else if (ev == EV_PRESS && key == KEY_HASH) {
        g_pb.view = PB_VIEW_SEARCH;
        ui_text_begin(&g_pb.t9, g_pb.search, 15u);
        ui_feedback(FB_CLICK);
    } else if (ev == EV_PRESS && key == KEY_RSK) {
        if (g_pb.search[0] != '\0') {
            g_pb.search[0] = '\0';
            pb_refresh();
            ui_feedback(FB_BACK);
        } else {
            ui_scene_pop(now);
            return;
        }
    }
    ui_request_redraw();
}

static const char *pb_soft(uint8_t which)
{
    pb_ensure_init();
    if (g_pb.view == PB_VIEW_DETAIL) {
        if (which == 0u) return "DEL";
        if (which == 1u) return "FAV";
        if (which == 2u) return "BACK";
        return NULL;
    }
    if (g_pb.view == PB_VIEW_CONFIRM) {
        if (which == 1u) return "YES";
        if (which == 2u) return "NO";
        return NULL;
    }
    if (g_pb.view == PB_VIEW_ADD_NAME || g_pb.view == PB_VIEW_ADD_NUMBER ||
        g_pb.view == PB_VIEW_SEARCH) {
        if (which == 0u) return "OK";
        if (which == 1u) return "OK";
        if (which == 2u) return "DEL";
        return NULL;
    }
    if (which == 0u) return "ADD";
    if (which == 1u) return "OPEN";
    if (which == 2u) return (g_pb.search[0] != '\0') ? "CLEAR" : "BACK";
    return NULL;
}

static const scene_ops_t PB_SCENE = {
    SCENE_PHONEBOOK, "Phonebook", pb_enter, NULL, pb_draw, pb_key, pb_soft, NULL
};

const scene_ops_t *app_phonebook_scene(void)
{
    return &PB_SCENE;
}
