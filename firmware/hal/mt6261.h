#ifndef MT6261_H
#define MT6261_H

#include <stdint.h>

#define REG8(addr)  (*(volatile uint8_t *)(addr))
#define REG16(addr) (*(volatile uint16_t *)(addr))
#define REG32(addr) (*(volatile uint32_t *)(addr))

/* Peripheral base addresses verified from Lava A3 MT6261 stock ROM */
#define CONFIG_BASE   0xA0010000u
#define IOCFG_BASE    0xA0010100u
#define CLK_CONDD     REG32(IOCFG_BASE + 0x000Cu)
#define GPIO_BASE     0xA0020000u
#define WDT_BASE      0xA0030000u
#define UART1_BASE    0xA0080000u
#define UART2_BASE    0xA0090000u
#define KPD_BASE      0xA00D0000u
#define GPT_BASE      0xA00C0000u
#define I2C_BASE      0xA0120000u /* HW I2C controller (MT6261); formerly mislabelled PWM_BASE — no PWM regs exist in stock (STOCK_RE §4.2) */
#define LCD_BASE      0xA0450000u
#define SFI_REMAP     0xA0510000u
/* Boot-engine memory remap: 0=bootcode, 2=flash bank0/RAM bank1,
 * 3=flash bank1/RAM bank0 (the layout this firmware runs in). */
#define EMI_REMAP     REG16(SFI_REMAP + 0x0000u)
#define CACHE_BASE    0xA0530000u
#define MPU_BASE      0xA0540000u
#define PLL_BASE      0xA0170000u
#define PMU_BASE      0xA0700000u
#define RTC_BASE      0xA0710000u
#define USB_BASE      0xA0900000u

/* System Clock Gating (write 1 to _CLR to enable peripheral clocks) */
#define CLKGATE_CTL0      REG32(CONFIG_BASE + 0x0300u)
#define CLKGATE_CTL1      REG32(CONFIG_BASE + 0x0304u)
#define CLKGATE_CTL2      REG32(CONFIG_BASE + 0x0308u)
#define CLKGATE_CTL0_SET  REG32(CONFIG_BASE + 0x0310u)
#define CLKGATE_CTL1_SET  REG32(CONFIG_BASE + 0x0314u)
#define CLKGATE_CTL2_SET  REG32(CONFIG_BASE + 0x0318u)
#define CLKGATE_CTL0_CLR  REG32(CONFIG_BASE + 0x0320u)
#define CLKGATE_CTL1_CLR  REG32(CONFIG_BASE + 0x0324u)
#define CLKGATE_CTL2_CLR  REG32(CONFIG_BASE + 0x0328u)

#define CLKGATE_CTL0_LCD      (1u << 0)
#define CLKGATE_CTL0_SLCD     (1u << 7)
#define CLKGATE_CTL1_DMA      (1u << 1)
#define CLKGATE_CTL1_USB      (1u << 2)
#define CLKGATE_CTL2_PWM      (1u << 0)   /* legacy DZ09 name: MT6261 has no PWM block; 0xA0120000 is I2C */
#define CLKGATE_CTL2_GPT      (1u << 2)
#define CLKGATE_CTL2_AUXADC   (1u << 3)
#define ANALOG_CG_CLR0        REG16(0xA0730010u)
#define ANALOG_CG_AUXADC_BCLK (1u << 2)
#define ANALOG_CG_PMU_F26M    (1u << 4)

/* Watchdog
 * The BootROM disables the WDT with a 32-bit read-modify-write of
 * (mode | 0x2200) & ~1 at 0x5730; always access it as a word. */
#define WDT_MODE      REG32(WDT_BASE + 0x0000u)
#define WDT_LENGTH    REG32(WDT_BASE + 0x0004u)
#define WDT_RESTART   REG32(WDT_BASE + 0x0008u)
#define WDT_SWRST     REG32(WDT_BASE + 0x001Cu)
#define WDT_SWRST_KEY 0x1209u

/* GPIO (MT6261, offsets verified against fernvale-gpio.h and dump.bin) */
#define GPIO_DIR(n)      REG32(GPIO_BASE + 0x0000u + 0x10u * ((n) >> 5))
#define GPIO_DIR_SET(n)  REG32(GPIO_BASE + 0x0004u + 0x10u * ((n) >> 5))
#define GPIO_DIR_CLR(n)  REG32(GPIO_BASE + 0x0008u + 0x10u * ((n) >> 5))
#define GPIO_PULLEN(n)   REG32(GPIO_BASE + 0x0100u + 0x10u * ((n) >> 5))
#define GPIO_DINV(n)     REG32(GPIO_BASE + 0x0200u + 0x10u * ((n) >> 5))
#define GPIO_DOUT(n)     REG32(GPIO_BASE + 0x0300u + 0x10u * ((n) >> 5))
#define GPIO_DOUT_SET(n) REG32(GPIO_BASE + 0x0304u + 0x10u * ((n) >> 5))
#define GPIO_DOUT_CLR(n) REG32(GPIO_BASE + 0x0308u + 0x10u * ((n) >> 5))
#define GPIO_DIN(n)      REG32(GPIO_BASE + 0x0400u + 0x10u * ((n) >> 5))
#define GPIO_PULLSEL(n)  REG32(GPIO_BASE + 0x0500u + 0x10u * ((n) >> 5))
#define GPIO_PUPDEN(n)   REG32(GPIO_BASE + 0x0A00u + 0x10u * ((n) >> 5))
#define GPIO_RESEN(n)    REG32(GPIO_BASE + 0x0B00u + 0x10u * ((n) >> 5))
#define GPIO_DRV1        REG32(GPIO_BASE + 0x0810u)
#define GPIO_MODE(n)     REG32(GPIO_BASE + 0x0C00u + 0x10u * ((n) >> 3))

/* LCD Serial Interface & ROI/Layer DMA (MT6261, verified against dump.bin @ 0x1001ca60) */
#define LCD_STA           REG16(LCD_BASE + 0x0000u)
#define LCD_INTEN         REG16(LCD_BASE + 0x0004u)
#define LCD_INTSTAT       REG16(LCD_BASE + 0x0008u)
#define LCD_START         REG16(LCD_BASE + 0x000Cu)
#define LCD_RSTB          REG16(LCD_BASE + 0x0010u)
#define LCD_SIF_CON       REG16(LCD_BASE + 0x0018u)
#define LCD_SIF_TIM       REG32(LCD_BASE + 0x001Cu)
#define LCD_SIF_CS        REG32(LCD_BASE + 0x0028u)
#define LCD_SIF_RDCTL     REG32(LCD_BASE + 0x002Cu)
#define LCD_TEARING       REG32(LCD_BASE + 0x0050u)
#define LCD_GMC_CTRL      REG32(LCD_BASE + 0x0054u)
#define LCD_ROI_CTRL      REG32(LCD_BASE + 0x0080u)
#define LCD_ROI_OFFSET    REG32(LCD_BASE + 0x0084u)
#define LCD_ROI_CMD_ADDR  REG32(LCD_BASE + 0x0088u)
#define LCD_ROI_DATA_ADDR REG32(LCD_BASE + 0x008Cu)
#define LCD_ROI_SIZE      REG32(LCD_BASE + 0x0090u)
#define LCD_LAYER0_CTRL   REG32(LCD_BASE + 0x00B0u)
#define LCD_LAYER0_OFFSET REG32(LCD_BASE + 0x00B8u)
#define LCD_LAYER0_SRC    REG32(LCD_BASE + 0x00BCu)
#define LCD_LAYER0_SIZE   REG32(LCD_BASE + 0x00C0u)
#define LCD_LAYER0_PITCH  REG16(LCD_BASE + 0x00CCu)
#define LCD_FREERUN_CTRL  REG32(LCD_BASE + 0x0240u)
#define LCD_SIF_CMD       REG8(LCD_BASE  + 0x0F80u)
#define LCD_SIF_DATA      REG8(LCD_BASE  + 0x0F90u)
#define LCD_SIF_DATA16    REG16(LCD_BASE + 0x0F90u)
#define LCD_SIF_DATA32    REG32(LCD_BASE + 0x0F90u)

/* Keypad Controller (MT6261) */
#define KPD_STATUS    REG16(KPD_BASE + 0x0000u)
#define KPD_MEM1      REG16(KPD_BASE + 0x0004u)
#define KPD_MEM2      REG16(KPD_BASE + 0x0008u)
#define KPD_MEM3      REG16(KPD_BASE + 0x000Cu)
#define KPD_MEM4      REG16(KPD_BASE + 0x0010u)
#define KPD_MEM5      REG16(KPD_BASE + 0x0014u)
#define KPD_DEBOUNCE  REG16(KPD_BASE + 0x0018u)
#define KPD_ENABLE    REG16(KPD_BASE + 0x0024u)

/* PMU / PMIC Keep-Alive, ISINK & KPLED (verified against fernly PMIC_CTRL + dump.bin)
 *
 * The stock A3 firmware indexes its PMU "resource" table at 0x10008204 with
 * three backlight channels: 0xC00, 0xC10 and 0xC20.  Each channel exposes a
 * 16-bit CON0 whose bit0 is the enable and bits[6:4] hold the brightness step
 * (stock field map at 0x10008048: ids 0x10/0x11 = EN, id 0x12 = STEP).  The
 * driver must drive all three; 0xC00 is ISINK0 = the LCD backlight, so the
 * older driver that started at 0xC10 left the main backlight dark (the
 * LCD then looked blank even though the keypad LED worked). */
#define PMIC_CTRL9         REG16(PMU_BASE + 0x0A24u)
#define PMIC_CTRL10        REG16(PMU_BASE + 0x0A28u)
#define PMIC_CTRL10_ADC_EN 0x0070u /* bits[6:4]=7 enables PMU AUXADC mux (dump.bin @ 0x10004040) */
#define GPIO_AUDIO_PA_PIN  2u      /* GPIO 2 (avoid colliding with torch on GPIO 1) */
#define GPIO_TORCH_PIN     1u      /* GPIO 1 (verified rear torch LED on hardware) */
#define PMU_ABIST_CON1     REG16(PMU_BASE + 0x0024u)
#define PMU_CHR_CON0       REG16(PMU_BASE + 0x0A00u)
#define PMU_CHR_CON1       REG16(PMU_BASE + 0x0A04u)
#define PMU_CHR_CON2       REG16(PMU_BASE + 0x0A08u)
#define PMU_CHR_CON4       REG16(PMU_BASE + 0x0A10u)
#define PMU_CHR_CON5       REG16(PMU_BASE + 0x0A14u)
#define PMU_CHR_CON9       REG16(PMU_BASE + 0x0A24u)
#define PMU_CHR_CON10      REG16(PMU_BASE + 0x0A28u)
#define PMU_CHR_CON11      REG16(PMU_BASE + 0x0A2Cu)
#define PMU_CHR_CON12      REG16(PMU_BASE + 0x0A30u)
#define PMU_CHR_CON15      REG16(PMU_BASE + 0x0A3Cu)
#define PMU_STRUP_CON0     REG16(PMU_BASE + 0x0A80u)
#define PMU_STRUP_CON1     REG16(PMU_BASE + 0x0A84u)
#define PMU_STRUP_CON2     REG16(PMU_BASE + 0x0A88u)
#define PMU_TEST_CON0      REG16(PMU_BASE + 0x0F00u)
#define PMU_CHRDET_BIT     (1u << 5) /* RGS_CHRDET in PMU_CHR_CON0 (dump.bin @ 0x10004c48) */
#define PMU_CHRDET()       ((PMU_CHR_CON0 & PMU_CHRDET_BIT) ? 1u : 0u)
#define PMU_AUXADC_CON     REG16(PMU_BASE + 0x0094u)
#define PMU_ISINK_CON0(n)  REG16(PMU_BASE + 0x0C00u + (((uint32_t)(n) & 3u) << 4))
#define PMU_ISINK_CON1(n)  REG16(PMU_BASE + 0x0C04u + (((uint32_t)(n) & 3u) << 4))
#define PMU_ISINK_CHANNELS 3u  /* 0xC00, 0xC10, 0xC20 */
#define PMU_KPLED_CON0     REG16(PMU_BASE + 0x0C80u)   /* stock PMU is RMW16; REG32 zeroed +0xC82 (F17) */

/* AUXADC (MT6261, verified in dump.bin @ 0x1002bd7c / 0x1002bdd8) */
#define AUXADC_BASE        0xA0790000u
#define AUXADC_CON0        REG16(AUXADC_BASE + 0x0000u)
#define AUXADC_CON1        REG16(AUXADC_BASE + 0x0004u)
#define AUXADC_CON3        REG16(AUXADC_BASE + 0x000Cu)
#define AUXADC_DAT(ch)     REG16(AUXADC_BASE + 0x0010u + (((uint32_t)(ch) & 0x0Fu) << 2))
#define AUXADC_CH_VBAT     0u
#define AUXADC_CH_ISENSE   1u
#define AUXADC_CH_VCHR     2u
#define EFUSE_AUXADC_CAL   REG32(0xA01C0200u)
uint16_t auxadc_read(uint8_t ch);
uint32_t auxadc_vbat_mv(uint16_t raw);

/* RTC (MT6261) */
#define RTC_BBPU        REG16(RTC_BASE + 0x0000u)
#define RTC_TC_SEC      REG16(RTC_BASE + 0x0014u)
#define RTC_TC_MIN      REG16(RTC_BASE + 0x0018u)
#define RTC_TC_HOU      REG16(RTC_BASE + 0x001Cu)
#define RTC_TC_DOM      REG16(RTC_BASE + 0x0020u)
#define RTC_TC_DOW      REG16(RTC_BASE + 0x0024u)
#define RTC_TC_MTH      REG16(RTC_BASE + 0x0028u)
#define RTC_TC_YEA      REG16(RTC_BASE + 0x002Cu)
#define RTC_AL_DOW      REG16(RTC_BASE + 0x0040u)
#define RTC_OSC32CON    REG16(RTC_BASE + 0x004Cu)
#define RTC_POWERKEY1   REG16(RTC_BASE + 0x0050u)
#define RTC_POWERKEY2   REG16(RTC_BASE + 0x0054u)
#define RTC_PDN1        REG16(RTC_BASE + 0x0058u)
#define RTC_SPAR0       REG16(RTC_BASE + 0x0060u)
#define RTC_WRTGR       REG16(RTC_BASE + 0x0074u)
#define RTC_CON         REG16(RTC_BASE + 0x0078u)

/* USB 2.0 OTG / CDC Controller (MT6261, matching fernvale-usb.h) */
#define USB_CTRL_FADDR          REG8(USB_BASE + 0x00u)
#define USB_CTRL_POWER          REG8(USB_BASE + 0x01u)
#define USB_CTRL_INTRIN         REG8(USB_BASE + 0x02u)
#define USB_CTRL_INTROUT        REG8(USB_BASE + 0x04u)
#define USB_CTRL_INTRUSB        REG8(USB_BASE + 0x06u)
#define USB_CTRL_INTRINE        REG8(USB_BASE + 0x07u)
#define USB_CTRL_INTROUTE       REG8(USB_BASE + 0x09u)
#define USB_CTRL_INTRUSBE       REG8(USB_BASE + 0x0Bu)
#define USB_CTRL_INDEX          REG8(USB_BASE + 0x0Eu)
#define USB_CTRL_RSTCTRL        REG8(USB_BASE + 0x0Fu)
#define USB_CTRL_EP_INMAXP      REG8(USB_BASE + 0x10u)
#define USB_PHY_CON0            REG32(0xA09108C0u)
#define USB_PHY_CON4            REG32(0xA09108C4u)
#define USB_CTRL_EP_INCSR1      REG8(USB_BASE + 0x11u)
#define USB_CTRL_EP_INCSR2      REG8(USB_BASE + 0x12u)
#define USB_CTRL_EP_OUTMAXP     REG8(USB_BASE + 0x13u)
#define USB_CTRL_EP_OUTCSR1     REG8(USB_BASE + 0x14u)
#define USB_CTRL_EP_OUTCSR2     REG8(USB_BASE + 0x15u)
#define USB_CTRL_EP_COUNT1      REG8(USB_BASE + 0x16u)
#define USB_CTRL_EP_COUNT2      REG8(USB_BASE + 0x17u)
#define USB_CTRL_EP0_FIFO_DB0   (USB_BASE + 0x20u)
#define USB_CTRL_EP1_FIFO_DB0   (USB_BASE + 0x24u)
#define USB_CTRL_CON            REG32(USB_BASE + 0x240u)

#define USB_EP_INCSR1_INPKTRDY     (1u << 0)
#define USB_EP_INCSR1_FLUSHFIFO    (1u << 3)
#define USB_EP_INCSR1_SENDSTALL    (1u << 4)
#define USB_EP_INCSR1_SENTSTALL    (1u << 5)
#define USB_EP_INCSR1_CLRDATATOG   (1u << 6)
#define USB_EP_INCSR1_ABORTPKTEN   (1u << 7)
#define USB_EP_INCSR2_MODE         (1u << 5)
#define USB_EP_OUTCSR1_RXPKTRDY    (1u << 0)
#define USB_EP_OUTCSR1_FLUSHFIFO   (1u << 4)
#define USB_EP_OUTCSR1_SENDSTALL   (1u << 5)
#define USB_EP_OUTCSR1_SENTSTALL   (1u << 6)
#define USB_EP_OUTCSR1_CLRDATATOG  (1u << 7)
#define USB_EP0_CSR_OUTPKTRDY      (1u << 0)
#define USB_EP0_CSR_INPKTRDY       (1u << 1)
#define USB_EP0_CSR_SENTSTALL      (1u << 2)
#define USB_EP0_CSR_DATAEND        (1u << 3)
#define USB_EP0_CSR_SETUPEND       (1u << 4)
#define USB_EP0_CSR_SENDSTALL      (1u << 5)
#define USB_EP0_CSR_SOUTPKTRDY     (1u << 6)
#define USB_EP0_CSR_SSETUPEND      (1u << 7)
#define USB_INTRUSB_SUSPEND        (1u << 0)
#define USB_INTRUSB_RESUME         (1u << 1)
#define USB_INTRUSB_RESET          (1u << 2)
#define USB_INTRINE_EP0            (1u << 0)
#define USB_INTRINE_EP1_IN         (1u << 1)
#define USB_INTROUTE_EP1_OUT       (1u << 1)
#define USB_CTRL_CON_DPPULLUP      (1u << 0)
#define USB_CTRL_CON_NULLPKT_FIX   (1u << 5)

/* UART1 */
#define UART1_RBR     REG32(UART1_BASE + 0x0000u)
#define UART1_THR     REG32(UART1_BASE + 0x0000u)
#define UART1_LSR     REG32(UART1_BASE + 0x0014u)

/* AHB Cache & MPU controller (BL1 enables it; keep Flash cached & SRAM uncached) */
#define CACHE_CON     REG16(CACHE_BASE + 0x0000u)
#define CACHE_OP      REG32(CACHE_BASE + 0x0004u)
#define CACHE_EN      REG32(CACHE_BASE + 0x002Cu)
#define MPU_RSTART(n) REG32(MPU_BASE + 0x0000u + (((uint32_t)(n) & 15u) << 2))
#define MPU_REND(n)   REG32(MPU_BASE + 0x0040u + (((uint32_t)(n) & 15u) << 2))

/* Clock mux / dividers & PLL control (verified in brom.bin & dump.bin 0x10001cf0) */
#define CLK_CONDA     REG32(IOCFG_BASE + 0x0000u)
#define CLK_CONDC     REG32(IOCFG_BASE + 0x0008u)
#define CLK_CONDH     REG32(IOCFG_BASE + 0x001Cu)
#define PLL_CON_48    REG16(PLL_BASE + 0x0048u)
#define PLL_CON_4C    REG16(PLL_BASE + 0x004Cu)
#define PLL_CON_50    REG16(PLL_BASE + 0x0050u)
#define MPLL_CON0     REG16(PLL_BASE + 0x0100u)
#define MPLL_CON1     REG16(PLL_BASE + 0x0104u)
#define UPLL_CON0     REG16(PLL_BASE + 0x0140u)
#define PLL_CON_640   REG16(PLL_BASE + 0x0640u)
#define PLL_CON_700   REG16(PLL_BASE + 0x0700u)

/*
 * Busy-wait calibration.
 *
 * The MT6261 ARM7EJ-S runs the MAUI/BROM image at ~260 MHz.  The compiled
 * inner loop below costs about 9 cycles per iteration, so 1 ms is roughly
 * 260e6 / 9 ~= 28900 iterations.  This matches xobs/fernly, whose _msleep()
 * spins 73000 NOPs per millisecond (also ~260 MHz).
 *
 * Override with -DDELAY_LOOPS_PER_MS=... after measuring the real core clock.
 * Deliberately err on the slow side: a too-long delay is harmless for panel
 * reset/init, a too-short one breaks ST7735S/GC9106 power-up timing.
 */
#ifndef DELAY_LOOPS_PER_MS
#define DELAY_LOOPS_PER_MS 29000u
#endif

/* GPT timers (MT6261, verified against DZ09 gpt.h and dump.bin)
 *
 * GPT4 is the free-running 26 MHz counter used by gpt4_now()/delay_ms().
 * GPT1/GPT2 are match timers that can generate IRQ_GPT_CODE interrupts.
 * GPT1_CON/DAT/PS @ +0x00/+0x04/+0x14; GPT_STA @ +0x010 (read-clear). */
#define GPT1_CON      REG32(GPT_BASE + 0x0000u)
#define GPT1_DAT      REG32(GPT_BASE + 0x0004u)
#define GPT1_PS       REG32(GPT_BASE + 0x0014u)
#define GPT_STA       REG32(GPT_BASE + 0x0010u)
#define GPT1_TO       (1u << 0)   /* GPT1 timeout, read-clear */
#define GPT_OneShot   (0 << 14)
#define GPT_ARepeat   (1 << 14)
#define GPT_Enable    (1 << 15)

/* GPT4 free-running 26 MHz hardware timer (verified in brom.bin @ 0x7470) */
#define GPT4_CON      REG32(GPT_BASE + 0x0028u)
#define GPT4_DAT      REG32(GPT_BASE + 0x002Cu)
#define GPT4_TICKS_MS 26041u

/* Combined IRQ Controller (CIRQ) @ 0xA0060000 + ADIE CIRQ @ 0xA0760000
 * Verified against DZ09 nvic.h and MT6261 memory map.
 * IRQ sources 0x00..0x1F mapped to mask0, 0x20..0x3F to mask1.
 * Key IRQ codes for this firmware:
 *   0x0B = OSTIMER_ARM (system timer), 0x13 = DMA, 0x17 = GPT,
 *   0x19 = USB, 0x1C = LCD, 0x1E = WDT.
 * EINT sources 0x00..0x18, ADIE EINT sources 0x19..0x2B. */
#define CIRQ_BASE       0xA0060000u
#define ADIE_CIRQ_BASE  0xA0760000u

#define IRQ_MASK0       REG32(CIRQ_BASE + 0x0000u)
#define IRQ_MASK1       REG32(CIRQ_BASE + 0x0004u)
#define IRQ_MASK_SET0   REG32(CIRQ_BASE + 0x0020u)
#define IRQ_MASK_SET1   REG32(CIRQ_BASE + 0x0024u)
#define IRQ_MASK_CLR0   REG32(CIRQ_BASE + 0x0040u)
#define IRQ_MASK_CLR1   REG32(CIRQ_BASE + 0x0044u)

#define IRQ_SENS0       REG32(CIRQ_BASE + 0x0060u)
#define IRQ_SENS1       REG32(CIRQ_BASE + 0x0064u)
#define IRQ_SENS_SET0   REG32(CIRQ_BASE + 0x0080u)
#define IRQ_SENS_SET1   REG32(CIRQ_BASE + 0x0084u)
#define IRQ_SENS_CLR0   REG32(CIRQ_BASE + 0x00A0u)
#define IRQ_SENS_CLR1   REG32(CIRQ_BASE + 0x00A4u)

#define IRQ_SOFT0       REG32(CIRQ_BASE + 0x00C0u)
#define IRQ_SOFT1       REG32(CIRQ_BASE + 0x00C4u)
#define IRQ_SOFT_SET0   REG32(CIRQ_BASE + 0x00E0u)
#define IRQ_SOFT_SET1   REG32(CIRQ_BASE + 0x00E4u)
#define IRQ_SOFT_CLR0   REG32(CIRQ_BASE + 0x0100u)
#define IRQ_SOFT_CLR1   REG32(CIRQ_BASE + 0x0104u)

#define IRQ_ASTA0       REG32(CIRQ_BASE + 0x0120u)
#define IRQ_ASTA1       REG32(CIRQ_BASE + 0x0124u)

#define FIQ_ASTA0       REG32(CIRQ_BASE + 0x0140u)
#define FIQ_ASTA1       REG32(CIRQ_BASE + 0x0144u)

#define IRQ_EOIOH0      REG32(CIRQ_BASE + 0x0160u)
#define IRQ_EOIOH1      REG32(CIRQ_BASE + 0x0164u)

#define IRQ_FSEL0       REG32(CIRQ_BASE + 0x0180u)
#define IRQ_FSEL1       REG32(CIRQ_BASE + 0x0184u)

#define IRQ_STA2        REG32(CIRQ_BASE + 0x01A0u)
#define NOIRQ           (1u << 8)
#define IRQMASK         0x3Fu
#define FIQ_STA2        REG32(CIRQ_BASE + 0x01A4u)
#define NOFIQ           (1u << 8)
#define IRQ_EOI2        REG32(CIRQ_BASE + 0x01A8u)

#define IRQ_STV         REG32(CIRQ_BASE + 0x01BCu)

#define IRQ_SEL0        REG32(CIRQ_BASE + 0x0200u)
#define IRQ_SEL1        REG32(CIRQ_BASE + 0x0204u)
#define IRQ_SEL2        REG32(CIRQ_BASE + 0x0208u)
#define IRQ_SEL3        REG32(CIRQ_BASE + 0x020Cu)
#define IRQ_SEL4        REG32(CIRQ_BASE + 0x0210u)

/* IRQ source codes used by this firmware */
#define IRQ_TDMA_CODE           0x00
#define IRQ_CTIRQ1_CODE         0x01
#define IRQ_CTIRQ2_CODE         0x02
#define IRQ_GPI_CODE            0x03
#define IRQ_GPII_CODE           0x04
#define IRQ_HIF_CODE            0x05
#define IRQ_SW_LISR1_CODE       0x06
#define IRQ_SW_LISR2_CODE       0x07
#define IRQ_MD_SLEEP_CODE       0x08
#define IRQ_DIE2DIE_CODE        0x0A
#define IRQ_OSTIMER_ARM_CODE    0x0B
#define IRQ_TOPSM_CODE          0x0C
#define IRQ_SIM_CODE            0x12
#define IRQ_DMA_CODE            0x13
#define IRQ_UART1_CODE          0x14
#define IRQ_KPAD_CODE           0x15
#define IRQ_UART2_CODE          0x16
#define IRQ_GPT_CODE            0x17
#define IRQ_EINT_CODE           0x18
#define IRQ_USB_CODE            0x19
#define IRQ_MSDC_CODE           0x1A
#define IRQ_SFI_CODE            0x1B
#define IRQ_LCD_CODE            0x1C
#define IRQ_UART3_CODE          0x1D
#define IRQ_WDT_CODE            0x1E
#define IRQ_DSP2CPU_CODE        0x1F

#define ADIE_IRQ_EINT_CODE      0x35
#define IRQ_RTC_CODE            0x36

/* EINT controller */
#define EINT_STATUS     REG32(CIRQ_BASE + 0x0300u)
#define EINT_INTACK     REG32(CIRQ_BASE + 0x0308u)
#define EINT_EEVT       REG32(CIRQ_BASE + 0x0310u)
#define EINT_MASK       REG32(CIRQ_BASE + 0x0318u)
#define EINT_MASK_SET   REG32(CIRQ_BASE + 0x0320u)
#define EINT_MASK_CLR   REG32(CIRQ_BASE + 0x0328u)
#define EINT_SENS       REG32(CIRQ_BASE + 0x0330u)
#define EINT_SENS_SET   REG32(CIRQ_BASE + 0x0338u)
#define EINT_SENS_CLR   REG32(CIRQ_BASE + 0x0340u)
#define EINT_SOFT       REG32(CIRQ_BASE + 0x0348u)
#define EINT_SOFT_SET   REG32(CIRQ_BASE + 0x0350u)
#define EINT_SOFT_CLR   REG32(CIRQ_BASE + 0x0358u)
#define EINT_D0EN       REG32(CIRQ_BASE + 0x0360u)
#define EINT_CON(n)     REG32(CIRQ_BASE + 0x0380u + 4u * ((uint32_t)(n) & 0x1Fu))
#define EINT_DEBEN      (1u << 15)

/* ADIE EINT controller (16-bit) */
#define ADIE_EINT_STATUS   REG16(ADIE_CIRQ_BASE + 0x0300u)
#define ADIE_EINT_INTACK   REG16(ADIE_CIRQ_BASE + 0x0308u)
#define ADIE_EINT_EEVT     REG16(ADIE_CIRQ_BASE + 0x0310u)
#define ADIE_EINT_MASK     REG16(ADIE_CIRQ_BASE + 0x0318u)
#define ADIE_EINT_MASK_SET REG16(ADIE_CIRQ_BASE + 0x0320u)
#define ADIE_EINT_MASK_CLR REG16(ADIE_CIRQ_BASE + 0x0328u)
#define ADIE_EINT_SENS     REG16(ADIE_CIRQ_BASE + 0x0330u)
#define ADIE_EINT_SENS_SET REG16(ADIE_CIRQ_BASE + 0x0338u)
#define ADIE_EINT_SENS_CLR REG16(ADIE_CIRQ_BASE + 0x0340u)
#define ADIE_EINT_SOFT     REG16(ADIE_CIRQ_BASE + 0x0348u)
#define ADIE_EINT_SOFT_SET REG16(ADIE_CIRQ_BASE + 0x0350u)
#define ADIE_EINT_SOFT_CLR REG16(ADIE_CIRQ_BASE + 0x0358u)
#define ADIE_EINT_D0EN     REG16(ADIE_CIRQ_BASE + 0x0360u)
#define ADIE_EINT_CON(n)   REG16(ADIE_CIRQ_BASE + 0x0380u + 4u * ((uint32_t)(n) & 0x1Fu))  /* stride 4B: mask was 0xF, wrapped >=16 (F17) */
#define ADIE_EINT_DEBEN    (1u << 15)
#define ADIE_EINT_DBCRST   REG16(ADIE_CIRQ_BASE + 0x0410u)

/* CIRQ / ADIE CIRQ mask/sense all-ones constants */
#define IRQ_MASK0_ALL       0xFFFFFFFFu
#define IRQ_MASK1_ALL       0xFFFFFFFFu
#define EINT_MASK_ALL       0xFFFFFFFFu
#define ADIE_IRQ_MASK_ALL   0xFFFFu
#define ADIE_EINT_MASK_ALL  0xFFFFu

static inline uint32_t gpt4_now(void) {
    return GPT4_DAT;
}

uint32_t gpt4_now_ms(void);
uint32_t hal_irq_save(void);
void hal_irq_restore(uint32_t cpsr);
/* Mask/restore IRQ+FIQ (FIQ may vector into sectors the self-update rewrites). */
uint32_t hal_irq_fiq_save(void);
void hal_fiq_restore(uint32_t cpsr);

void delay_ms(uint32_t ms);

#endif /* MT6261_H */
