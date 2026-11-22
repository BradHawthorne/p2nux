/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 Brad Hawthorne */
/*
 * The board's program startup, in place of a C library's: the entry the kernel jumps to.
 *
 * At entry (Linux's binfmt_elf_fdpic and ELF_FDPIC_PLAT_INIT): sp points at argc, then argv's pointers and a null,
 * envp's and a null, then the auxiliary vector; r7 holds the program's loadmap; r8 (an interpreter's loadmap) and
 * r9 (PT_DYNAMIC) are 0 for a static program. The program is relocated (start.c, fixup.h), r9 takes the GOT, and
 * p2_start_main (start.c) runs main(argc, argv, envp) on an 8-byte aligned stack; its return is the exit status.
 *
 * .rofixup is in the read-only segment with this code, so its bounds are found from the pc: no fixup names them.
 * The kernel clears the bss itself.
 */
	.syntax unified
	.thumb
	.section .text._start, "ax", %progbits
	.global	_start
	.type	_start, %function
	.thumb_func
_start:
	mov	r4, sp			@ argc, argv, envp, auxv: kept for main
	mov	r0, r7			@ the loadmap
	ldr	r1, .Llist
.Lp1:	add	r1, pc
	ldr	r2, .Lend
.Lp2:	add	r2, pc
	bic	r3, r4, #7
	mov	sp, r3
	bl	p2_start_fixup		@ r0: the GOT
	mov	r9, r0
	ldr	r0, [r4]		@ argc
	adds	r1, r4, #4		@ argv
	add	r2, r1, r0, lsl #2
	adds	r2, #4			@ envp, past argv's null
	bl	p2_start_main		@ environ, then main, then its exit
	.align	2
.Llist:	.word	__ROFIXUP_LIST__ - (.Lp1 + 4)
.Lend:	.word	__ROFIXUP_END__ - (.Lp2 + 4)
	.size	_start, . - _start
