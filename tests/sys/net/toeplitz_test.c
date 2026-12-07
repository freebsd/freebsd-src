/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Rubicon Communications, LLC (Netgate)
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

/*
 * Tests for toeplitz_hash(), compiled from the kernel's sys/net/toeplitz.c.
 */

#include <sys/param.h>
#include <sys/endian.h>
#include <sys/mman.h>
#include <sys/socket.h>

#include <net/toeplitz.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <atf-c.h>
#include <stdint.h>
#include <unistd.h>

/*
 * The shortest key toeplitz_hash() takes: it reads the first 32 key bits
 * before it looks at the key length.
 */
#define	KEYLEN_MIN	4
#define	KEYLEN_MAX	40
#define	DATALEN_MAX	64

/*
 * The key of Microsoft's verification vectors, which is also the default
 * RSS key in sys/net/rss_config.c.
 */
static const uint8_t ms_key[KEYLEN_MAX] = {
	0x6d, 0x5a, 0x56, 0xda, 0x25, 0x5b, 0x0e, 0xc2,
	0x41, 0x67, 0x25, 0x3d, 0x43, 0xa3, 0x8f, 0xb0,
	0xd0, 0xca, 0x2b, 0xcb, 0xae, 0x7b, 0x30, 0xb4,
	0x77, 0xcb, 0x2d, 0xa3, 0x80, 0x30, 0xf2, 0x0c,
	0x6a, 0x42, 0xb7, 0x3b, 0xbe, 0xac, 0x01, 0xfa,
};

/*
 * Bit i of a byte string, most significant bit of the first byte first,
 * or 0 past its end.
 */
static u_int
bit(const uint8_t *p, u_int len, u_int i)
{
	if (i / NBBY >= len)
		return (0);
	return ((p[i / NBBY] >> (NBBY - 1 - i % NBBY)) & 1);
}

/*
 * The hash as defined: the XOR, over every input bit that is set, of the
 * 32 key bits that start at the same position.  Key bits past the end of
 * the key are 0.
 */
static uint32_t
ref_hash(u_int keylen, const uint8_t *key, u_int datalen,
    const uint8_t *data)
{
	uint32_t hash, k;
	u_int i, j;

	hash = 0;
	for (i = 0; i < datalen * NBBY; i++) {
		if (bit(data, datalen, i) == 0)
			continue;
		k = 0;
		for (j = 0; j < 32; j++)
			k = (k << 1) | bit(key, keylen, i + j);
		hash ^= k;
	}
	return (hash);
}

/*
 * A fixed pseudo-random sequence, so that a failure can be reproduced.
 * Each test case runs in a process of its own and starts it anew.
 */
static void
fill(uint8_t *p, size_t len)
{
	static uint64_t x = 0x9e3779b97f4a7c15;

	while (len-- > 0) {
		x ^= x << 13;
		x ^= x >> 7;
		x ^= x << 17;
		*p++ = x >> 32;
	}
}

/*
 * Map a page with an inaccessible page after it and return the end of the
 * first one: bytes placed right before it cannot be read past.
 */
static uint8_t *
guard_page(void)
{
	size_t pagesz;
	uint8_t *p;

	pagesz = getpagesize();
	p = mmap(NULL, 2 * pagesz, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	ATF_REQUIRE(p != MAP_FAILED);
	ATF_REQUIRE(mprotect(p + pagesz, pagesz, PROT_NONE) == 0);
	return (p + pagesz);
}

/*
 * One of Microsoft's verification vectors: the hash of the source and
 * destination addresses, then of those and the source and destination
 * ports.
 */
static void
check_vector(int af, const char *src, const char *dst, uint16_t sport,
    uint16_t dport, uint32_t hash2, uint32_t hash4)
{
	uint8_t data[2 * sizeof(struct in6_addr) + 2 * sizeof(uint16_t)];
	uint32_t hash;
	u_int alen;

	alen = af == AF_INET ? sizeof(struct in_addr) :
	    sizeof(struct in6_addr);
	ATF_REQUIRE(inet_pton(af, src, data) == 1);
	ATF_REQUIRE(inet_pton(af, dst, data + alen) == 1);
	be16enc(data + 2 * alen, sport);
	be16enc(data + 2 * alen + 2, dport);

	hash = toeplitz_hash(sizeof(ms_key), ms_key, 2 * alen, data);
	ATF_CHECK_MSG(hash == hash2, "%s %s: 0x%08x, expected 0x%08x",
	    src, dst, hash, hash2);
	hash = toeplitz_hash(sizeof(ms_key), ms_key, 2 * alen + 4, data);
	ATF_CHECK_MSG(hash == hash4, "%s %s %u %u: 0x%08x, expected 0x%08x",
	    src, dst, sport, dport, hash, hash4);
}

/* "Verifying the RSS Hash Calculation", Microsoft NDIS documentation. */
ATF_TC_WITHOUT_HEAD(vectors_ipv4);
ATF_TC_BODY(vectors_ipv4, tc)
{
	check_vector(AF_INET, "66.9.149.187", "161.142.100.80", 2794, 1766,
	    0x323e8fc2, 0x51ccc178);
	check_vector(AF_INET, "199.92.111.2", "65.69.140.83", 14230, 4739,
	    0xd718262a, 0xc626b0ea);
	check_vector(AF_INET, "24.19.198.95", "12.22.207.184", 12898, 38024,
	    0xd2d0a5de, 0x5c2b394a);
	check_vector(AF_INET, "38.27.205.30", "209.142.163.6", 48228, 2217,
	    0x82989176, 0xafc7327f);
	check_vector(AF_INET, "153.39.163.191", "202.188.127.2", 44251, 1303,
	    0x5d1809c5, 0x10e828a2);
}

ATF_TC_WITHOUT_HEAD(vectors_ipv6);
ATF_TC_BODY(vectors_ipv6, tc)
{
	check_vector(AF_INET6, "3ffe:2501:200:1fff::7", "3ffe:2501:200:3::1",
	    2794, 1766, 0x2cc18cd5, 0x40207d3d);
	check_vector(AF_INET6, "3ffe:501:8::260:97ff:fe40:efab", "ff02::1",
	    14230, 4739, 0x0f0c461c, 0xdde51bbf);
	check_vector(AF_INET6, "3ffe:1900:4545:3:200:f8ff:fe21:67cf",
	    "fe80::200:f8ff:fe21:67cf", 44251, 38024, 0x4b61e985, 0x02d1feef);
}

/*
 * Random keys and inputs of every length, at every alignment, against
 * the definition.  The key bytes past the key length are random too, and
 * must not change the hash.
 */
ATF_TC_WITHOUT_HEAD(random);
ATF_TC_BODY(random, tc)
{
	uint8_t key[KEYLEN_MAX], buf[DATALEN_MAX + sizeof(uint64_t)];
	const uint8_t *data;
	uint32_t hash, want;
	u_int align, datalen, keylen;

	for (keylen = KEYLEN_MIN; keylen <= KEYLEN_MAX; keylen++) {
		for (datalen = 0; datalen <= DATALEN_MAX; datalen++) {
			for (align = 0; align < sizeof(uint64_t); align++) {
				fill(key, sizeof(key));
				fill(buf, sizeof(buf));
				data = buf + align;
				want = ref_hash(keylen, key, datalen, data);
				hash = toeplitz_hash(keylen, key, datalen,
				    data);
				ATF_REQUIRE_MSG(hash == want, "keylen %u "
				    "datalen %u align %u: 0x%08x, "
				    "expected 0x%08x", keylen, datalen, align,
				    hash, want);
			}
		}
	}
}

/*
 * No byte past the end of the key or the input is read: both end right
 * before an inaccessible page, and a read past them kills the test.
 */
ATF_TC_WITHOUT_HEAD(bounds);
ATF_TC_BODY(bounds, tc)
{
	uint8_t *data, *data_end, *key, *key_end;
	uint32_t hash, want;
	u_int datalen, keylen;

	key_end = guard_page();
	data_end = guard_page();
	for (keylen = KEYLEN_MIN; keylen <= KEYLEN_MAX; keylen++) {
		for (datalen = 0; datalen <= DATALEN_MAX; datalen++) {
			key = key_end - keylen;
			data = data_end - datalen;
			fill(key, keylen);
			fill(data, datalen);
			want = ref_hash(keylen, key, datalen, data);
			hash = toeplitz_hash(keylen, key, datalen, data);
			ATF_REQUIRE_MSG(hash == want,
			    "keylen %u datalen %u: 0x%08x, expected 0x%08x",
			    keylen, datalen, hash, want);
		}
	}
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, vectors_ipv4);
	ATF_TP_ADD_TC(tp, vectors_ipv6);
	ATF_TP_ADD_TC(tp, random);
	ATF_TP_ADD_TC(tp, bounds);

	return (atf_no_error());
}
