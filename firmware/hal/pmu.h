#ifndef HAL_PMU_H
#define HAL_PMU_H

#include <stdint.h>

typedef enum {
    PMU_CHG_OFF = 0,
    PMU_CHG_PRE = 1,
    PMU_CHG_CC  = 2,
    PMU_CHG_CV  = 3,
    PMU_CHG_DONE = 4,
    PMU_CHG_FAULT = 5
} pmu_chg_state_t;

typedef struct {
    pmu_chg_state_t state;
    uint8_t  vbus_present;
    uint8_t  charging;
    uint8_t  charge_done;
    uint8_t  fault_flags;    /* bit0=HV, bit1=LV, bit2=VBAT_OV, bit3=THR */
    uint8_t  cv_det;
    uint16_t vbat_mv;
    uint16_t isense_mv;
    uint16_t charge_ma;      /* estimated 5 * max(0, isense_mv - vbat_mv) */
    uint16_t target_ma;      /* 200 (pre-charge), 450 (CC/CV), 0 (off/done) */
    uint16_t chr_con0;
    uint16_t chr_con1;
    uint16_t chr_con2;
    uint16_t chr_con5;
    uint16_t chr_con9;
    uint16_t chr_con10;
    uint16_t chr_con12;
} pmu_chg_info_t;

/* Fault bit masks reported in pmu_chg_info_t.fault_flags */
#define PMU_FAULT_VBUS_HV  (1u << 0)
#define PMU_FAULT_VBUS_LV  (1u << 1)
#define PMU_FAULT_VBAT_OV  (1u << 2)
#define PMU_FAULT_THERMAL  (1u << 3)

/* Initialize PMU / charger hardware registers cleanly (matches MT6261 stock
 * 0x1000F800 + ABIST/STRUP setup; disables USBDL and arms OV/VCDT limits). */
void pmu_init(void);

/* Periodic charger poll (call every ~2 s with filtered VBAT & raw ISENSE mV):
 * enables/tapers/terminates HW charging and kicks HW charger WDT cleanly. */
void pmu_charger_poll(uint32_t vbat_mv, uint32_t isense_mv);

/* Disable active charging and charger WDT cleanly (used before shutdown). */
void pmu_charger_stop(void);

/* Copy current charger telemetry snapshot. */
void pmu_get_info(pmu_chg_info_t *out);

const char *pmu_state_name(pmu_chg_state_t st);

#endif /* HAL_PMU_H */
