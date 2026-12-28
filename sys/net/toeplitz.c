/*-
 * Copyright (c) 2010 David Malone <dwmalone@FreeBSD.org>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <sys/param.h>

#include <net/toeplitz.h>

#include <sys/systm.h>

uint32_t
toeplitz_hash(u_int keylen, const uint8_t *key, u_int datalen,
    const uint8_t *data)
{
	uint64_t window;
	uint32_t hash;
	u_int b, i, k;

	/*
	 * Each input bit adds the 32 key bits that start at its own
	 * position.  window holds the 64 key bits from the current input
	 * byte on, so those for its bit b (most significant first) are bits
	 * 32 - b to 63 - b.  Key bits past the end of the key are 0.
	 */
	window = 0;
	for (k = 0; k < sizeof(window); k++)
		window = (window << NBBY) | (k < keylen ? key[k] : 0);
	hash = 0;
	for (i = 0; i < datalen; i++) {
		for (b = 0; b < NBBY; b++)
			hash ^= (uint32_t)(window >> (32 - b)) &
			    -(uint32_t)((data[i] >> (NBBY - 1 - b)) & 1);
		k = i + sizeof(window);
		window = (window << NBBY) | (k < keylen ? key[k] : 0);
	}
	return (hash);
}
