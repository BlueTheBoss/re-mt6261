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
1:	strb	r1, [r0], #1
	subs	r2, r2, #1
	bne	1b
	mov	r0, r12
	bx	lr

	.global	memmove
	.type	memmove, %function
/* void *memmove(void *dst, const void *src, size_t n) */
memmove:
	mov	r12, r0
	cmp	r0, r1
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
