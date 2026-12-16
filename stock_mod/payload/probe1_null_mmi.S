/* probe1_null_mmi.S — Tier-3 probe 1 payload (null MMI task entry).
 *
 * Linked/placed at cave VA 0x100C3000 (see ../tools/patch_tier3.py, which
 * embeds these exact bytes). Task entry arrives in Thumb state
 * (entry_ptr LSB set). The stub simply spins: Nucleus PLUS is preemptive,
 * so timer HISRs and higher-priority tasks still run; only lower-priority
 * work starves, which is acceptable for a bring-up probe. Replace with a
 * KAL recv/free loop once the inherited-queue ABI is mapped (probe 4).
 *
 * Assemble check:
 *   arm-none-eabi-gcc -march=armv5te -mthumb -nostdlib -Wl,-Ttext=0x100C3000 \
 *       probe1_null_mmi.S -o probe1.elf
 *   arm-none-eabi-objcopy -O binary probe1.elf probe1.bin   # expect: fe e7
 */
    .syntax unified
    .thumb
    .global _start
_start:
    b       .                       /* fe e7 */
