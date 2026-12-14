/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2024 Strahinja Stanisic <strajabot@FreeBSD.org>
 */

#include <machine/asm.h>

        .weak   rindex
        .set    rindex, strrchr

/*
 * a0 - const char *s
 * a1 - int c
 */
ENTRY(strrchr)
	/*
	 * a0 - const uint64_t *ptr_align
	 * a1 - data / hz
	 * a2 - iter (data ^ cccccccc)
	 * a3 - temporary
	 * a4 - temporary
	 * a5 - const char[8] cccccccc
	 * a6 - save_end (ptr + 7 of last matching word, or 0 if none)
	 * a7 - save_iter
	 * t0 - const uint64_t REP8_0X01
	 * t1 - const uint64_t REP8_0X80
	 * t2 - temporary / hc
	 */
	slli t2, a0, 3
	andi a0, a0, ~0b111
	ld a3, 0(a0)			/* start first load early	*/
	li t0, 0x01010101
	andi a1, a1, 0xFF
	slli t1, t0, 32
	li a6, 0			/* no match yet			*/
	or t0, t0, t1			/* REP8_0X01			*/
	mul a5, a1, t0			/* cccccccc			*/
	sll t2, t0, t2
	slli t1, t0, 7			/* REP8_0X80			*/
	xor t2, t2, t0			/* 0x01 in bytes before s	*/
	or a1, a3, t2			/* mask bytes before s in data	*/
	xor a2, a3, a5			/* iter = data ^ cccccccc	*/
	or a2, a2, t2			/* mask bytes before s in iter	*/
	j .Lloop_entry

.Lsave:
	addi a6, a0, -1			/* ptr + 7 (always % 8 == 7)	*/
	mv a7, a2			/* save iter			*/
.Lloop:
	ld a1, 0(a0)			/* data = *ptr_align		*/
	xor a2, a1, a5			/* iter = data ^ cccccccc	*/
.Lloop_entry:
	not a3, a1
	not a4, a2
	sub a1, a1, t0
	sub t2, a2, t0
	and a1, a1, a3			/* (data - REP8_0X01) & ~data	*/
	and t2, t2, a4			/* (iter - REP8_0X01) & ~iter	*/
	or a3, a1, t2
	and a3, a3, t1			/* any NUL or c?		*/
	addi a0, a0, 8
	beqz a3, .Lloop

	and a1, a1, t1			/* NUL found?			*/
	beqz a1, .Lsave			/* if not, word matched c	*/

	/* Tail word contains NUL: keep only matches at or before first NUL. */
	addi a4, a1, -1
	and t2, t2, t1
	xor a4, a4, a1			/* 0xFF in bytes 0..first_nul	*/
	and t2, t2, a4
	beqz t2, .Lfind_char
	not a4, a4
	addi a6, a0, -1			/* ptr + 7			*/
	or a7, a2, a4			/* mask out bytes past NUL	*/

.Lfind_char:
	beqz a6, .Lno_match
	/*
	 * Exact (borrow-free) zero-byte test, smear 0s downward from the
	 * highest matching byte k, then count the 7 - k upper non-zero bytes.
	 */
	not t2, t1			/* 0x7f7f7f7f7f7f7f7f		*/
	and a1, a7, t2
	add a1, a1, t2
	or a1, a1, a7			/* bit 7 = 0 iff byte == 0	*/
	srai a2, a1, 8
	and a1, a1, a2
	srai a2, a1, 16
	and a1, a1, a2
	srai a2, a1, 32
	and a1, a1, a2			/* bit 7 = 1 in bytes k+1..7	*/
	srli a1, a1, 7
	and a1, a1, t0			/* 0x01 in bytes k+1..7		*/
	mul a1, a1, t0			/* byte 7 = 7 - k		*/
	srli a1, a1, 56			/* 7 - k			*/
	sub a0, a6, a1			/* (ptr + 7) - (7 - k)		*/
	ret

.Lno_match:
	li a0, 0
	ret
END(strrchr)
