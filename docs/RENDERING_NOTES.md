# Rendering Pipeline & Optimisations

> **HISTORICAL (pre-gdisp UI).** This describes the former band
> renderer (`services/renderer.c`, not linked) and deleted
> `ui_frame_*` helpers. Current pipeline: `gdisp.c` +
> `ui_neobrutal` + `ui_homescreen`/`ui_kit` dirty-region rendering
> — see `DESIGN.md` Performance notes. Kept for the pacing/barrier
> analysis in the body below.

The UI runs on a stock MT6261 (`ARM7EJ-S`, ~260 MHz) with a 128x160 RGB565 panel
on the 8-bit serial LCD interface (`LCD_SIF_*` @ `0xA0450000`). There is **no
framebuffer**: primitives are written straight to the panel.

## Pipeline facts

| Item | Value |
|---|---|
| Byte pacing | `lcd_sif_pace()` waits `sif_wait_ticks` GPT4 ticks **before every byte** |
| Default pace | 24 ticks ST7735S / 10 ticks GC9106 (26.041 MHz GPT4) |
| Effective pixel cost | ~1.84 us/px (ST7735S), ~0.77 us/px (GC9106) |
| Full view clear (128x136) | 17,408 px = ~32 ms (ST) / ~13 ms (GC) |
| Band buffer | `gfx_band[128*8]` = 2 KB in SRAM; used for text + scene animations |
| DMA | `lcd_dma_blit()` exists but is synchronous (busy-polls `LCD_STA`) and only driven by the selftest app |
| Frame pacing | 15 fps via `GFX_FRAME_TICKS` (`gfx_frame_ready`) |

## What was slow

1. **Per-pixel CS read-modify-write.** `gfx_draw_char_6x8`, `gfx_draw_clk_char`,
   `gfx_draw_progress` and 4bpp blits called `lcd_write_rgb565()` per pixel,
   which does two pace waits and four `LCD_SIF_CS` accesses for every pixel.
2. **Redundant fills.** `gfx_draw_box()` painted the whole rectangle in the
   border colour and then again in the fill colour.
3. **Status cluster churn.** `ui_frame_update_status()` opened 10-14 tiny
   windows every 2 s (and on every charger/USB edge) even when nothing changed.
4. **Blocking feedback.** The softkey flash waited 65 ms inside the key handler;
   the dither wipe spent 176 ms in busy-waits; the backlight fade froze input
   for up to 110 ms.
5. **Animation overdraw.** Home rain repainted the entire 42x40 window each
   frame; the cat and lamp repainted static pixels; the RTC was sampled at 15 Hz.

## What changed

- `gfx_draw_char_6x8`, `gfx_draw_char_3x5`, `gfx_draw_clk_char`: compose into
  `gfx_band` and push a single window (one pace per byte instead of two plus
  CS RMW).
- `gfx_draw_box`: four 1 px border strips + one inner fill.
- `ui_frame_update_status`: whole 20x5 cluster composed in one band; skipped
  entirely when `(usb, chg, bars, colour)` is unchanged.
- `ui_frame_flash_softkey` + `ui_frame_tick`: amber feedback is drawn now and
  restored ~45 ms later from the main loop, so the key handler never blocks.
- `gfx_dither_wipe`: 17 full-width 8-row bands (top-to-bottom curtain) instead
  of 1,280 4x4 fills with fixed waits.
- Home scene: rain erases/draws only the 3 px each drop occupied, the cat is
  only repainted when breath/blink actually change, only the lamp's 14x2 light
  pool is repainted, and the RTC is cached at 1 Hz.
- `gfx_draw_progress`: remembers the last bar and repaints only the cells that
  crossed the filled boundary; any full-width fill invalidates the cache.
- Backlight wake/sleep fades are a main-loop state machine (`bl_fade_tick`)
  instead of `delay_ms(22)` loops.
- `VBAT`: 1/4 EMA + 16 mV deadband, so the status bar no longer repaints on
  ADC jitter.

## Tuning SIF pacing on hardware

The pace is the only thing that limits fill throughput. `spd` reports the
current value; `spd <hex>` overrides it at runtime (panel timing registers are
untouched):

```
mt6261> spd
SIF pace=24 ticks
mt6261> spd 18
SIF pace=24 ticks -> 18
```

Lower it until the display shows artefacts, then go back up one step. The
built-in `debug` overlay (`dbg_overlay`) reports frame time and pixel count so
improvements are measurable.

## Free SRAM

`FLASH_BUILD` has ~4.7 KB free stack; a second 128x8 band would leave ~650 B,
which is not safe. Damage tracking should use a small dirty-rect list (tens of
bytes), not a framebuffer.
