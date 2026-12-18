/*
 * Copyright (c) 2026 Amir Shakeri <amirmuhammadshk@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <fenv.h>
#include <float.h>
#include <math.h>

#include "test-utils.h"

#pragma STDC FENV_ACCESS ON

#define	TEST_ZERO(type, value, expected) do {				\
	volatile type x = (value);					\
	int result;							\
	ATF_REQUIRE_EQ(0, feclearexcept(FE_ALL_EXCEPT));		\
	result = !!iszero(x);						\
	CHECK_FP_EXCEPTIONS(0, ALL_STD_EXCEPT);				\
	ATF_CHECK_EQ((expected), result);				\
} while (0)

#define	TEST_ALL(value, expected) do {					\
	TEST_ZERO(float, value, expected);				\
	TEST_ZERO(double, value, expected);				\
	TEST_ZERO(long double, value, expected);			\
} while (0)

ATF_TC_WITHOUT_HEAD(zero);
ATF_TC_BODY(zero, tc)
{
	TEST_ALL(0.0, 1);
	TEST_ALL(-0.0, 1);
}

ATF_TC_WITHOUT_HEAD(nonzero);
ATF_TC_BODY(nonzero, tc)
{
	TEST_ALL(1.0, 0);
	TEST_ALL(-1.0, 0);
	TEST_ALL(0.5, 0);
	TEST_ALL(INFINITY, 0);
	TEST_ALL(-INFINITY, 0);
	TEST_ALL(NAN, 0);

	TEST_ZERO(float, FLT_TRUE_MIN, 0);
	TEST_ZERO(double, DBL_TRUE_MIN, 0);
	TEST_ZERO(long double, LDBL_TRUE_MIN, 0);
}

/*
 * Classification of a signaling NaN must not raise FE_INVALID when
 * the argument is already in its semantic type.  On i386, passing a
 * float or double loads it onto the x87 stack, which converts it to
 * extended precision and raises FE_INVALID, so only long double can
 * be checked there.
 */
ATF_TC_WITHOUT_HEAD(signaling_nan);
ATF_TC_BODY(signaling_nan, tc)
{
#ifndef __i386__
	TEST_ZERO(float, __builtin_nansf(""), 0);
	TEST_ZERO(double, __builtin_nans(""), 0);
#endif
	TEST_ZERO(long double, __builtin_nansl(""), 0);
}

ATF_TC_WITHOUT_HEAD(single_evaluation);
ATF_TC_BODY(single_evaluation, tc)
{
	double values[] = { 0.0, 1.0 };
	int i = 0;

	ATF_CHECK(iszero(values[i++]));
	ATF_CHECK_EQ(1, i);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, zero);
	ATF_TP_ADD_TC(tp, nonzero);
	ATF_TP_ADD_TC(tp, signaling_nan);
	ATF_TP_ADD_TC(tp, single_evaluation);

	return (atf_no_error());
}
