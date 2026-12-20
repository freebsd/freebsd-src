/*-
 * Copyright (c) 2024 Robert Clausecker <fuz@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <elf.h>
#include <machine/ifunc.h>
#include <sha.h>

extern void _libmd_sha1block_scalar(SHA1_CTX *, const void *, size_t);
extern void _libmd_sha1block_sha1(SHA1_CTX *, const void *, size_t);

DEFINE_UIFUNC(, void, sha1_block, (SHA1_CTX *, const void *, size_t))
{
	if (at_hwcap & HWCAP_SHA1)
		return (_libmd_sha1block_sha1);
	else
		return (_libmd_sha1block_scalar);
}
