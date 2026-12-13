// A frame for one instruction, copied into a JIT page by interp.c, which writes the instruction into slot 0.
// x0 = struct state { uint64_t x[31]; uint64_t nzcv; uint8_t v[32][16]; }: every register but x18 (the platform's)
// and SP is loaded from it before the instruction and stored back after it. Slot 1 is "movz x16, #0xaaaa", so a
// branch to +8 can be told from one to +4 (or none).
	.text
	.globl	_stub_start, _stub_slot, _stub_end
	.p2align 2
_stub_start:
	sub	sp, sp, #176
	stp	x19, x20, [sp, #0]
	stp	x21, x22, [sp, #16]
	stp	x23, x24, [sp, #32]
	stp	x25, x26, [sp, #48]
	stp	x27, x28, [sp, #64]
	stp	x29, x30, [sp, #80]
	stp	d8, d9, [sp, #96]
	stp	d10, d11, [sp, #112]
	stp	d12, d13, [sp, #128]
	stp	d14, d15, [sp, #144]
	str	x0, [sp, #160]
	add	x1, x0, #256
	ld1	{v0.16b, v1.16b, v2.16b, v3.16b}, [x1], #64
	ld1	{v4.16b, v5.16b, v6.16b, v7.16b}, [x1], #64
	ld1	{v8.16b, v9.16b, v10.16b, v11.16b}, [x1], #64
	ld1	{v12.16b, v13.16b, v14.16b, v15.16b}, [x1], #64
	ld1	{v16.16b, v17.16b, v18.16b, v19.16b}, [x1], #64
	ld1	{v20.16b, v21.16b, v22.16b, v23.16b}, [x1], #64
	ld1	{v24.16b, v25.16b, v26.16b, v27.16b}, [x1], #64
	ld1	{v28.16b, v29.16b, v30.16b, v31.16b}, [x1], #64
	ldr	x1, [x0, #248]
	msr	nzcv, x1
	ldp	x2, x3, [x0, #16]
	ldp	x4, x5, [x0, #32]
	ldp	x6, x7, [x0, #48]
	ldp	x8, x9, [x0, #64]
	ldp	x10, x11, [x0, #80]
	ldp	x12, x13, [x0, #96]
	ldp	x14, x15, [x0, #112]
	ldp	x16, x17, [x0, #128]
	ldp	x19, x20, [x0, #152]
	ldp	x21, x22, [x0, #168]
	ldp	x23, x24, [x0, #184]
	ldp	x25, x26, [x0, #200]
	ldp	x27, x28, [x0, #216]
	ldp	x29, x30, [x0, #232]
	ldp	x0, x1, [x0]
_stub_slot:
	nop
	movz	x16, #0xaaaa
	stp	x0, x1, [sp, #-16]!
	ldr	x0, [sp, #176]
	stp	x2, x3, [x0, #16]
	stp	x4, x5, [x0, #32]
	stp	x6, x7, [x0, #48]
	stp	x8, x9, [x0, #64]
	stp	x10, x11, [x0, #80]
	stp	x12, x13, [x0, #96]
	stp	x14, x15, [x0, #112]
	stp	x16, x17, [x0, #128]
	stp	x19, x20, [x0, #152]
	stp	x21, x22, [x0, #168]
	stp	x23, x24, [x0, #184]
	stp	x25, x26, [x0, #200]
	stp	x27, x28, [x0, #216]
	stp	x29, x30, [x0, #232]
	ldp	x2, x3, [sp], #16
	stp	x2, x3, [x0]
	mrs	x1, nzcv
	str	x1, [x0, #248]
	add	x1, x0, #256
	st1	{v0.16b, v1.16b, v2.16b, v3.16b}, [x1], #64
	st1	{v4.16b, v5.16b, v6.16b, v7.16b}, [x1], #64
	st1	{v8.16b, v9.16b, v10.16b, v11.16b}, [x1], #64
	st1	{v12.16b, v13.16b, v14.16b, v15.16b}, [x1], #64
	st1	{v16.16b, v17.16b, v18.16b, v19.16b}, [x1], #64
	st1	{v20.16b, v21.16b, v22.16b, v23.16b}, [x1], #64
	st1	{v24.16b, v25.16b, v26.16b, v27.16b}, [x1], #64
	st1	{v28.16b, v29.16b, v30.16b, v31.16b}, [x1], #64
	ldp	x19, x20, [sp, #0]
	ldp	x21, x22, [sp, #16]
	ldp	x23, x24, [sp, #32]
	ldp	x25, x26, [sp, #48]
	ldp	x27, x28, [sp, #64]
	ldp	x29, x30, [sp, #80]
	ldp	d8, d9, [sp, #96]
	ldp	d10, d11, [sp, #112]
	ldp	d12, d13, [sp, #128]
	ldp	d14, d15, [sp, #144]
	add	sp, sp, #176
	ret
_stub_end:
