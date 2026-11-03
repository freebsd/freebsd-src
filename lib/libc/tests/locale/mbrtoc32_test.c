/*-
 * SPDX-License-Identifier: BSD-2-Clause
 */
/*
 * Test program for mbrtoc32() as specified by ISO/IEC 9899:2011.
 */

#include <atf-c.h>
#include <errno.h>
#include <locale.h>
#include <string.h>
#include <uchar.h>

static void
require_lc_ctype(const char *locale_name)
{
	char *lc_ctype_set;

	lc_ctype_set = setlocale(LC_CTYPE, locale_name);
	if (lc_ctype_set == NULL)
		atf_tc_fail("setlocale(LC_CTYPE, \"%s\") failed; errno=%d",
		    locale_name, errno);

	ATF_REQUIRE(strcmp(lc_ctype_set, locale_name) == 0);
}

static mbstate_t s;
static char32_t c32;

ATF_TC_WITHOUT_HEAD(mbrtoc32_gb18030_test);
ATF_TC_BODY(mbrtoc32_gb18030_test, tc)
{
	require_lc_ctype("zh_CN.GB18030");

	/* Double-byte character. */
	memset(&s, 0, sizeof(s));
	c32 = 0;
	ATF_REQUIRE(mbrtoc32(&c32, "\xb0\xa1", 2, &s) == 2);
	ATF_REQUIRE(c32 == 0x554a);

	/* First, an arbitrary and last character outside the BMP. */
	memset(&s, 0, sizeof(s));
	c32 = 0;
	ATF_REQUIRE(mbrtoc32(&c32, "\x90\x30\x81\x30", 4, &s) == 4);
	ATF_REQUIRE(c32 == 0x10000);
	memset(&s, 0, sizeof(s));
	c32 = 0;
	ATF_REQUIRE(mbrtoc32(&c32, "\x94\x39\xfd\x37", 4, &s) == 4);
	ATF_REQUIRE(c32 == 0x1f60b);
	memset(&s, 0, sizeof(s));
	c32 = 0;
	ATF_REQUIRE(mbrtoc32(&c32, "\xe3\x32\x9a\x35", 4, &s) == 4);
	ATF_REQUIRE(c32 == 0x10ffff);

	/* Well-formed, but beyond U+10FFFF. */
	memset(&s, 0, sizeof(s));
	errno = 0;
	ATF_REQUIRE(mbrtoc32(&c32, "\xe3\x32\x9a\x36", 4, &s) == (size_t)-1);
	ATF_REQUIRE(errno == EILSEQ);

	/* Restarting in the middle of a four-byte character. */
	memset(&s, 0, sizeof(s));
	c32 = 0;
	ATF_REQUIRE(mbrtoc32(&c32, "\x94\x39", 2, &s) == (size_t)-2);
	ATF_REQUIRE(mbrtoc32(&c32, "\xfd\x37", 2, &s) == 2);
	ATF_REQUIRE(c32 == 0x1f60b);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, mbrtoc32_gb18030_test);

	return (atf_no_error());
}
