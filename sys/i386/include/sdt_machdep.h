/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2024 Mark Johnston <markj@FreeBSD.org>
 */

#ifndef _SYS_SDT_MACHDEP_H_
#define	_SYS_SDT_MACHDEP_H_

/*
 * A five-byte no-op, "leal %ds:0(%esi,%eiz,1), %esi".  It must be a single
 * instruction, and must match sdt_nop in sdt_machdep.c.  The multi-byte NOP
 * (0f 1f) is not used because not every supported CPU has it.
 */
#define	_SDT_ASM_PATCH_INSTR		".byte 0x3e, 0x8d, 0x74, 0x26, 0x00"

/*
 * Work around an apparent clang bug or limitation which prevents the use of the
 * "i" (immediate) constraint with the probe structure.
 */
#define	_SDT_ASM_PROBE_CONSTRAINT	"Ws"
#define	_SDT_ASM_PROBE_OPERAND		"p"

#endif
