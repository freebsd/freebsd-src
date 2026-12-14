/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * The size, inodes, maxfilesize and easize options of tmpfs take a number
 * with an optional k, m, g or t suffix.  A malformed value, or a value
 * that does not fit into off_t, must fail the mount or the update with
 * EINVAL, instead of being ignored or wrapped.
 */

#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>

#include <atf-c.h>
#include <errno.h>
#include <mntopts.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

#define	MNT		"mnt"

static char errmsg[256];

static const char *const size_opts[] = {
	"size", "inodes", "maxfilesize", "easize",
};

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

/* Mount with the size, check the size reported by statfs(2), unmount. */
static void
check_size(const char *val, uint64_t size)
{
	struct statfs sfs;

	ATF_REQUIRE_MSG(tmpfs_nmount(0, "size", val, NULL) == 0,
	    "size=%s: %s", val, errmsg);
	ATF_REQUIRE(statfs(MNT, &sfs) == 0);
	ATF_CHECK_MSG(sfs.f_blocks * sfs.f_bsize == size,
	    "size=%s: %ju bytes", val, (uintmax_t)(sfs.f_blocks * sfs.f_bsize));
	ATF_REQUIRE(unmount(MNT, 0) == 0);
}

/* Check that the mount with the size succeeds, and unmount. */
static void
check_mount(const char *val)
{
	int error;

	error = tmpfs_nmount(0, "size", val, NULL);
	ATF_CHECK_MSG(error == 0, "size=%s: %s", val, errmsg);
	if (error == 0)
		ATF_REQUIRE(unmount(MNT, 0) == 0);
}

/*
 * Check that the mount, or the update with MNT_UPDATE, with the option
 * fails with EINVAL.  Undo an unexpected mount.
 */
static void
check_einval(int flags, const char *name, const char *val)
{
	int error;

	error = tmpfs_nmount(flags, name, val, NULL);
	ATF_CHECK_MSG(error == EINVAL, "%s=%s: %s", name,
	    val != NULL ? val : "(none)", error == 0 ? "accepted" : errmsg);
	if (error == 0 && (flags & MNT_UPDATE) == 0)
		ATF_REQUIRE(unmount(MNT, 0) == 0);
}

static void
unmount_tmpfs(void)
{
	(void)unmount(MNT, MNT_FORCE);
}

ATF_TC_WITH_CLEANUP(suffixes);
ATF_TC_HEAD(suffixes, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "The k, m, g and t suffixes multiply the size by powers of 1024");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(suffixes, tc)
{
	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	check_size("65536", (uint64_t)64 << 10);
	check_size("64k", (uint64_t)64 << 10);
	check_size("64K", (uint64_t)64 << 10);
	check_size("1m", (uint64_t)1 << 20);
	check_size("1M", (uint64_t)1 << 20);
	check_size("1g", (uint64_t)1 << 30);
	check_size("1G", (uint64_t)1 << 30);
	check_size("1t", (uint64_t)1 << 40);
	check_size("1T", (uint64_t)1 << 40);
}
ATF_TC_CLEANUP(suffixes, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(invalid);
ATF_TC_HEAD(invalid, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "A malformed value fails the mount with EINVAL");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(invalid, tc)
{
	static const char *const vals[] = {
		NULL, "", "x", "k", "1x", "1p", "1GB", "-1",
	};
	u_int i, j;

	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	for (i = 0; i < nitems(size_opts); i++) {
		for (j = 0; j < nitems(vals); j++)
			check_einval(0, size_opts[i], vals[j]);
	}
}
ATF_TC_CLEANUP(invalid, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(overflow);
ATF_TC_HEAD(overflow, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "A size that does not fit into off_t fails the mount with EINVAL");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(overflow, tc)
{
	static const char *const vals[] = {
		"9223372036854775808",	/* 2^63, strtoq() overflows */
		"9007199254740992k",	/* 2^63 */
		"9007199254740992m",	/* 2^73 */
		"9007199254740992g",	/* 2^83 */
		"9007199254740992t",	/* 2^93 */
		"8388608t",		/* 2^63 */
		"16777216t",		/* 2^64, wraps to 0 */
		"18014398509481985k",	/* 2^64 + 2^10, wraps to 2^10 */
	};
	u_int i;

	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	for (i = 0; i < nitems(vals); i++)
		check_einval(0, "size", vals[i]);

	/* The values just below 2^63 still fit. */
	check_mount("9223372036854775806");
	check_mount("9007199254740991k");
	check_mount("8796093022207m");
	check_mount("8589934591g");
	check_mount("8388607t");
}
ATF_TC_CLEANUP(overflow, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(update);
ATF_TC_HEAD(update, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "A malformed or overflowing value fails the update with EINVAL");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(update, tc)
{
	struct statfs sfs;
	u_int i;

	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	ATF_REQUIRE_MSG(tmpfs_nmount(0, "size", "1m", NULL) == 0,
	    "nmount: %s", errmsg);
	for (i = 0; i < nitems(size_opts); i++) {
		check_einval(MNT_UPDATE, size_opts[i], "1x");
		check_einval(MNT_UPDATE, size_opts[i], "16777216t");
	}
	ATF_REQUIRE(statfs(MNT, &sfs) == 0);
	ATF_CHECK_INTEQ(1024 * 1024, sfs.f_blocks * sfs.f_bsize);
}
ATF_TC_CLEANUP(update, tc)
{
	unmount_tmpfs();
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, suffixes);
	ATF_TP_ADD_TC(tp, invalid);
	ATF_TP_ADD_TC(tp, overflow);
	ATF_TP_ADD_TC(tp, update);

	return (atf_no_error());
}
