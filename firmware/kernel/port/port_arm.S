/* Interrupt-mask helpers in pure ARM code.
 *
 * These MUST live in an ARM-mode TU: entered via normal C calls from
 * Thumb code, the CPU is in Thumb state at entry only if the symbol
 * is odd (Thumb). ARM-mode symbols here are even-addressed, so BL
 * enters ARM state correctly and `bx lr` interworks back to Thumb.
 * (Inline ".arm"-switch asm inside Thumb C functions executes
 * ARM-encoded instructions in Thumb state — garbage. That wedged
 * os_log at boot and pvPortMalloc in xTaskCreate.) */
	.arm
	.global	portSetInterruptMask
	.type	portSetInterruptMask, %function
/* uint32_t portSetInterruptMask(void): save CPSR, set I-bit, return saved. */
portSetInterruptMask:
	mrs	r0, cpsr
	mov	r1, r0
	orr	r1, r1, #0x80
	msr	cpsr_c, r1
	bx	lr

	.global	portClearInterruptMask
	.type	portClearInterruptMask, %function
/* void portClearInterruptMask(uint32_t saved_cpsr): restore ONLY I-bit (0x80), preserving mode/F/T. */
portClearInterruptMask:
	mrs	r1, cpsr
	bic	r1, r1, #0x80
	and	r0, r0, #0x80
	orr	r1, r1, r0
	msr	cpsr_c, r1
	bx	lr

	.global	portEnableInterrupts
	.type	portEnableInterrupts, %function
/* void portEnableInterrupts(void): clear I-bit. */
portEnableInterrupts:
	mrs	r0, cpsr
	bic	r0, r0, #0x80
	msr	cpsr_c, r0
	bx	lr
