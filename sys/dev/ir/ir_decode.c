/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>

#include <dev/ir/ir_decode.h>

#define	NEC_HDR_PULSE	9000
#define	NEC_HDR_SPACE	4500
#define	NEC_RPT_SPACE	2250
#define	NEC_BIT_PULSE	560
#define	NEC_ZERO_SPACE	560
#define	NEC_ONE_SPACE	1690
#define	NEC_BITS	32

#define	RC5_UNIT	889
#define	RC5_BITS	14

#define	RC6_UNIT	444
#define	RC6_LDR_PULSE	2666
#define	RC6_LDR_SPACE	889
#define	RC6_MCE_PREFIX	0x800f
#define	RC6_MCE_TOGGLE	0x8000

static bool
ir_near(uint32_t us, uint32_t want)
{
	uint32_t tol = want * 3 / 10 + 120;

	return (us + tol >= want && us <= want + tol);
}

static bool
ir_is(const struct ir_sample *s, bool pulse, uint32_t want)
{

	return (s->pulse == pulse && ir_near(s->us, want));
}

static bool
ir_decode_nec(const struct ir_sample *s, int n, struct ir_result *r)
{
	uint32_t v = 0;
	uint8_t a, na, c, nc;

	if (n < 3 || !ir_is(&s[0], true, NEC_HDR_PULSE))
		return (false);
	if (ir_is(&s[1], false, NEC_RPT_SPACE) &&
	    ir_is(&s[2], true, NEC_BIT_PULSE)) {
		r->repeat = true;
		return (true);
	}
	if (n < 3 + 2 * NEC_BITS || !ir_is(&s[1], false, NEC_HDR_SPACE))
		return (false);
	for (int i = 0; i < NEC_BITS; i++) {
		const struct ir_sample *p = &s[2 + 2 * i];

		if (!p->pulse || p->us < NEC_BIT_PULSE / 2 ||
		    p->us > 2 * NEC_BIT_PULSE || p[1].pulse ||
		    p[1].us < NEC_ZERO_SPACE / 2 || p[1].us > 2 * NEC_ONE_SPACE)
			return (false);
		if (p[1].us > (NEC_ZERO_SPACE + NEC_ONE_SPACE) / 2)
			v |= 1u << i;
	}
	if (!ir_is(&s[2 + 2 * NEC_BITS], true, NEC_BIT_PULSE))
		return (false);
	a = v;
	na = v >> 8;
	c = v >> 16;
	nc = v >> 24;
	if ((c ^ nc) != 0xff) {
		r->proto = RC_PROTO_NEC32;
		r->scancode = (uint32_t)a << 24 | (uint32_t)na << 16 |
		    (uint32_t)c << 8 | nc;
	} else if ((a ^ na) != 0xff) {
		r->proto = RC_PROTO_NECX;
		r->scancode = (uint32_t)a << 16 | (uint32_t)na << 8 | c;
	} else {
		r->proto = RC_PROTO_NEC;
		r->scancode = (uint32_t)a << 8 | c;
	}
	return (true);
}

/*
 * Expand samples into half-bit levels.  Edges are placed by rounding the
 * running time, so a stretched pulse and the shortened space after it
 * cancel instead of accumulating.
 */
static int
ir_halves(const struct ir_sample *s, int n, uint32_t unit, int max,
    uint32_t t, uint8_t *lv, int cap, int pos)
{
	int edge = (t + unit / 2) / unit;

	for (int i = 0; i < n; i++) {
		int k;

		t += s[i].us;
		k = (t + unit / 2) / unit - edge;
		edge += k;
		if (k < 1 || k > max)
			return (-1);
		while (k-- > 0) {
			if (pos >= cap)
				return (-1);
			lv[pos++] = s[i].pulse;
		}
	}
	return (pos);
}

static int
ir_manchester(const uint8_t *lv, bool one_first)
{

	if (lv[0] == lv[1])
		return (-1);
	return (lv[0] == one_first);
}

static bool
ir_manchester_bits(const uint8_t *lv, int nbits, bool one_first, uint64_t *out)
{
	uint64_t v = 0;
	int b;

	for (int i = 0; i < nbits; i++) {
		if ((b = ir_manchester(&lv[2 * i], one_first)) < 0)
			return (false);
		v = v << 1 | b;
	}
	*out = v;
	return (true);
}

static bool
ir_decode_rc5(const struct ir_sample *s, int n, struct ir_result *r)
{
	uint8_t lv[2 * RC5_BITS];
	uint64_t v;
	int len;

	if (n < 2 || !s[0].pulse)
		return (false);
	lv[0] = 0;
	if ((len = ir_halves(s, n, RC5_UNIT, 2, 0, lv, nitems(lv), 1)) < 0)
		return (false);
	if (len == nitems(lv) - 1)
		lv[len++] = 0;
	if (len != nitems(lv))
		return (false);
	if (!ir_manchester_bits(lv, RC5_BITS, false, &v))
		return (false);
	if ((v >> 13) != 1)
		return (false);
	r->proto = RC_PROTO_RC5;
	r->toggle = (v >> 11) & 1;
	r->scancode = ((v >> 6) & 0x1f) << 8 | (v & 0x3f) |
	    (((v >> 12) & 1) == 0 ? 0x40 : 0);
	return (true);
}

static bool
ir_decode_rc6(const struct ir_sample *s, int n, struct ir_result *r)
{
	uint8_t lv[2 * (1 + 3 + 2 + 32)];
	uint64_t mode, v;
	int len, bits;

	if (n < 4 || !ir_is(&s[0], true, RC6_LDR_PULSE) ||
	    !ir_is(&s[1], false, RC6_LDR_SPACE))
		return (false);
	if ((len = ir_halves(s + 2, n - 2, RC6_UNIT, 3, s[0].us + s[1].us,
	    lv, nitems(lv), 0)) < 0)
		return (false);
	if (len & 1)
		lv[len++] = 0;
	if (len < 12 || ir_manchester(lv, true) != 1)
		return (false);
	if (!ir_manchester_bits(&lv[2], 3, true, &mode))
		return (false);
	if (lv[8] != lv[9] || lv[10] != lv[11] || lv[8] == lv[10])
		return (false);
	bits = (len - 12) / 2;
	if (!ir_manchester_bits(&lv[12], bits, true, &v))
		return (false);
	if (mode == 0 && bits == 16) {
		r->proto = RC_PROTO_RC6_0;
		r->toggle = lv[8];
		r->scancode = v;
		return (true);
	}
	if (mode != 6)
		return (false);
	switch (bits) {
	case 20:
		r->proto = RC_PROTO_RC6_6A_20;
		break;
	case 24:
		r->proto = RC_PROTO_RC6_6A_24;
		break;
	case 32:
		if ((v >> 16) == RC6_MCE_PREFIX) {
			r->proto = RC_PROTO_RC6_MCE;
			r->toggle = (v & RC6_MCE_TOGGLE) != 0;
			v &= ~(uint64_t)RC6_MCE_TOGGLE;
		} else
			r->proto = RC_PROTO_RC6_6A_32;
		break;
	default:
		return (false);
	}
	r->scancode = v;
	return (true);
}

bool
ir_decode(const struct ir_sample *s, int n, struct ir_result *r)
{

	*r = (struct ir_result) { .proto = RC_PROTO_UNKNOWN };
	return (ir_decode_nec(s, n, r) || ir_decode_rc6(s, n, r) ||
	    ir_decode_rc5(s, n, r));
}
