/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * I/O between a tmpfs file and its own mapping, with the user buffer
 * mapping the file page that is written or read.  The file is mapped
 * before its pages are populated, and the pages touched before the I/O
 * are kept away from the tested pages, so that neither mmap(2) nor the
 * fault-around prefaults the buffer, and the copy faults on it.  The fault
 * must not wait for the busy of the file page held by the I/O itself,
 * otherwise the test hangs.
 */

#include <sys/param.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/uio.h>

#include <atf-c.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <mntopts.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define	NPAGES		16

static void
mount_fs(const char *fstype, const char *fspath, const char *target,
    bool pgread)
{
	struct iovec *iov;
	char errmsg[256];
	int error, iovlen;

	iov = NULL;
	iovlen = 0;

	ATF_REQUIRE(mkdir(fspath, 0755) == 0);
	build_iovec(&iov, &iovlen, "fstype", __DECONST(char *, fstype),
	    (size_t)-1);
	build_iovec(&iov, &iovlen, "fspath", __DECONST(char *, fspath),
	    (size_t)-1);
	if (target != NULL) {
		build_iovec(&iov, &iovlen, "target", __DECONST(char *, target),
		    (size_t)-1);
	}
	if (pgread)
		build_iovec(&iov, &iovlen, "pgread", NULL, 0);
	build_iovec(&iov, &iovlen, "errmsg", errmsg, sizeof(errmsg));
	errmsg[0] = '\0';
	error = nmount(iov, iovlen, 0);
	ATF_REQUIRE_MSG(error == 0, "nmount %s: %s", fstype,
	    errmsg[0] != '\0' ? errmsg : strerror(errno));
	free_iovec(&iov, &iovlen);
}

static void
unmount_fs(const char *fspath)
{
	if (unmount(fspath, MNT_FORCE) != 0)
		warn("unmount %s", fspath);
}

/*
 * Create the file of NPAGES pages, map it with mflags, and populate the
 * pages listed in pidx with a pattern, which is also stored into
 * *expectedp.  For a private mapping, COW the last page to create the
 * shadow object.  A fault for read on another page is then resolved in the
 * file object below the shadow, and busies the file page, while a busy
 * page of the top object is mapped for read without busying it.
 */
static char *
setup(const char *path, int mflags, const size_t *pidx, size_t npidx,
    int *fdp, char **expectedp)
{
	char *expected, *p;
	size_t i, len, off, ps;
	int fd;

	ps = getpagesize();
	len = NPAGES * ps;
	fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0644);
	ATF_REQUIRE_MSG(fd >= 0, "open %s: %s", path, strerror(errno));
	ATF_REQUIRE_MSG(ftruncate(fd, len) == 0, "ftruncate: %s",
	    strerror(errno));
	p = mmap(NULL, len, PROT_READ | PROT_WRITE, mflags, fd, 0);
	ATF_REQUIRE_MSG(p != MAP_FAILED, "mmap: %s", strerror(errno));

	expected = calloc(1, len);
	ATF_REQUIRE(expected != NULL);
	for (i = 0; i < npidx; i++) {
		for (off = pidx[i] * ps; off < (pidx[i] + 1) * ps; off++)
			expected[off] = (char)(off % 251);
		ATF_REQUIRE_MSG(pwrite(fd, expected + pidx[i] * ps, ps,
		    pidx[i] * ps) == (ssize_t)ps, "pwrite: %s", strerror(errno));
	}
	if ((mflags & MAP_PRIVATE) != 0)
		p[len - 1] = 1;

	*fdp = fd;
	*expectedp = expected;
	return (p);
}

static void
finish(int fd, char *p, char *expected)
{
	char *buf;
	size_t len;

	len = NPAGES * getpagesize();
	buf = malloc(len);
	ATF_REQUIRE(buf != NULL);
	ATF_REQUIRE_MSG(pread(fd, buf, len, 0) == (ssize_t)len, "pread: %s",
	    strerror(errno));
	ATF_CHECK_MSG(memcmp(buf, expected, len) == 0,
	    "unexpected file contents");
	free(buf);
	free(expected);
	ATF_REQUIRE(munmap(p, len) == 0);
	ATF_REQUIRE(close(fd) == 0);
}

static void
do_write_from_private_mapping(const char *path)
{
	const size_t pidx[] = { 0, 8, 9 };
	char *expected, *p;
	size_t ps;
	int fd;

	ps = getpagesize();
	p = setup(path, MAP_PRIVATE, pidx, nitems(pidx), &fd, &expected);

	/* The source is in the destination page. */
	ATF_REQUIRE_MSG(pwrite(fd, p + 100, 200, 1000) == 200, "pwrite: %s",
	    strerror(errno));
	memcpy(expected + 1000, expected + 100, 200);

	/* The source spans two pages, the second one is the destination. */
	ATF_REQUIRE_MSG(pwrite(fd, p + 9 * ps - 100, 300, 9 * ps + 1000) ==
	    300, "pwrite: %s", strerror(errno));
	memcpy(expected + 9 * ps + 1000, expected + 9 * ps - 100, 300);

	finish(fd, p, expected);
}

static void
do_read_into_shared_mapping(const char *path)
{
	const size_t pidx[] = { 0, 8, 9 };
	char *expected, *p;
	size_t ps;
	int fd;

	ps = getpagesize();
	p = setup(path, MAP_SHARED, pidx, nitems(pidx), &fd, &expected);

	/* The destination is in the source page. */
	ATF_REQUIRE_MSG(pread(fd, p + 1000, 200, 100) == 200, "pread: %s",
	    strerror(errno));
	memcpy(expected + 1000, expected + 100, 200);

	/* The destination spans two pages, the second one is the source. */
	ATF_REQUIRE_MSG(pread(fd, p + 9 * ps - 100, 300, 9 * ps + 1000) ==
	    300, "pread: %s", strerror(errno));
	memcpy(expected + 9 * ps - 100, expected + 9 * ps + 1000, 300);

	finish(fd, p, expected);
}

ATF_TC_WITH_CLEANUP(write_from_private_mapping);
ATF_TC_HEAD(write_from_private_mapping, tc)
{
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(write_from_private_mapping, tc)
{
	mount_fs("tmpfs", "mnt", NULL, false);
	do_write_from_private_mapping("mnt/file");
}
ATF_TC_CLEANUP(write_from_private_mapping, tc)
{
	unmount_fs("mnt");
}

/* tmpfs_read() */
ATF_TC_WITH_CLEANUP(read_into_shared_mapping);
ATF_TC_HEAD(read_into_shared_mapping, tc)
{
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(read_into_shared_mapping, tc)
{
	mount_fs("tmpfs", "mnt", NULL, false);
	do_read_into_shared_mapping("mnt/file");
}
ATF_TC_CLEANUP(read_into_shared_mapping, tc)
{
	unmount_fs("mnt");
}

/* tmpfs_read_pgcache() */
ATF_TC_WITH_CLEANUP(read_into_shared_mapping_pgread);
ATF_TC_HEAD(read_into_shared_mapping_pgread, tc)
{
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(read_into_shared_mapping_pgread, tc)
{
	mount_fs("tmpfs", "mnt", NULL, true);
	do_read_into_shared_mapping("mnt/file");
}
ATF_TC_CLEANUP(read_into_shared_mapping_pgread, tc)
{
	unmount_fs("mnt");
}

/* null_read_pgcache() over tmpfs_read_pgcache() */
ATF_TC_WITH_CLEANUP(read_into_shared_mapping_nullfs);
ATF_TC_HEAD(read_into_shared_mapping_nullfs, tc)
{
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(read_into_shared_mapping_nullfs, tc)
{
	mount_fs("tmpfs", "mnt", NULL, true);
	mount_fs("nullfs", "mnt2", "mnt", false);
	do_read_into_shared_mapping("mnt2/file");
}
ATF_TC_CLEANUP(read_into_shared_mapping_nullfs, tc)
{
	unmount_fs("mnt2");
	unmount_fs("mnt");
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, write_from_private_mapping);
	ATF_TP_ADD_TC(tp, read_into_shared_mapping);
	ATF_TP_ADD_TC(tp, read_into_shared_mapping_pgread);
	ATF_TP_ADD_TC(tp, read_into_shared_mapping_nullfs);
	return (atf_no_error());
}
