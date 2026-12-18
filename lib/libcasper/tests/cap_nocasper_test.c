/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Razvan-Stefan Anton <antonrazvanstefan06@gmail.com>
 */

#include <sys/resource.h>

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef WITH_CASPER
#undef WITH_CASPER
#endif
#include <libcasper.h>

#include <atf-c.h>

ATF_TC_WITHOUT_HEAD(cap_clone_dup_failure);
ATF_TC_BODY(cap_clone_dup_failure, tc)
{
	struct rlimit rl;
	cap_channel_t *chan, *clone;
	int devnull;

	devnull = open("/dev/null", O_RDONLY);
	ATF_REQUIRE_MSG(devnull >= 0, "open /dev/null: %s", strerror(errno));

	chan = cap_wrap(devnull, CASPER_NO_UNIQ);
	ATF_REQUIRE_MSG(chan != NULL, "cap_wrap: %s", strerror(errno));

	/* Control check: cloning succeeds while file descriptors are available. */
	clone = cap_clone(chan);
	ATF_REQUIRE_MSG(clone != NULL, "cap_clone: %s", strerror(errno));
	ATF_REQUIRE_EQ(CASPER_NO_UNIQ, clone->cch_flags);
	cap_close(clone);

	/* Exhaust file descriptors so dup(2) inside cap_clone() fails. */
	rl.rlim_cur = 16;
	rl.rlim_max = 16;
	ATF_REQUIRE_MSG(setrlimit(RLIMIT_NOFILE, &rl) == 0,
	    "setrlimit: %s", strerror(errno));
	while (open("/dev/null", O_RDONLY) >= 0)
		continue;

	errno = 0;
	clone = cap_clone(chan);
	ATF_REQUIRE_EQ(NULL, clone);
	ATF_REQUIRE_EQ(EMFILE, errno);

	cap_close(chan);
}

ATF_TP_ADD_TCS(tp)
{

	ATF_TP_ADD_TC(tp, cap_clone_dup_failure);
	return (atf_no_error());
}
