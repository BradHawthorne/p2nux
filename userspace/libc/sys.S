/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The two calls C cannot make. vfork: the child runs on the parent's stack until it execs or exits, so nothing is
 * pushed between the call and its return. syscall: the number first, then up to six arguments, shifted down a
 * register (the fifth to seventh from the stack). r7 is saved in r12 or on the stack; r9 (FDPIC) is untouched.
 */
	.syntax unified
	.thumb
#include <asm/unistd.h>

	.section .text.vfork, "ax", %progbits
	.global	vfork
	.type	vfork, %function
	.thumb_func
vfork:
	mov	ip, r7
	movw	r7, #__NR_vfork
	svc	#0
	mov	r7, ip
	cmn	r0, #4096
	it	cc
	bxcc	lr
	b	p2_libc_error
	.size	vfork, . - vfork

	.section .text.syscall, "ax", %progbits
	.global	syscall
	.type	syscall, %function
	.thumb_func
syscall:
	push	{r4, r5, r6, r7}
	mov	r7, r0
	mov	r0, r1
	mov	r1, r2
	mov	r2, r3
	ldr	r3, [sp, #16]
	ldr	r4, [sp, #20]
	ldr	r5, [sp, #24]
	ldr	r6, [sp, #28]
	svc	#0
	pop	{r4, r5, r6, r7}
	cmn	r0, #4096
	it	cc
	bxcc	lr
	b	p2_libc_error
	.size	syscall, . - syscall
