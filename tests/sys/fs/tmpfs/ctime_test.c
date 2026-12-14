/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * The ctime of a tmpfs file must change when utimensat(2) sets a time, and
 * when an extended attribute is set or deleted.  Each check first waits
 * for time_second to pass the old ctime, so that the update is visible
 * with any vfs.timestamp_precision.
 */

#include <sys/param.h>
#include <sys/extattr.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>

#include <atf-c.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <mntopts.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define	MNT		"mnt"
#define	FPATH		MNT "/file"

static void
mount_tmpfs(void)
{
	struct iovec *iov;
	char errmsg[256];
	int iovlen;

	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	iov = NULL;
	iovlen = 0;
	build_iovec(&iov, &iovlen, "fstype", __DECONST(char *, "tmpfs"),
	    (size_t)-1);
	build_iovec(&iov, &iovlen, "fspath", __DECONST(char *, MNT),
	    (size_t)-1);
	build_iovec(&iov, &iovlen, "errmsg", errmsg, sizeof(errmsg));
	errmsg[0] = '\0';
	ATF_REQUIRE_MSG(nmount(iov, iovlen, 0) == 0, "nmount: %s",
	    errmsg[0] != '\0' ? errmsg : strerror(errno));
	free_iovec(&iov, &iovlen);
}

static void
unmount_tmpfs(void)
{
	if (unmount(MNT, MNT_FORCE) != 0)
		warn("unmount");
}

static void
create(void)
{
	int fd;

	fd = open(FPATH, O_WRONLY | O_CREAT | O_EXCL, 0644);
	ATF_REQUIRE_MSG(fd >= 0, "open: %s", strerror(errno));
	ATF_REQUIRE(close(fd) == 0);
}

static struct timespec
ctime_wait(void)
{
	struct stat sb;
	struct timespec now;

	ATF_REQUIRE(stat(FPATH, &sb) == 0);
	for (;;) {
		ATF_REQUIRE(clock_gettime(CLOCK_SECOND, &now) == 0);
		if (now.tv_sec > sb.st_ctim.tv_sec)
			break;
		usleep(10000);
	}
	return (sb.st_ctim);
}

static bool
ctime_changed(const struct timespec *old)
{
	struct stat sb;

	ATF_REQUIRE(stat(FPATH, &sb) == 0);
	return (timespeccmp(&sb.st_ctim, old, !=));
}

static void
set_times(long atime, long mtime)
{
	struct timespec ts[2];

	ts[0].tv_sec = ts[1].tv_sec = 0;
	ts[0].tv_nsec = atime;
	ts[1].tv_nsec = mtime;
	ATF_REQUIRE_MSG(utimensat(AT_FDCWD, FPATH, ts, 0) == 0,
	    "utimensat: %s", strerror(errno));
}

ATF_TC_WITH_CLEANUP(utimensat);
ATF_TC_HEAD(utimensat, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Setting atime or mtime with utimensat(2) updates ctime");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(utimensat, tc)
{
	struct timespec old;

	mount_tmpfs();
	create();

	old = ctime_wait();
	set_times(UTIME_NOW, UTIME_OMIT);
	ATF_CHECK_MSG(ctime_changed(&old), "setting atime kept ctime");

	/*
	 * Use UTIME_NOW, since an mtime below the birth time also sets the
	 * birth time, which updates ctime by itself.
	 */
	old = ctime_wait();
	set_times(UTIME_OMIT, UTIME_NOW);
	ATF_CHECK_MSG(ctime_changed(&old), "setting mtime kept ctime");

	/* With both times omitted, nothing is marked for update. */
	old = ctime_wait();
	set_times(UTIME_OMIT, UTIME_OMIT);
	ATF_CHECK_MSG(!ctime_changed(&old),
	    "omitting both times changed ctime");
}
ATF_TC_CLEANUP(utimensat, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(extattr);
ATF_TC_HEAD(extattr, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Setting or deleting an extended attribute updates ctime");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(extattr, tc)
{
	struct timespec old;

	mount_tmpfs();
	create();

	old = ctime_wait();
	ATF_REQUIRE_MSG(extattr_set_file(FPATH, EXTATTR_NAMESPACE_USER, "a",
	    "b", 1) == 1, "extattr_set_file: %s", strerror(errno));
	ATF_CHECK_MSG(ctime_changed(&old), "setting attribute kept ctime");

	/* The replacement fails on the copyin of the value. */
	old = ctime_wait();
	ATF_REQUIRE_ERRNO(EFAULT, extattr_set_file(FPATH,
	    EXTATTR_NAMESPACE_USER, "a", NULL, 1) == -1);
	ATF_CHECK_MSG(!ctime_changed(&old), "failed set changed ctime");

	old = ctime_wait();
	ATF_REQUIRE_MSG(extattr_delete_file(FPATH, EXTATTR_NAMESPACE_USER,
	    "a") == 0, "extattr_delete_file: %s", strerror(errno));
	ATF_CHECK_MSG(ctime_changed(&old), "deleting attribute kept ctime");
}
ATF_TC_CLEANUP(extattr, tc)
{
	unmount_tmpfs();
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, utimensat);
	ATF_TP_ADD_TC(tp, extattr);

	return (atf_no_error());
}
