/* Freestanding memcpy/memset/memmove in ARM asm.
 * C definitions get discarded by GCC LTO (treated as provided
 * builtins); assembler symbols are immune.
 * dst is saved in r12 at entry and restored to r0 on every exit
 * (audit P1-7: forward paths used to return advanced r0). */
	.arm
	.global	memcpy
	.type	memcpy, %function
/* void *memcpy(void *dst, const void *src, size_t n) */
memcpy:
	mov	r12, r0
	cmp	r2, #0
	bxeq	lr
	orr	r3, r0, r1
	tst	r3, #3
	bne	1f
0:	cmp	r2, #4
	blo	1f
	ldr	r3, [r1], #4
	str	r3, [r0], #4
	subs	r2, r2, #4
	bne	0b
	mov	r0, r12
	bx	lr
1:	ldrb	r3, [r1], #1
	strb	r3, [r0], #1
	subs	r2, r2, #1
	bne	1b
	mov	r0, r12
	bx	lr

	.global	memset
	.type	memset, %function
/* void *memset(void *dst, int v, size_t n) */
memset:
	mov	r12, r0
	cmp	r2, #0
	bxeq	lr
	and	r1, r1, #0xFF
	tst	r0, #3
	bne	1f
	cmp	r2, #4
	blo	1f
	orr	r3, r1, r1, lsl #8
	orr	r3, r3, r3, lsl #16
0:	str	r3, [r0], #4
	sub	r2, r2, #4
	cmp	r2, #4
	bhs	0b
	cmp	r2, #0
	beq	2f
1:	strb	r1, [r0], #1
	subs	r2, r2, #1
	bne	1b
2:	mov	r0, r12
	bx	lr

	.global	memmove
	.type	memmove, %function
/* void *memmove(void *dst, const void *src, size_t n) */
memmove:
	mov	r12, r0
	cmp	r0, r1
	bxeq	lr
	bhs	2f
	cmp	r2, #0
	bxeq	lr
1:	ldrb	r3, [r1], #1
	strb	r3, [r0], #1
	subs	r2, r2, #1
	bne	1b
	mov	r0, r12
	bx	lr
2:	add	r0, r0, r2
	add	r1, r1, r2
	cmp	r2, #0
	beq	4f
3:	ldrb	r3, [r1, #-1]!
	strb	r3, [r0, #-1]!
	subs	r2, r2, #1
	bne	3b
4:	mov	r0, r12
	bx	lr
