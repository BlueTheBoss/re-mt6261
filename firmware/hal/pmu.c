#include "hal/pmu.h"
#include "hal/mt6261.h"

/* Hardware register bitfields (MT6261 PMU, verified in DZ09 pmu.h + dump.bin @ 0x1000F800) */
#define CHR_CON0_VCDT_HV_EN     (1u << 0)
#define CHR_CON0_CSDAC_EN       (1u << 3)
#define CHR_CON0_CHR_EN         (1u << 4)
#define CHR_CON0_CHRDET         (1u << 5)
#define CHR_CON0_VCDT_LV_DET    (1u << 6)
#define CHR_CON0_VCDT_HV_DET    (1u << 7)
#define CHR_CON0_LV_VTH(v)      (((uint16_t)(v) & 0x0Fu) << 8)
#define CHR_CON0_HV_VTH(v)      (((uint16_t)(v) & 0x0Fu) << 12)
#define CHR_LV_VTH_420V         0x00u
#define CHR_HV_VTH_700V         0x0Bu   /* matches stock 0x1000F84C */

#define CHR_CON1_CV_EN          (1u << 0)
#define CHR_CON1_CC_EN          (1u << 1)
#define CHR_CON1_CV_DET         (1u << 2)
#define CHR_CON1_CC_VTH(v)      (((uint16_t)(v) & 0x03u) << 4)
#define CHR_CON1_CV_VTH(v)      (((uint16_t)(v) & 0x1Fu) << 8)
#define CHR_CC_VTH_340V         0x02u   /* matches stock 0x1000F866 */
#define CHR_CV_VTH_4200V        0x10u

#define CHR_CON2_CS_VTH(v)      (((uint16_t)(v) & 0x0Fu) << 0)
#define CHR_CON2_CS_EN          (1u << 8)
#define CHR_CS_VTH_450MA        0x0Cu
#define CHR_CS_VTH_300MA        0x0Du
#define CHR_CS_VTH_200MA        0x0Eu

#define CHR_CON4_CSDLY_128US    (3u << 12)

#define CHR_CON5_OV_EN          (1u << 0)
#define CHR_CON5_OV_DEG         (1u << 1)
#define CHR_CON5_OV_DET         (1u << 3)
#define CHR_CON5_OV_VTH(v)      (((uint16_t)(v) & 0x07u) << 4)
#define CHR_OV_VTH_425V         0x01u   /* matches stock 0x1000F884 */
#define CHR_CON5_BATON_TDET_EN  (1u << 12) /* matches stock 0x1000F87C */

#define CHR_CON9_TD(v)          (((uint16_t)(v) & 0x0Fu) << 0)
#define CHR_CHRWDT_32S          0x03u   /* matches stock 0x1000F894 */
#define CHR_CON9_WDT_EN         (1u << 4)
#define CHR_CON9_WDT_WR         (1u << 5)
#define CHR_CON9_WDT_FLAG_WR    (1u << 9)
#define CHR_CON9_WDT_OUT        (1u << 15)

#define CHR_CON10_VBAT_EN       (1u << 4)
#define CHR_CON10_VSEN_EN       (1u << 5)
#define CHR_CON10_CHR_EN        (1u << 6)
#define CHR_CON10_USBDL_RST     (1u << 14)
#define CHR_CON10_USBDL_SET     (1u << 15)

#define CHR_CON11_BC11_BB_CTRL  (1u << 10)
#define CHR_CON11_BC11_RST      (1u << 11)

#define CHR_CON12_CSDAC_MODE    (1u << 2)
#define CHR_CON12_HWCV_EN       (1u << 6)
#define CHR_CON12_ULC_DET_EN    (1u << 7)
#define CHR_CON12_LOW_ICH_DB(v) (((uint16_t)(v) & 0x3Fu) << 8)

#define STRUP_CON0_THR_HWPDN_EN (1u << 3)
#define STRUP_CON0_USBDL_EN     (1u << 4)
#define STRUP_CON0_THR_PWROFF   (1u << 11)
#define STRUP_CON1_PGDET_DIS    (1u << 3)

#define BAT_PRE_EXIT_MV         3400u
#define BAT_CV_TOP_MV           4180u
#define BAT_RECHARGE_MV         4080u
#define BAT_SOFT_OV_MV          4260u
#define BAT_TAPER_DONE_MA       70u
#define TAPER_DEBOUNCE_TICKS    5u      /* 5 * 2s = 10 s low current in CV */
#define CV_FULL_FALLBACK_TICKS  30u     /* 30 * 2s = 60 s at >=4200 mV + CV_DET */

static pmu_chg_info_t g_pmu;
static uint8_t g_taper_cnt = 0u;
static uint8_t g_cv_full_cnt = 0u;
static uint8_t g_latched_done = 0u;

static void pmu_chr_wdt_set(int enable) {
    uint16_t v = (uint16_t)((PMU_CHR_CON9 & 0xFFF0u) | CHR_CON9_TD(CHR_CHRWDT_32S));
    PMU_CHR_CON9 = (uint16_t)(v | CHR_CON9_WDT_WR);
    if (enable) {
        PMU_CHR_CON9 |= CHR_CON9_WDT_EN;
    } else {
        PMU_CHR_CON9 &= (uint16_t)~CHR_CON9_WDT_EN;
    }
    uint32_t guard = 50000u;
    while ((PMU_CHR_CON9 & CHR_CON9_WDT_OUT) && guard--) {
    }
    PMU_CHR_CON9 |= CHR_CON9_WDT_FLAG_WR;
}

static void pmu_hw_disable_charger(void) {
    PMU_CHR_CON0 &= (uint16_t)~(CHR_CON0_CHR_EN | CHR_CON0_CSDAC_EN);
    PMU_CHR_CON1 &= (uint16_t)~(CHR_CON1_CC_EN | CHR_CON1_CV_EN);
    PMU_CHR_CON2 &= (uint16_t)~CHR_CON2_CS_EN;
    PMU_CHR_CON10 &= (uint16_t)~(CHR_CON10_CHR_EN | CHR_CON10_VSEN_EN);
    pmu_chr_wdt_set(0);
}

static void pmu_hw_enable_charger(uint8_t cs_vth, int allow_cc, uint16_t con1_now) {
    PMU_CHR_CON10 = (uint16_t)((PMU_CHR_CON10 & ~CHR_CON10_USBDL_SET) |
                               CHR_CON10_USBDL_RST | CHR_CON10_VBAT_EN |
                               CHR_CON10_VSEN_EN | CHR_CON10_CHR_EN);
    PMU_CHR_CON2 = (uint16_t)(CHR_CON2_CS_EN | CHR_CON2_CS_VTH(cs_vth));

    uint16_t c1 = (uint16_t)(CHR_CON1_CV_VTH(CHR_CV_VTH_4200V) |
                             CHR_CON1_CC_VTH(CHR_CC_VTH_340V) |
                             CHR_CON1_CV_EN);
    if (allow_cc && !(con1_now & CHR_CON1_CV_DET)) {
        c1 |= CHR_CON1_CC_EN;
    }
    PMU_CHR_CON1 = c1;

    PMU_CHR_CON0 = (uint16_t)(CHR_CON0_HV_VTH(CHR_HV_VTH_700V) |
                              CHR_CON0_LV_VTH(CHR_LV_VTH_420V) |
                              CHR_CON0_VCDT_HV_EN | CHR_CON0_CSDAC_EN |
                              CHR_CON0_CHR_EN);
    pmu_chr_wdt_set(1);
}

static void pmu_snapshot_regs(void) {
    g_pmu.chr_con0  = PMU_CHR_CON0;
    g_pmu.chr_con1  = PMU_CHR_CON1;
    g_pmu.chr_con2  = PMU_CHR_CON2;
    g_pmu.chr_con5  = PMU_CHR_CON5;
    g_pmu.chr_con9  = PMU_CHR_CON9;
    g_pmu.chr_con10 = PMU_CHR_CON10;
    g_pmu.chr_con12 = PMU_CHR_CON12;
}

void pmu_init(void) {
    /* Clear USBDL download lock while preserving THR thermal shutdown enable. */
    PMU_STRUP_CON0 = (uint16_t)((PMU_STRUP_CON0 & ~STRUP_CON0_USBDL_EN) |
                                STRUP_CON0_THR_HWPDN_EN);
    PMU_STRUP_CON1 |= STRUP_CON1_PGDET_DIS;
    PMU_CHR_CON10 = (uint16_t)((PMU_CHR_CON10 & ~(CHR_CON10_USBDL_SET |
                                                   CHR_CON10_CHR_EN |
                                                   CHR_CON10_VSEN_EN |
                                                   CHR_CON10_VBAT_EN)) |
                               CHR_CON10_USBDL_RST);

    /* Stock ABIST_CON1 + STRUP_CON2 setup (dump.bin @ 0x100281A4 / 0x10028240). */
    PMU_ABIST_CON1 = (uint16_t)((PMU_ABIST_CON1 & 0xFF00u) | 0x0037u);
    PMU_STRUP_CON2 = (uint16_t)((PMU_STRUP_CON2 & 0xFF00u) | 0x010Du);

    /* Charger power-on baseline (dump.bin @ 0x1000F800 + DZ09 pmu.c). */
    PMU_CHR_CON15 = 0x0059u;
    PMU_CHR_CON0  = (uint16_t)(CHR_CON0_HV_VTH(CHR_HV_VTH_700V) |
                               CHR_CON0_LV_VTH(CHR_LV_VTH_420V) |
                               CHR_CON0_VCDT_HV_EN);
    PMU_CHR_CON1  = (uint16_t)(CHR_CON1_CV_VTH(CHR_CV_VTH_4200V) |
                               CHR_CON1_CC_VTH(CHR_CC_VTH_340V));
    PMU_CHR_CON2  = (uint16_t)CHR_CON2_CS_VTH(CHR_CS_VTH_300MA);
    PMU_CHR_CON4  = CHR_CON4_CSDLY_128US;
    PMU_CHR_CON5  = (uint16_t)((PMU_CHR_CON5 & ~0x0070u) |
                               CHR_CON5_OV_VTH(CHR_OV_VTH_425V) |
                               CHR_CON5_OV_DEG | CHR_CON5_OV_EN |
                               CHR_CON5_BATON_TDET_EN);
    /* Hand D+/D- control back to baseband USB PHY cleanly (stock 0x1000F8B2). */
    PMU_CHR_CON11 = (uint16_t)(CHR_CON11_BC11_RST | CHR_CON11_BC11_BB_CTRL);
    PMU_CHR_CON12 = (uint16_t)(CHR_CON12_LOW_ICH_DB(4u) |
                               CHR_CON12_ULC_DET_EN |
                               CHR_CON12_HWCV_EN |
                               CHR_CON12_CSDAC_MODE);

    pmu_chr_wdt_set(0);

    g_taper_cnt = 0u;
    g_cv_full_cnt = 0u;
    g_latched_done = 0u;
    g_pmu.state = PMU_CHG_OFF;
    g_pmu.vbus_present = PMU_CHRDET() ? 1u : 0u;
    g_pmu.charging = 0u;
    g_pmu.charge_done = 0u;
    g_pmu.fault_flags = 0u;
    g_pmu.cv_det = 0u;
    g_pmu.vbat_mv = 0u;
    g_pmu.isense_mv = 0u;
    g_pmu.charge_ma = 0u;
    g_pmu.target_ma = 0u;
    pmu_snapshot_regs();
}

void pmu_charger_poll(uint32_t vbat_mv, uint32_t isense_mv) {
    uint16_t con0 = PMU_CHR_CON0;
    uint16_t con1 = PMU_CHR_CON1;
    uint16_t con5 = PMU_CHR_CON5;
    uint16_t strup0 = PMU_STRUP_CON0;

    g_pmu.vbat_mv = (vbat_mv > 0xFFFFu) ? 0xFFFFu : (uint16_t)vbat_mv;
    g_pmu.isense_mv = (isense_mv > 0xFFFFu) ? 0xFFFFu : (uint16_t)isense_mv;
    g_pmu.charge_ma = (isense_mv > vbat_mv && vbat_mv > 0u)
                      ? (uint16_t)(5u * (isense_mv - vbat_mv))
                      : 0u;
    g_pmu.cv_det = (con1 & CHR_CON1_CV_DET) ? 1u : 0u;

    uint8_t vbus = (con0 & CHR_CON0_CHRDET) ? 1u : 0u;
    g_pmu.vbus_present = vbus;

    if (!vbus) {
        pmu_hw_disable_charger();
        g_taper_cnt = 0u;
        g_cv_full_cnt = 0u;
        g_latched_done = 0u;
        g_pmu.state = PMU_CHG_OFF;
        g_pmu.charging = 0u;
        g_pmu.charge_done = 0u;
        g_pmu.fault_flags = 0u;
        g_pmu.target_ma = 0u;
        pmu_snapshot_regs();
        return;
    }

    uint8_t faults = 0u;
    if (con0 & CHR_CON0_VCDT_HV_DET)     faults |= PMU_FAULT_VBUS_HV;
    /* MT6261 RGS_VCDT_LV_DET (bit 6) = 1 when VBUS >= LV_VTH (valid); 0 = under-voltage. */
    if (!(con0 & CHR_CON0_VCDT_LV_DET))  faults |= PMU_FAULT_VBUS_LV;
    if ((con5 & CHR_CON5_OV_DET) || vbat_mv >= BAT_SOFT_OV_MV) {
        faults |= PMU_FAULT_VBAT_OV;
    }
    if (strup0 & STRUP_CON0_THR_PWROFF) faults |= PMU_FAULT_THERMAL;
    g_pmu.fault_flags = faults;

    /* If OV trips right at full pack (>= 4170 mV) without VBUS/thermal fault,
     * treat as safe full termination rather than sticking in FAULT. */
    if ((faults & PMU_FAULT_VBAT_OV) &&
        (faults == PMU_FAULT_VBAT_OV) &&
        vbat_mv >= 4170u) {
        pmu_hw_disable_charger();
        g_latched_done = 1u;
        g_pmu.state = PMU_CHG_DONE;
        g_pmu.charging = 0u;
        g_pmu.charge_done = 1u;
        g_pmu.fault_flags = 0u;
        g_pmu.target_ma = 0u;
        pmu_snapshot_regs();
        return;
    }

    if (faults != 0u) {
        pmu_hw_disable_charger();
        g_taper_cnt = 0u;
        g_cv_full_cnt = 0u;
        g_pmu.state = PMU_CHG_FAULT;
        g_pmu.charging = 0u;
        g_pmu.charge_done = 0u;
        g_pmu.target_ma = 0u;
        pmu_snapshot_regs();
        return;
    }

    /* No usable battery reading (< 500 mV): do not drive charge current. */
    if (vbat_mv == 0u) {
        pmu_hw_disable_charger();
        g_taper_cnt = 0u;
        g_cv_full_cnt = 0u;
        g_latched_done = 0u;
        g_pmu.state = PMU_CHG_OFF;
        g_pmu.charging = 0u;
        g_pmu.charge_done = 0u;
        g_pmu.target_ma = 0u;
        pmu_snapshot_regs();
        return;
    }

    if (g_latched_done) {
        if (vbat_mv < BAT_RECHARGE_MV) {
            g_latched_done = 0u;
            g_taper_cnt = 0u;
            g_cv_full_cnt = 0u;
        } else {
            pmu_hw_disable_charger();
            g_pmu.state = PMU_CHG_DONE;
            g_pmu.charging = 0u;
            g_pmu.charge_done = 1u;
            g_pmu.target_ma = 0u;
            pmu_snapshot_regs();
            return;
        }
    }

    uint8_t was_charging = (con0 & CHR_CON0_CHR_EN) ? 1u : 0u;
    int is_pre = (vbat_mv < BAT_PRE_EXIT_MV) ? 1 : 0;
    int is_cv = (!is_pre && ((con1 & CHR_CON1_CV_DET) || vbat_mv >= BAT_CV_TOP_MV)) ? 1 : 0;

    /* Check termination only while hardware charger has already been running. */
    if (was_charging && is_cv) {
        if (g_pmu.charge_ma > 0u && g_pmu.charge_ma <= BAT_TAPER_DONE_MA) {
            if (g_taper_cnt < 255u) g_taper_cnt++;
        } else {
            g_taper_cnt = 0u;
        }

        if ((con1 & CHR_CON1_CV_DET) && vbat_mv >= 4195u) {
            if (g_cv_full_cnt < 255u) g_cv_full_cnt++;
        } else {
            g_cv_full_cnt = 0u;
        }

        if (g_taper_cnt >= TAPER_DEBOUNCE_TICKS ||
            g_cv_full_cnt >= CV_FULL_FALLBACK_TICKS) {
            pmu_hw_disable_charger();
            g_latched_done = 1u;
            g_pmu.state = PMU_CHG_DONE;
            g_pmu.charging = 0u;
            g_pmu.charge_done = 1u;
            g_pmu.target_ma = 0u;
            pmu_snapshot_regs();
            return;
        }
    } else {
        g_taper_cnt = 0u;
        g_cv_full_cnt = 0u;
    }

    if (is_pre) {
        pmu_hw_enable_charger(CHR_CS_VTH_200MA, 1, con1);
        g_pmu.state = PMU_CHG_PRE;
        g_pmu.target_ma = 200u;
    } else if (is_cv) {
        pmu_hw_enable_charger(CHR_CS_VTH_300MA, 0, con1);
        g_pmu.state = PMU_CHG_CV;
        g_pmu.target_ma = 300u;
    } else {
        pmu_hw_enable_charger(CHR_CS_VTH_300MA, 1, con1);
        g_pmu.state = PMU_CHG_CC;
        g_pmu.target_ma = 300u;
    }

    g_pmu.charging = 1u;
    g_pmu.charge_done = 0u;
    pmu_snapshot_regs();
}

void pmu_charger_stop(void) {
    pmu_hw_disable_charger();
    g_pmu.charging = 0u;
    g_pmu.target_ma = 0u;
    pmu_snapshot_regs();
}

void pmu_get_info(pmu_chg_info_t *out) {
    if (out != 0) {
        *out = g_pmu;
    }
}

const char *pmu_state_name(pmu_chg_state_t st) {
    switch (st) {
    case PMU_CHG_OFF:   return "OFF";
    case PMU_CHG_PRE:   return "PRE";
    case PMU_CHG_CC:    return "CC";
    case PMU_CHG_CV:    return "CV";
    case PMU_CHG_DONE:  return "DONE";
    case PMU_CHG_FAULT: return "FAULT";
    default:            return "?";
    }
}
