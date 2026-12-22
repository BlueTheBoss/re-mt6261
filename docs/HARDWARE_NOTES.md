# Lava A3 (`MT6261`) Hardware & Register Notes

Every MMIO base and sequence below was verified by disassembling `dump.bin` / `brom.bin` and cross-checking against [`xobs/fernly`](https://github.com/xobs/fernly).

## 1. Peripheral Base Addresses (`0xA0xxxxxx`)

| Block | Base Address | Purpose / Notes |
|---|---|---|
| `CONFIG` / Clock Gates | `0xA0010000` | `CTL0..2` read at `0x0300..0x0308`; write `1` to `0x0320/0x0324/0x0328` (`_CLR`) to un-gate |
| `IOCFG` | `0xA0010100` | LCD/pad IO config at `0xA001011C` (`dump.bin` clears bits `[6:4]` = `0x70`) |
| `GPIO` | `0xA0020000` | `DIR=+0x000`, `PULLEN=+0x100`, `DINV=+0x200`, `DOUT=+0x300`, `DIN=+0x400`, `PULLSEL=+0x500`, `DRV1=+0x810`, `MODE=+0xC00` |
| `WDT` | `0xA0030000` | Disable with a **32-bit read-modify-write**: `mode = (mode \| 0x2200) & ~1` (verified at `0x5730` in `brom.bin`). Software reset: write `0x1209` to `+0x1C`. |
| `UART1` / `UART2` | `0xA0080000` / `0xA0090000` | Standard 16550-like UARTs |
| `KPD` (Keypad) | `0xA00D0000` | `STATUS=+0x00`, `MEM1..MEM5=+0x04..+0x14` active-low key bitmap |
| `PWM` | `0xA0120000` | PWM channels |
| `LCD` (Serial I/F) | `0xA0450000` | `STA=+0x00`, `RSTB=+0x10`, `SIF_CON=+0x18`, `SIF_TIM=+0x1C`, `SIF_CS=+0x28`, `RDCTL=+0x2C`, `CMD=+0xF80`, `DATA=+0xF90` |
| `SFI_REMAP` | `0xA0510000` | NOR/PSRAM remapping |
| `PMU` / `PMIC` | `0xA0700000` | `PMIC_CTRL9=+0xA24`, `PMIC_CTRL10=+0xA28`, `ISINK_CON0(0..2)=+0xC00/+0xC10/+0xC20`, `KPLED_CON0=+0xC80` |
| `RTC` | `0xA0710000` | `RTC_BBPU=+0x00` (unlock key `0x4300`; `EXT_BOOTLOADER` writes `0x4308` at `0x10004822`) |
| `USB` | `0xA0900000` | Mentor MUSB HDRC (`FADDR=+0x00`, `INTRIN=+0x02`, `INTROUT=+0x04`, `INDEX=+0x0E`, `EP1_FIFO=+0x24`, `CON=+0x240`) |

---

## 2. Stock GPIO Init Table (`dump.bin @ 0x10083c14`)

The board configuration is a struct at `0x10083c14`. `0x1001024c` copies the seven **MODE** words from `0x10083c3c` (`struct + 0x28`) into `GPIO_MODE0..6` (`0xA0020C00`). Neighbouring routines apply the rest of the struct:

| Struct offset | Target register | Value |
|---|---|---|
| `+0x08/+0x0C` | `PULLSEL0/1` (`0xA0020500`) | `0x0001F400` / `0x0020113F` |
| `+0x10/+0x14` | `PULLEN0/1` (`0xA0020100`) | `0x0001F7E9` / `0x00E0113F` |
| `+0x18/+0x1C` | `DOUT0/1` (`0xA0020300`) | `0x04000800` / `0x00000800` |
| `+0x20/+0x24` | `PUPDEN0/1` (`0xA0020A00`) | `0xBC3E0000` / `0x000FE6C0` |
| `+0x28..+0x40` | `MODE0..6` (`0xA0020C00`) | see below |

Mode words:

- `MODE0 = 0x00000000` (`IO0..7` = GPIO)
- `MODE1 = 0x11111100`
- `MODE2 = 0x11111111`
- `MODE3 = 0x11111111`
- `MODE4 = 0x11111111`
- `MODE5 = 0x11011111` (`IO45` starts as Mode 0 GPIO OUT LOW in the static table `0x10083c14`, then `LCD_Reset` at `0x10034d70` switches `IO45` to Mode 1 via `GPIO_ModeSetup(45, 1)` before pulsing `LCD_RSTB`; `IO40..44`, `IO46..47` = Mode 1)
- `MODE6 = 0x00221111` (`IO48..51` = Mode 1; `IO52..53` = Mode 2)

`0x10010340` / `0x10010368` also zero the four `RESEN` words at `0xA0020B00`, `0xB10`, `0xB20`, `0xB30`.

This table is what routes the keypad matrix pins to the KPD block and gives **GPIO 47** (panel strap) its pull-down: `PUPDEN1` bit 15 = 1, `PULLSEL1` bit 15 = 0. Without it the pin floats and panel detection is random. The KPD controller itself needs no explicit init (confirmed by `refs/fernly/scriptic/keypad.S`).

> **Critical Pin Note (`GPIO 45`):** Both `EXT_BOOTLOADER` (`0x100045a4`, `0x100047d0`) and main ROM (`0x1000e122`, `0x10026440`) leave `GPIO 45` as **Mode 0 output LOW** in early boot (`0x10083c14`), which holds the panel signal low; stock `LCD_Reset` (`0x10034d70`, called at `0x1002f884`) explicitly calls `GPIO_ModeSetup(45, 1)` (`0x10040538`) right before toggling `LCD_RSTB` (`0xA0450010`).

---

## 3. Serial LCD Findings (`dump.bin`)

1. **SIF Wait Barrier (do not poll `LCD_STA & 0x01`):**
   Stock ROM routines (`0x100255c0`, `0x10029302`, `0x1002cf28`) never spin on `LCD_STA & 0x01` between PIO byte writes to `LCD_SIF_CMD` (`0xA0450F80`) / `LCD_SIF_DATA` (`0xA0450F90`). Instead they clear `LCD_SIF_CS` (`0xA0450028`) bits `[2:0]` and read-write `LCD_SIF_CS` back.
2. **Pad Drive Current:**
   Both `init_lcd_interface_GC9106` (`0x10022d70`) and `init_lcd_interface_ST7735S` (`0x10022e58`) call `0x10028298(3)` to set `GPIO_DRV1` (`0xA0020810`) bits `[10:8] = 3`.
3. **Panel ID Read (`0x10029714`, `LCM_ID_Validation`):**
   Clears bit 24 of `LCD_SIF_CS`, clears bit 0 of `0xA045002C`, writes `0x04` to `LCD_SIF_CMD`, sets `LCD_SIF_CS |= 1`, performs a dummy 16-bit read from `0xA0450F90`, reads 2 ID bytes, and restores bit 24 / bit 0.
   It returns `1` only when the combined ID equals **`0x89F0`** (literal at `0x100297EC`); anything else returns `0`.

4. **Stock ST7735S init (`0x1002D38C`)** — reconstructed from the disassembly:
   ```
   11 (delay 120 ms)
   B1 0A 3C 01
   B2 01 08 05
   B3 01 08 05 05 08 05
   B4 03
   C0 28 08 04
   C1 C0
   C2 0D 00
   C3 8D 2A
   C4 8D EE
   C5 14
   36 D0
   E0 04 22 07 0A 2E 30 25 2A 28 26 2E 3A 00 01 03 13
   E1 04 16 06 0D 2D 26 23 27 27 25 2D 3B 00 01 04 13
   35 00
   3A 05
   29
   ```
   The firmware now matches this byte-for-byte (earlier it had `B3` byte 4 = `01` and was missing the second `2D` in `E1`).

5. **Stock GC9106 init (`0x1002D010`)** — includes the hardware reset, then:
   ```
   (RSTB=1, 5 ms; RSTB=0, 10 ms; RSTB=1, 120 ms)
   FE
   FE
   EF
   B3 03
   21
   36 D8
   3A 05
   B4 21
   B6 11
   A3 1B
   AC 0B
   F0 20 60 0B 72 6F 3A 3A 00 17 10 1D 0E 1F 0F
   F1 0A 24 3F 2F C9 00 01 00 03 12 09 1C 13 0F
   35 00
   FE
   FF
   11 (delay 120 ms)
   29
   ```
   The firmware now matches this too (earlier `F0` bytes 6–7 were `03 03`).

6. **Stock RAMWR / transfer start (`0x10029368`):** stock sets the window with
   `2A`, `2B`, `2C`, then:
   ```
   LCD_INTEN (0xA0450004) |= 1
   (0xA0450080)          &= ~(1 << 15)
   LCD_START (0xA045000C) = 0
   LCD_START (0xA045000C) = 0x8000
   ```
   The firmware currently sends `2A/2B/2C` and then pushes pixel bytes through
   `LCD_SIF_DATA` without ever programming `LCD_INTEN`, `0xA0450080` or
   `LCD_START`. This is the leading suspect for the white panel.

---

## 4. PMU Backlight & Keep-Alive

- **No-Battery / USB Keep-Alive (`fernly/main.c`):**
  - `PMIC_CTRL10` (`0xA0700A28`) = `0x8000` (USBDL mode)
  - `PMIC_CTRL9` (`0xA0700A24`) = `0x0002` (disable battery watchdog)
- **Backlight channels (stock A3, verified from `dump.bin`):**
  - The stock resource table at `0x10008204` holds three 12-byte entries with the
    register address at `+4`: `{0, 0xA0700C00}`, `{1, 0xA0700C10}`, `{2, 0xA0700C20}`.
    So the stock firmware drives **`0xC00`, `0xC10`, `0xC20`** (not `0xC10..0xC40`).
  - `0x10004dc4(channel, field_id, value)` reads the entry address and applies a
    16-bit read-modify-write via the generic field helper `0x10005ad8`.
  - The field table at `0x10008048` has **6-byte entries** `{id, offset, mask16, shift}`.
    For the backlight registers: id `0x10`/`0x11` = `EN` (offset `0`, mask `0x0001`,
    shift `0`), id `0x12` = `STEP` (offset `0`, mask `0x0070`, shift `4`). The
    dispatcher at `0x10003fa0` selects these ids.
  - **`0xC00` is ISINK0 and drives the LCD backlight** (matches the MT6261/SIM800L
    pinout: ISINK0 = LCD backlight, ISINK1 = keypad backlight). The earlier driver
    started at `0xC10` and never enabled `0xC00`, so the panel stayed dark even
    though the keypad LED (a separate `KPLED` block) worked.
  - Write value `((level & 7) << 4) | 0x03`: bit0 = `EN`, bit1 = `MODE` (set by the
    fernly driver), bits `[6:4]` = brightness step.
  - **Hardware readback note:** after `backlight_set(4)` the A3 returns
    `C00=0x0081`, `C10=0x8041`, `C20=0x8041`. Bit 15 is a status bit and bit1
    does not stick, so `0xC00` behaves like the gang/status register described in
    fernly rather than a plain bank. The old 32-bit bank writes also cleared
    `CON1` (`0xC14`/`0xC24`/…); switching to 16-bit read-modify-write on `CON0`
    (and preserving `CON1`) is what actually brought the backlight up. The exact
    channel→LED mapping is not yet confirmed by a per-channel hardware sweep.
- **Keypad Backlight LED (`fernly/include/fernvale-kbd.h`):**
  - `PMU_KPLED_CON0` (`0xA0700C80`) = `0x0003` (ON) / `0x0000` (OFF).

---

## 5. Bring-Up Progress (Lava A3)

Verified on hardware via `[2]` RAM boot:

| Subsystem | State | Notes |
|---|---|---|
| BROM handoff / SRAM boot | Working | Firmware runs from `0x70008800`, stack top `0x7000B000` |
| Keypad LED | Working | `PMU_KPLED_CON0` (`0xA0700C80`) = `3` |
| LCD backlight | Working | Enabled by driving all three stock ISINK channels (`0xC00/0xC10/0xC20`); `0xC00` was the missing LCD channel |
| Keypad matrix | Present | KPD MEM registers read non-`0xFFFF`; key values still to be mapped |
| USB console | Working after RAM boot | Silent on cold SPI-NOR boot (`FADDR == 0`) |
| LCD panel content | **Working (`ST7735S` / `GC9106`)** | Verified in `[2]` SRAM boot (`26 MHz` XTAL) and `[5]` cold SPI-NOR battery boot (`260 MHz` MPLL): displays `LAVA A3 BAREOS` loading bar -> dashboard UI and live keypad |
| Cold SPI-NOR battery boot | **Working** | `BL1` -> `fw_flash_gfh.bin` (`0x00A000` -> `0x1000A5B0`): `RTC_BBPU`/`RTC_WRTGR` power hold, `USB_CTRL_FADDR` guard on `PMIC_CTRL10`, AHB cache disable, and `GPT4`-paced LCD SIF |
| Core clock / overclock | **Working** | MPLL multiplier 8 (`o4`) probed at boot against the stock multiplier and kept only if it measures faster; live `o0..o4` switching, stock/XTAL fallback |

### Resolved issue: white panel

The white panel in SRAM boot (`[2]`) had two root causes verified against `dump.bin` and `brom.bin`:

1. **`CLK_CONDH[6:4]` (`0xA001011C`) clock source**: `0x1002e764..0x1002e786` selects the LCD SIF clock (`0` = 132 MHz MPLL, `5` = 26 MHz XTAL). Because BootROM leaves MPLL off (`0xA0170100` bit 0 = 0), clearing `CLK_CONDH[6:4]` to `0` gave the LCD SIF controller a 0 Hz clock. Setting `CLK_CONDH[6:4] = 5` (`0x50`) clocks SIF from 26 MHz XTAL.
2. **`GPIO 45` pinmux**: `0x10083c14` leaves `GPIO 45` as Mode 0 output LOW, whereas stock `0x10034d70` switches `GPIO 45` to Mode 1 (`GPIO_ModeSetup(45, 1)`) before pulsing `LCD_RSTB` (`0xA0450010`).

Diagnostics available on the USB shell: `i` (state incl. `ISINK C00/C10/C20`, `DMA_TO`, and `LCD_RDID`), `I` (ID regs `0x04/0x0A/0x09`), `b`/`B` (backlight toggle / per-channel sweep), `s`/`c` (forced ST7735S/GC9106 init), `r`/`g`/`w` (solid fills), `P` (PIO blue fill), `D` (DMA probe), `M`/`m<HEX>` (`LCD_SIF_CON` sweep/set).

---

## 6. Timing (`delay_ms`)

`delay_ms()` (`main.c`) uses the `GPT4` free-running `26 MHz` hardware counter (`GPT_BASE = 0xA00C0000`, `GPT4_CON = +0x28`, `GPT4_DAT = +0x2C`, `26,041` ticks/ms verified in `brom.bin @ 0x7470`) bounded by a guard counter (`DELAY_LOOPS_PER_MS = 29000` per ms), giving accurate `SLPOUT`/reset timing independent of CPU PLL/cache state. Firmware C sources compile with `-mthumb -mthumb-interwork` (`Makefile`), leaving >1.6 KB SYSRAM stack headroom below `0x7000B000`.

The reset path disables the watchdog with the BootROM's 32-bit read-modify-write (`(mode | 0x2200) & ~1`) and any exception vector branches to `fault`, which writes `0x1209` to `WDT_SWRST` (`0xA003001C`) to reboot rather than spinning forever.

### Core MPLL / overclocking (`main.c`)

- BL1's clock routine (`dump.bin @ 0x10001cf0`) programs `MPLL_CON0 = (mult << 10) | 1`; the stock high-bin boot uses multiplier 6 (~260 MHz) with `CLK_CONDA |= 0x9100`, `CLK_CONDH = 0xDA12`, `CLK_CONDC = 0xB621`. The low-bin path (multiplier 5) ends at the same `0xB621` bus divider.
- `cpu_apply_mpll()` drops `CLK_CONDC` to `0x8008` (26 MHz XTAL) before relocking the PLL, then restores the divider. It must execute from SRAM: `gpt4_wait_ticks()`, `cpu_apply_mpll()` and `cpu_measure_mhz()` are `.ramfunc`, so no SPI-NOR/XIP fetch happens while the bus clock changes (the previous out-of-line `gpt4_wait_ticks` was reached through a veneer into flash).
- Boot default is multiplier **8** (`o4`), validated on hardware. Because `8 << 10` uses bit 13 (outside the `[12:10]` field BL1 drives), `cpu_boot_clock()` proves the setting at every boot: it measures the candidate, then the stock multiplier, and keeps whichever is faster, so a board whose PLL ignores the extra bit falls back to the stock clock automatically. If even that does not come up (PLL disable bit set or < 100 MHz), it falls back to `o0` (26 MHz XTAL). Build with `-DCPU_BOOT_MPLL_MULT=0` or `=6` to skip the OC probe.
- Live USB commands: `o0` = XTAL, `o1..o4` = multipliers 5..8. `o2` reproduces the stock BL1 clock; `o4` is the validated maximum. The status screen shows the measured MHz and an `OC`/`MP`/`MX` tag.
- The firmware is linked with `-flto` so the 10 KB `fw_ram.bin` window (`0x70008800..0x7000B000`) still leaves ~640 B of stack after `.data`/`.bss`.

### Resolved issue: cold SPI-NOR battery boot (`BL1` `260 MHz` handoff)

Running `fw_flash_gfh.bin` from SPI NOR (`0x00A000` -> `0x1000A5B0`) via stock `BL1` differed from `[2]` BROM SRAM boot in four ways, all verified on hardware:

1. **Battery power hold (`main.c`, verified on hardware):** ungate the PMU 26 MHz clock (`ANALOG_CG_CLR0 = ANALOG_CG_PMU_F26M`, `0xA0730010` bit4) **before** any PMU/RTC access, then `rtc_latch_power()`: `RTC_BBPU |= 0x430C` (`0xA0710000`, key `0x4300` + latch bits `0x0C`) and `RTC_WRTGR = 1` (`0xA0710074`) polling `CBUSY` (`0x0040`) until bit2 sets. The stock latch tail is also required — merely setting `BBPU` bit2 (readback `0x000D`) is **not** sufficient: the device then runs only while PWRKEY is held and dies immediately on release. Stock additionally (a) clears `RTC_PDN1` (`+0x58`) bits[3:1] and commits again, (b) writes the `POWERKEY1/2` unlock keys (`0xA357`/`0x67D2`, `+0x50`/`+0x54`), and (c) writes default `OSC32CON` (`0x040F`, `+0x4C`), each committed via `RTC_WRTGR`. Boot then **leaves** USBDL download mode (DZ09 `PMU_DisableUSBDLMode`): clear `STRUP_CON0` (`PMU+0xA80`) bit4, set `CHR_CON10` (`PMIC_CTRL10`, `+0xA28`) RST bit14 / clear SET bit15 — forcing USBDL on battery power also breaks release-hold. `STRUP_CON2` (`+0xA88`) flag select `0x0D` + enable bit8 and `PMIC_CTRL9` (`+0xA24`) low byte `0x37` (charger-watchdog timeout 1024 s + WR) match the stock MAUI PMU helpers decoded at `0x100281a4`/`0x10028240`.
2. **Pre-init white flash (`main.c`):** `backlight_set(0u)` runs at the start of `main()` before `lcd_init()`, and `delay_ms(16)` follows `lcd_display_on()` before enabling ISINK (`4u`).
3. **AHB Cache/MPU & DMA (`boot/start.S`, `main.c`):** `BL1` configures the MT6261 AHB cache/MPU (`0xA0530000`); `reset_handler` writes `CACHE_OP = 3` and clears `CACHE_CON[1:0]` before `.data`/`.bss`. Once in `main()`, the cache is re-enabled for the XIP flash window (MPU region 1, `0x10000000-0x10200000`, attr `0x180`) and for the CPU-only framebuffer block (region 2, `.psram_fb`, 4 KB-aligned, never a DMA target); the background stays uncached so SRAM/PSRAM DMA buffers and peripheral registers remain coherent, and the SFI NOR write path invalidates the cache around erase/program. `lcd_init()` / `lcd_init_forced()` default to paced PIO rendering (`dma_dead = 1u`).
4. **`260 MHz` CPU vs `LCD_SIF` timing (`hal/lcd.c`):** `lcd_init_interface()` uses stock `132 MHz` `MPLL` SIF (`CLK_CONDH[6:4] = 0`, `0xCC34` / `0x9910`) when `MPLL` is active, and `lcd_sif_wait()` waits `32` `GPT4` ticks (`~1.23 us`) *before* toggling `LCD_SIF_CS` (and `lcd_write_rgb565()` / `lcd_read_reg()` apply it per byte).

---

## 7. Sensor & Peripheral Reverse-Engineering (`dump.bin`)

1. **`VBAT` / `AUXADC` (`0xA0790000` + `PMIC_CTRL10` + `EFUSE_AUXADC_CAL`):**
   - Stock `AUXADC` readers (`0x1002bd48`, `0x1002bd7c`, `0x1002bdd8`, `0x1003b07c`) call `0x10039154(1)` before sampling and `0x10039154(0)` after.
   - `0x10039154` calls `DclPMU_Control(..., 0x060E, 7/0)` -> `0x10004040` -> field `15` in `0x10008048` (`reg_off=+0x28`, `mask=0x0070`, `shift=4` on `0xA0700A00`), which sets **`PMIC_CTRL10` (`0xA0700A28`) bits `[6:4] = 7` (`0x0070`)** to enable the PMU AUXADC analog/mux path.
   - `0x10048f0c` / `0x10048f28` dummy-read all 5 channels `AUXADC_DAT(0..4)` both before and after setting `AUXADC_CON1 |= (1 << ch)`.
   - `0x100451b0` / `0x10045208` read `EFUSE_AUXADC_CAL` (`0xA01C0200`): bit 1 (`0x00000002`) is the valid flag, `slope_trim = ((efuse >> 10) & 0x7F) - 64`, and `offset_trim = ((efuse >> 2) & 0x3F) - 32`.
   - Verified live on hardware (`EF = 0x00010476`, `VBAT = 0x2DD..0x2E0`): raw `AUXADC_DAT(0)` is 10-bit/4x-scaled (`22400 mV` full-scale over `4096`), yielding `3988..4004 mV`.

2. **`MSDC0` / SD Card (`0xA0130000`):**
   - `0x10010656` enables **`CLK_CONDD` (`0xA001010C`) bit 0 (`|= 1`)**.
   - `0x1000e366` clears `MSDC_IOCON` bit 15 (`0x8000`), `0x10011e4c` clears `MSDC_IOCON` bits `[9:8]` (`0x0300`), `0x10010648` sets `SDC_CFG` `DTOC = 0x50` (`0x50u << 24`), `0x10010666` clears `MSDC_CFG` bits `[4:3]`, and `0x1000ec14`/`0x1000ec80` toggle `MSDC_CFG` bit 17 (`0x00020000`) as `DMAEN`.
   - Live hardware findings: `MSDC_CFG` bit 2 (`FIFOCLR`) does not self-clear and must be cleared explicitly in software. (Earlier `CMD0` timeouts were resolved by the timeout-loop and clock-gate fixes; card now initializes — CMD0–7 OK, OCR `C0FF8000`, SDHC.) Remaining failure: CMD17 never completes (`SDC_CMDSTA=0`); static pass points at the DMA-armed data phase (stock sets DMAEN bit17 before data commands) — see `docs/STOCK_RE.md` §14.2-P6. SD pinmux is GPIO31–36 mode1 (stock board table; also set by `hal/lcd.c` MODE(24)/(32) at boot).

3. **Rear Torch LED (`GPIO 1`, verified on hardware):**
   - `ISINK3` (`0xA0700C30`) is unused in `dump.bin`.
   - Although `0x1006010c` references `0x10083c59` (`GPIO 2`), hardware testing on this Lava A3 PCB verified the rear torch LED is wired to **`GPIO 1`**.

4. **Speaker / Audio (`PMU_SPK` @ `0xA0700D00` + `AFE` @ `0x82200000`):**
   - `GPIO_AUDIO_PA_PIN` is moved to `GPIO 2` so audio does not collide with the `GPIO 1` torch LED.
   - `PMU_SPK_CON0` (`0xA0700D00`): bit 0 = `SPK_EN`, `RG_SPK_VOL` = bits `[5:4]` (2-bit, 0..3). Stock PMU init (`dump.bin` @ `0x100041c0`) sets `PMU_SPK_CON3` bits 14 and 11 (`0x4800`) and `PMU_SPK_CON6` bits `[11:8] = 8` (`0x0800`); stock "speaker on" (`0x10011898`, PMU field table @ `0x10008048`) is field 58 = `CON0` bit 0 first, then field 59 = `CON7` bit 8.
   - Ordering matters: `CON3`/`CON6`/`RG_SPK_VOL` are in the switched analog domain and are only accepted after `CON0` bit 0 (`SPK_EN`) is asserted. Writing them first leaves the block unpowered and reads `0`.
   - Verified on hardware after the ordering fix (RAM image, `A`/`aud`): readback is `CON0=0x0031 CON3=0x4800 CON6=0x0800 CON7=0x0100` and the speaker is clearly audible. Earlier "writes do not stick" results were the pre-power write order, not a bus problem.
   - Keeping `SPK_EN = 1` while toggling only `CON7`/`CON3` is silent because nothing drives the `ABBA` (`0xA073xxxx`) / `AFE` audio DAC path; those registers configure the amp, they do not generate a tone.
   - UI integration: `audio_click()` on key press, `audio_notify()` on charger plug/unplug, `audio_chime()` from `aud`; all skipped when `g_cfg.profile == 1` (silent) and the amp is muted when the screen sleeps. RAM image keeps a compact `A`/`aud` ping because it does not link `audio.c`.
   - The MT6261 has no usable "tone generator" register block: key/ring tones are PCM produced by the media DSP and fed through the AFE DAC into the analog baseband DAC/amp. Music therefore needs the AFE downlink buffer (`0x82100000`/`0x82200000`) plus the ABB DAC/amp setup, not a simple beep register.

5. **Cold-Boot USB CDC-ACM (`0xA0900000` + `0xA09108C0`, verified on hardware):**
   - Cold-boot sequence from `brom.bin` (`0x04b0`, `0x1466..0x1518`): enable `UPLL_CON0 |= 1` (`0xA0170140`), clear `USB_PHY_CON4` bit 15 (`0xA09108C4`), set `USB_PHY_CON0` bit 11 (`0xA09108C0`), soft-reset `USB_CTRL_RSTCTRL` (`0xA090000F`: `0x80` -> `0x00`), set `USB_CTRL_POWER = 0x11` (`0xA0900001`), and enable `USB_CTRL_CON_DPPULLUP` (`0xA0900240`).
   - With `EP0` CDC-ACM enumeration (`VID 0x0E8D`, `PID 0x0003`) and `INPKTRDY` polling in `usb_flush()`, cold SPI NOR boot enumerates as `/dev/ttyACM0`.
   - **Hot replug:** the host issues a bus reset on every reconnect. `usb_bus_reset()` (`usb_serial.c`) now clears `FADDR`, flushes/re-arms **EP0 as well as EP1/EP2**, re-asserts `DPPULLUP`, and rewrites `USB_CTRL_POWER = 0x11`. A polled fallback treats "configured device with `FADDR == 0`" as a reset, so enumeration recovers even if the `INTRUSB_RESET` bit is missed between polls. `SUSPEND` parks TX and `RESUME` re-arms it.
   - **Host side matters too:** once the device re-enumerates, Linux re-binds `cdc_acm`, so `serial_mon.py` used to sit forever waiting for a "detached" interface. It now detaches the kernel driver itself on reattach (`connect()`), distinguishes real unplug (`UsbGone`) from I/O errors, and reconnects automatically.
   - Battery-only boot no longer waits the 500 ms enumeration timeout; the wait now only runs when `USB_CTRL_FADDR != 0` or `PMU_CHRDET()` reports USB power.

6. **Charger Detection (`PMU_CHR_CON0` @ `0xA0700A00`, verified in `dump.bin` & hardware):**
   - Disassembly at `0x10004c44` confirms `RGS_CHRDET` is **`PMU_CHR_CON0` bit 5 (`1u << 5`)**, whereas `PMU_CHR_CON5` (`0xA0700A14`) bit 10 reads `0` (`0x7111`) during USB charging.
   - `main.c` polls `PMU_CHRDET()` and `USB_CTRL_FADDR` on every loop iteration so the status-bar charging bolt (`ui_frame.c`) updates immediately rather than waiting for the 2-second `VBAT` ADC poll.

---

## 8. Memory Map: 4 MB PSRAM at `0x00000000`

The MT6261 exposes up to 4 MB of on-die PSRAM in the `0x00000000` window, selected by
the boot-engine remap register `EMI_REMAP` (`SFI_REMAP` `0xA0510000`, low two bits):
`0` = boot jump code, `2` = flash bank 0 / RAM bank 1, `3` = flash bank 1 / RAM bank 0
(the `MR_FB1RB0` layout the stock firmware runs in). Flash and RAM are two address banks;
mode 3 puts flash at `0x10000000` and RAM at `0x00000000`, which is where this firmware's
flash image also executes from. The BROM leaves mode `0` (boot jump code at `0x0`) behind
after boot.

Evidence from the BROM disassembly ([`RuslanZS/MT6261_BootROM`](https://github.com/RuslanZS/MT6261_BootROM))
and from `dump.bin` (this exact phone, so it is not an assumption from another model):

- The BROM's RAM test at `0xFFF07380` saves `EMI_REMAP`, writes `3`, stores
  `0x5A5A5A5A` at `0x00000000`/`0x00000004`, then restores the mode — proof that mode 3
  is what makes `0x0` writable RAM.
- The stock application reset code at `0x1000a6a0` copies its 128-byte vector table
  **to `0x00000000`**, so bank 0 is writable RAM while the app runs.
- At `0x1000a714` it loads `0x003FB000` and calls `0x1000b478`, which copies 128 bytes
  there — i.e. `4 MB − 20 KB`, the top of the RAM. The top 20 KB is reserved (modem /
  staging area), so firmware scratch space is `0x00000000..0x003FAFFF`.
- The flash image keeps its own copy at `0x10000000`, confirming the bank mirror.

This firmware currently uses only the 10 KB on-chip SRAM window
(`0x70008800`..`0x7000B000`) and never touches bank 0. A 128×160 RGB565 framebuffer is
40 KB, so the PSRAM is large enough for full-frame composition and LCD DMA output without
disturbing the existing band renderer.

`hal/irq.c`'s `irq_init()` performs the remap (`EMI_REMAP` read-modify-write to mode 3)
before installing the exception vector table at `0x0`; it **is called** at
boot in the default scheduler flash build (`main.c`, under
`ENABLE_SCHEDULER`); the superloop fallback build does not call it. The BROM leaves mode `0` (boot jump code) at
`0x0`, so a plain read reports `0` and no PSRAM — that is expected, not a failure. A
`psram_probe` diagnostic (save remap, switch to 3, read/write-test `0x100000`/`0x200000`/
`0x300000`, restore) previously confirmed 4 MB writable at `0x0` (`PSRAM 3>3 3/3 1`).
See §10.3 for the remap semantics and the full address-space overview.

---

## 9. Corrections from full-stock RE (2026-12-08, see `STOCK_RE.md` §4.3)

Verified against stock disassembly by the power/clock agent; **do not
revert to the older claims** without hardware tests:

1. **`0x37` tail write**: `MAUI:0x100281A4` writes `0x37` to
   **ABIST_CON1 (`0xA0700024`)**, not `PMIC_CTRL9 (0xA0700A24)` as §6.1
   above (and our `rtc_latch_power`) does. Boot works on HW with the
   current write; test writing `0x37` to `0xA0700024` additionally/
   instead before changing the proven sequence.
2. **Charger WDT timeout**: stock PMU init sets `CHR_CON9.TD=3`
   (32 s per DZ09 table), not 1024 s/TD=7.
3. **OSC32CON**: no stock write of constant `0x040F` exists; setter
   `0x10028CC0` writes `0x1A57` → `0x2B68` → data. Our `0x040F` write
   is DZ09-default, unverified in stock.
4. **Clock-gate comments**: `SET` = gate **off**, `CLR` = gate **on**
   (`mt6261.h` comments inverted; addresses correct).
5. **VBAT math**: stock uses efuse-calibrated doubles on 12-bit DAT
   (scale `28000000.0`); DZ09 `5600*adc/0x3FF` and our integer form
   are approximations.
6. **WDT width**: MAUI MODE/LENGTH accesses are 16-bit; the 32-bit
   `(mode|0x2200)&~1` idiom is BROM/BL1 only.
7. **`PWM_BASE 0xA0120000` is the I2C controller** on MT6261 (no PWM
   writes exist in stock at any base); vibrator = PMU VIBR LDO
   (`0xA07001B0` bit11 SS_BYPASS at init).
8. **Ack helper**: `0x1003FE9C` writes EOIOH (ack), it is not Enable
   (`0x10040A28` MASK_CLR is). Stock `SetSensitivity(code,0)` writes
   SENS_SET (level) at almost all sites.

---

## 10. Memory & flash map (ex-`FLASH_MAP.md`, folded 2026-12-13)

All offsets and headers below were verified against a full 4 MB (`0x400000` bytes) SPI NOR dump (`dump.bin`) and 64 KB internal BootROM (`brom.bin`), and cross-checked against the [MT6261 BootROM disassembly](https://github.com/RuslanZS/MT6261_BootROM) (`Memory Map.txt` plus its own code).

### 10.0 Address Space at a Glance

| Range | Size | Contents |
|---|---|---|
| `0x00000000`–`0x0FFFFFFF` | 256 MB window | PSRAM window (4 MB on-die RAM, mirrored at 8 MB offsets); **only visible when `EMI_REMAP` selects bank 0** — see §10.3 |
| `0x10000000`–`0x1FFFFFFF` | 256 MB window | SPI NOR flash, XIP (chip is 4 MB, `0x10000000`–`0x103FFFFF`) |
| `0x70000000`–`0x7000CFFF` | 52 KB | On-chip SRAM (BROM map; our usable window ends at `0x7000B000`) |
| `0x80000000`–`0x80000008` | 8 B | Chip config block (mirror at `0xA0000000`) |
| `0x82000000`–`0x82CFFFFF` | ~13 MB | Modem/DSP system: DP RAM `0x82200000`, AFE `0x82CD0000` |
| `0x83000000`–`0x830FFFFF` | 1 MB | Modem peripherals (TDMA, FCS, GPRS cipher, BSI, BPI) |
| `0xA0000000`–`0xA0FFFFFF` | 16 MB | Peripheral registers (see [HARDWARE_NOTES.md](HARDWARE_NOTES.md) section 1) |
| `0xFFF00000`–`0xFFFFFFFF` | 64 KB | Boot ROM, mirrored every 64 KB |

### 10.1 SPI NOR Flash Layout (`Winbond 0xef7016`, 4 MB)

Physical flash maps into CPU XIP address space starting at `0x10000000`.

| Flash Offset | End Offset | XIP Address | Region / Contents | Notes |
|---|---|---|---|---|
| `0x000000` | `0x000800` | `0x10000000` | `SF_BOOT` | Serial flash boot header (keep untouched) |
| `0x000800` | `0x002800` | `0x10000800` | `BL1` (GFH `sig=1`) | Signed 1st-stage bootloader; loads to `0x70006000` |
| `0x002800` | `0x00A000` | `0x10002800` | `EXT_BOOTLOADER` (GFH `sig=1`) | Signed 2nd-stage bootloader; XIP at `0x10002800` |
| `0x00A000` | `0x00A5B0` | `0x1000A000` | Main MAUI `GFH` Header (`sig=0`) | **Unsigned** (`sig_type=0`); `load_addr=0x1000A000`, `jump_off=0x5B0` |
| `0x00A5B0` | `0x0C2FDC` | `0x1000A5B0` | Stock Primary MAUI ROM | ARM vector table entry at `0x1000A5B0` (`custom firmware entry`) |
| `0x0C33DC` | `0x2B478C` | `0x100C33DC` | Secondary MAUI / ALICE | Nested GFH at `0x0C33DC`; `DCMGBODY` (`0x16CC20`), `ALICE_2` (`0x17F5E0`). `0x0C3428` is a length-prefixed data-chunk header, **not** an ASCII `ZIMAGE` tag (that string is absent from the dump). |
| `0x2B4800` | `0x2B5000` | `0x102B4800` | `LAVAMOD2` | Vendor data / jump stub |
| `0x2B5000` | `0x300000` | `0x102B5000` | FTL / FAT12 / `NVRAM` | Contains `NVD_IMEI` (`0x2BDC40`), `CALIBRAT` (`0x2BDC60`), backup at `0x2FE000` |
| `0x300000` | `0x400000` | `0x10300000` | Empty Tail (1 MB) | Erased (`0xFF`) in stock dump |

#### Safe Custom Firmware Slot
- **Allowed write range:** `0x00A000` – `0x2B5000` (`0x2AB000` bytes / ~2.67 MB), sector-aligned (`4 KB`).
- **Protected regions (never erase/overwrite):**
  - `0x000000` – `0x00A000` (signed bootloaders — modifying these bricks USB/cold boot unless resigned)
  - `0x2B5000` – `0x300000` (unique radio calibration & `NVD_IMEI`)

#### Unsigned GFH Header Patch (`boot/mk_gfh.py`)
`EXT_BOOTLOADER` validates the main ROM GFH header at `0x1000A000` without checking a signature (`sig_type=0`):
- `0x00`: `"MMM\x01"` + GFH `FILE_INFO` (`"FILE_INFO"` at `0x08`)
- `0x1B`: `sig_type = 0x00` (u8; `0x17` is the top byte of `file_ver` — older docs said `0x17` by coincidence of values, see `STOCK_RE.md` §2)
- `0x1C`: `load_addr = 0x1000A000` (little-endian `uint32`)
- `0x20`: `file_len` (little-endian `uint32`, total bytes including `0x5B0`-byte header)
- `0x28`: `offset = 0x5B0`; `0x30`: `jump_offset = 0x5B0` (both must be set)
- Execution starts at `0x1000A000 + 0x5B0 = 0x1000A5B0` (`load + jump_offset@+0x30`).

---

### 10.2 On-Chip SYSRAM Map (`0x70000000–0x7000B000`)

Observed in `brom.bin` vector/boundary table (`0x0020–0x0034`, `0x81EC–0x81F0`):

| Address Range | Purpose in BROM / Bare-Metal |
|---|---|
| `0x70000000` – `0x70005FFF` | Internal BROM runtime state, USB buffers (`0x700040xx`), stack (`0x70002xxx`/`0x70004xxx`) |
| `0x70006000` – `0x70007FFF` | Stock `BL1` load region (`EXT_BOOTLOADER` / `fernly` loader area) |
| `0x70008000` – `0x70008340` | `mediatek_flash` `simple_da` (`payload.bin`) |
| `0x70008800` – `0x7000AFFF` | `fw_ram.bin` load + `.data` + `.bss` + stack (`_stack_top = 0x7000B000`, 10 KB) |

> **Important:** `brom.bin` sets the upper SYSRAM boundary at `0x7000B000` (unlike MT6260's `0x7000C000`). Do not place `_stack_top` above `0x7000B000`.

---

### 10.3 PSRAM Window & Boot-Engine Remap (`0xA0510000`)

The MT6261 has two address banks selected by `EMI_REMAP`, a 16-bit register at
`0xA0510000` ("boot configuration block", same base we call `SFI_REMAP`):

| Value | Meaning |
|---|---|
| `0` | Boot jump code at `0x0` (what the BROM leaves behind) |
| `2` | Flash in bank 0, RAM in bank 1 |
| `3` | **Flash in bank 1 (`0x10000000`), RAM/PSRAM in bank 0 (`0x00000000`)** |

Evidence:

- The BROM's own RAM test at `0xFFF07380` saves `EMI_REMAP`, writes `3`, stores
  `0x5A5A5A5A` at `0x00000000`/`0x00000004`, then restores the saved mode. Mode 3 is
  therefore what makes `0x0` writable RAM.
- Stock app reset (`dump.bin @ 0x1000A6A0`) copies its 128-byte vector table to
  `0x00000000` and stages a table at `0x003FB000` (4 MB − 20 KB), so the stock app runs
  in mode 3.
- The flash image keeps its copy at `0x10000000`, confirming the bank mirror.

Implications for our firmware:

- The BROM leaves mode `0`, so a plain read of `EMI_REMAP` returns `0` and `0x0` is
  boot code, not RAM. This is why the first `R` probe printed `PSRAM r=0 0/3`.
- `hal/irq.c`'s `irq_init()` sets `EMI_REMAP = 3` (read-modify-write) before installing
  the vector table at `0x0`, matching the stock app. It **is called** at
  boot in the default scheduler flash build (`main.c`, under
  `ENABLE_SCHEDULER`); the superloop fallback build does not call it.
  Flash stays at `0x10000000` either way.
- A `psram_probe` diagnostic (save mode, switch to 3, read/write-test one word at
  `0x100000`/`0x200000`/`0x300000`, restore) previously confirmed 4 MB writable at
  `0x0`: `PSRAM 3>3 3/3 1`.
- Writable PSRAM is assumed to be `0x00000000`–`0x003FAFFF` (top 20 KB belongs to the
  modem/staging area). A 128×160 RGB565 framebuffer is 40 KB, so the window is large
  enough for full-frame composition plus LCD DMA output.
