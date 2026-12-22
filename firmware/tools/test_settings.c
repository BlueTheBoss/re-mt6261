/* Host test for the keyed settings service (services/settings.c):
 * mapping, clamping, no-op detection, persistence hook and the
 * BUS_CH_CFG broadcast. ui_cfg()/sys_cfg_save() are stubbed here.
 * Build/run:  make -C firmware test-settings */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "services/bus.h"
#include "services/settings.h"
#include "services/ui_power.h"

static int failures = 0;

static void check(const char *what, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

/* ---------------- ui_power stubs ---------------- */
static sys_cfg_t g_cfg;
static uint32_t g_saves;
static bool g_save_rc = true;

sys_cfg_t *ui_cfg(void) { return &g_cfg; }
bool sys_cfg_save(const sys_cfg_t *cfg)
{
    (void)cfg;
    g_saves++;
    return g_save_rc;
}

/* ---------------- bus recorder ---------------- */
static struct {
    int msgs;
    uint32_t a, b;
} rec;

static void on_cfg(const bus_msg_t *m)
{
    rec.msgs++;
    rec.a = m->a;
    rec.b = m->b;
}

static const svc_desc_t CFG_SVC = { "cfg", 0u, NULL, NULL, on_cfg };

static void fresh(void)
{
    memset(&g_cfg, 0, sizeof(g_cfg));
    g_saves = 0u;
    g_save_rc = true;
    rec.msgs = 0;
    bus_reset();
    svc_register(&CFG_SVC, BUS_CH_CFG);
    svc_init_all();
}

static void test_set_get_broadcast(void)
{
    fresh();
    check("unknown key read is 0", settings_get(SET_COUNT) == 0u);
    check("set theme ok", settings_set(SET_THEME, 5u));
    check("theme stored", settings_get(SET_THEME) == 5u);
    check("theme persisted once", g_saves == 1u);
    check("save reported ok", settings_last_save_ok());
    bus_pump();
    check("cfg broadcast on change", rec.msgs == 1 && rec.a == SET_THEME && rec.b == 5u);

    check("same value accepted", settings_set(SET_THEME, 5u));
    bus_pump();
    check("unchanged value: no save", g_saves == 1u);
    check("unchanged value: no message", rec.msgs == 1);
}

static void test_clamp(void)
{
    fresh();
    settings_set(SET_BRIGHT, 99u);
    check("brightness clamps to 10", settings_get(SET_BRIGHT) == 10u);
    settings_set(SET_TIMEOUT, 42u);
    check("timeout clamps to 4", settings_get(SET_TIMEOUT) == 4u);
    settings_set(SET_THEME, 250u);
    check("theme clamps to last", settings_get(SET_THEME) == (uint32_t)(UI_THEME_COUNT - 1u));
    settings_set(SET_ANIM, 7u);
    check("anim clamps to 2", settings_get(SET_ANIM) == 2u);
}

static void test_flags(void)
{
    fresh();
    check("silent flag starts clear", settings_get(SET_SILENT) == 0u);
    settings_set(SET_SILENT, 1u);
    check("silent flag set", settings_get(SET_SILENT) == 1u);
    check("silent bit is the cfg flag", (g_cfg.flags & SYS_CFG_FLAG_SILENT) != 0u);
    settings_set(SET_SILENT, 0u);
    check("silent flag cleared", settings_get(SET_SILENT) == 0u);
    check("silent bit cleared", (g_cfg.flags & SYS_CFG_FLAG_SILENT) == 0u);
    settings_set(SET_DIM, 9u);
    check("dim flag clamps to 1", settings_get(SET_DIM) == 1u);
}

static void test_bad_key_and_save_failure(void)
{
    fresh();
    check("unknown key rejected", !settings_set(SET_COUNT, 1u));
    g_save_rc = false;
    settings_set(SET_VOLUME, 3u);
    check("save failure still applies RAM value", settings_get(SET_VOLUME) == 3u);
    check("save failure reported", !settings_last_save_ok());
    bus_pump();
    check("save failure still broadcasts", rec.msgs == 1 && rec.b == 3u);
}

static void test_phone_mode_date_fmt(void)
{
    fresh();
    check("phone mode default 0", settings_get(SET_PHONE_MODE) == 0u);
    check("date fmt default 0", settings_get(SET_DATE_FMT) == 0u);

    check("set phone mode ok", settings_set(SET_PHONE_MODE, 1u));
    check("phone mode stored", settings_get(SET_PHONE_MODE) == 1u);
    check("phone mode in cfg", g_cfg.phone_mode == PHONE_MODE_OFFLINE);
    check("phone mode persisted once", g_saves == 1u);
    bus_pump();
    check("phone mode broadcast",
          rec.msgs == 1 && rec.a == SET_PHONE_MODE && rec.b == 1u);

    settings_set(SET_PHONE_MODE, 99u);
    check("phone mode clamps to DND", settings_get(SET_PHONE_MODE) == 2u);
    check("phone mode DND in cfg", g_cfg.phone_mode == PHONE_MODE_DND);

    settings_set(SET_DATE_FMT, 9u);
    check("date fmt clamps to MDY", settings_get(SET_DATE_FMT) == 1u);
    check("date fmt MDY in cfg", g_cfg.date_fmt == DATE_FMT_MDY);
    settings_set(SET_DATE_FMT, 0u);
    check("date fmt back to DMY", settings_get(SET_DATE_FMT) == 0u);

    check("phonemode name lookup",
          settings_key_by_name("phonemode") == (int)SET_PHONE_MODE);
    check("datefmt name lookup",
          settings_key_by_name("datefmt") == (int)SET_DATE_FMT);
}

static void test_pin(void)
{
    static const char *const spot[] = {
        "0000", "0001", "1234", "5555", "9999"
    };
    uint32_t i;
    int all_nonzero = 1;

    check("pin hash deterministic",
          pin_hash_for("1234") == pin_hash_for("1234"));
    check("pin hash differs: 1234 vs 1235",
          pin_hash_for("1234") != pin_hash_for("1235"));
    check("pin hash differs: 0000 vs 9999",
          pin_hash_for("0000") != pin_hash_for("9999"));
    check("pin hash differs: 1234 vs 4321",
          pin_hash_for("1234") != pin_hash_for("4321"));
    for (i = 0u; i < (uint32_t)(sizeof(spot) / sizeof(spot[0])); i++) {
        if (pin_hash_for(spot[i]) == 0u) all_nonzero = 0;
    }
    check("pin hash never 0 (spot checks)", all_nonzero);
    check("pin hash NULL digits is 0 (unset)", pin_hash_for(NULL) == 0u);

    fresh();
    g_cfg.pin_enabled = 0u;
    g_cfg.pin_hash = 0u;
    check("disabled PIN matches anything (skip prompt)",
          pin_matches(&g_cfg, "1234"));
    check("disabled PIN matches NULL digits", pin_matches(&g_cfg, NULL));

    g_cfg.pin_enabled = 1u;
    g_cfg.pin_hash = pin_hash_for("1234");
    check("enabled PIN matches correct digits", pin_matches(&g_cfg, "1234"));
    check("enabled PIN rejects wrong digits", !pin_matches(&g_cfg, "1235"));
    check("enabled PIN rejects NULL digits", !pin_matches(&g_cfg, NULL));

    g_cfg.pin_hash = 0u; /* corrupt enabled-without-hash state */
    check("enabled PIN with hash 0 matches nothing",
          !pin_matches(&g_cfg, "1234"));

    check("NULL cfg matches (treated as disabled)",
          pin_matches(NULL, "1234"));
}

static void test_names(void)
{
    check("name lookup theme", settings_key_by_name("theme") == (int)SET_THEME);
    check("name lookup 24h", settings_key_by_name("24h") == (int)SET_24H);
    check("unknown name", settings_key_by_name("nope") == -1);
    int ok = 1;
    for (uint16_t i = 0u; i < SET_COUNT; i++) {
        if (settings_key_by_name(settings_key_name(i)) != (int)i) ok = 0;
    }
    check("every key name round-trips", ok);
}

int main(void)
{
    test_set_get_broadcast();
    test_clamp();
    test_flags();
    test_bad_key_and_save_failure();
    test_phone_mode_date_fmt();
    test_pin();
    test_names();
    if (failures != 0) {
        printf("SETTINGS TEST FAILED (%d failures)\n", failures);
        return 1;
    }
    printf("SETTINGS TEST OK (0 failures)\n");
    return 0;
}
