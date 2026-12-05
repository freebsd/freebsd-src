/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2024 Mark Johnston <markj@FreeBSD.org>
 */

#include <sys/systm.h>
#include <sys/sdt.h>

#include <machine/md_var.h>

/*
 * Return true if we can overwrite a nop at "patchpoint" with a jump to the
 * target address.
 */
bool
sdt_tracepoint_valid(uintptr_t patchpoint, uintptr_t target)
{
	intptr_t offset;

	if (patchpoint == target ||
	    (patchpoint & 3) != 0 || (target & 3) != 0)
		return (false);
	offset = target - patchpoint;
	/* The LI field of "b" holds 24 bits, in units of 4 bytes. */
	if (offset < -(1 << 25) || offset >= (1 << 25))
		return (false);
	return (true);
}

/*
 * Overwrite the copy of _SDT_ASM_PATCH_INSTR at the tracepoint with a jump to
 * the target address.
 */
void
sdt_tracepoint_patch(uintptr_t patchpoint, uintptr_t target)
{
	uint32_t instr;

	KASSERT(sdt_tracepoint_valid(patchpoint, target),
	    ("%s: invalid tracepoint %#jx -> %#jx",
	    __func__, (uintmax_t)patchpoint, (uintmax_t)target));

	instr = ((target - patchpoint) & 0x03fffffcul) | 0x48000000;
	memcpy((void *)patchpoint, &instr, sizeof(instr));
	__syncicache((void *)patchpoint, sizeof(instr));
}

/*
 * Overwrite the patchpoint with a nop instruction.
 */
void
sdt_tracepoint_restore(uintptr_t patchpoint)
{
	uint32_t instr;

	instr = 0x60000000;
	memcpy((void *)patchpoint, &instr, sizeof(instr));
	__syncicache((void *)patchpoint, sizeof(instr));
}
