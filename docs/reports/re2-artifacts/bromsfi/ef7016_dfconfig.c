/*
 * ef7016_dfconfig.c - TDFCONFIG entry for Lava A3 Winbond EF7016 (W25Q32-class)
 * for the DZ09 sf.c/sfi.c driver (DZ09 Source/Lib/MT6261/Drivers/sfi.h tag_DFCONFIG).
 *
 * Values extracted verbatim from STOCK EXT code in Lava dump.bin:
 *   - JEDEC table (10-byte entries) @ EXT VA 0x10008678 (file 0x8678),
 *     duplicated in MAUI @ VA 0x1000A234 (file 0xA234):
 *       idx0 C22536, idx1 EF4016, idx2 C22016, idx3 EF7016 *** Lava ***,
 *       idx4 C86016, idx5 C22538
 *     matcher: EXT 0x10005392 (veneer 0x100094DC), cmp bytewise len=[entry+1].
 *   - SFI config table "COMBO_MEM_SFI" @ EXT VA 0x10009A5C (file 0x9A5C),
 *     staged to SRAM 0x70005F74 by EXT scatter (pool @0x10007584/88, len 0x288):
 *       header 24B ("COMBO_MEM_SFI\0\0\0", u32 1, u32 6) + 6 entries x 0x68.
 *     configurator: EXT 0x10008B80: idx = identify(); entry = table+idx*0x68;
 *       BL 0x100097EA(0, entry+0x40)   [pre-reg sequence, stock]
 *       [0xA0140000+0x00] = [entry+0x18]  MAC_CTL
 *       [0xA0140000+0x04] = [entry+0x1C]  DIRECT_CTL
 *       [0xA0140000+0x08] = [entry+0x20]  MISC_CTL
 *       [0xA0140000+0x0C] = [entry+0x24]  MISC_CTL2
 *       [0xA0140000+0x24] = [entry+0x28]  DLY_CTL2
 *       [0xA0140000+0x28] = [entry+0x2C]  DLY_CTL3
 *       SFIO_CFG0/1/2 @0xA0010600 = (cfg & 0xFFF8FFF8) | [entry+0x30] DRIVING
 *     EF7016 is idx3 -> entry file 0x9B94, r4 = VA 0x10009BAC.
 *
 * DeviceID byte order: DZ09 SF_DevReadID reads 3 JEDEC bytes into a LE u32
 * (byte0 = LSB). Stock bytes EF 70 16 -> 0x001670EF.
 * (NOTE: 0x001760EF would be bytes EF 60 17 - transposed; do NOT use.
 *  Cross-check: DZ09's own GD25LQ64 entry 0x001760C8 = bytes C8 60 17 LE.)
 *
 * Paste into DZ09 Source/Application/Drivers/dflib.c DFConfigList[] alongside
 * the GD25LQ64 entry (keep the {0x00000000} terminator last). This file is
 * self-contained only so it can be syntax-checked standalone; in DZ09 proper,
 * drop the typedef block below and keep the two sequence arrays + entry.
 */
#include <stdint.h>
#include <stddef.h>

/* --- DZ09 mirror types (sfi.h / systypes.h) - omit when pasting into DZ09 --- */
typedef enum { false = 0, true = !false } boolean_dz09;
typedef enum tag_BSRANGE_dz { BR_4K = (1 << 0), BR_32K = (1 << 1), BR_64K = (1 << 2) } TBSRANGE_dz;
typedef struct tag_DFCONFIG_dz {
    uint32_t   DeviceID;
    char      *DeviceName;
    boolean_dz09 Address4Bytes;
    uint16_t   PageSize;
    uint32_t   TotalPages;
    TBSRANGE_dz EraseSupport;
    uint8_t   *PreInitSequence;
    uint8_t   *PostInitSequence;
    uint32_t   SFI_MAC_CTL;
    uint32_t   SFI_DIRECT_CTL;
    uint32_t   SFI_MISC_CTL;
    uint32_t   SFI_MISC_CTL2;
    uint32_t   SFI_DLY_CTL_2;
    uint32_t   SFI_DLY_CTL_3;
    uint32_t   DRIVING;
} TDFCONFIG_dz;
/* --- end mirror types --- */

/*
 * Stock sequence for idx3 (at entry+0x40, VA 0x10009BD4), stock format
 * [type][len][payload...], type1 = SPI-mode send, type3 = send with
 * DIRECT_CTL bit0 set (0x100097EA), type0 = terminator (restore bit0):
 *   [01][01][50]                          -> cmd 0x50 (volatile SR write enable)
 *   [01][03][01 02 02]                    -> cmd 0x01, SR1=0x02, SR2=0x02 (QE)
 *   [03][08][01 11 01 11 00 00 00 40]     -> cmd 0x01 + 7 bytes (verbatim stock;
 *                                          semantics beyond SR1/SR2 unclear - U)
 * Stock sends ALL entries BEFORE writing DIRECT_CTL, toggling bit0 around the
 * type3 entry. DZ09 format is [len][cmd][data...] with no per-entry mode toggle;
 * following the DZ09 GD25LQ64 precedent (its stock type3 entry C0 22 became
 * PostInit), the type1 entries go to PreInit and the type3 entry to PostInit
 * (sent after DIRECT_CTL=0xEB0B57F0 is written). Terminator byte 0x00.
 */
uint8_t EF7016PRE[]  = { 0x01, 0x50,
                         0x03, 0x01, 0x02, 0x02,
                         0x00 };
uint8_t EF7016POST[] = { 0x08, 0x01, 0x11, 0x01, 0x11, 0x00, 0x00, 0x00, 0x40,
                         0x00 };

/*
 * Field evidence (per-field):
 *  DeviceID      0x001670EF   JEDEC bytes EF 70 16 (EXT 0x10008698 / MAUI 0x1000A254), LE-packed per DZ09 SF_DevReadID
 *  DeviceName    "W25Q32-EF7016"  label only (printed by DZ09); chip is Winbond 32Mbit class
 *  Address4Bytes false        4 MiB < 16 MiB (3-byte addressing); stock DIRECT CMD1_EXTADDR bit1 = 0
 *  PageSize      256          NOR standard page (DZ09 SF_Write needs power-of-two page); not in stock table - I
 *  TotalPages    16384        4 MiB / 256 (32 Mbit, JEDEC byte3 0x16; matches 4 MiB dump.bin)
 *  EraseSupport  BR_4K|BR_32K|BR_64K  W25Q32-class commands 0x20/0x52/0xD8; not in stock table - I
 *  SFI_MAC_CTL   0x00010000   entry+0x18 @VA 0x10009BAC (bit16 RELEASE_MAC)
 *  SFI_DIRECT_CTL 0xEB0B57F0  entry+0x1C: CMD1=0xEB CMD2=0x0B CMD1dummy=5 CMD2dummy=7 mode=0xF bits3-0=0
 *  SFI_MISC_CTL  0x52F80000   entry+0x20: CS_EXT=5, NO_RELOAD(bit23)=1, bits19-22=1111
 *  SFI_MISC_CTL2 0x00000001   entry+0x24: WRAP_ACC_EN=1
 *  SFI_DLY_CTL_2 0x00000000   entry+0x28 -> SFI+0x24
 *  SFI_DLY_CTL_3 0x24000024   entry+0x2C -> SFI+0x28
 *  DRIVING       0x00020002   entry+0x30, ORed into SFIO_CFG0/1/2 masked 0xFFF8FFF8
 */
const TDFCONFIG_dz EF7016_CONFIG = {
    0x001670EF, "W25Q32-EF7016", false, 256, 16384, BR_4K | BR_32K | BR_64K,
    EF7016PRE, EF7016POST,
    0x00010000, 0xEB0B57F0, 0x52F80000, 0x00000001, 0x00000000, 0x24000024, 0x00020002
};

/* In DZ09 dflib.c the list is TDFCONFIG[]; mirror shape for standalone check: */
const TDFCONFIG_dz DFConfigList_dz[] = {
    EF7016_CONFIG,
    { 0x00000000 }
};

#ifdef EF7016_STANDALONE_TEST
#include <stdio.h>
int main(void) {
    const TDFCONFIG_dz *c = &DFConfigList_dz[0];
    printf("ID=%08X name=%s pages=%u cap=%uKiB DIRECT=%08X\n",
           c->DeviceID, c->DeviceName, c->TotalPages,
           (c->PageSize * c->TotalPages) >> 10, c->SFI_DIRECT_CTL);
    return !(c->DeviceID == 0x001670EF && c->TotalPages == 16384);
}
#endif
