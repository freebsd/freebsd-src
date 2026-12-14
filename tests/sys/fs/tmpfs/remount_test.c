/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Remount of tmpfs with the options that cannot be changed.  The mount
 * adjusts some values, e.g. rounds the size up to pages, and the remount
 * must accept the original value.  The remount gets the options of the
 * mount merged in, so this matters even if it does not pass the option.
 */

#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>

#include <atf-c.h>
#include <err.h>
#include <errno.h>
#include <limits.h>
#include <mntopts.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define	MNT		"mnt"

static char errmsg[256];

/*
 * Mount tmpfs at MNT, or update the mount with MNT_UPDATE, with the
 * NULL-terminated list of option name and value pairs.  Return the errno,
 * leaving the reason in errmsg.
 */
static int
tmpfs_nmount(int flags, ...)
{
	struct iovec *iov;
	va_list ap;
	char *name;
	int error, iovlen;

	iov = NULL;
	iovlen = 0;
	build_iovec(&iov, &iovlen, "fstype", __DECONST(char *, "tmpfs"),
	    (size_t)-1);
	build_iovec(&iov, &iovlen, "fspath", __DECONST(char *, MNT),
	    (size_t)-1);
	va_start(ap, flags);
	while ((name = va_arg(ap, char *)) != NULL)
		build_iovec(&iov, &iovlen, name, va_arg(ap, char *),
		    (size_t)-1);
	va_end(ap);
	build_iovec(&iov, &iovlen, "errmsg", errmsg, sizeof(errmsg));
	errmsg[0] = '\0';
	error = nmount(iov, iovlen, flags) == 0 ? 0 : errno;
	if (error != 0 && errmsg[0] == '\0')
		strlcpy(errmsg, strerror(error), sizeof(errmsg));
	free_iovec(&iov, &iovlen);
	return (error);
}

static void
unmount_tmpfs(void)
{
	if (unmount(MNT, MNT_FORCE) != 0)
		warn("unmount");
}

ATF_TC_WITH_CLEANUP(size_unaligned);
ATF_TC_HEAD(size_unaligned, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Remount with a size that is not page-aligned");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(size_unaligned, tc)
{
	struct statfs sfs;
	char size[32], same[32], other[32];
	long pgsz;

	pgsz = getpagesize();
	snprintf(size, sizeof(size), "%ld", 100 * pgsz + 1);
	snprintf(same, sizeof(same), "%ld", 101 * pgsz);
	snprintf(other, sizeof(other), "%ld", 102 * pgsz);

	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	ATF_REQUIRE_MSG(tmpfs_nmount(0, "size", size, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE(statfs(MNT, &sfs) == 0);
	ATF_REQUIRE_INTEQ(101, sfs.f_blocks);

	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, "size", size, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, "size", same, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE_INTEQ(EOPNOTSUPP, tmpfs_nmount(MNT_UPDATE, "size", other,
	    NULL));
}
ATF_TC_CLEANUP(size_unaligned, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(size_unlimited);
ATF_TC_HEAD(size_unlimited, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Remount with a size that is treated as unlimited");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(size_unlimited, tc)
{
	char size[32];

	/*
	 * Rounding up to pages would overflow, so there is no limit.  OFF_MAX
	 * itself is rejected, as strtoq() returns it on overflow.
	 */
	snprintf(size, sizeof(size), "%jd", (intmax_t)OFF_MAX - 1);
	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	ATF_REQUIRE_MSG(tmpfs_nmount(0, "size", size, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, "size", size, NULL) == 0,
	    "nmount: %s", errmsg);
}
ATF_TC_CLEANUP(size_unlimited, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(inodes_default);
ATF_TC_HEAD(inodes_default, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Remount with an inodes value that selects the default");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(inodes_default, tc)
{
	/* An inodes value up to 3 selects the default, derived from size. */
	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	ATF_REQUIRE_MSG(tmpfs_nmount(0, "size", "1m", "inodes", "1",
	    NULL) == 0, "nmount: %s", errmsg);
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, "inodes", "3", NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE_INTEQ(EOPNOTSUPP, tmpfs_nmount(MNT_UPDATE, "inodes",
	    "1000", NULL));
}
ATF_TC_CLEANUP(inodes_default, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(inodes_clamped);
ATF_TC_HEAD(inodes_clamped, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Remount with an inodes value that was clamped to INT_MAX");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(inodes_clamped, tc)
{
	struct statfs sfs;
	char inodes[32];

	snprintf(inodes, sizeof(inodes), "%jd", (intmax_t)INT_MAX + 1);
	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	ATF_REQUIRE_MSG(tmpfs_nmount(0, "inodes", inodes, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE(statfs(MNT, &sfs) == 0);
	ATF_REQUIRE_INTEQ(INT_MAX, sfs.f_files);

	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, "inodes", inodes, NULL) == 0,
	    "nmount: %s", errmsg);
}
ATF_TC_CLEANUP(inodes_clamped, tc)
{
	unmount_tmpfs();
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, size_unaligned);
	ATF_TP_ADD_TC(tp, size_unlimited);
	ATF_TP_ADD_TC(tp, inodes_default);
	ATF_TP_ADD_TC(tp, inodes_clamped);

	return (atf_no_error());
}
