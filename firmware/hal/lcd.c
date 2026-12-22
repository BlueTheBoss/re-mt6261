#include <stddef.h>
#include "hal/lcd.h"
#include "hal/mt6261.h"

static uint16_t dma_buf[1024] __attribute__((section(".psram_bss"), aligned(4)));
static uint32_t dma_timeout_cnt = 0u;
static uint8_t dma_dead = 1u;
static lcd_panel_t active_panel = LCD_PANEL_ST7735S;
static uint32_t sif_wait_ticks = 22u;
/* Tracked panel display state for idempotent on/off below. Both
 * init sequences end with the display OFF (no 0x29; main.c calls
 * lcd_display_on() after GRAM clear + first draw). */
static uint8_t lcd_display_state = 0u;

/* Pace consecutive SIF transfers BEFORE touching LCD_SIF_CS, then apply stock
 * serial wait barrier (0x100255c4 / 0x10029302) so a 260-364+ MHz CPU never
 * glitches a byte in flight. */
static inline void lcd_sif_pace(void) {
    uint32_t t0 = GPT4_DAT;
    uint32_t target = sif_wait_ticks;
    uint32_t guard = target * 8u + 256u;
    while ((uint32_t)(GPT4_DAT - t0) < target && guard--) {
    }
}

static inline void lcd_sif_wait(void) {
    lcd_sif_pace();
    uint32_t cs = LCD_SIF_CS & ~0x07u;
    LCD_SIF_CS = cs;
    cs = LCD_SIF_CS;
    LCD_SIF_CS = cs;
}

void lcd_set_sif_pace(uint32_t ticks) {
    if (ticks < 4u) ticks = 4u;
    if (ticks > 200u) ticks = 200u;
    sif_wait_ticks = ticks;
}

uint32_t lcd_get_sif_pace(void) {
    return sif_wait_ticks;
}

void lcd_write_rgb565(uint8_t hi, uint8_t lo) {
    lcd_sif_wait();
    LCD_SIF_DATA = hi;
    lcd_sif_wait();
    LCD_SIF_DATA = lo;
}

__attribute__((section(".ramfunc")))
void lcd_push_pixels(const uint16_t *px, uint32_t count) {
    if (px == NULL || count == 0u) return;
    lcd_sif_wait();
    while (count--) {
        uint16_t c = *px++;
        lcd_sif_pace();
        LCD_SIF_DATA = (uint8_t)(c >> 8);
        lcd_sif_pace();
        LCD_SIF_DATA = (uint8_t)(c & 0xFFu);
    }
}

__attribute__((section(".ramfunc")))
void lcd_push_solid(uint16_t col, uint32_t count) {
    if (count == 0u) return;
    uint8_t hi = (uint8_t)(col >> 8);
    uint8_t lo = (uint8_t)(col & 0xFFu);
    lcd_sif_wait();
    while (count--) {
        lcd_sif_pace();
        LCD_SIF_DATA = hi;
        lcd_sif_pace();
        LCD_SIF_DATA = lo;
    }
}

__attribute__((noinline))
static void lcd_cmd(uint8_t cmd) {
    lcd_sif_wait();
    LCD_SIF_CMD = cmd;
}

__attribute__((noinline))
static void lcd_data(uint8_t val) {
    lcd_sif_wait();
    LCD_SIF_DATA = val;
}

static inline void gpio_set_mode_nibble(uint32_t pin, uint32_t mode) {
    uint32_t shift = (pin & 7u) * 4u;
    uint32_t reg = GPIO_MODE(pin);
    reg = (reg & ~(0xFu << shift)) | ((mode & 0xFu) << shift);
    GPIO_MODE(pin) = reg;
}

/*
 * Apply the board pin configuration that stock MAUI uses.  The table lives at
 * 0x10083c14 in dump.bin and is applied by 0x1001024c (MODE), 0x10010280
 * (DOUT), 0x100102b0 (PULLEN), 0x100102e0 (PULLSEL), 0x10010310 (PUPDEN) and
 * 0x10010340/0x10010368 (RESEN).  Reproducing it is what routes the keypad
 * matrix to the KPD block and gives GPIO 47 its pull-down panel strap.
 */
static void lcd_setup_gpio(void) {
    /* Stock GPIO table @ 0x10083c14: DIR0/1 (+0x00/+0x04), DINV0/1 = 0,
     * DOUT0/1 (+0x18/+0x1C, DOUT1 bit 11 = GPIO 43 LSRSTB high). */
    GPIO_DIR(0u)  = 0xA7C00806u;
    GPIO_DIR(32u) = 0x0003EEC0u;
    GPIO_DINV(0u)  = 0u;
    GPIO_DINV(32u) = 0u;
    GPIO_DOUT(0u) = 0x04000800u;
    GPIO_DOUT(32u) = 0x00000800u;

    /* PULLEN0/1: +0x10/+0x14 */
    GPIO_PULLEN(0u) = 0x0001F7E9u;
    GPIO_PULLEN(32u) = 0x00E0113Fu;

    /* PULLSEL0/1: +0x08/+0x0C.  GPIO 47 (bit 15) selects pull-down. */
    GPIO_PULLSEL(0u) = 0x0001F400u;
    GPIO_PULLSEL(32u) = 0x0020113Fu;

    /* PUPDEN0/1: +0x20/+0x24.  GPIO 47 (bit 15) pull enabled. */
    GPIO_PUPDEN(0u) = 0xBC3E0000u;
    GPIO_PUPDEN(32u) = 0x000FE6C0u;

    /* RESEN banks 0..3 are cleared by stock init. */
    GPIO_RESEN(0u) = 0u;
    GPIO_RESEN(32u) = 0u;
    GPIO_RESEN(64u) = 0u;
    GPIO_RESEN(96u) = 0u;

    /* MODE0..6: +0x28..+0x40.  GPIO 45 starts in mode 0 output low (per
     * 0x10083c14) and is switched to mode 1 in lcd_hw_reset() (0x10034d70).
     * GPIO 41/42/43/46/48..51 = mode 1 (serial LCD); 52/53 = mode 2. */
    GPIO_MODE(0u)  = 0x00000000u;
    GPIO_MODE(8u)  = 0x11111100u;
    GPIO_MODE(16u) = 0x11111111u;
    GPIO_MODE(24u) = 0x11111111u;
    GPIO_MODE(32u) = 0x11111111u;
    GPIO_MODE(40u) = 0x11011111u;
    GPIO_MODE(48u) = 0x00221111u;

    /* Match 0x10028298(3): LCD pad driving control in GPIO_DRV1[10:8] */
    GPIO_DRV1 = (GPIO_DRV1 & ~(0x7u << 8)) | (3u << 8);
}

static void lcd_hw_reset(void) {
    /* Match 0x10034d70 in dump.bin: switch GPIO 45 to mode 1, then pulse LCD_RSTB */
    gpio_set_mode_nibble(45u, 1u);
    LCD_RSTB = 1u;
    delay_ms(2);
    LCD_RSTB = 0u;
    delay_ms(2);
    LCD_RSTB = 1u;
    delay_ms(50);
}

uint8_t lcd_read_gpio47(void) {
    uint32_t saved_dir1 = GPIO_DIR(47u);
    uint32_t saved_mode = GPIO_MODE(47u);
    uint32_t shift = (47u & 7u) * 4u;
    uint32_t saved_nibble = (saved_mode >> shift) & 0xFu;
    gpio_set_mode_nibble(47u, 0u);
    GPIO_DIR_CLR(47u) = (1u << (47u & 31u));
    delay_ms(1); /* let the pull-down settle before sampling the strap */
    uint8_t value = (GPIO_DIN(47u) & (1u << (47u & 31u))) ? 1u : 0u;
    GPIO_DIR(47u) = saved_dir1;
    gpio_set_mode_nibble(47u, saved_nibble); /* restore whatever mux was active */
    return value;
}

void lcd_read_reg(uint8_t cmd, uint8_t *out, uint8_t n) {
    if (out == NULL) return;
    lcd_sif_wait();
    LCD_SIF_CS &= ~(1u << 24);
    LCD_SIF_RDCTL &= ~1u;
    LCD_SIF_CMD = cmd;
    lcd_sif_wait();
    LCD_SIF_CS = (LCD_SIF_CS & ~0x07u) | 1u;
    (void)LCD_SIF_DATA16; /* dummy cycle */
    lcd_sif_pace();
    for (uint8_t i = 0; i < n; i++) {
        lcd_sif_pace();
        out[i] = LCD_SIF_DATA;
    }
    lcd_sif_pace();
    LCD_SIF_RDCTL |= 1u;
    LCD_SIF_CS |= (1u << 24);
}

uint16_t lcd_read_id(void) {
    /* Match 0x10029714 (LCM_ID_Validation) in dump.bin */
    uint8_t b[2];
    lcd_read_reg(0x04u, b, 2u);
    return (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
}

/*
 * Match stock LCM_ID_Validation (0x10029714): the panel answers its ID over
 * the serial interface, and 0x89F0 identifies the ST7735S.  Any other ID is
 * the GC9106.  GPIO 47 is only a board strap, so use it as a fallback when
 * the bus returns an implausible value (no panel response).
 */
static lcd_panel_t lcd_detect_panel(void) {
    /* Known IDs win outright. Implausible (0/FFFF/garbage): ONE retry;
     * if still implausible, GPIO47 strap fallback (never a blind GC9106
     * fallthrough — that class caused the 2026-12-08 white screen). */
    uint16_t id = lcd_read_id();
    if (id == 0x89F0u) return LCD_PANEL_ST7735S;
    if (id == 0x9108u) return LCD_PANEL_GC9106;
    id = lcd_read_id();
    if (id == 0x89F0u) return LCD_PANEL_ST7735S;
    if (id == 0x9108u) return LCD_PANEL_GC9106;
    return lcd_read_gpio47() ? LCD_PANEL_GC9106 : LCD_PANEL_ST7735S;
}

static void lcd_init_interface(lcd_panel_t panel) {
    active_panel = panel;
    /* Reset ROI/DMA engine before configuring SIF (matches 0x1001ca72) */
    LCD_START = 1u;
    LCD_START = 0u;
    LCD_INTEN = 0u;
    LCD_TEARING = 0u;
    LCD_GMC_CTRL = 0u;
    LCD_FREERUN_CTRL = 0u;
    LCD_ROI_CTRL = 0u;

    /* Use stock 132 MHz MPLL SIF clock (CLK_CONDH[6:4] = 0) and panel timing
     * when MPLL is active (BL1 flash boot or OC), or 26 MHz XTAL (5) under BROM. */
    uint32_t mpll_active = (CLK_CONDC & 0x0200u) ? 1u : 0u;
    CLK_CONDH = (CLK_CONDH & ~0x70u) | (mpll_active ? 0x00u : 0x50u);
    LCD_SIF_CON &= ~(0x40u | 0x80u);

    uint32_t cs = LCD_SIF_CS;
    cs &= ~0x08u;
    cs |= (1u << 24);
    cs &= ~0x07u;
    LCD_SIF_CS = cs;

    uint32_t tim = LCD_SIF_TIM;
    tim = (tim & ~(0xFu << 20)) | (1u << 20);
    tim &= ~(0xFu << 16);
    if (panel == LCD_PANEL_GC9106) {
        tim |= (1u << 16);
    }
    if (mpll_active) {
        /* Exact stock 132 MHz timings from dump.bin (0x10022d70 / 0x10022e58);
         * ST7735S 0xCC34 byte time is ~545 ns (~14.2 GPT4 ticks @ 26 MHz). */
        tim = (tim & ~0xFFFFu) | (panel == LCD_PANEL_GC9106 ? 0x9910u : 0xCC34u);
        sif_wait_ticks = (panel == LCD_PANEL_GC9106) ? 8u : 15u;
    } else {
        /* 26 MHz XTAL timing (~770 ns/byte, faster PIO under BROM SRAM boot) */
        tim = (tim & ~0xFFFFu) | 0x2210u;
        sif_wait_ticks = 22u;
    }
    LCD_SIF_TIM = tim;
    LCD_SIF_CS &= ~0x07u;
}

void lcd_refresh_bus(void) {
    lcd_init_interface(active_panel);
}

void lcd_set_dma(uint8_t enable) {
#ifndef LCD_DMA_DIAG
    (void)enable;
    dma_dead = 1u;   /* Keep PIO active: ui_fb is pre-swapped for PIO */
#else
    dma_dead = enable ? 0u : 1u;
#endif
}

uint8_t lcd_dma_enabled(void) {
    return dma_dead ? 0u : 1u;
}

#define LCD_SEQ_DELAY 0xFEu

static void lcd_run_seq(const uint8_t *seq, uint32_t len) {
    uint32_t i = 0u;
    while (i + 1u < len) {
        uint8_t cmd = seq[i++];
        uint8_t n = seq[i++];
        if (n == LCD_SEQ_DELAY) {
            delay_ms(cmd);
            continue;
        }
        lcd_cmd(cmd);
        while (n-- && i < len) {
            lcd_data(seq[i++]);
        }
    }
}

static const uint8_t st7735s_init_seq[] = {
    0x11u, 0u,
    120u,  LCD_SEQ_DELAY,
    0xB1u, 3u, 0x0Au, 0x3Cu, 0x01u,
    0xB2u, 3u, 0x01u, 0x08u, 0x05u,
    0xB3u, 6u, 0x01u, 0x08u, 0x05u, 0x05u, 0x08u, 0x05u,
    0xB4u, 1u, 0x03u,
    0xC0u, 3u, 0x28u, 0x08u, 0x04u,
    0xC1u, 1u, 0xC0u,
    0xC2u, 2u, 0x0Du, 0x00u,
    0xC3u, 2u, 0x8Du, 0x2Au,
    0xC4u, 2u, 0x8Du, 0xEEu,
    0xC5u, 1u, 0x14u,
    0x36u, 1u, 0xD0u,
    0xE0u, 16u, 0x04u, 0x22u, 0x07u, 0x0Au, 0x2Eu, 0x30u, 0x25u, 0x2Au,
                0x28u, 0x26u, 0x2Eu, 0x3Au, 0x00u, 0x01u, 0x03u, 0x13u,
    0xE1u, 16u, 0x04u, 0x16u, 0x06u, 0x0Du, 0x2Du, 0x26u, 0x23u, 0x27u,
                0x27u, 0x25u, 0x2Du, 0x3Bu, 0x00u, 0x01u, 0x04u, 0x13u,
    0x35u, 1u, 0x00u,
    0x3Au, 1u, 0x05u,
    15u,   LCD_SEQ_DELAY,
};   /* no 0x29 here: main calls lcd_display_on() after GRAM clear + first draw (HW-proven flow) */

static const uint8_t gc9106_init_seq[] = {
    0xFEu, 0u,
    0xFEu, 0u,
    0xEFu, 0u,
    0xB3u, 1u, 0x03u,
    0x21u, 0u,
    0x36u, 1u, 0xD8u,
    0x3Au, 1u, 0x05u,
    0xB4u, 1u, 0x21u,
    0xB6u, 1u, 0x11u,
    0xA3u, 1u, 0x1Bu,
    0xACu, 1u, 0x0Bu,
    0xF0u, 14u, 0x20u, 0x60u, 0x0Bu, 0x72u, 0x6Fu, 0x3Au, 0x3Au, 0x00u,
                0x17u, 0x10u, 0x1Du, 0x0Eu, 0x1Fu, 0x0Fu,
    0xF1u, 14u, 0x0Au, 0x24u, 0x3Fu, 0x2Fu, 0xC9u, 0x00u, 0x01u, 0x00u,
                0x03u, 0x12u, 0x09u, 0x1Cu, 0x13u, 0x0Fu,
    0x35u, 1u, 0x00u,
    0xFEu, 0u,
    0xFFu, 0u,
    0x11u, 0u,
    120u,  LCD_SEQ_DELAY,
};   /* DISPLAY ON after GRAM clear, via lcd_display_on() (see ST seq note) */

static void lcd_apply_panel(lcd_panel_t panel) {
    lcd_display_state = 0u; /* reset + init seq: display off */
    if (panel == LCD_PANEL_GC9106) {
        lcd_init_interface(LCD_PANEL_GC9106);
        lcd_hw_reset();
        lcd_run_seq(gc9106_init_seq, sizeof(gc9106_init_seq));
    } else {
        lcd_run_seq(st7735s_init_seq, sizeof(st7735s_init_seq));
    }
    /* Clear GRAM to lofi background while Display is still OFF; caller invokes
     * lcd_display_on() after drawing the UI so the frame appears at once.
     * NOTE: lcd_probe_dma() wiring was tried here and reverted — the
     * resulting build wedged at boot (LCD off, no USB). Suspect the
     * probe blit leaves ROI/LCD_START state active that then breaks
     * the SIF PIO sequence. Re-probe only after display_on + SIF
     * quiesce, as a separate HW-verified step. */
    lcd_clear_pio(LCD_BG_LOFI);
}

void lcd_display_on(void) {
    if (lcd_display_state) return; /* idempotent: skip duplicate 0x29 */
    lcd_cmd(0x29u);
    lcd_display_state = 1u;
}

void lcd_display_off(void) {
    if (!lcd_display_state) return; /* idempotent: skip duplicate 0x28 */
    lcd_cmd(0x28u);
    lcd_display_state = 0u;
}

uint8_t lcd_display_is_on(void) {
    return lcd_display_state;
}

lcd_panel_t lcd_init_forced(lcd_panel_t panel) {
    dma_dead = 1u;
    lcd_setup_gpio();
    /* Configure the bus with generic timing before probing the ID. */
    lcd_init_interface(LCD_PANEL_ST7735S);
    lcd_hw_reset();
    lcd_apply_panel(panel);
    return panel;
}

lcd_panel_t lcd_init(void) {
    dma_dead = 1u;
    lcd_setup_gpio();
    /* Probe the panel ID the same way stock does: bus configured, panel out
     * of reset, then read the two ID bytes. */
    lcd_init_interface(LCD_PANEL_ST7735S);
    lcd_hw_reset();
    lcd_panel_t panel = lcd_detect_panel();
    lcd_apply_panel(panel);
    return panel;
}

void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    lcd_cmd(0x2A);
    lcd_data((uint8_t)(x0 >> 8));
    lcd_data((uint8_t)(x0 & 0xFFu));
    lcd_data((uint8_t)(x1 >> 8));
    lcd_data((uint8_t)(x1 & 0xFFu));

    lcd_cmd(0x2B);
    lcd_data((uint8_t)(y0 >> 8));
    lcd_data((uint8_t)(y0 & 0xFFu));
    lcd_data((uint8_t)(y1 >> 8));
    lcd_data((uint8_t)(y1 & 0xFFu));

    lcd_cmd(0x2C);
}

/* Probe-only register variants (lcd_probe_dma <mode>): one flash tests
 * all of them. 0xFF = real render path (stock values). */
typedef struct {
    uint32_t roi_ctrl;
    uint32_t l0_ctrl;
    uint32_t ofs;
    uint32_t raw_size;   /* 0 = derive from w/h */
    uint8_t  pitch_px;   /* 1 = pitch field in pixels, not bytes */
    uint8_t  swap_data;  /* 1 = source pixels byte-swapped */
} lcd_probe_cfg_t;

/* Values marked STOCK were transcribed from the stock LCD driver in
 * ALICE_2 decomp (0x102A9342-0x102A93C4): it programs
 * ROI_CTRL->0x80000050, LAYER0/ROI_OFFSET=0x02000200,
 * LAYER0/ROI_SIZE=0x014000F0 and LAYER0_CTRL bit20. */
static const lcd_probe_cfg_t PROBE_MODES[12] = {
    { 0x00000011u, 0x00100000u, 0x04000400u, 0u,          0u, 0u }, /* 0 EXACT stock (primary 0x1001CA60) */
    { 0x00000011u, 0x00100000u, 0x04000400u, 0u,          0u, 1u }, /* 1 stock, byte-swapped src */
    { 0x00000011u, 0x00100000u, 0x00000000u, 0u,          0u, 0u }, /* 2 stock, offsets 0 */
    { 0x00000011u, 0x00000000u, 0x04000400u, 0u,          0u, 0u }, /* 3 stock, L0_CTRL 0 */
    { 0x00000050u, 0x00100000u, 0x02000200u, 0u,          0u, 0u }, /* 4 alice-frag values */
    { 0x00000011u, 0x00100000u, 0x04000400u, 0u,          1u, 0u }, /* 5 pitch in px */
    { 0x00000011u, 0x00100000u, 0x04000400u, 0x014000F0u, 0u, 0u }, /* 6 stock + raw size */
    { 0x00000011u, 0x00500000u, 0x04000400u, 0u,          0u, 0u }, /* 7 CLRDPT=5<<20 */
    { 0x00000011u, 0x00100000u, 0x02000200u, 0u,          0u, 0u }, /* 8 alice offsets */
    { 0x00000011u, 0x00100000u, 0x04000400u, 0u,          0u, 1u }, /* 9 stock swapped dup */
    { 0x00000010u, 0x00100000u, 0x04000400u, 0u,          0u, 0u }, /* 10 no EN0 */
    { 0x00000011u, 0x00100000u, 0x04000401u, 0u,          0u, 0u }, /* 11 offset +1 */
};
static uint32_t roi_probe_mode = 0xFFu;

static int lcd_dma_blit_stride(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h,
                               uint32_t src_addr, uint16_t stride_px) {
    /* Exact stock LCD ROI DMA sequence, transcribed from primary
     * 0x1001CA60 (plaintext Thumb in dump.bin). Ordering matters and
     * mirrors the stock disassembly instruction for instruction; the
     * PIO window commands are sent by lcd_set_window where stock calls
     * its driver vtable window function. */
    const lcd_probe_cfg_t *pc = (roi_probe_mode < 12u) ? &PROBE_MODES[roi_probe_mode] : NULL;
    uint32_t ofs  = pc ? pc->ofs : 0x04000400u;
    uint32_t roic = (pc ? pc->roi_ctrl : 0x11u) & 0x7FFFFFFFu; /* bit31 set below */
    uint32_t l0c  = pc ? pc->l0_ctrl : 0x00100000u;
    uint32_t size = (pc && pc->raw_size) ? pc->raw_size : (((uint32_t)h << 16) | w);
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_DMA;
    LCD_START = 1u;
    LCD_START = 0u;
    LCD_INTEN = 0u;
    LCD_FREERUN_CTRL = 0u;
    LCD_ROI_CTRL = 0u;
    LCD_TEARING = 0u;   /* stock zeroes these in its interface init */
    LCD_GMC_CTRL = 0u;
    LCD_START = 1u;
    LCD_START = 0u;
    LCD_ROI_CTRL = (LCD_ROI_CTRL & 0xFDFFFF00u) | 0x11u;
    LCD_ROI_CMD_ADDR = LCD_BASE + 0x0F80u;
    LCD_ROI_DATA_ADDR = LCD_BASE + 0x0F90u;

    lcd_set_window(x0, y0, (uint16_t)(x0 + w - 1u), (uint16_t)(y0 + h - 1u));

    LCD_ROI_CTRL |= 0x80000000u;
    LCD_ROI_CTRL = (LCD_ROI_CTRL & 0xFDFFFF00u) | roic;
    LCD_ROI_CMD_ADDR = LCD_BASE + 0x0F80u;
    LCD_ROI_DATA_ADDR = LCD_BASE + 0x0F90u;
    LCD_ROI_OFFSET = ofs;
    LCD_ROI_SIZE = size;

    LCD_LAYER0_CTRL = 0u;
    LCD_LAYER0_CTRL |= l0c; /* CLRDPT_RGB565 in the stock path */
    LCD_LAYER0_OFFSET = ofs;
    LCD_LAYER0_SIZE = size;
    LCD_LAYER0_SRC = src_addr;
    LCD_LAYER0_PITCH = (uint16_t)((pc && pc->pitch_px) ? stride_px
                                                       : stride_px * 2u);

    LCD_INTEN |= 1u;
    (void)LCD_INTSTAT;
    LCD_ROI_CTRL &= ~(1u << 15); /* clear ENC */
    LCD_START = 0u;
    LCD_START = 0x8000u;

    /* MT6261 LCD_STA.BUSY takes several bus/SIF cycles to assert after
     * LCD_START = 0x8000 (stock 0x1001cb42 spins 100 loops before polling).
     * Without this wait at 260 MHz CPU, LCD_STA & 1 reads 0 immediately and
     * the next blit aborts the active DMA transfer mid-flight. */
    uint32_t t_start = gpt4_now();
    uint32_t guard = 4096u;
    int saw_busy = 0;
    while ((uint32_t)(gpt4_now() - t_start) < 8u && guard--) {
        if (LCD_STA & 1u) saw_busy = 1;
    }
    guard = 1000000u;
    while ((LCD_STA & 1u) &&
           (uint32_t)(gpt4_now() - t_start) < (60u * GPT4_TICKS_MS) &&
           guard--) {
        saw_busy = 1;
    }
    /* Never-asserted BUSY (clock gated / engine dead) must FAIL, not
     * false-succeed: the old code returned 0 in exactly that case. */
    if (!saw_busy || (LCD_STA & 1u)) {
        dma_timeout_cnt++;
        dma_dead = 1u;
        LCD_START = 1u;
        LCD_START = 0u;
        LCD_INTEN &= ~1u;
        (void)LCD_INTSTAT;
        return -1;
    }
    LCD_INTEN &= ~1u;
    (void)LCD_INTSTAT;
    return 0;
}

static int lcd_dma_blit(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h, uint32_t src_addr) {
    return lcd_dma_blit_stride(x0, y0, w, h, src_addr, w);
}

int lcd_blit_rgb565(uint16_t x0, uint16_t y0, uint16_t w, uint16_t h,
                    const uint16_t *px, uint16_t stride_px) {
    if (dma_dead || px == NULL || w == 0u || h == 0u) return -1;
    if (((uint32_t)px & 3u) != 0u) return -1;
    if (x0 + w > LCD_WIDTH || y0 + h > LCD_HEIGHT) return -1;
    return lcd_dma_blit_stride(x0, y0, w, h, (uint32_t)px, stride_px);
}

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* 32x32 four-quadrant pattern, big enough to judge by eye:
 *   top-left RED 0xF800   top-right GREEN 0x07E0
 *   bot-left BLUE 0x001F  bot-right WHITE 0xFFFF
 * Expected when correct: red | green / blue | white.
 * Byte-swap (memory order pushed as-is) turns RED into BLUE and
 * GREEN into MAGENTA (0xE007); channel swap (RGB<->BGR) turns RED
 * into BLUE and BLUE into RED but leaves GREEN green. So the green
 * quadrant alone tells which failure it is. */
static void lcd_probe_pattern(uint8_t swap)
{
    for (uint16_t y = 0u; y < 32u; y++) {
        for (uint16_t x = 0u; x < 32u; x++) {
            uint16_t c;
            if (y < 16u) c = (x < 16u) ? 0xF800u : 0x07E0u;
            else         c = (x < 16u) ? 0x001Fu : 0xFFFFu;
            if (swap) c = (uint16_t)((c >> 8) | (c << 8));
            dma_buf[y * 32u + x] = c;
        }
    }
}

int lcd_probe_dma(uint32_t mode) {
    int rc = 0;
    dma_dead = 0u;
    if (mode == 8u) {
        /* Matrix: draw all 8 variants at once, 4x2 grid of 32x32
         * squares (top row modes 0-3, bottom row 4-7). One command,
         * one look: which grid cells show clean red/green/blue/white? */
        for (uint32_t m = 0u; m < 12u; m++) {
            int r;
            roi_probe_mode = m;
            lcd_probe_pattern(PROBE_MODES[m].swap_data);
            r = lcd_dma_blit((uint16_t)((m % 4u) * 32u),
                             (uint16_t)((m / 4u) * 32u),
                             32u, 32u, (uint32_t)dma_buf);
            if (r != 0) rc = r;
        }
        goto restore;
    }
    roi_probe_mode = mode;
    /* 32x32 four-quadrant pattern, big enough to judge by eye:
     *   top-left RED 0xF800   top-right GREEN 0x07E0
     *   bot-left BLUE 0x001F  bot-right WHITE 0xFFFF
     * Expected when correct: red | green / blue | white.
     * Byte-swap (memory order pushed as-is) turns RED into BLUE and
     * GREEN into MAGENTA (0xE007); channel swap (RGB<->BGR) turns RED
     * into BLUE and BLUE into RED but leaves GREEN green. So the green
     * quadrant alone tells which failure it is. */
    lcd_probe_pattern((roi_probe_mode < 12u) ? PROBE_MODES[roi_probe_mode].swap_data : 0u);
    rc = lcd_dma_blit(0u, 0u, 32u, 32u, (uint32_t)dma_buf);
restore:
    /* Restore: stop the ROI engine and re-init the SIF/interface so the
     * PIO render path is untouched after the probe (the old probe left
     * ROI/LCD_START state active and broke subsequent rendering). */
    LCD_START = 1u;
    LCD_START = 0u;
    LCD_ROI_CTRL = 0u;
    LCD_INTEN = 0u;
    (void)LCD_INTSTAT;
    lcd_init_interface(active_panel);
    dma_dead = 1u;
    roi_probe_mode = 0xFFu;
    return rc;
}
#endif /* FLASH_BUILD && !RAM_SCHED_TEST */

uint32_t lcd_dma_timeouts(void) {
    return dma_timeout_cnt;
}

static void lcd_fill_rect_pio(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565) {
    lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u));
    /* Batched push (display audit #4): one CS wait up front, pace-only
     * per byte — same bytes on the wire, no per-pixel CS RMW. */
    lcd_push_solid(rgb565, (uint32_t)w * (uint32_t)h);
}

void lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t rgb565) {
    if (w == 0 || h == 0 || x >= LCD_WIDTH || y >= LCD_HEIGHT) return;
    if (x + w > LCD_WIDTH) w = LCD_WIDTH - x;
    if (y + h > LCD_HEIGHT) h = LCD_HEIGHT - y;

    if (dma_dead) {
        lcd_fill_rect_pio(x, y, w, h, rgb565);
        return;
    }

    uint16_t buf_cap = (uint16_t)(sizeof(dma_buf) / sizeof(dma_buf[0]));
    uint16_t max_rows = (uint16_t)(buf_cap / w);
    uint16_t strip_w = max_rows ? w : buf_cap;
    if (max_rows == 0u) max_rows = 1u;

    uint16_t fill_n = (uint16_t)(strip_w * (h < max_rows ? h : max_rows));
    for (uint16_t i = 0; i < fill_n; i++) {
        dma_buf[i] = rgb565;
    }

    uint16_t cy = y;
    uint16_t rem_y = h;
    while (rem_y > 0u) {
        uint16_t ch = rem_y < max_rows ? rem_y : max_rows;
        uint16_t cx = x;
        uint16_t rem_x = w;
        while (rem_x > 0u) {
            uint16_t cw = rem_x < strip_w ? rem_x : strip_w;
            if (lcd_dma_blit(cx, cy, cw, ch, (uint32_t)dma_buf) != 0) {
                lcd_fill_rect_pio(x, y, w, h, rgb565);
                return;
            }
            cx = (uint16_t)(cx + cw);
            rem_x = (uint16_t)(rem_x - cw);
        }
        cy = (uint16_t)(cy + ch);
        rem_y = (uint16_t)(rem_y - ch);
    }
}

void lcd_clear(uint16_t rgb565) {
    lcd_fill_rect(0, 0, LCD_WIDTH, LCD_HEIGHT, rgb565);
}

void lcd_clear_pio(uint16_t rgb565) {
    /* Stock PIO clear pattern (0x10046c7c): 2A/2B/2C then direct byte writes */
    lcd_fill_rect_pio(0u, 0u, LCD_WIDTH, LCD_HEIGHT, rgb565);
}

/* Minimal 5x7 uppercase/ASCII font (space .. Z) */
static const uint8_t font5x7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x00,0x00,0x5F,0x00,0x00}, /* '!' */
    {0x00,0x07,0x00,0x07,0x00}, /* '"' */
    {0x14,0x7F,0x14,0x7F,0x14}, /* '#' */
    {0x24,0x2A,0x7F,0x2A,0x12}, /* '$' */
    {0x23,0x13,0x08,0x64,0x62}, /* '%' */
    {0x36,0x49,0x55,0x22,0x50}, /* '&' */
    {0x00,0x05,0x03,0x00,0x00}, /* ''' */
    {0x00,0x1C,0x22,0x41,0x00}, /* '(' */
    {0x00,0x41,0x22,0x1C,0x00}, /* ')' */
    {0x14,0x08,0x3E,0x08,0x14}, /* '*' */
    {0x08,0x08,0x3E,0x08,0x08}, /* '+' */
    {0x00,0x50,0x30,0x00,0x00}, /* ',' */
    {0x08,0x08,0x08,0x08,0x08}, /* '-' */
    {0x00,0x60,0x60,0x00,0x00}, /* '.' */
    {0x20,0x10,0x08,0x04,0x02}, /* '/' */
    {0x3E,0x51,0x49,0x45,0x3E}, /* '0' */
    {0x00,0x42,0x7F,0x40,0x00}, /* '1' */
    {0x42,0x61,0x51,0x49,0x46}, /* '2' */
    {0x21,0x41,0x45,0x4B,0x31}, /* '3' */
    {0x18,0x14,0x12,0x7F,0x10}, /* '4' */
    {0x27,0x45,0x45,0x45,0x39}, /* '5' */
    {0x3C,0x4A,0x49,0x49,0x30}, /* '6' */
    {0x01,0x71,0x09,0x05,0x03}, /* '7' */
    {0x36,0x49,0x49,0x49,0x36}, /* '8' */
    {0x06,0x49,0x49,0x29,0x1E}, /* '9' */
    {0x00,0x36,0x36,0x00,0x00}, /* ':' */
    {0x00,0x56,0x36,0x00,0x00}, /* ';' */
    {0x08,0x14,0x22,0x41,0x00}, /* '<' */
    {0x14,0x14,0x14,0x14,0x14}, /* '=' */
    {0x00,0x41,0x22,0x14,0x08}, /* '>' */
    {0x02,0x01,0x51,0x09,0x06}, /* '?' */
    {0x32,0x49,0x79,0x41,0x3E}, /* '@' */
    {0x7E,0x11,0x11,0x11,0x7E}, /* 'A' */
    {0x7F,0x49,0x49,0x49,0x36}, /* 'B' */
    {0x3E,0x41,0x41,0x41,0x22}, /* 'C' */
    {0x7F,0x41,0x41,0x22,0x1C}, /* 'D' */
    {0x7F,0x49,0x49,0x49,0x41}, /* 'E' */
    {0x7F,0x09,0x09,0x09,0x01}, /* 'F' */
    {0x3E,0x41,0x49,0x49,0x7A}, /* 'G' */
    {0x7F,0x08,0x08,0x08,0x7F}, /* 'H' */
    {0x00,0x41,0x7F,0x41,0x00}, /* 'I' */
    {0x20,0x40,0x41,0x3F,0x01}, /* 'J' */
    {0x7F,0x08,0x14,0x22,0x41}, /* 'K' */
    {0x7F,0x40,0x40,0x40,0x40}, /* 'L' */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* 'M' */
    {0x7F,0x04,0x08,0x10,0x7F}, /* 'N' */
    {0x3E,0x41,0x41,0x41,0x3E}, /* 'O' */
    {0x7F,0x09,0x09,0x09,0x06}, /* 'P' */
    {0x3E,0x41,0x51,0x21,0x5E}, /* 'Q' */
    {0x7F,0x09,0x19,0x29,0x46}, /* 'R' */
    {0x46,0x49,0x49,0x49,0x31}, /* 'S' */
    {0x01,0x01,0x7F,0x01,0x01}, /* 'T' */
    {0x3F,0x40,0x40,0x40,0x3F}, /* 'U' */
    {0x1F,0x20,0x40,0x20,0x1F}, /* 'V' */
    {0x3F,0x40,0x38,0x40,0x3F}, /* 'W' */
    {0x63,0x14,0x08,0x14,0x63}, /* 'X' */
    {0x07,0x08,0x70,0x08,0x07}, /* 'Y' */
    {0x61,0x51,0x49,0x45,0x43}  /* 'Z' */
};

const uint8_t *lcd_font5x7_glyph(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c < ' ' || c > 'Z') c = '?';
    return font5x7[c - ' '];
}

void lcd_draw_char(uint16_t x, uint16_t y, char c, uint16_t fg, uint16_t bg, uint8_t scale) {
    if (scale == 0) scale = 1;
    const uint8_t *glyph = lcd_font5x7_glyph(c);
    uint16_t w = (uint16_t)(5u * scale);
    uint16_t h = (uint16_t)(7u * scale);
    if (x + w > LCD_WIDTH || y + h > LCD_HEIGHT) return;

    if (!dma_dead && scale == 1u) {
        uint16_t idx = 0u;
        for (uint8_t row = 0; row < 7u; row++) {
            for (uint8_t col = 0; col < 5u; col++) {
                dma_buf[idx++] = ((glyph[col] >> row) & 1u) ? fg : bg;
            }
        }
        if (lcd_dma_blit(x, y, w, h, (uint32_t)dma_buf) == 0) {
            return;
        }
    }

    lcd_set_window(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u));
    uint8_t fg_hi = (uint8_t)(fg >> 8), fg_lo = (uint8_t)(fg & 0xFFu);
    uint8_t bg_hi = (uint8_t)(bg >> 8), bg_lo = (uint8_t)(bg & 0xFFu);
    /* Pace-batched inline push (display audit #4): identical byte stream
     * to the old per-pixel lcd_write_rgb565 loop, minus 2 CS RMWs/px. */
    lcd_sif_wait();
    for (uint8_t row = 0; row < 7u; row++) {
        for (uint8_t sr = 0; sr < scale; sr++) {
            for (uint8_t col = 0; col < 5u; col++) {
                uint8_t on = (glyph[col] >> row) & 1u;
                uint8_t hi = on ? fg_hi : bg_hi;
                uint8_t lo = on ? fg_lo : bg_lo;
                for (uint8_t sc = 0; sc < scale; sc++) {
                    lcd_sif_pace();
                    LCD_SIF_DATA = hi;
                    lcd_sif_pace();
                    LCD_SIF_DATA = lo;
                }
            }
        }
    }
}

void lcd_draw_string(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg, uint8_t scale) {
    if (s == NULL) return;
    if (scale == 0u) scale = 1u;
    uint16_t cx = x;
    while (*s) {
        if (*s == '\n') {
            cx = x;
            y = (uint16_t)(y + 8u * scale);
        } else {
            lcd_draw_char(cx, y, *s, fg, bg, scale);
            cx = (uint16_t)(cx + 6u * scale);
        }
        s++;
    }
}

/* Backlight via PMU ISINK0-2 (moved from main.c; level tracked here). */
static uint8_t lcd_bl_level = 4u;

void lcd_backlight_set(uint8_t level) {
    if (level > 7u) level = 7u;
    uint32_t cpsr = hal_irq_save();
    lcd_bl_level = level;
    for (uint32_t i = 0; i < PMU_ISINK_CHANNELS; i++) {
        uint16_t v = PMU_ISINK_CON0(i);
        v &= (uint16_t)~0x0071u;
        if (level) {
            v |= (uint16_t)(((((uint32_t)level & 0x7u) << 4) | 0x03u));
        }
        PMU_ISINK_CON0(i) = v;
    }
    hal_irq_restore(cpsr);
}

uint8_t lcd_backlight_get(void) {
    return lcd_bl_level;
}
