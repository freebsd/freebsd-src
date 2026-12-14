/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2024 Strahinja Stanisic <strajabot@FreeBSD.org>
 */

#include <machine/asm.h>

/*
 * a0 - const char *s
 * a1 - size_t maxlen;
 */
ENTRY(strnlen)
	/*
	 * a0 - const char *s;
	 * a1 - size_t maxlen;
	 * a2 - const uint64_t *ptr;
	 * a3 - uint64_t iter;
	 * a4 - const uint64_t *end_align;
	 * a5 - uint64_t iter2;
	 * t0 - 0x0101010101010101;
	 * t1 - 0x8080808080808080;
	 */
	beqz a1, .Lnot_found

	/* Align s down to 8 bytes and start the first load early. */
	andi a2, a0, ~0b111
	slli t2, a0, 3
	ld a3, (a2)
	li t0, 0x01010101
	slli t1, t0, 32
	or t0, t0, t1
	sll t2, t0, t2
	slli t1, t0, 7
	xor t2, t2, t0			/* 0x01 in bytes before s */

	/* Mask bytes before s and check the first word. */
	or a3, a3, t2
	not t2, a3
	sub a3, a3, t0
	and t2, t2, t1
	and a3, a3, t2
	bnez a3, .Lfind_zero

	addi a2, a2, 8
	sub t2, a2, a0			/* bytes checked so far (1..8) */
	bleu a1, t2, .Lnot_found

	/*
	 * Probe the second word before computing end_align.  This keeps short
	 * strings crossing an 8-byte boundary fast and allows aligning ptr down
	 * to 16 bytes without an unpredictable alignment branch.
	 */
	ld a3, (a2)
	not t2, a3
	sub a3, a3, t0
	and t2, t2, t1
	and a3, a3, t2
	bnez a3, .Lfind_zero

	addi a2, a2, 8
	sub t2, a2, a0			/* bytes checked so far (9..16) */
	bleu a1, t2, .Lnot_found

	/* end_align = (s + maxlen + 15) & ~0b1111 (clamped to 0 on overflow) */
	add a4, a0, a1
	sltu t2, a0, a4
	andi a2, a2, ~0b1111
	neg t2, t2
	and a4, a4, t2
	addi a4, a4, 15
	andi a4, a4, ~0b1111

.Lloop:
	ld a3, (a2)
	ld a5, 8(a2)

	/* Combined has_zero across both 8-byte words. */
	not t2, a3
	not t3, a5
	sub a3, a3, t0
	sub a5, a5, t0
	and a3, a3, t2
	and a5, a5, t3
	or t2, a3, a5
	and t2, t2, t1
	bnez t2, .Lfound_pair

	addi a2, a2, 16
	bne a2, a4, .Lloop

.Lnot_found:
	mv a0, a1
	ret

.Lfound_pair:
	and a3, a3, t1
	bnez a3, .Lfind_zero
	and a3, a5, t1
	addi a2, a2, 8

.Lfind_zero:
	/*
	 * Lowest set bit of a3 is at 8*k + 7 where k is the first zero byte.
	 * (a3 ^ (a3 - 1)) & t0 puts 0x01 in bytes 0..k; multiplying by t0
	 * sums them into byte 7 as k + 1.
	 */
	addi t2, a3, -1
	sub a2, a2, a0
	xor a3, a3, t2
	addi a2, a2, -1
	and a3, a3, t0
	mul a3, a3, t0
	srli a3, a3, 56

	/* zero_idx = (ptr - s - 1) + (k + 1) */
	add a2, a2, a3

	/* min(zero_idx, maxlen) */
	sltu t1, a2, a1
	sub a2, a2, a1
	neg t1, t1
	and a2, a2, t1
	add a0, a1, a2
	ret
END(strnlen)
