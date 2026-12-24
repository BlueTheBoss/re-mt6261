/* Host simulator: drives the real firmware UI (ui_app_init/tick/on_kpd)
 * with scripted key/timing/battery sequences and screenshots the panel
 * stub framebuffer after each step. Output: simulator/out/<name>.ppm (+json),
 * converted to PNG + contact sheet by render.py.
 *
 * MMIO trick: the real hal/mt6261.h register macros dereference
 * absolute 0xA0xxxxxx addresses. We mmap that window anonymously so
 * GPT4/RTC/PMU/SFI accesses land in RAM; GPT4_DAT is advanced by
 * sim_advance() to make gpt4_now_ms() return simulated time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "sim_harness.h"
#include "hal/sd.h"
#include "hal/audio_pcm.h"
#include "services/audio_wav.h"
#include "services/bus.h"
#include "services/store.h"
#include "services/store_sd.h"
#include "hal/mt6261.h"
#include "services/scene.h"
#include "apps/apps.h"
#include "services/ui_app.h"
#include "services/ui_core.h"
#include "services/ui_power.h"

/* Globals owned by main.c in the real firmware, defined by stubs.c. */
extern uint32_t g_vbat_mv;
extern uint8_t g_charger;

/* Host-sim introspection from ui_shell.c (compiled with UI_HOST_SIM). */
extern uint16_t ui_sim_hex_page(void);
extern uint32_t ui_sim_reader_win_base(void);
extern uint16_t ui_sim_auth_count(void);
extern uint32_t ui_sim_auth_code0(void);
extern uint16_t ui_sim_alarm_count(void);
extern uint8_t ui_sim_stopwatch_running(void);
extern uint8_t ui_sim_alarm_ringing(void); /* matches ui_shell.c definition */
extern uint32_t sim_nor_erase_count(void);
extern uint32_t sim_nor_program_count(void);
extern int sim_store_find(const char *name);
extern void sim_sd_tear_next_write(void);
extern void sim_sd_fail_next_scan(void);
extern void sim_sd_fail_next_file_read(uint32_t cluster);
extern void sim_nor_tear_next_program(void);

uint32_t sim_now_ms = 0;

void sim_init_mmio(void)
{
    void *p = mmap((void *)(uintptr_t)0xA0000000u, 0x01000000u,
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
                   -1, 0);
    if (p == MAP_FAILED) {
        perror("mmap MMIO window 0xA0000000");
        exit(1);
    }
    memset(p, 0, 0x01000000u);
}

void sim_advance(uint32_t ms)
{
    while (ms) {
        uint32_t step = ms >= 10u ? 10u : ms;
        sim_now_ms += step;
        GPT4_DAT = sim_now_ms * GPT4_TICKS_MS;
        audio_pcm_sim_advance_ms(step);
        ui_app_tick();
        bus_pump();
        ms -= step;
    }
}

/* Advance `frames` animation frames of `step_ms` each. Semantics are
 * exactly sim_advance(step_ms) repeated (10 ms UI ticks inside). */
void sim_advance_frames(int frames, uint32_t step_ms)
{
    for (int i = 0; i < frames; i++)
        sim_advance(step_ms);
}

void sim_key_down(key_id_t key)
{
    struct kpd_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.key = key;
    ev.pressed = 1;
    ui_app_on_kpd(&ev);
}

void sim_key_up(key_id_t key)
{
    struct kpd_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.key = key;
    ev.pressed = 0;
    ui_app_on_kpd(&ev);
}

void sim_tap(key_id_t key)
{
    sim_key_down(key);
    sim_advance(40);
    sim_key_up(key);
    sim_advance(160);
}

void sim_hold(key_id_t key, uint32_t hold_ms)
{
    sim_key_down(key);
    sim_advance(hold_ms);
    sim_key_up(key);
    sim_advance(120);
}

void sim_set_battery(uint32_t mv, uint8_t charger)
{
    g_vbat_mv = mv;
    g_charger = charger;
}

void sim_set_rtc(uint32_t hh, uint32_t mm, uint32_t ss,
                 uint32_t dd, uint32_t mo, uint32_t yy)
{
    RTC_TC_HOU = (uint16_t)hh;
    RTC_TC_MIN = (uint16_t)mm;
    RTC_TC_SEC = (uint16_t)ss;
    RTC_TC_DOM = (uint16_t)dd;
    RTC_TC_MTH = (uint16_t)mo;
    RTC_TC_YEA = (uint16_t)(yy % 100u);
}

static void sim_write_shot(const char *name)
{
    char path[256];
    snprintf(path, sizeof(path), "out/%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6\n128 160\n255\n");
    for (int i = 0; i < 128 * 160; i++) {
        uint16_t c = sim_panel[i];
        unsigned r = (c >> 11) & 31u, g = (c >> 5) & 63u, b = c & 31u;
        uint8_t rgb[3];
        rgb[0] = (uint8_t)((r << 3) | (r >> 2));
        rgb[1] = (uint8_t)((g << 2) | (g >> 4));
        rgb[2] = (uint8_t)((b << 3) | (b >> 2));
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    snprintf(path, sizeof(path), "out/%s.json", name);
    f = fopen(path, "w");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "{\"bl_level\":%u,\"display_on\":%d,\"now_ms\":%u,"
               "\"vbat_mv\":%u,\"charger\":%u,\"headset\":%d}",
            sim_bl_level, sim_display_on, sim_now_ms,
            g_vbat_mv, g_charger, sim_headset);
    fclose(f);
    printf("shot %-24s t=%ums bl=%u disp=%d vbat=%u chg=%u | %s\n",
           name, sim_now_ms, sim_bl_level, sim_display_on, g_vbat_mv, g_charger,
           ui_app_debug_dump());
}

void sim_shot(const char *name)
{
    sim_write_shot(name);
}

/* Frame sequence for inspecting motion: <prefix>_00 now, then one frame
 * every step_ms (33 ms ≈ 30 fps is typical; the scenarios below use
 * 40 ms). No advance after the final frame. */
void sim_shot_seq(const char *prefix, int count, uint32_t step_ms)
{
    for (int i = 0; i < count; i++) {
        char name[64];
        if (i > 0)
            sim_advance_frames(1, step_ms);
        snprintf(name, sizeof(name), "%s_%02d", prefix, i);
        sim_write_shot(name);
    }
}


static void sim_go_home(void)
{
    for (int i = 0; i < 5; i++) sim_tap(KPD_KEY_END);
}

/* Open app by 3x5 grid index (home has no digit launch anymore). */
static void sim_open_app(int idx)
{
    int r, row = idx / 3, col = idx % 3;
    sim_go_home(); /* normalize to Home from any stack depth */
    sim_advance(120);
    sim_tap(KPD_KEY_LSK);
    sim_advance(120);
    for (r = 0; r < row; r++) sim_tap(KPD_KEY_DOWN);
    for (r = 0; r < col; r++) sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_OK);
    sim_advance(300);
}

int main(void)
{
    mkdir("out", 0777);
    sim_init_mmio();
    sim_set_battery(3940u, 0u);
    sim_set_rtc(19u, 7u, 0u, 8u, 12u, 26u);

    bus_init();
    scene_init();
    apps_register_all();

    /* Seed a prior boot's records, then reset only the mounted-card state. */
    if (sd_init() != 0) return 1;
    store_sd_bind();
    if (store_init() != 0) return 1;
    store_record_t note = { .data = { 'A' } };
    uint16_t note_id = store_put(STORE_TYPE_NOTE, &note);
    if (note_id == 0u || store_save() != 0) return 1;
    /* Strip the footer to reproduce the legacy single-file format. */
    sd_file_t previous;
    uint8_t legacy_blob[STORE_BLOB_SIZE];
    if (sd_find_entry(0u, "STORE.DAT", &previous) != 0 ||
        sd_read_clus_range(previous.first_clus, previous.size, 0u,
                           legacy_blob, sizeof(legacy_blob)) != (int)sizeof(legacy_blob) ||
        sd_create_file(0u, "STORE.DAT", legacy_blob, sizeof(legacy_blob), NULL) != 0) {
        puts("FAIL: legacy record-store fixture could not be created");
        return 1;
    }
    sd_boot_reset();
    ui_app_init();
    if (svc_init_all() != 0 || !store_find(STORE_TYPE_NOTE, note_id, &note) ||
        note.data[0] != 'A') {
        puts("FAIL: UI boot did not load the saved record");
        return 1;
    }
    note.data[0] = 'B';
    store_put(STORE_TYPE_NOTE, &note);
    sim_sd_tear_next_write();
    if (store_save() == 0 || store_init() != 1 ||
        !store_find(STORE_TYPE_NOTE, note_id, &note) || note.data[0] != 'A') {
        puts("FAIL: torn SD write did not preserve the previous record");
        return 1;
    }
    note.data[0] = 'C';
    store_put(STORE_TYPE_NOTE, &note);
    if (store_save() != 0 || store_init() != 1 ||
        !store_find(STORE_TYPE_NOTE, note_id, &note) || note.data[0] != 'C') {
        puts("FAIL: a later SD write did not recover");
        return 1;
    }
    puts("PASS: boot restores records and torn SD writes preserve the prior copy");

    static const uint8_t wav8[364] = {
        'R','I','F','F', 100,1,0,0, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0,1,0, 64,31,0,0, 64,31,0,0, 1,0,8,0,
        'd','a','t','a', 64,1,0,0
    };
    if (audio_wav_play_mem(wav8, sizeof(wav8), "SAMPLE.WAV") != 0) {
        puts("FAIL: 8-bit WAV could not start");
        return 1;
    }
    audio_wav_stop();
    /* LFN fixture: the stub root carries a name longer than 8.3, so the
     * 64-byte name field is proven to flow into the UI list. */
    if (g_sd.file_cnt < 6u || strlen(g_sd.files[5].name) <= 12u) {
        printf("FAIL: long-name fixture missing (cnt=%u)\n", (unsigned)g_sd.file_cnt);
        return 1;
    }
    /* Boot splash (~1100 ms in the premium pass; ui_app_init already drew
     * frame 1): capture t=0,200,...,1000 ms. The 00_ prefix sorts these
     * before 01_home_deck in render.py's lexical glob, and the trailing
     * 500 ms advance keeps shot 01 at exactly t=1500 as before. */
    sim_shot_seq("00_boot", 6, 200);
    sim_advance(500);
    sim_shot("01_home_deck");

    /* Deck focus: RIGHT moves FILES -> SIG (wrap via LEFT x2). */
    sim_tap(KPD_KEY_RIGHT);
    sim_shot("02_home_deck_right");
    sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_RIGHT); /* TIMER */
    sim_tap(KPD_KEY_LEFT);  /* SETUP */

    /* Themes (direct public API ui_theme_set). */
    ui_theme_set(8); sim_advance(500); sim_shot("03_theme_flipper");
    ui_theme_set(9); sim_advance(500); sim_shot("04_theme_paper");
    ui_theme_set(10); sim_advance(500); sim_shot("05_theme_phosphor");
    ui_theme_set(0); sim_advance(500);

    /* Torch toggle on Home (RSK): card highlight + toast. */
    sim_tap(KPD_KEY_RSK);
    sim_shot("06_torch_on");
    sim_tap(KPD_KEY_RSK);
    sim_advance(1300); /* toast expiry -> remount repaint */

    /* Launcher drawer (list only): LSK opens, DOWN moves. */
    sim_tap(KPD_KEY_LSK);
    sim_advance(300);
    sim_shot("07_launcher_list");
    sim_tap(KPD_KEY_DOWN);
    sim_advance(300);
    sim_shot("08_launcher_focus");
    sim_tap(KPD_KEY_END); /* go home */
    sim_advance(300);

    /* Open Files and select the explicit HEX action. */
    sim_open_app(0);
    sim_shot("09_files");
    sim_tap(KPD_KEY_LSK);
    sim_tap(KPD_KEY_UP);
    sim_tap(KPD_KEY_UP);
    sim_tap(KPD_KEY_OK);
    if (!strstr(ui_app_debug_dump(), ">HEX cur=")) {
        puts("FAIL: Files did not open the HEX inspector");
        return 1;
    }
    sim_shot("10_hex_inspector");
    sim_tap(KPD_KEY_RSK);
    sim_tap(KPD_KEY_RSK); /* -> Home */
    sim_advance(300);

    sim_open_app(9);          /* Settings */
    sim_shot("11_settings");
    sim_tap(KPD_KEY_OK); /* enter DISPLAY category */
    sim_advance(100);
    sim_tap(KPD_KEY_RIGHT); /* brightness +1 (crash repro) */
    sim_advance(300);
    sim_shot("11a_bright");
    sim_tap(KPD_KEY_DOWN);
    sim_tap(KPD_KEY_RIGHT); /* timeout cycle (crash repro) */
    sim_advance(300);
    sim_shot("11a2_timeout");
    for (int i = 0; i < 4; i++) sim_tap(KPD_KEY_DOWN); /* Bright -> Theme row */
    sim_tap(KPD_KEY_OK); /* open switcher */
    sim_advance(300);
    sim_tap(KPD_KEY_DOWN); /* live-preview next theme (Obsidian) */
    sim_advance(300);
    sim_shot("11b_theme_switcher");
    if (ui_theme_index() != 1) {
        printf("FAIL: theme preview idx=%d != 1\n", ui_theme_index());
        return 1;
    }
    sim_tap(KPD_KEY_RSK); /* cancel: restores saved theme */
    sim_advance(300);
    if (ui_theme_index() != 0) {
        printf("FAIL: theme cancel idx=%d != 0\n", ui_theme_index());
        return 1;
    }
    sim_tap(KPD_KEY_RSK); /* -> DISPLAY category */
    sim_advance(150);
    sim_tap(KPD_KEY_RSK); /* -> category list */
    sim_advance(150);
    sim_tap(KPD_KEY_RSK); /* -> launcher */
    sim_advance(300);
    sim_tap(KPD_KEY_END); /* -> Home */
    sim_advance(300);

    sim_open_app(10);         /* SysMon */
    sim_advance(3200);
    sim_shot("12_signal_scope");
    sim_tap(KPD_KEY_RSK); /* -> Home */
    sim_advance(300);

    sim_open_app(2);          /* Clock */
    sim_tap(KPD_KEY_RIGHT); /* Alarm -> World */
    sim_tap(KPD_KEY_RIGHT); /* World -> Stopwatch */
    sim_tap(KPD_KEY_OK); /* start */
    sim_advance(1600);
    if (!ui_sim_stopwatch_running()) {
        puts("FAIL: Stopwatch scenario did not start the stopwatch");
        return 1;
    }
    sim_shot("13_stopwatch");
    sim_go_home(); /* service keeps running */
    sim_advance(300);
    sim_shot("14_home_svc_strip");

    sim_open_app(14);         /* About */
    sim_shot("15_about");
    sim_tap(KPD_KEY_RSK); /* -> Home */
    sim_advance(300);

    /* Quick Control Sheet: open and dismiss without changing anything.
     * A close must not attempt a NOR erase/program for an unchanged cfg. */
    uint32_t quick_nor_before = sim_nor_erase_count();
    sim_hold(KPD_KEY_LSK, 750);
    sim_shot("16_quick_sheet");
    sim_tap(KPD_KEY_RSK);
    sim_advance(300);
    if (sim_nor_erase_count() != quick_nor_before) {
        printf("FAIL: untouched Quick Settings attempted NOR save (%u -> %u)\n",
               (unsigned)quick_nor_before,
               (unsigned)sim_nor_erase_count());
        return 1;
    }
    printf("PASS: untouched Quick Settings close performs no NOR erase\n");
    quick_nor_before = sim_nor_erase_count();
    uint32_t quick_nor_program_before = sim_nor_program_count();
    sim_hold(KPD_KEY_LSK, 750);
    sim_tap(KPD_KEY_RIGHT); /* Bright +1: exactly one deferred save */
    sim_tap(KPD_KEY_RSK);
    sim_advance(300);
    if (sim_nor_erase_count() != quick_nor_before ||
        sim_nor_program_count() != quick_nor_program_before + 1u) {
        printf("FAIL: changed Quick Settings NOR ops erase=%u->%u program=%u->%u\n",
               (unsigned)quick_nor_before, (unsigned)sim_nor_erase_count(),
               (unsigned)quick_nor_program_before,
               (unsigned)sim_nor_program_count());
        return 1;
    }
    printf("PASS: changed Quick Settings appends one NOR record without erase\n");
    sys_cfg_t cfg_reload;
    uint8_t quick_brightness = ui_cfg()->brightness;
    if (!sys_cfg_load(&cfg_reload) || cfg_reload.brightness != quick_brightness) {
        printf("FAIL: appended settings record did not survive reload\n");
        return 1;
    }
    printf("PASS: appended settings record reloads with valid CRC\n");

    /* Exercise sector rotation: each journal holds 102 records. The
     * first sector already has the Quick Settings record, so 204 more
     * saves fill both journals and require one safe erase of the old one. */
    quick_nor_before = sim_nor_erase_count();
    for (uint16_t i = 0u; i < 204u; i++) {
        if (!sys_cfg_save(ui_cfg())) {
            printf("FAIL: settings journal rotation save %u failed\n", (unsigned)i);
            return 1;
        }
    }
    if (sim_nor_erase_count() != quick_nor_before + 1u ||
        !sys_cfg_load(&cfg_reload) || cfg_reload.brightness != quick_brightness) {
        printf("FAIL: journal rotation/recovery failed (erase %u -> %u)\n",
               (unsigned)quick_nor_before, (unsigned)sim_nor_erase_count());
        return 1;
    }
    printf("PASS: full settings journals rotate and recover after one erase\n");

    sys_cfg_t torn_cfg = cfg_reload;
    torn_cfg.brightness = (uint8_t)(quick_brightness > 1u ? quick_brightness - 1u : 2u);
    sim_nor_tear_next_program();
    if (sys_cfg_save(&torn_cfg) || !sys_cfg_load(&cfg_reload) ||
        cfg_reload.brightness != quick_brightness) {
        puts("FAIL: torn NOR write replaced the latest valid settings");
        return 1;
    }
    puts("PASS: torn settings writes preserve the previous record");

    /* Power menu: END held >=5000 ms. */
    sim_key_down(KPD_KEY_END);
    sim_advance(5100);
    sim_shot("17_power_menu");
    sim_key_up(KPD_KEY_END);
    sim_advance(150);
    sim_tap(KPD_KEY_RSK);
    sim_advance(300);

    /* Lock overlay: lock via public API, unlock by holding '*'. */
    ui_power_set_locked(1);
    sim_advance(300);
    sim_shot("18_lock");
    sim_hold(KPD_KEY_STAR, 900);
    sim_advance(250);

    /* Headset insertion edge (toast/banner path). */
    sim_headset = 1;
    sim_advance(700);
    sim_shot("19_headset_inserted");
    sim_headset = 0;
    sim_advance(700);

    /* Low battery: the gauge EMA (7/8 per 2 s sample) needs ~15
     * samples to walk 3940 -> ~3560 mV (~4%), so dwell with periodic
     * activity taps (also keeps the 30 s screen timeout away).
     * 3500 mV stays above the 3400 mV forced-shutdown threshold. */
    sim_tap(KPD_KEY_END); /* normalize to Home */
    sim_set_battery(3500u, 0u);
    for (int i = 0; i < 6; i++) {
        sim_advance(5000);
        sim_tap(KPD_KEY_DOWN); /* opens drawer (activity) */
        sim_tap(KPD_KEY_END);  /* back Home */
    }
    sim_shot("20_low_battery");
    sim_set_battery(4050u, 1u);
    sim_advance(2400);
    sim_shot("21_charging");

    /* Dim-before-sleep: 10 s timeout -> dims at 5 s inactivity. */
    sim_tap(KPD_KEY_END);
    sim_set_battery(3940u, 0u);
    ui_cfg()->timeout_idx = 0;
    sim_tap(KPD_KEY_DOWN); /* activity (opens drawer) */
    sim_tap(KPD_KEY_END);  /* back Home, activity=now */
    sim_advance(5600);
    sim_shot("22_dimmed");
    sim_tap(KPD_KEY_OK);   /* first-click wake (swallowed) */
    sim_advance(400);
    sim_shot("23_wake_swallowed");
    ui_cfg()->timeout_idx = 2;

    /* The gauge is still latched at the low-battery shots' ~4% /
     * CRITICAL - PLUG IN (shot 23): ui_power.c never lets the
     * displayed percent rise on battery, only while charging, so a
     * dwell at 3940 mV alone would stay at 4% forever. Recover on the
     * charger instead (4180 mV, ~8-10 2 s EMA samples -> filt ~4000 mV
     * / ~80%, clear of the 4150 mV charge-done proxy), then restore
     * 3940 mV off-charger. Periodic taps keep the panel awake. */
    sim_set_battery(4180u, 1u);
    for (int i = 0; i < 4; i++) {
        sim_advance(5000);
        sim_tap(KPD_KEY_DOWN); /* activity (opens drawer) */
        sim_tap(KPD_KEY_END);  /* back Home */
    }
    sim_set_battery(3940u, 0u);
    sim_advance(2500);

    /* ---- Motion sequences (premium pass): capture DURING the motion ----
     * Glides/transitions start on the key press (ui_app_on_kpd drains it
     * immediately), so each sequence below is a press+release pair at one
     * 10 ms tick, then frames every 40 ms. sim_tap's 160 ms settle after
     * release would let a 120-140 ms glide/transition finish before _00. */
    sim_tap(KPD_KEY_END); /* normalize to Home */
    sim_advance(200);
    sim_key_down(KPD_KEY_LSK);
    sim_advance(10);
    sim_key_up(KPD_KEY_LSK);
    sim_shot_seq("29_drawer_in", 5, 40);
    sim_advance(300); /* settle in the drawer */

    /* Scene transition (140 ms): OK launches Settings (idx 9 = 3x DOWN) from the drawer. */
    sim_key_down(KPD_KEY_DOWN);
    sim_advance(10);
    sim_key_up(KPD_KEY_DOWN);
    sim_advance(200);
    sim_key_down(KPD_KEY_DOWN);
    sim_advance(10);
    sim_key_up(KPD_KEY_DOWN);
    sim_advance(200);
    sim_key_down(KPD_KEY_DOWN);
    sim_advance(10);
    sim_key_up(KPD_KEY_DOWN);
    sim_advance(200);
    sim_key_down(KPD_KEY_OK);
    sim_advance(10);
    sim_key_up(KPD_KEY_OK);
    sim_shot_seq("30_settings_in", 5, 40);
    sim_go_home(); /* -> Home */
    sim_advance(300);

    /* Pressed state: OK held with no release (pressed tile/softkey). */
    sim_key_down(KPD_KEY_OK);
    sim_advance(60);
    sim_shot("31_ok_pressed");
    sim_key_up(KPD_KEY_OK); /* release launches the focused app */
    sim_advance(300);
    sim_go_home(); /* -> Home */
    sim_advance(300);

    /* Launcher pill glide: open the drawer, settle, then DOWN. */
    sim_tap(KPD_KEY_LSK);
    sim_advance(300);
    sim_key_down(KPD_KEY_DOWN);
    sim_advance(10);
    sim_key_up(KPD_KEY_DOWN);
    sim_shot_seq("32_list_glide", 5, 40);
    sim_go_home(); /* -> Home */
    sim_advance(300);

    /* --- coverage expansion (audit blind spots) --- */
    /* Back home, normal battery, all themes re-shot on Home */
    sim_tap(KPD_KEY_END);
    sim_set_battery(3940u, 0u);
    sim_advance(2500);
    ui_theme_set(8); sim_advance(600); sim_shot("33_theme_flipper_home");
    ui_theme_set(9); sim_advance(600); sim_shot("34_theme_paper_home");
    ui_theme_set(10); sim_advance(600); sim_shot("35_theme_phosphor_home");
    ui_theme_set(0); sim_advance(600);

    /* Settings deep scroll + Bat Rdout ICON+% */
    sim_open_app(9);
    for (int i = 0; i < 10; i++) sim_tap(KPD_KEY_DOWN);
    sim_shot("36_settings_deep");
    for (int i = 0; i < 10; i++) sim_tap(KPD_KEY_UP);
    sim_tap(KPD_KEY_END);

    /* Text scene (Set Time): caret + pending state */
    sim_open_app(9);
    for (int i = 0; i < 5; i++) sim_tap(KPD_KEY_UP);
    for (int i = 0; i < 17; i++) sim_tap(KPD_KEY_DOWN); /* to Set Time row area */
    sim_shot("37_settings_time_row");
    sim_tap(KPD_KEY_END);

    /* Opening clock/date editors must push the numeric text scene, not
     * route into Files or the log saver. Both editors start prefilled. */
    sim_open_app(9);
    sim_tap(KPD_KEY_DOWN); /* Power */
    sim_tap(KPD_KEY_DOWN); /* Sound */
    sim_tap(KPD_KEY_DOWN); /* Clock */
    sim_tap(KPD_KEY_OK);   /* enter Clock category */
    sim_tap(KPD_KEY_OK);   /* Set Time */
    sim_advance(220);
    const char *text_dump = ui_app_debug_dump();
    const char *time_value = text_dump ? strstr(text_dump, "target=0 value=") : NULL;
    if (!time_value || time_value[strlen("target=0 value=")] == '\0' ||
        !strstr(text_dump, ">TEXT") || sim_store_find("LOG.TXT") >= 0) {
        printf("FAIL: Set Time opened wrong/empty scene: %s\n",
               text_dump ? text_dump : "(no dump)");
        return 1;
    }
    printf("PASS: Set Time opens prefilled numeric editor, no Files/log route\n");
    sim_tap(KPD_KEY_END);
    sim_tap(KPD_KEY_DOWN); /* Set Date */
    sim_tap(KPD_KEY_OK);
    sim_advance(220);
    text_dump = ui_app_debug_dump();
    const char *date_value = text_dump ? strstr(text_dump, "target=1 value=") : NULL;
    if (!date_value || date_value[strlen("target=1 value=")] == '\0' ||
        !strstr(text_dump, ">TEXT") || sim_store_find("LOG.TXT") >= 0) {
        printf("FAIL: Set Date opened wrong/empty scene: %s\n",
               text_dump ? text_dump : "(no dump)");
        return 1;
    }
    printf("PASS: Set Date opens prefilled numeric editor, no Files/log route\n");
    sim_tap(KPD_KEY_END);
    sim_tap(KPD_KEY_END);

    /* Confirm modal (Format SD): navigate near bottom then ACT */
    sim_open_app(9);
    for (int i = 0; i < 12; i++) sim_tap(KPD_KEY_DOWN);
    sim_shot("38_settings_mid");
    sim_tap(KPD_KEY_END);

    /* Info modal via SD Info row search: page down with HASH */
    sim_open_app(9);
    sim_tap(KPD_KEY_HASH);
    sim_tap(KPD_KEY_HASH);
    sim_shot("39_settings_paged");
    sim_tap(KPD_KEY_END);

    /* Lock progressive hold */
    ui_power_set_locked(1);
    sim_advance(200);
    sim_key_down(KPD_KEY_STAR);
    sim_advance(350);
    sim_shot("40_lock_hold_mid");
    sim_key_up(KPD_KEY_STAR);
    sim_advance(900); /* unlock completes (<700ms held total? re-lock below if needed) */
    if (!ui_power_is_locked()) { ui_power_set_locked(1); sim_advance(200); }
    sim_key_down(KPD_KEY_OK);
    sim_advance(60);
    sim_shot("41_lock_shake");
    sim_key_up(KPD_KEY_OK);
    sim_hold(KPD_KEY_STAR, 900);
    sim_advance(300);

    /* Low-battery 15% banner dwell */
    sim_tap(KPD_KEY_END);
    sim_set_battery(3680u, 0u);
    for (int i = 0; i < 4; i++) { sim_advance(5000); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_END); }
    sim_advance(400);
    sim_shot("42_lowbat15");
    sim_set_battery(3940u, 0u);
    sim_advance(2500);

    /* Charge done */
    sim_set_battery(4180u, 1u);
    sim_advance(4500);
    sim_shot("43_charge_done");
    sim_set_battery(3940u, 0u);
    sim_advance(2000);

    /* Files action sheet (LSK on Files) */
    sim_tap(KPD_KEY_END);
    sim_open_app(0);
    sim_tap(KPD_KEY_LSK);
    sim_advance(400);
    sim_shot("44_files_sheet");
    sim_tap(KPD_KEY_RSK);
    sim_tap(KPD_KEY_RSK);
    sim_advance(300);

    /* --- Batch A/B/C app coverage (drawer navigation) --- */
    sim_tap(KPD_KEY_END);
    sim_set_battery(3940u, 0u);
    sim_advance(1500);
    /* helper sequence is inlined per app: LSK, DOWN xN, OK */

    /* Calculator (drawer idx 7): 12 + 34 = */
    sim_open_app(7);
    sim_tap(KPD_KEY_1);
    sim_tap(KPD_KEY_2);
    sim_tap(KPD_KEY_UP); /* + */
    sim_tap(KPD_KEY_3);
    sim_tap(KPD_KEY_4);
    sim_shot("45_calc_expr");
    sim_tap(KPD_KEY_OK); /* = */
    sim_advance(300);
    sim_shot("46_calc_result");
    sim_go_home();

    /* Calendar (idx 3) */
    sim_open_app(3);
    sim_shot("47_calendar");
    sim_tap(KPD_KEY_HASH); /* next month */
    sim_advance(300);
    sim_shot("48_calendar_next");
    sim_go_home();

    /* Countdown via Clock (idx 2 -> RIGHT x3 to TMR): start, run, home strip */
    sim_open_app(2);
    sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_RIGHT);
    sim_shot("49_countdown_ready");
    sim_tap(KPD_KEY_OK); /* start */
    sim_advance(2500);
    sim_shot("50_countdown_run");
    sim_go_home(); /* home: strip shows countdown */
    sim_advance(600);
    sim_shot("51_home_countdown_strip");
    /* pause it: re-enter via Clock -> TMR, OK toggles */
    sim_open_app(2);
    sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_OK); /* pause */
    sim_advance(300);
    sim_go_home();

    /* Monitor (idx 12) */
    sim_open_app(12);
    sim_advance(500);
    sim_shot("52_monitor");
    sim_go_home();

    /* Input Lab (idx 13): a few real events first */
    sim_tap(KPD_KEY_UP);
    sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_LSK); /* opens launcher (recorded) */
    sim_go_home();
    sim_open_app(13);
    sim_advance(100);
    sim_shot("53_input_lab");
    sim_go_home();

    /* Torch Tools (idx 11): SOS run */
    sim_open_app(11);
    sim_shot("54_torch_tools");
    sim_tap(KPD_KEY_DOWN);
    sim_tap(KPD_KEY_DOWN);
    sim_tap(KPD_KEY_OK); /* run SOS */
    sim_advance(120);
    sim_shot("55_torch_sos_lit");
    sim_go_home();
    sim_advance(400);

    /* Reader (idx 5): list -> text -> back to list */
    sim_open_app(5);
    sim_advance(100);
    sim_shot("56_reader_list");
    sim_tap(KPD_KEY_OK);
    sim_advance(400);
    sim_shot("57_reader_text");
    sim_tap(KPD_KEY_RSK); /* back to list */
    sim_advance(300);
    sim_go_home();

    /* Snake via Games Hub (idx 8 -> OK) */
    sim_open_app(8);
    sim_tap(KPD_KEY_OK); /* select Snake */
    sim_advance(200);
    sim_shot("58_snake_ready");
    sim_tap(KPD_KEY_OK); /* start */
    sim_advance(900);
    sim_tap(KPD_KEY_UP);
    sim_advance(700);
    sim_tap(KPD_KEY_LEFT);
    sim_advance(700);
    sim_shot("59_snake_play");
    sim_go_home();
    sim_advance(300);

    /* Simon via Games Hub (idx 8 -> DOWN + OK) */
    sim_open_app(8);
    sim_tap(KPD_KEY_DOWN); /* select Simon */
    sim_tap(KPD_KEY_OK);
    sim_advance(200);
    sim_shot("60_simon_ready");
    sim_tap(KPD_KEY_OK); /* start show */
    sim_advance(600);
    sim_shot("61_simon_show");
    sim_advance(2500);
    sim_shot("62_simon_input");
    sim_go_home();
    sim_advance(300);

    /* --- Off-charge (dead battery) coverage --- */
    /* Dead pack on charger: EMA needs samples; dwell with activity */
    sim_tap(KPD_KEY_END);
    sim_set_battery(3450u, 1u);
    for (int i = 0; i < 14; i++) { sim_advance(4000); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_END); }
    sim_advance(1200);
    sim_shot("63_charge_dead");
    /* Peek timeout: wait past 10 s entry window, screen dark */
    sim_advance(11000);
    sim_shot("64_charge_dark");
    /* Single click relights for 5 s */
    sim_tap(KPD_KEY_OK);
    sim_advance(300);
    sim_shot("65_charge_peek");
    /* Recover: pack rises above 3550 -> session exits to Home */
    sim_set_battery(3900u, 1u);
    sim_advance(6000);
    sim_shot("66_charge_recovered");
    sim_set_battery(3940u, 0u);
    sim_advance(2000);

    /* Music (idx 1): browse \Audio\ WAVs, play SONG.WAV, verify DPRAM sink writes */
    sim_open_app(1);
    sim_shot("67_music_list");
    sim_tap(KPD_KEY_OK); /* play SONG.WAV */
    sim_advance(350);
    sim_shot("68_music_playing");
    uint32_t dpram_writes = audio_pcm_sim_write_count();
    sim_tap(KPD_KEY_LSK); /* STOP */
    sim_advance(100);
    sim_go_home();
    sim_advance(300);

    /* --- Files subdirectory browsing + HEX of a subdir file --- */
    /* AUDIO is root entry index 4. */
    sim_go_home();
    sim_open_app(0);
    for (int i = 0; i < 4; i++) sim_tap(KPD_KEY_DOWN);
    sim_tap(KPD_KEY_OK);       /* enter /SD/AUDIO */
    sim_advance(300);
    sim_shot("69_files_audio_dir");
    sim_tap(KPD_KEY_LSK);
    sim_tap(KPD_KEY_UP);
    sim_tap(KPD_KEY_UP);
    sim_tap(KPD_KEY_OK);       /* View HEX for SONG.WAV */
    sim_advance(300);
    if (!strstr(ui_app_debug_dump(), ">HEX cur=")) {
        puts("FAIL: Files did not open the WAV in the HEX inspector");
        return 1;
    }
    sim_shot("70_hex_audio_wav");
    sim_tap(KPD_KEY_RSK);      /* back to /SD/AUDIO */
    sim_tap(KPD_KEY_RSK);      /* back to /SD */
    sim_advance(200);
    sim_go_home();

    /* --- HEX u16 page: hold HASH past the old u8 cap (page 255). ---
     * The 12 s stuck-key guard suppresses one long hold, so use three
     * holds with an activity tap in between. */
    sim_open_app(0);       /* Files */
    sim_tap(KPD_KEY_LSK);  /* Options */
    sim_tap(KPD_KEY_UP);   /* -> VIEW TEXT */
    sim_tap(KPD_KEY_UP);   /* -> VIEW HEX */
    sim_tap(KPD_KEY_OK);   /* DEMO.TXT -> HEX */
    sim_advance(200);
    sim_hold(KPD_KEY_HASH, 10000);
    sim_tap(KPD_KEY_LEFT);    /* activity reset (ignored by key_hex) */
    sim_hold(KPD_KEY_HASH, 10000);
    sim_tap(KPD_KEY_LEFT);
    sim_hold(KPD_KEY_HASH, 10000);
    sim_shot("71_hex_page_gt_8k");
    if (ui_sim_hex_page() <= 255u) {
        printf("FAIL: hex page %u did not pass 255\n", (unsigned)ui_sim_hex_page());
        return 1;
    }
    sim_tap(KPD_KEY_RSK);
    sim_go_home();
    sim_advance(200);

    /* --- Reader sliding 4 KiB windows: DEMO.TXT is 20 KB, so paging
     * down must move the window base past 0. --- */
    sim_open_app(5); /* Reader */
    sim_tap(KPD_KEY_OK);     /* open first .TXT = DEMO.TXT */
    sim_advance(300);
    sim_tap(KPD_KEY_6);      /* +10% jump */
    sim_tap(KPD_KEY_6);      /* +10% jump */
    sim_tap(KPD_KEY_6);      /* +10% jump: slides the 4 KiB window */
    sim_shot("72_reader_win_slide");
    if (ui_sim_reader_win_base() == 0u) {
        printf("FAIL: reader window did not slide (base=0)\n");
        return 1;
    }
    sim_go_home();
    sim_advance(200);

    /* --- SD write path: Save Log twice (create, then modify), then
     * delete a file through the confirmed sheet action. --- */
    sim_open_app(0);          /* Files */
    sim_advance(200);
    sim_tap(KPD_KEY_LSK);        /* action sheet */
    sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN);
    sim_tap(KPD_KEY_OK);         /* Save Log -> confirm */
    sim_tap(KPD_KEY_RIGHT);      /* focus CONFIRM */
    sim_tap(KPD_KEY_OK);         /* creates LOG.TXT */
    sim_advance(300);
    if (sim_store_find("LOG.TXT") < 0) {
        printf("FAIL: LOG.TXT not created\n");
        return 1;
    }
    sim_tap(KPD_KEY_LSK);
    sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN);
    sim_tap(KPD_KEY_OK);         /* Save Log again -> confirm */
    sim_tap(KPD_KEY_RIGHT);
    sim_tap(KPD_KEY_OK);         /* updates it */
    sim_advance(300);
    if (sim_store_creates < 1u || sim_store_updates < 1u) {
        printf("FAIL: write path create=%u updates=%u\n",
               (unsigned)sim_store_creates, (unsigned)sim_store_updates);
        return 1;
    }
    sim_shot("73_save_log");
    sim_tap(KPD_KEY_LSK);
    sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN);
    sim_tap(KPD_KEY_OK);         /* Delete -> confirm modal */
    sim_tap(KPD_KEY_RIGHT);      /* focus CONFIRM (default is Cancel) */
    sim_tap(KPD_KEY_OK);
    sim_advance(300);
    if (sim_store_deletes < 1u || g_sd.file_cnt != 5u) {
        printf("FAIL: delete path deletes=%u file_cnt=%u\n",
               (unsigned)sim_store_deletes, (unsigned)g_sd.file_cnt);
        return 1;
    }
    sim_shot("74_files_deleted");
    sim_tap(KPD_KEY_END);
    sim_advance(200);

    /* --- Rename via the Files sheet + TEXT prompt (types "a.txt") --- */
    sim_open_app(0);          /* Files */
    sim_advance(200);
    sim_tap(KPD_KEY_LSK);
    sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN); /* Rename */
    sim_tap(KPD_KEY_OK);
    sim_advance(200);
    sim_tap(KPD_KEY_2);          /* a */
    sim_tap(KPD_KEY_1);          /* . */
    sim_tap(KPD_KEY_8);          /* t */
    sim_tap(KPD_KEY_9);          /* w */
    sim_tap(KPD_KEY_9);          /* x */
    sim_tap(KPD_KEY_8);          /* t */
    sim_tap(KPD_KEY_OK);         /* submit -> sd_rename() */
    sim_advance(300);
    if (sim_renames == 0u) {
        printf("FAIL: rename was not executed\n");
        return 1;
    }
    sim_shot("75_renamed");

    /* --- Format SD via Settings (confirmed) --- */
    sim_open_app(9);          /* Settings */
    sim_advance(200);
    for (int i = 0; i < 5; i++) sim_tap(KPD_KEY_DOWN); /* -> STORAGE category */
    sim_tap(KPD_KEY_OK);
    sim_advance(100);
    for (int i = 0; i < 2; i++) sim_tap(KPD_KEY_DOWN); /* -> Format SD */
    sim_shot("76_format_row");
    sim_tap(KPD_KEY_OK);         /* confirm modal */
    sim_tap(KPD_KEY_RIGHT);      /* focus CONFIRM (default Cancel) */
    sim_tap(KPD_KEY_OK);
    sim_advance(300);
    if (sim_formats == 0u) {
        printf("FAIL: format was not executed\n");
        return 1;
    }
    sim_shot("77_format_done");
    sim_tap(KPD_KEY_END);
    sim_advance(200);

    /* --- v8 apps: Alarm / Authenticator / Pomodoro --- */
    {
        static const char alarms_txt[] = "0700 MON-FRI Wake ON\n2130 DAILY Meds OFF\n";
        static const char auth_txt[] =
            "GITHUB ARMEVOX JBSWY3DPEHPK3PXP\n"
            "CLOUDFLARE ARMEVOX@HOME JBSWY3DPEHPK3PXP\n"
            "BADLINE\n";
        if (sd_create_file(0u, "ALARMS.TXT", (const uint8_t *)alarms_txt,
                           sizeof(alarms_txt) - 1u, NULL) != 0 ||
            sd_create_file(0u, "AUTH.TXT", (const uint8_t *)auth_txt,
                           sizeof(auth_txt) - 1u, NULL) != 0) {
            printf("FAIL: v8 fixture create\n");
            return 1;
        }
    }
    sim_open_app(2); /* Clock (Alarm) */
    sim_shot("78_alarm_list");
    if (ui_sim_alarm_count() != 2u) {
        printf("FAIL: alarm count %u != 2\n", ui_sim_alarm_count());
        return 1;
    }
    sim_tap(KPD_KEY_LSK); /* edit alarm 0 */
    sim_tap(KPD_KEY_UP); /* hour 7 -> 8 */
    sim_shot("78c_alarm_edit");
    sim_tap(KPD_KEY_END); /* discard edit */
    sim_tap(KPD_KEY_RSK); /* add a draft */
    sim_tap(KPD_KEY_END); /* discard the draft without reopening */
    if (ui_sim_alarm_count() != 2u) {
        printf("FAIL: alarm count after discarding drafts %u != 2\n", ui_sim_alarm_count());
        return 1;
    }
    sim_tap(KPD_KEY_OK); /* toggle first alarm off and save */
    sim_advance(300);
    sim_shot("78b_alarm_toggled");
    sim_set_rtc(7u, 0u, 0u, 8u, 12u, 26u);
    sim_advance(30);
    if (ui_sim_alarm_ringing()) {
        puts("FAIL: disabled alarm remained in the running schedule");
        return 1;
    }
    sim_set_rtc(19u, 7u, 0u, 8u, 12u, 26u);
    sim_tap(KPD_KEY_END);
    sim_open_app(6); /* Authenticator */
    sim_shot("79_auth_list");
    if (ui_sim_auth_count() != 2u) {
        printf("FAIL: auth count %u != 2\n", ui_sim_auth_count());
        return 1;
    }
    if (ui_sim_auth_code0() != 438272u) {
        printf("FAIL: auth code0 %u != 438272\n", ui_sim_auth_code0());
        return 1;
    }
    sim_tap(KPD_KEY_OK); /* detail */
    sim_advance(300);
    sim_shot("80_auth_detail");
    sim_tap(KPD_KEY_RSK); /* -> list */
    sim_advance(200);
    sim_tap(KPD_KEY_LSK); /* LOAD/import scene */
    sim_advance(300);
    sim_shot("79b_auth_import");
    sim_tap(KPD_KEY_OK); /* IMPORT */
    sim_advance(300);
    sim_shot("79c_auth_imported");
    if (ui_sim_auth_count() != 2u) {
        printf("FAIL: auth count after import %u != 2\n", ui_sim_auth_count());
        return 1;
    }
    if (ui_sim_auth_code0() != 438272u) {
        printf("FAIL: auth code0 after import %u != 438272\n", ui_sim_auth_code0());
        return 1;
    }
    sim_tap(KPD_KEY_END); /* -> home */
    sim_open_app(2); /* Clock (Pomodoro tab via RSK/LEFT) */
    sim_tap(KPD_KEY_LEFT); /* ALRM -> POMO */
    sim_tap(KPD_KEY_OK); /* start focus */
    for (int i = 0; i < 12; i++) { sim_advance(5000); sim_tap(KPD_KEY_DOWN); } /* stay awake */
    sim_shot("81_pomodoro");
    sim_tap(KPD_KEY_END);
    sim_advance(200);

    /* --- Alarm ring: 19:07 DAILY matches the frozen RTC (Tue 19:07) --- */
    {
        static const char ring_txt[] = "1907 DAILY RingTest ON\n";
        if (sd_create_file(0u, "ALARMS.TXT", (const uint8_t *)ring_txt,
                           sizeof(ring_txt) - 1u, NULL) != 0) {
            printf("FAIL: alarm ring fixture create\n");
            return 1;
        }
    }
    sim_open_app(2); /* Clock/Alarm (reloads the rewritten fixture on enter) */
    sim_advance(500);
    sim_shot("82_alarm_ring");
    if (ui_sim_alarm_ringing() != 1u) {
        printf("FAIL: alarm not ringing (%u != 1)\n", ui_sim_alarm_ringing());
        return 1;
    }
    sim_tap(KPD_KEY_END); /* dismiss ring */
    sim_advance(300);
    if (ui_sim_alarm_ringing() != 0u) {
        printf("FAIL: alarm still ringing after END (%u != 0)\n",
               ui_sim_alarm_ringing());
        return 1;
    }
    sim_shot("82b_alarm_after_ring");
    RTC_TC_SEC = 1u;
    sim_advance(30);
    if (ui_sim_alarm_ringing()) {
        puts("FAIL: dismissed alarm rang again in the same minute");
        return 1;
    }

    /* --- Settings restructure: Diagnostics subscene + Controls --- */
    sim_open_app(9); /* Settings */
    sim_tap(KPD_KEY_DOWN); /* POWER category */
    sim_tap(KPD_KEY_OK);
    for (int i = 0; i < 4; i++) sim_tap(KPD_KEY_DOWN); /* Diagnostics row */
    sim_tap(KPD_KEY_OK);
    sim_advance(300);
    if (!strstr(ui_app_debug_dump(), ">DIAG cur=")) {
        puts("FAIL: Settings did not open Diagnostics");
        return 1;
    }
    sim_shot("83_diag");
    sim_tap(KPD_KEY_END); /* -> home */
    sim_open_app(14); /* About */
    sim_tap(KPD_KEY_OK); /* -> Controls */
    sim_advance(300);
    sim_shot("84_controls");
    sim_tap(KPD_KEY_RSK); /* -> About */
    sim_tap(KPD_KEY_END); /* -> home */
    sim_advance(200);

    /* --- Settings polish: Date Format toggle and empty crash record --- */
    sim_open_app(9); /* Settings */
    sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN);
    sim_tap(KPD_KEY_OK); /* Clock group */
    sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN); sim_tap(KPD_KEY_DOWN);
    sim_shot("85_date_format_dmy");
    sim_tap(KPD_KEY_OK); /* exercise the reported Date Fmt click */
    sim_advance(300);
    sim_shot("86_date_format_mdy");
    sim_tap(KPD_KEY_END); /* back to category picker */
    sim_tap(KPD_KEY_END); /* return to launcher */
    sim_tap(KPD_KEY_END); /* home */
    sim_advance(200);
    sim_shot("86b_home_date_mdy");

    sim_open_app(9); /* Settings */
    for (int i = 0; i < 6; i++) sim_tap(KPD_KEY_DOWN); /* System group */
    sim_tap(KPD_KEY_OK);
    sim_tap(KPD_KEY_DOWN); /* About -> Last Crash */
    sim_shot("87_last_crash_row");
    sim_tap(KPD_KEY_OK);
    sim_advance(250);
    sim_shot("88_last_crash_empty");
    sim_tap(KPD_KEY_END);
    sim_tap(KPD_KEY_END);

    /* Create a folder and paste the selected file into it without leaving Files. */
    sim_go_home();
    sim_open_app(0);
    sim_tap(KPD_KEY_LSK);
    for (int i = 0; i < 5; i++) sim_tap(KPD_KEY_DOWN); /* Copy */
    sim_tap(KPD_KEY_OK);
    sim_tap(KPD_KEY_LSK);
    for (int i = 0; i < 3; i++) sim_tap(KPD_KEY_UP); /* New Folder */
    sim_tap(KPD_KEY_OK);
    sim_tap(KPD_KEY_2); /* A */
    sim_advance(1000);
    sim_tap(KPD_KEY_OK);
    sd_file_t folder, pasted;
    if (sd_find_entry(0u, "A", &folder) != 0 || !folder.is_dir) {
        puts("FAIL: Files did not create the new folder");
        return 1;
    }
    for (int i = 0; i < 16; i++) sim_tap(KPD_KEY_DOWN); /* Last root entry */
    sim_tap(KPD_KEY_OK); /* Open new folder */
    sim_tap(KPD_KEY_LSK); /* Options is available in an empty folder */
    for (int i = 0; i < 4; i++) sim_tap(KPD_KEY_UP); /* Paste */
    sim_tap(KPD_KEY_OK);
    sim_tap(KPD_KEY_OK); /* Keep the original name */
    sim_advance(1500);
    if (sd_find_entry(folder.first_clus, "DEMO.TXT", &pasted) != 0 || pasted.size != 20000u) {
        puts("FAIL: Files did not paste the copied file into the new folder");
        return 1;
    }
    puts("PASS: Files created a folder and copied a file into it");

    sim_go_home();
    sim_sd_fail_next_scan();
    sim_open_app(5); /* Reader */
    const scene_ops_t *reader = scene_find(SCENE_READER);
    if (!reader || strcmp(reader->soft(0), "RETRY") != 0) {
        puts("FAIL: Reader did not expose a retry after an SD scan error");
        return 1;
    }
    sim_tap(KPD_KEY_LSK);
    if (strcmp(reader->soft(0), "OPEN") != 0 || !g_sd.mounted) {
        puts("FAIL: Reader did not recover from the SD scan error");
        return 1;
    }
    puts("PASS: Reader recovered from an SD scan error without rebooting");
    sd_file_t demo;
    if (sd_find_entry(0u, "DEMO.TXT", &demo) != 0) return 1;
    sim_sd_fail_next_file_read(demo.first_clus);
    uint32_t writes_before = sim_store_creates + sim_store_updates;
    sim_tap(KPD_KEY_OK);
    if (reader->soft(0) != NULL) {
        puts("FAIL: Reader offered to bookmark an unreadable file");
        return 1;
    }
    sim_tap(KPD_KEY_RSK);
    if (strcmp(reader->soft(0), "RETRY") != 0 ||
        sim_store_creates + sim_store_updates != writes_before) {
        puts("FAIL: Reader did not preserve bookmarks after a file read error");
        return 1;
    }
    sim_tap(KPD_KEY_LSK);
    sim_tap(KPD_KEY_OK);
    if (!reader->soft(0) || strcmp(reader->soft(0), "BM") != 0) {
        puts("FAIL: Reader did not reopen the file after retry");
        return 1;
    }
    puts("PASS: Reader recovered from a file read error without changing bookmarks");

    printf("done: t=%ums beeps=%d dpram_writes=%u usb_capture=%u bytes "
           "range_reads=%u audio_dir_lists=%u store_c=%u store_u=%u store_d=%u "
           "renames=%u formats=%u lcd_px=%u\n",
           sim_now_ms, sim_beep_count, dpram_writes, sim_usb_capture_len,
           sim_range_calls, sim_dir200_lists,
           sim_store_creates, sim_store_updates, sim_store_deletes,
           sim_renames, sim_formats, sim_lcd_pixels);
    if (sim_range_calls == 0u) {
        printf("FAIL: no sd_read_clus_range() calls (HEX/Reader path not exercised)\n");
        return 1;
    }
    if (sim_dir200_lists == 0u) {
        printf("FAIL: /AUDIO directory was never listed (subdir browsing not exercised)\n");
        return 1;
    }
    return 0;
}
