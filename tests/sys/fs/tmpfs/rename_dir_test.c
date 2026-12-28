/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * A directory which is replaced by rename(2) must be removed in the same
 * way as by rmdir(2).
 */

#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>

#include <atf-c.h>
#include <errno.h>
#include <fcntl.h>
#include <mntopts.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define	MNT		"mnt"

static void
mount_tmpfs(void)
{
	struct iovec *iov;
	int iovlen;

	iov = NULL;
	iovlen = 0;
	build_iovec(&iov, &iovlen, "fstype", __DECONST(char *, "tmpfs"),
	    (size_t)-1);
	build_iovec(&iov, &iovlen, "fspath", __DECONST(char *, MNT),
	    (size_t)-1);
	ATF_REQUIRE_EQ(0, mkdir(MNT, 0755));
	ATF_REQUIRE_MSG(nmount(iov, iovlen, 0) == 0, "nmount: %s",
	    strerror(errno));
	free_iovec(&iov, &iovlen);
}

static void
check_nlink(const char *path, nlink_t nlink)
{
	struct stat sb;

	ATF_REQUIRE_EQ(0, stat(path, &sb));
	ATF_REQUIRE_EQ_MSG(nlink, sb.st_nlink, "%s: %ju links, not %ju", path,
	    (uintmax_t)sb.st_nlink, (uintmax_t)nlink);
}

ATF_TC_WITH_CLEANUP(links);
ATF_TC_HEAD(links, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "The link of the parent and the inode are released");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(links, tc)
{
	struct statfs after, before;
	int i;

	mount_tmpfs();
	ATF_REQUIRE_EQ(0, mkdir(MNT "/a", 0755));
	ATF_REQUIRE_EQ(0, mkdir(MNT "/a/old", 0755));
	ATF_REQUIRE_EQ(0, mkdir(MNT "/b", 0755));
	ATF_REQUIRE_EQ(0, mkdir(MNT "/b/old", 0755));
	ATF_REQUIRE_EQ(0, statfs(MNT, &before));

	for (i = 0; i < 10; i++) {
		/* From the same directory, and from another one. */
		ATF_REQUIRE_EQ(0, mkdir(MNT "/a/new", 0755));
		ATF_REQUIRE_EQ(0, rename(MNT "/a/new", MNT "/a/old"));
		ATF_REQUIRE_EQ(0, mkdir(MNT "/a/new", 0755));
		ATF_REQUIRE_EQ(0, rename(MNT "/a/new", MNT "/b/old"));
	}
	check_nlink(MNT, 4);
	check_nlink(MNT "/a", 3);
	check_nlink(MNT "/a/old", 2);
	check_nlink(MNT "/b", 3);
	check_nlink(MNT "/b/old", 2);
	ATF_REQUIRE_EQ(0, statfs(MNT, &after));
	ATF_REQUIRE_EQ(before.f_ffree, after.f_ffree);
}
ATF_TC_CLEANUP(links, tc)
{
	(void)unmount(MNT, MNT_FORCE);
}

ATF_TC_WITH_CLEANUP(open_dir);
ATF_TC_HEAD(open_dir, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "No files can be created in the replaced directory");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(open_dir, tc)
{
	struct stat sb;
	int fd;

	mount_tmpfs();
	ATF_REQUIRE_EQ(0, mkdir(MNT "/new", 0755));
	ATF_REQUIRE_EQ(0, mkdir(MNT "/old", 0755));
	fd = open(MNT "/old", O_RDONLY | O_DIRECTORY);
	ATF_REQUIRE(fd >= 0);
	ATF_REQUIRE_EQ(0, rename(MNT "/new", MNT "/old"));

	ATF_REQUIRE_EQ(0, fstat(fd, &sb));
	ATF_REQUIRE_EQ(0, sb.st_nlink);
	ATF_REQUIRE_ERRNO(ENOENT, openat(fd, "f", O_CREAT | O_RDWR,
	    0644) == -1);
	ATF_REQUIRE_ERRNO(ENOENT, mkdirat(fd, "d", 0755) == -1);
	ATF_REQUIRE_EQ(0, close(fd));
}
ATF_TC_CLEANUP(open_dir, tc)
{
	(void)unmount(MNT, MNT_FORCE);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, links);
	ATF_TP_ADD_TC(tp, open_dir);

	return (atf_no_error());
}
