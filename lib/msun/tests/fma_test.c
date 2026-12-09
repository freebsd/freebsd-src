/*-
 * Copyright (c) 2008 David Schultz <das@FreeBSD.org>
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

/*
 * Tests for fma{,f,l}().
 */

#include <sys/param.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "test-utils.h"

#pragma STDC FENV_ACCESS ON

/*
 * Test that a function returns the correct value and sets the
 * exception flags correctly. The exceptmask specifies which
 * exceptions we should check. We need to be lenient for several
 * reasons, but mainly because on some architectures it's impossible
 * to raise FE_OVERFLOW without raising FE_INEXACT.
 *
 * These are macros instead of functions so that assert provides more
 * meaningful error messages.
 */
#define	test(func, x, y, z, result, exceptmask, excepts) do {		\
	volatile long double _vx = (x), _vy = (y), _vz = (z);		\
	ATF_CHECK(feclearexcept(FE_ALL_EXCEPT) == 0);			\
	CHECK_FPEQUAL((func)(_vx, _vy, _vz), (result));		\
	CHECK_FP_EXCEPTIONS_MSG(excepts, exceptmask, "for %s(%s)",	\
	    #func, #x);							\
} while (0)

#define	testall(x, y, z, result, exceptmask, excepts)	do {		\
	test(fma, (double)(x), (double)(y), (double)(z),		\
		(double)(result), (exceptmask), (excepts));		\
	test(fmaf, (float)(x), (float)(y), (float)(z),			\
		(float)(result), (exceptmask), (excepts));		\
	test(fmal, (x), (y), (z), (result), (exceptmask), (excepts));	\
} while (0)

/* Test in all rounding modes. */
#define	testrnd(func, x, y, z, rn, ru, rd, rz, exceptmask, excepts)	do { \
	fesetround(FE_TONEAREST);					\
	test((func), (x), (y), (z), (rn), (exceptmask), (excepts));	\
	fesetround(FE_UPWARD);						\
	test((func), (x), (y), (z), (ru), (exceptmask), (excepts));	\
	fesetround(FE_DOWNWARD);					\
	test((func), (x), (y), (z), (rd), (exceptmask), (excepts));	\
	fesetround(FE_TOWARDZERO);					\
	test((func), (x), (y), (z), (rz), (exceptmask), (excepts));	\
} while (0)

/*
 * This is needed because clang constant-folds fma in ways that are incorrect
 * in rounding modes other than FE_TONEAREST.
 */
static volatile double one = 1.0;

static void
test_zeroes(void)
{
	const int rd = (fegetround() == FE_DOWNWARD);

	testall(0.0, 0.0, 0.0, 0.0, ALL_STD_EXCEPT, 0);
	testall(1.0, 0.0, 0.0, 0.0, ALL_STD_EXCEPT, 0);
	testall(0.0, 1.0, 0.0, 0.0, ALL_STD_EXCEPT, 0);
	testall(0.0, 0.0, 1.0, 1.0, ALL_STD_EXCEPT, 0);

	testall(-0.0, 0.0, 0.0, rd ? -0.0 : 0.0, ALL_STD_EXCEPT, 0);
	testall(0.0, -0.0, 0.0, rd ? -0.0 : 0.0, ALL_STD_EXCEPT, 0);
	testall(-0.0, -0.0, 0.0, 0.0, ALL_STD_EXCEPT, 0);
	testall(0.0, 0.0, -0.0, rd ? -0.0 : 0.0, ALL_STD_EXCEPT, 0);
	testall(-0.0, -0.0, -0.0, rd ? -0.0 : 0.0, ALL_STD_EXCEPT, 0);

	testall(-0.0, 0.0, -0.0, -0.0, ALL_STD_EXCEPT, 0);
	testall(0.0, -0.0, -0.0, -0.0, ALL_STD_EXCEPT, 0);

	testall(-one, one, one, rd ? -0.0 : 0.0, ALL_STD_EXCEPT, 0);
	testall(one, -one, one, rd ? -0.0 : 0.0, ALL_STD_EXCEPT, 0);
	testall(-one, -one, -one, rd ? -0.0 : 0.0, ALL_STD_EXCEPT, 0);

	switch (fegetround()) {
	case FE_TONEAREST:
	case FE_TOWARDZERO:
		test(fmaf, -FLT_MIN, FLT_MIN, 0.0, -0.0,
		     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
		test(fma, -DBL_MIN, DBL_MIN, 0.0, -0.0,
		     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
		test(fmal, -LDBL_MIN, LDBL_MIN, 0.0, -0.0,
		     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	}
}

static void
test_infinities(void)
{
#if defined(__aarch64__) || defined(__riscv)
	atf_tc_expect_fail("https://bugs.freebsd.org/290099");
#endif
	testall(INFINITY, 1.0, -1.0, INFINITY, ALL_STD_EXCEPT, 0);
	testall(-1.0, INFINITY, 0.0, -INFINITY, ALL_STD_EXCEPT, 0);
	testall(0.0, 0.0, INFINITY, INFINITY, ALL_STD_EXCEPT, 0);
	testall(1.0, 1.0, INFINITY, INFINITY, ALL_STD_EXCEPT, 0);
	testall(1.0, 1.0, -INFINITY, -INFINITY, ALL_STD_EXCEPT, 0);

	testall(INFINITY, -INFINITY, 1.0, -INFINITY, ALL_STD_EXCEPT, 0);
	testall(INFINITY, INFINITY, 1.0, INFINITY, ALL_STD_EXCEPT, 0);
	testall(-INFINITY, -INFINITY, INFINITY, INFINITY, ALL_STD_EXCEPT, 0);

	testall(0.0, INFINITY, 1.0, NAN, ALL_STD_EXCEPT, FE_INVALID);
	testall(INFINITY, 0.0, -0.0, NAN, ALL_STD_EXCEPT, FE_INVALID);

	/* The invalid exception is optional in this case. */
	testall(INFINITY, 0.0, NAN, NAN, ALL_STD_EXCEPT & ~FE_INVALID, 0);

	testall(INFINITY, INFINITY, -INFINITY, NAN,
		ALL_STD_EXCEPT, FE_INVALID);
	testall(-INFINITY, INFINITY, INFINITY, NAN,
		ALL_STD_EXCEPT, FE_INVALID);
	testall(INFINITY, -1.0, INFINITY, NAN,
		ALL_STD_EXCEPT, FE_INVALID);

	test(fmaf, FLT_MAX, FLT_MAX, -INFINITY, -INFINITY, ALL_STD_EXCEPT, 0);
	test(fma, DBL_MAX, DBL_MAX, -INFINITY, -INFINITY, ALL_STD_EXCEPT, 0);
	test(fmal, LDBL_MAX, LDBL_MAX, -INFINITY, -INFINITY,
	     ALL_STD_EXCEPT, 0);
	test(fmaf, FLT_MAX, -FLT_MAX, INFINITY, INFINITY, ALL_STD_EXCEPT, 0);
	test(fma, DBL_MAX, -DBL_MAX, INFINITY, INFINITY, ALL_STD_EXCEPT, 0);
	test(fmal, LDBL_MAX, -LDBL_MAX, INFINITY, INFINITY,
	     ALL_STD_EXCEPT, 0);
}

static void
test_nans(void)
{
	testall(NAN, 0.0, 0.0, NAN, ALL_STD_EXCEPT, 0);
	testall(1.0, NAN, 1.0, NAN, ALL_STD_EXCEPT, 0);
	testall(1.0, -1.0, NAN, NAN, ALL_STD_EXCEPT, 0);
	testall(0.0, 0.0, NAN, NAN, ALL_STD_EXCEPT, 0);
	testall(NAN, NAN, NAN, NAN, ALL_STD_EXCEPT, 0);

	/* x*y should not raise an inexact/overflow/underflow if z is NaN. */
	testall(M_PI, M_PI, NAN, NAN, ALL_STD_EXCEPT, 0);
	test(fmaf, FLT_MIN, FLT_MIN, NAN, NAN, ALL_STD_EXCEPT, 0);
	test(fma, DBL_MIN, DBL_MIN, NAN, NAN, ALL_STD_EXCEPT, 0);
	test(fmal, LDBL_MIN, LDBL_MIN, NAN, NAN, ALL_STD_EXCEPT, 0);
	test(fmaf, FLT_MAX, FLT_MAX, NAN, NAN, ALL_STD_EXCEPT, 0);
	test(fma, DBL_MAX, DBL_MAX, NAN, NAN, ALL_STD_EXCEPT, 0);
	test(fmal, LDBL_MAX, LDBL_MAX, NAN, NAN, ALL_STD_EXCEPT, 0);
}

/*
 * Tests for cases where z is very small compared to x*y.
 */
static void
test_small_z(void)
{
	/* x*y positive, z positive */
	if (fegetround() == FE_UPWARD) {
		test(fmaf, one, one, 0x1.0p-100, 1.0 + FLT_EPSILON,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, one, one, 0x1.0p-200, 1.0 + DBL_EPSILON,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, one, one, 0x1.0p-200, 1.0 + LDBL_EPSILON,
		     ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		testall(0x1.0p100, one, 0x1.0p-100, 0x1.0p100,
			ALL_STD_EXCEPT, FE_INEXACT);
	}

	/* x*y negative, z negative */
	if (fegetround() == FE_DOWNWARD) {
		test(fmaf, -one, one, -0x1.0p-100, -(1.0 + FLT_EPSILON),
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, -one, one, -0x1.0p-200, -(1.0 + DBL_EPSILON),
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, -one, one, -0x1.0p-200, -(1.0 + LDBL_EPSILON),
		     ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		testall(0x1.0p100, -one, -0x1.0p-100, -0x1.0p100,
			ALL_STD_EXCEPT, FE_INEXACT);
	}

	/* x*y positive, z negative */
	if (fegetround() == FE_DOWNWARD || fegetround() == FE_TOWARDZERO) {
		test(fmaf, one, one, -0x1.0p-100, 1.0 - FLT_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, one, one, -0x1.0p-200, 1.0 - DBL_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, one, one, -0x1.0p-200, 1.0 - LDBL_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		testall(0x1.0p100, one, -0x1.0p-100, 0x1.0p100,
			ALL_STD_EXCEPT, FE_INEXACT);
	}

	/* x*y negative, z positive */
	if (fegetround() == FE_UPWARD || fegetround() == FE_TOWARDZERO) {
		test(fmaf, -one, one, 0x1.0p-100, -1.0 + FLT_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, -one, one, 0x1.0p-200, -1.0 + DBL_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, -one, one, 0x1.0p-200, -1.0 + LDBL_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		testall(-0x1.0p100, one, 0x1.0p-100, -0x1.0p100,
			ALL_STD_EXCEPT, FE_INEXACT);
	}
}

/*
 * Tests for cases where z is very large compared to x*y.
 */
static void
test_big_z(void)
{
	/* z positive, x*y positive */
	if (fegetround() == FE_UPWARD) {
		test(fmaf, 0x1.0p-50, 0x1.0p-50, 1.0, 1.0 + FLT_EPSILON,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, 0x1.0p-100, 0x1.0p-100, 1.0, 1.0 + DBL_EPSILON,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, 0x1.0p-100, 0x1.0p-100, 1.0, 1.0 + LDBL_EPSILON,
		     ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		testall(-0x1.0p-50, -0x1.0p-50, 0x1.0p100, 0x1.0p100,
			ALL_STD_EXCEPT, FE_INEXACT);
	}

	/* z negative, x*y negative */
	if (fegetround() == FE_DOWNWARD) {
		test(fmaf, -0x1.0p-50, 0x1.0p-50, -1.0, -(1.0 + FLT_EPSILON),
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, -0x1.0p-100, 0x1.0p-100, -1.0, -(1.0 + DBL_EPSILON),
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, -0x1.0p-100, 0x1.0p-100, -1.0, -(1.0 + LDBL_EPSILON),
		     ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		testall(0x1.0p-50, -0x1.0p-50, -0x1.0p100, -0x1.0p100,
			ALL_STD_EXCEPT, FE_INEXACT);
	}

	/* z negative, x*y positive */
	if (fegetround() == FE_UPWARD || fegetround() == FE_TOWARDZERO) {
		test(fmaf, -0x1.0p-50, -0x1.0p-50, -1.0,
		     -1.0 + FLT_EPSILON / 2, ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, -0x1.0p-100, -0x1.0p-100, -1.0,
		     -1.0 + DBL_EPSILON / 2, ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, -0x1.0p-100, -0x1.0p-100, -1.0,
		     -1.0 + LDBL_EPSILON / 2, ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		testall(0x1.0p-50, 0x1.0p-50, -0x1.0p100, -0x1.0p100,
			ALL_STD_EXCEPT, FE_INEXACT);
	}

	/* z positive, x*y negative */
	if (fegetround() == FE_DOWNWARD || fegetround() == FE_TOWARDZERO) {
		test(fmaf, 0x1.0p-50, -0x1.0p-50, 1.0, 1.0 - FLT_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, 0x1.0p-100, -0x1.0p-100, 1.0, 1.0 - DBL_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, 0x1.0p-100, -0x1.0p-100, 1.0, 1.0 - LDBL_EPSILON / 2,
		     ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		testall(-0x1.0p-50, 0x1.0p-50, 0x1.0p100, 0x1.0p100,
			ALL_STD_EXCEPT, FE_INEXACT);
	}

	/*
	 * z is a power of two, and x*y of the opposite sign is more than
	 * half of the spacing below |z|.
	 */
	if (fegetround() == FE_DOWNWARD) {
		test(fmaf, 0.75, 0.75 * FLT_EPSILON / 2, -1.0, -1.0,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, 0.75, 0.75 * DBL_EPSILON / 2, -1.0, -1.0,
		     ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, 0.75, 0.75 * LDBL_EPSILON / 2, -1.0, -1.0,
		     ALL_STD_EXCEPT, FE_INEXACT);
	} else {
		test(fmaf, 0.75, 0.75 * FLT_EPSILON / 2, -1.0,
		     -1.0 + FLT_EPSILON / 2, ALL_STD_EXCEPT, FE_INEXACT);
		test(fma, 0.75, 0.75 * DBL_EPSILON / 2, -1.0,
		     -1.0 + DBL_EPSILON / 2, ALL_STD_EXCEPT, FE_INEXACT);
		test(fmal, 0.75, 0.75 * LDBL_EPSILON / 2, -1.0,
		     -1.0 + LDBL_EPSILON / 2, ALL_STD_EXCEPT, FE_INEXACT);
	}

	/* The same for z = MIN, where the sum rounds to MIN but is tiny. */
	if (fegetround() == FE_TONEAREST) {
		test(fmaf, 0.75 * FLT_EPSILON / 4, -1.5 * FLT_MIN, FLT_MIN,
		     FLT_MIN, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
		test(fma, 0.75 * DBL_EPSILON / 4, -1.5 * DBL_MIN, DBL_MIN,
		     DBL_MIN, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
		test(fmal, 0.75 * LDBL_EPSILON / 4, -1.5 * LDBL_MIN, LDBL_MIN,
		     LDBL_MIN, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	}
}

static void
test_accuracy(void)
{

	/* ilogb(x*y) - ilogb(z) = 20 */
	testrnd(fmaf, -0x1.c139d8p-51, -0x1.600e7ap32, 0x1.26558cp-38,
		0x1.34e48ap-18, 0x1.34e48cp-18, 0x1.34e48ap-18, 0x1.34e48ap-18,
		ALL_STD_EXCEPT, FE_INEXACT);
	testrnd(fma, -0x1.c139d7b84f1a3p-51, -0x1.600e7a2a16484p32,
		0x1.26558cac31580p-38, 0x1.34e48a78aae97p-18,
		0x1.34e48a78aae97p-18, 0x1.34e48a78aae96p-18,
		0x1.34e48a78aae96p-18, ALL_STD_EXCEPT, FE_INEXACT);
#if LDBL_MANT_DIG == 113
	testrnd(fmal, -0x1.c139d7b84f1a3079263afcc5bae3p-51L,
		-0x1.600e7a2a164840edbe2e7d301a72p32L,
		0x1.26558cac315807eb07e448042101p-38L,
		0x1.34e48a78aae96c76ed36077dd387p-18L,
		0x1.34e48a78aae96c76ed36077dd388p-18L,
		0x1.34e48a78aae96c76ed36077dd387p-18L,
		0x1.34e48a78aae96c76ed36077dd387p-18L,
		ALL_STD_EXCEPT, FE_INEXACT);
#elif LDBL_MANT_DIG == 64
	testrnd(fmal, -0x1.c139d7b84f1a307ap-51L, -0x1.600e7a2a164840eep32L,
		0x1.26558cac315807ecp-38L, 0x1.34e48a78aae96c78p-18L,
		0x1.34e48a78aae96c78p-18L, 0x1.34e48a78aae96c76p-18L,
		0x1.34e48a78aae96c76p-18L, ALL_STD_EXCEPT, FE_INEXACT);
#elif LDBL_MANT_DIG == 53
	testrnd(fmal, -0x1.c139d7b84f1a3p-51L, -0x1.600e7a2a16484p32L,
		0x1.26558cac31580p-38L, 0x1.34e48a78aae97p-18L,
		0x1.34e48a78aae97p-18L, 0x1.34e48a78aae96p-18L,
		0x1.34e48a78aae96p-18L, ALL_STD_EXCEPT, FE_INEXACT);
#endif

	/* ilogb(x*y) - ilogb(z) = -40 */
	testrnd(fmaf, 0x1.98210ap53, 0x1.9556acp-24, 0x1.d87da4p70,
		0x1.d87da4p70, 0x1.d87da6p70, 0x1.d87da4p70, 0x1.d87da4p70,
		ALL_STD_EXCEPT, FE_INEXACT);
	testrnd(fma, 0x1.98210ac83fe2bp53, 0x1.9556ac1475f0fp-24,
		0x1.d87da3aafc60ep70, 0x1.d87da3aafda40p70,
		0x1.d87da3aafda40p70, 0x1.d87da3aafda3fp70,
		0x1.d87da3aafda3fp70, ALL_STD_EXCEPT, FE_INEXACT);
#if LDBL_MANT_DIG == 113
	testrnd(fmal, 0x1.98210ac83fe2a8f65b6278b74cebp53L,
		0x1.9556ac1475f0f28968b61d0de65ap-24L,
		0x1.d87da3aafc60d830aa4c6d73b749p70L,
		0x1.d87da3aafda3f36a69eb86488224p70L,
		0x1.d87da3aafda3f36a69eb86488225p70L,
		0x1.d87da3aafda3f36a69eb86488224p70L,
		0x1.d87da3aafda3f36a69eb86488224p70L,
		ALL_STD_EXCEPT, FE_INEXACT);
#elif LDBL_MANT_DIG == 64
	testrnd(fmal, 0x1.98210ac83fe2a8f6p53L, 0x1.9556ac1475f0f28ap-24L,
		0x1.d87da3aafc60d83p70L, 0x1.d87da3aafda3f36ap70L,
		0x1.d87da3aafda3f36ap70L, 0x1.d87da3aafda3f368p70L,
		0x1.d87da3aafda3f368p70L, ALL_STD_EXCEPT, FE_INEXACT);
#elif LDBL_MANT_DIG == 53
	testrnd(fmal, 0x1.98210ac83fe2bp53L, 0x1.9556ac1475f0fp-24L,
		0x1.d87da3aafc60ep70L, 0x1.d87da3aafda40p70L,
		0x1.d87da3aafda40p70L, 0x1.d87da3aafda3fp70L,
		0x1.d87da3aafda3fp70L, ALL_STD_EXCEPT, FE_INEXACT);
#endif

	/* ilogb(x*y) - ilogb(z) = 0 */
	testrnd(fmaf, 0x1.31ad02p+100, 0x1.2fbf7ap-42, -0x1.c3e106p+58,
		-0x1.64c27cp+56, -0x1.64c27ap+56, -0x1.64c27cp+56,
		-0x1.64c27ap+56, ALL_STD_EXCEPT, FE_INEXACT);
	testrnd(fma, 0x1.31ad012ede8aap+100, 0x1.2fbf79c839067p-42,
		-0x1.c3e106929056ep+58, -0x1.64c282b970a5fp+56,
		-0x1.64c282b970a5ep+56, -0x1.64c282b970a5fp+56,
		-0x1.64c282b970a5ep+56, ALL_STD_EXCEPT, FE_INEXACT);
#if LDBL_MANT_DIG == 113
	testrnd(fmal, 0x1.31ad012ede8aa282fa1c19376d16p+100L,
		 0x1.2fbf79c839066f0f5c68f6d2e814p-42L,
		-0x1.c3e106929056ec19de72bfe64215p+58L,
		-0x1.64c282b970a612598fc025ca8cddp+56L,
		-0x1.64c282b970a612598fc025ca8cddp+56L,
		-0x1.64c282b970a612598fc025ca8cdep+56L,
		-0x1.64c282b970a612598fc025ca8cddp+56L,
		ALL_STD_EXCEPT, FE_INEXACT);
#elif LDBL_MANT_DIG == 64
	testrnd(fmal, 0x1.31ad012ede8aa4eap+100L, 0x1.2fbf79c839066aeap-42L,
		-0x1.c3e106929056e61p+58L, -0x1.64c282b970a60298p+56L,
		-0x1.64c282b970a60298p+56L, -0x1.64c282b970a6029ap+56L,
		-0x1.64c282b970a60298p+56L, ALL_STD_EXCEPT, FE_INEXACT);
#elif LDBL_MANT_DIG == 53
	testrnd(fmal, 0x1.31ad012ede8aap+100L, 0x1.2fbf79c839067p-42L,
		-0x1.c3e106929056ep+58L, -0x1.64c282b970a5fp+56L,
		-0x1.64c282b970a5ep+56L, -0x1.64c282b970a5fp+56L,
		-0x1.64c282b970a5ep+56L, ALL_STD_EXCEPT, FE_INEXACT);
#endif

	/* x*y (rounded) ~= -z */
	testrnd(fmaf, 0x1.bbffeep-30, -0x1.1d164cp-74, 0x1.ee7296p-104,
		-0x1.c46ea8p-128, -0x1.c46ea8p-128, -0x1.c46ea8p-128,
		-0x1.c46ea8p-128, ALL_STD_EXCEPT, 0);
	testrnd(fma, 0x1.bbffeea6fc7d6p-30, 0x1.1d164c6cbf078p-74,
		-0x1.ee72993aff948p-104, -0x1.71f72ac7d9d8p-159,
		-0x1.71f72ac7d9d8p-159, -0x1.71f72ac7d9d8p-159,
		-0x1.71f72ac7d9d8p-159, ALL_STD_EXCEPT, 0);
#if LDBL_MANT_DIG == 113
	testrnd(fmal, 0x1.bbffeea6fc7d65927d147f437675p-30L,
		0x1.1d164c6cbf078b7a22607d1cd6a2p-74L,
		-0x1.ee72993aff94973876031bec0944p-104L,
		0x1.64e086175b3a2adc36e607058814p-217L,
		0x1.64e086175b3a2adc36e607058814p-217L,
		0x1.64e086175b3a2adc36e607058814p-217L,
		0x1.64e086175b3a2adc36e607058814p-217L,
		ALL_STD_EXCEPT, 0);
#elif LDBL_MANT_DIG == 64
	testrnd(fmal, 0x1.bbffeea6fc7d6592p-30L, 0x1.1d164c6cbf078b7ap-74L,
		-0x1.ee72993aff949736p-104L, 0x1.af190e7a1ee6ad94p-168L,
		0x1.af190e7a1ee6ad94p-168L, 0x1.af190e7a1ee6ad94p-168L,
		0x1.af190e7a1ee6ad94p-168L, ALL_STD_EXCEPT, 0);
#elif LDBL_MANT_DIG == 53
	testrnd(fmal, 0x1.bbffeea6fc7d6p-30L, 0x1.1d164c6cbf078p-74L,
		-0x1.ee72993aff948p-104L, -0x1.71f72ac7d9d8p-159L,
		-0x1.71f72ac7d9d8p-159L, -0x1.71f72ac7d9d8p-159L,
		-0x1.71f72ac7d9d8p-159L, ALL_STD_EXCEPT, 0);
#endif

	/* x*y + z is exact, but x*y is not */
	testrnd(fmaf, 0x1.000002p0, 0x1.fffffcp-1, 0x1p-46, 1.0, 1.0, 1.0,
		1.0, ALL_STD_EXCEPT, 0);
	testrnd(fma, 0x1.0000000000001p0, 0x1.ffffffffffffep-1, 0x1p-104, 1.0,
		1.0, 1.0, 1.0, ALL_STD_EXCEPT, 0);
#if LDBL_MANT_DIG == 113
	testrnd(fmal, 0x1.0000000000000000000000000001p0L,
		0x1.fffffffffffffffffffffffffffep-1L, 0x1p-224L, 1.0L, 1.0L,
		1.0L, 1.0L, ALL_STD_EXCEPT, 0);
#elif LDBL_MANT_DIG == 64
	testrnd(fmal, 0x1.0000000000000002p0L, 0x1.fffffffffffffffcp-1L,
		0x1p-126L, 1.0L, 1.0L, 1.0L, 1.0L, ALL_STD_EXCEPT, 0);
#elif LDBL_MANT_DIG == 53
	testrnd(fmal, 0x1.0000000000001p0L, 0x1.ffffffffffffep-1L, 0x1p-104L,
		1.0L, 1.0L, 1.0L, 1.0L, ALL_STD_EXCEPT, 0);
#endif
}

static void
test_double_rounding(void)
{

	/*
	 *     a =  0x1.8000000000001p0
	 *     b =  0x1.8000000000001p0
	 *     c = -0x0.0000000000000000000000000080...1p+1
	 * a * b =  0x1.2000000000001800000000000080p+1
	 *
	 * The correct behavior is to round DOWN to 0x1.2000000000001p+1 in
	 * round-to-nearest mode.  An implementation that computes a*b+c in
	 * double+double precision, however, will get 0x1.20000000000018p+1,
	 * and then round UP.
	 */
	fesetround(FE_TONEAREST);
	test(fma, 0x1.8000000000001p0, 0x1.8000000000001p0,
	     -0x1.0000000000001p-104, 0x1.2000000000001p+1,
	     ALL_STD_EXCEPT, FE_INEXACT);
	fesetround(FE_DOWNWARD);
	test(fma, 0x1.8000000000001p0, 0x1.8000000000001p0,
	     -0x1.0000000000001p-104, 0x1.2000000000001p+1,
	     ALL_STD_EXCEPT, FE_INEXACT);
	fesetround(FE_UPWARD);
	test(fma, 0x1.8000000000001p0, 0x1.8000000000001p0,
	     -0x1.0000000000001p-104, 0x1.2000000000002p+1,
	     ALL_STD_EXCEPT, FE_INEXACT);

	fesetround(FE_TONEAREST);
	test(fmaf, 0x1.800002p+0, 0x1.800002p+0, -0x1.000002p-46, 0x1.200002p+1,
	     ALL_STD_EXCEPT, FE_INEXACT);
	fesetround(FE_DOWNWARD);
	test(fmaf, 0x1.800002p+0, 0x1.800002p+0, -0x1.000002p-46, 0x1.200002p+1,
	     ALL_STD_EXCEPT, FE_INEXACT);
	fesetround(FE_UPWARD);
	test(fmaf, 0x1.800002p+0, 0x1.800002p+0, -0x1.000002p-46, 0x1.200004p+1,
	     ALL_STD_EXCEPT, FE_INEXACT);

	fesetround(FE_TONEAREST);
#if LDBL_MANT_DIG == 64
	test(fmal, 0x1.4p+0L, 0x1.0000000000000004p+0L, 0x1p-128L,
	     0x1.4000000000000006p+0L, ALL_STD_EXCEPT, FE_INEXACT);
#elif LDBL_MANT_DIG == 113
	test(fmal, 0x1.8000000000000000000000000001p+0L,
	     0x1.8000000000000000000000000001p+0L,
	     -0x1.0000000000000000000000000001p-224L,
	     0x1.2000000000000000000000000001p+1L, ALL_STD_EXCEPT, FE_INEXACT);
#endif

}

static void
test_fmaf_subnormals(void)
{

	fesetround(FE_TONEAREST);

	test(fmaf, -0x1.001p-81, 0x1.ffe002p-70, 0x1.0002p-133,
	     0x1.0001p-133, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmaf, -0x1.26524ep-54, -0x1.cb7868p+11, 0x1.d10f5ep-29,
	     0x1.d1179ep-29, ALL_STD_EXCEPT, FE_INEXACT);
	test(fmaf, 0x1p-120, 0x1p-120, 0x1p-149,
	     0x1p-149, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);

	/* One bit lost to denormalization: adjust up, adjust down, no adjust */
	test(fmaf, 0x1.b85f64p-32, -0x1.c39beap-110, 0x1.bd21ecp-127,
	     0x1.bd1bdcp-127, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmaf, -0x1.002d36p-68, 0x1.0ddabap-70, -0x1.908444p-127,
	     -0x1.90a604p-127, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmaf, -0x1.b84b0ep-66, 0x1.05003p-67, 0x1.3b889p-127,
	     0x1.3484fcp-127, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
}

static void
test_fma_subnormals(void)
{

	fesetround(FE_TONEAREST);

	/* One bit lost to denormalization: adjust up, adjust down, no adjust */
	test(fma, 0x1.7d70abe6c2ebcp-510, 0x1.4865f060ed9e1p-513,
	     -0x1.6ca16c564e09p-1025, 0x1.8e27e4c7f5bc6p-1023,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fma, -0x1.712ddd7ff0ff3p-518, 0x1.e15a8a8356d2cp-506,
	     0x1.22cc603be67bp-1025, -0x1.1261c777b850ap-1023,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fma, 0x1.d72ee194f183ap-508, 0x1.07bdde4a8c88ap-515,
	     -0x1.421cdba7dcd8p-1029, 0x1.e0662d11cd76ap-1023,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
}

static void
test_fmal_subnormals(void)
{

	fesetround(FE_TONEAREST);

#if LDBL_MANT_DIG == 64 || LDBL_MANT_DIG == 113
	/* Exact subnormal result */
	test(fmal, 0x1p-8200L, 0x1p-8200L, 0x1p-16440L,
	     0x1.0000000001p-16400L, ALL_STD_EXCEPT, 0);
#endif
#if LDBL_MANT_DIG == 64
	test(fmal, 0x1.0000000000000002p-8200L, 0x1.0000000000000002p-8200L,
	     -0x1p-16440L, 0x1.fffffffffep-16401L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);

	/* One bit lost to denormalization: adjust up, adjust down, no adjust */
	test(fmal, -0x1.aeb9d8d84ada60f8p-8114L, 0x1.496bb8c85973c4c8p-8268L,
	     0x1.8139e5bac1be8b1p-16382L, -0x1.5210610f08d35128p-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmal, -0x1.39abed998c14498ap-8229L, 0x1.fcb6e8c7aefd4386p-8155L,
	     0x1.8a3225757deece06p-16382L, 0x1.dcbba672f01baca4p-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmal, 0x1.dd28ff9a3d84025p-8101L, 0x1.9d6b1e51f0213418p-8281L,
	     -0x1.1ce632258114117p-16381L, 0x1.918cd16e601da21cp-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
#endif
}

static void
test_hidden_ties(void)
{

	fesetround(FE_TONEAREST);

	/* Just above a tie */
	test(fma, 0x1.0000000000001p+0, 0x1.fffffffffffffp-1,
	     0x1.0000000000001p-105, 0x1.0000000000001p+0,
	     ALL_STD_EXCEPT, FE_INEXACT);
	test(fma, -0x1.0000000000001p+86, 0x1.fffffffffffffp+135,
	     -0x1.00387cd1288a2p+117, -0x1.0000000000001p+222,
	     ALL_STD_EXCEPT, FE_INEXACT);
	test(fmaf, 0x1.000002p+0, 0x1.fffffep-1, 0x1.000002p-47,
	     0x1.000002p+0, ALL_STD_EXCEPT, FE_INEXACT);
	test(fmaf, -0x1.000002p+4, 0x1.fffffep+34, -0x1.03d792p-8,
	     -0x1.000002p+39, ALL_STD_EXCEPT, FE_INEXACT);

	/* Just below a tie */
	test(fma, 0x1.0000000000002p+0, 0x1.fffffffffffffp-1,
	     0x1.fffffffffffffp-105, 0x1.0000000000001p+0,
	     ALL_STD_EXCEPT, FE_INEXACT);
	test(fma, -0x1.0000000000002p+86, 0x1.fffffffffffffp+135,
	     -0x1.fffffffffffffp+117, -0x1.0000000000001p+222,
	     ALL_STD_EXCEPT, FE_INEXACT);
	test(fmaf, 0x1.000004p+0, 0x1.fffffep-1, 0x1.fffffep-47,
	     0x1.000002p+0, ALL_STD_EXCEPT, FE_INEXACT);
	test(fmaf, -0x1.000004p+4, 0x1.fffffep+34, -0x1.fffffep-8,
	     -0x1.000002p+39, ALL_STD_EXCEPT, FE_INEXACT);
}

/*
 * Tests for subnormal results in round-to-nearest mode.
 */
static void
test_subnormals(void)
{

	/*
	 * x*y+z is just above or just below the midpoint between two
	 * subnormals in the binade below the smallest normal.  One bit is
	 * lost, and the low part of the sum must break the tie.
	 */
	test(fmaf, 0x1.000002p-63, 0x1.000004p-64, -0x1p-149, 0x1.000004p-127,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmaf, 0x1.fffffcp-64, 0x1.000004p-64, 0x1p-149, 0x1.000004p-127,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fma, 0x1.0000000000001p-511, 0x1.0000000000002p-512, -0x1p-1074,
	     0x1.0000000000002p-1023, ALL_STD_EXCEPT,
	     FE_INEXACT | FE_UNDERFLOW);
	test(fma, 0x1.ffffffffffffep-512, 0x1.0000000000002p-512, 0x1p-1074,
	     0x1.0000000000002p-1023, ALL_STD_EXCEPT,
	     FE_INEXACT | FE_UNDERFLOW);
#if LDBL_MANT_DIG == 64
	test(fmal, 0x1.0000000000000002p-8191L, 0x1.0000000000000004p-8192L,
	     -0x1p-16445L, 0x1.0000000000000004p-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmal, 0x1.fffffffffffffffcp-8192L, 0x1.0000000000000004p-8192L,
	     0x1p-16445L, 0x1.0000000000000004p-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
#elif LDBL_MANT_DIG == 113
	test(fmal, 0x1.0000000000000000000000000001p-8191L,
	     0x1.0000000000000000000000000002p-8192L, -0x1p-16494L,
	     0x1.0000000000000000000000000002p-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmal, 0x1.fffffffffffffffffffffffffffep-8192L,
	     0x1.0000000000000000000000000002p-8192L, 0x1p-16494L,
	     0x1.0000000000000000000000000002p-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
#endif

	/*
	 * The high parts of x*y and z cancel to the smallest normal, and
	 * the low part of x*y takes the sum just below the midpoint under
	 * it, or close to the largest subnormal.
	 */
	test(fmaf, 0x1.000802p-62, 0x1.ffeffcp-63, -0x1.8p-125,
	     0x1.fffffcp-127, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmaf, 0x1.000a94p-62, 0x1.ffead8p-63, -0x1.8p-125,
	     0x1.fffffcp-127, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fma, 0x1.00000016a09e7p-510, 0x1.ffffffd2bec32p-511,
	     -0x1.8p-1021, 0x1.ffffffffffffep-1023, ALL_STD_EXCEPT,
	     FE_INEXACT | FE_UNDERFLOW);
	test(fma, 0x1.0000001deeea1p-510, 0x1.ffffffc4222bep-511,
	     -0x1.8p-1021, 0x1.ffffffffffffep-1023, ALL_STD_EXCEPT,
	     FE_INEXACT | FE_UNDERFLOW);
#if LDBL_MANT_DIG == 64
	test(fmal, 0x1.000000005a82799ap-8189L, 0x1.ffffffff4afb0cccp-8191L,
	     -0x1.cp-16380L, 0x1.fffffffffffffffcp-16383L, ALL_STD_EXCEPT,
	     FE_INEXACT | FE_UNDERFLOW);
	test(fmal, 0x1.0000000077bba844p-8189L, 0x1.ffffffff1088af78p-8191L,
	     -0x1.cp-16380L, 0x1.fffffffffffffffcp-16383L, ALL_STD_EXCEPT,
	     FE_INEXACT | FE_UNDERFLOW);
#elif LDBL_MANT_DIG == 113
	test(fmal, 0x1.000000000000005a827999fcef33p-8190L,
	     0x1.ffffffffffffff4afb0ccc06219ap-8191L, -0x1.8p-16381L,
	     0x1.fffffffffffffffffffffffffffep-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fmal, 0x1.0000000000000077bba845a0fd24p-8190L,
	     0x1.ffffffffffffff1088af74be05b8p-8191L, -0x1.8p-16381L,
	     0x1.fffffffffffffffffffffffffffep-16383L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
#endif

	/* The cases from PR 298260. */
	test(fmaf, 0x1.b85f64p-32, -0x1.c39beap-110, 0x1.bd21ecp-127,
	     0x1.bd1bdcp-127, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	test(fma, 0x1.7d70abe6c2ebcp-510, 0x1.4865f060ed9e1p-513,
	     -0x1.6ca16c564e09p-1025, 0x1.8e27e4c7f5bc6p-1023,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
#if LDBL_MANT_DIG == 64 || LDBL_MANT_DIG == 113
	test(fmal, 0x1p-8200L, 0x1p-8200L, 0x1p-16440L, 0x1.0000000001p-16400L,
	     ALL_STD_EXCEPT, 0);
#endif
}

/*
 * Tests for subnormal results in directed rounding modes.
 */
static void
test_subnormals_directed(void)
{

	/*
	 * x*y+z is just above or just below a subnormal.  In the modes
	 * that round the sum to that subnormal, scaling it is exact.
	 */
	testrnd(fmaf, 0x1.000002p-65, 0x1.fffffep-66, 0x1p-149,
		0x1.00002p-130, 0x1.00004p-130, 0x1.00002p-130, 0x1.00002p-130,
		ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	testrnd(fmaf, 0x1.000002p-65, 0x1.fffffcp-66, 0x1p-149,
		0x1.00002p-130, 0x1.00002p-130, 0x1p-130, 0x1p-130,
		ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	testrnd(fma, 0x1.0000000000001p-515, 0x1.fffffffffffffp-516, 0x1p-1074,
		0x1.00000000001p-1030, 0x1.00000000002p-1030,
		0x1.00000000001p-1030, 0x1.00000000001p-1030,
		ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	testrnd(fma, 0x1.0000000000001p-515, 0x1.ffffffffffffep-516, 0x1p-1074,
		0x1.00000000001p-1030, 0x1.00000000001p-1030, 0x1p-1030,
		0x1p-1030, ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
#if LDBL_MANT_DIG == 64
	testrnd(fmal, 0x1.0000000000000002p-8195L, 0x1.fffffffffffffffep-8196L,
		0x1p-16445L, 0x1.00000000000002p-16390L,
		0x1.00000000000004p-16390L, 0x1.00000000000002p-16390L,
		0x1.00000000000002p-16390L, ALL_STD_EXCEPT,
		FE_INEXACT | FE_UNDERFLOW);
	testrnd(fmal, 0x1.0000000000000002p-8195L, 0x1.fffffffffffffffcp-8196L,
		0x1p-16445L, 0x1.00000000000002p-16390L,
		0x1.00000000000002p-16390L, 0x1p-16390L, 0x1p-16390L,
		ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
#elif LDBL_MANT_DIG == 113
	/*
	 * Soft-float ldexpl() does not raise FE_UNDERFLOW, so only test
	 * the modes where fmal() has to raise it itself.
	 */
	fesetround(FE_DOWNWARD);
	test(fmal, 0x1.0000000000000000000000000001p-8200L,
	     0x1.ffffffffffffffffffffffffffffp-8201L, 0x1p-16494L,
	     0x1.000000000000000000000004p-16400L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	fesetround(FE_TOWARDZERO);
	test(fmal, 0x1.0000000000000000000000000001p-8200L,
	     0x1.ffffffffffffffffffffffffffffp-8201L, 0x1p-16494L,
	     0x1.000000000000000000000004p-16400L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
	fesetround(FE_UPWARD);
	test(fmal, 0x1.0000000000000000000000000001p-8200L,
	     0x1.fffffffffffffffffffffffffffep-8201L, 0x1p-16494L,
	     0x1.000000000000000000000004p-16400L,
	     ALL_STD_EXCEPT, FE_INEXACT | FE_UNDERFLOW);
#endif
}

static const int rmodes[] = {
	FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO
};

ATF_TC_WITHOUT_HEAD(zeroes);
ATF_TC_BODY(zeroes, tc)
{
#if defined(__aarch64__) || defined(__riscv)
	atf_tc_expect_fail("https://bugs.freebsd.org/290099");
#endif
	for (size_t i = 0; i < nitems(rmodes); i++) {
		debug("rmode = %d\n", rmodes[i]);
		fesetround(rmodes[i]);
		test_zeroes();
	}
}

ATF_TC_WITHOUT_HEAD(infinities);
ATF_TC_BODY(infinities, tc)
{
#if defined(__powerpc64__)
	atf_tc_expect_fail("https://bugs.freebsd.org/290099");
#endif
	for (size_t i = 0; i < nitems(rmodes); i++) {
		debug("rmode = %d\n", rmodes[i]);
		fesetround(rmodes[i]);
		test_infinities();
	}
}

ATF_TC_WITHOUT_HEAD(nans);
ATF_TC_BODY(nans, tc)
{
	fesetround(FE_TONEAREST);
	test_nans();
}


ATF_TC_WITHOUT_HEAD(small_z);
ATF_TC_BODY(small_z, tc)
{
	for (size_t i = 0; i < nitems(rmodes); i++) {
		debug("rmode = %d\n", rmodes[i]);
		fesetround(rmodes[i]);
		test_small_z();
	}
}


ATF_TC_WITHOUT_HEAD(big_z);
ATF_TC_BODY(big_z, tc)
{
	for (size_t i = 0; i < nitems(rmodes); i++) {
		debug("rmode = %d\n", rmodes[i]);
		fesetround(rmodes[i]);
		test_big_z();
	}
}

ATF_TC_WITHOUT_HEAD(accuracy);
ATF_TC_BODY(accuracy, tc)
{
	fesetround(FE_TONEAREST);
	test_accuracy();
}

ATF_TC_WITHOUT_HEAD(double_rounding);
ATF_TC_BODY(double_rounding, tc) {
	test_double_rounding();
}

ATF_TC_WITHOUT_HEAD(fmaf_subnormals);
ATF_TC_BODY(fmaf_subnormals, tc) {
	test_fmaf_subnormals();
}

ATF_TC_WITHOUT_HEAD(fma_subnormals);
ATF_TC_BODY(fma_subnormals, tc) {
	test_fma_subnormals();
}

ATF_TC_WITHOUT_HEAD(fmal_subnormals);
ATF_TC_BODY(fmal_subnormals, tc) {
	test_fmal_subnormals();
}

ATF_TC_WITHOUT_HEAD(hidden_ties);
ATF_TC_BODY(hidden_ties, tc) {
	test_hidden_ties();
}

ATF_TC_WITHOUT_HEAD(subnormals);
ATF_TC_BODY(subnormals, tc)
{
	fesetround(FE_TONEAREST);
	test_subnormals();
}

ATF_TC_WITHOUT_HEAD(subnormals_directed);
ATF_TC_BODY(subnormals_directed, tc)
{
	test_subnormals_directed();
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, zeroes);
	ATF_TP_ADD_TC(tp, infinities);
	ATF_TP_ADD_TC(tp, nans);
	ATF_TP_ADD_TC(tp, small_z);
	ATF_TP_ADD_TC(tp, big_z);
	ATF_TP_ADD_TC(tp, accuracy);
	ATF_TP_ADD_TC(tp, double_rounding);
	ATF_TP_ADD_TC(tp, fmaf_subnormals);
	ATF_TP_ADD_TC(tp, fma_subnormals);
	ATF_TP_ADD_TC(tp, fmal_subnormals);
	ATF_TP_ADD_TC(tp, hidden_ties);
	ATF_TP_ADD_TC(tp, subnormals);
	ATF_TP_ADD_TC(tp, subnormals_directed);

	/*
	 * TODO:
	 * - Cancellation tests (e.g., z = (double)x*y, but x*y is inexact)
	 */
	return (atf_no_error());
}
