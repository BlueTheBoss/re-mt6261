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
| `PMU` / `PMIC` | `0xA0700000` | `PMIC_CTRL9=+0xA24`, `PMIC_CTRL10=+0xA28`, `ISINK_BANK(0..3)=+0xC10..+0xC40`, `KPLED_CON0=+0xC80` |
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
- `MODE5 = 0x11011111` (`IO45` = Mode 0 GPIO OUT LOW = `PWRHOLD`; `IO40..44`, `IO46..47` = Mode 1)
- `MODE6 = 0x00221111` (`IO48..51` = Mode 1; `IO52..53` = Mode 2)

`0x10010340` / `0x10010368` also zero the four `RESEN` words at `0xA0020B00`, `0xB10`, `0xB20`, `0xB30`.

This table is what routes the keypad matrix pins to the KPD block and gives **GPIO 47** (panel strap) its pull-down: `PUPDEN1` bit 15 = 1, `PULLSEL1` bit 15 = 0. Without it the pin floats and panel detection is random. The KPD controller itself needs no explicit init (confirmed by `refs/fernly/scriptic/keypad.S`).

> **Critical Pin Warning (`GPIO 45`):** Both `EXT_BOOTLOADER` (`0x100045a4`, `0x100047d0`) and main ROM (`0x1000e122`, `0x10026440`) configure `GPIO 45` as **Mode 0 output LOW** right next to `RTC_BBPU` power control — it is **NOT** LCD reset (`LCD_RSTB` register `0xA0450010` handles reset, as seen at `0x1002d014`).

---

## 3. Serial LCD Findings (`dump.bin`)

1. **SIF Wait Barrier (do not poll `LCD_STA & 0x01`):**
   Stock ROM routines (`0x100255c0`, `0x10029302`, `0x1002cf28`) never spin on `LCD_STA & 0x01` between PIO byte writes to `LCD_SIF_CMD` (`0xA0450F80`) / `LCD_SIF_DATA` (`0xA0450F90`). Instead they clear `LCD_SIF_CS` (`0xA0450028`) bits `[2:0]` and read-write `LCD_SIF_CS` back.
2. **Pad Drive Current:**
   Both `init_lcd_interface_GC9106` (`0x10022d70`) and `init_lcd_interface_ST7735S` (`0x10022e58`) call `0x10028298(3)` to set `GPIO_DRV1` (`0xA0020810`) bits `[10:8] = 3`.
3. **Panel ID Read (`0x10029714`, `LCM_ID_Validation`):**
   Clears bit 24 of `LCD_SIF_CS`, clears bit 0 of `0xA045002C`, writes `0x04` to `LCD_SIF_CMD`, sets `LCD_SIF_CS |= 1`, performs a dummy 16-bit read from `0xA0450F90`, reads 2 ID bytes (`0x89F0` check for `ST7735S`, vs `GC9106`), and restores bit 24 / bit 0.

---

## 4. PMU Backlight & Keep-Alive

- **No-Battery / USB Keep-Alive (`fernly/main.c`):**
  - `PMIC_CTRL10` (`0xA0700A28`) = `0x8000` (USBDL mode)
  - `PMIC_CTRL9` (`0xA0700A24`) = `0x0002` (disable battery watchdog)
- **LCD Backlight ISINK Banks (`fernly/include/fernvale-bl.h`):**
  - Banks 0..3 live at `0xA0700C10`, `0xA0700C20`, `0xA0700C30`, `0xA0700C40`.
  - Writing `((level & 0x7) << 4) | 0x03` enables current sink (`0x03` = `MODE` + `EN`, bits `[6:4]` = brightness step).
- **Keypad Backlight LED (`fernly/include/fernvale-kbd.h`):**
  - `PMU_KPLED_CON0` (`0xA0700C80`) = `0x0003` (ON) / `0x0000` (OFF).

---

## 5. Timing (`delay_ms`)

`delay_ms()` (`firmware/include/mt6261.h`) is a busy loop. The compiler emits ~9 cycles per iteration, and the MAUI/BROM run state is ~260 MHz, so `DELAY_LOOPS_PER_MS = 29000` gives ~1 ms (the same order as `xobs/fernly`'s `_msleep`, which spins 73000 NOPs per ms). Delays are intentionally biased long: at the 26 MHz boot clock they become ~10 ms per requested ms, which is safe for the ST7735S/GC9106 120 ms `SLPOUT` and reset requirements. Re-measure and override with `-DDELAY_LOOPS_PER_MS=...` if a board runs at a different core clock.

The reset path disables the watchdog with the BootROM's 32-bit read-modify-write (`(mode | 0x2200) & ~1`) and any exception vector branches to `fault`, which writes `0x1209` to `WDT_SWRST` (`0xA003001C`) to reboot rather than spinning forever.
