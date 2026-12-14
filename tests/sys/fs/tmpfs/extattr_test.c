/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Accounting of the memory of tmpfs extended attributes against the
 * easize mount option.  An attribute is charged the length of its name
 * and value plus a header, and the sizes below leave about 1KB for the
 * header.  A lost charge or a lost release shows up as a wrong result of
 * a later extattr_set_file(2).
 */

#include <sys/param.h>
#include <sys/extattr.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/un.h>

#include <atf-c.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <mntopts.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

#define	MNT		"mnt"
#define	FILE1		MNT "/file1"
#define	FILE2		MNT "/file2"
#define	SOCK		MNT "/sock"
#define	CHR		MNT "/chr"
#define	VALSZ		3000
#define	FILLSZ		4096

static char errmsg[256];
static char val[2 * VALSZ];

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
mount_tmpfs(const char *size, const char *easize)
{
	ATF_REQUIRE(mkdir(MNT, 0755) == 0);
	ATF_REQUIRE_MSG(tmpfs_nmount(0, "size", size, "easize", easize,
	    NULL) == 0, "nmount: %s", errmsg);
}

static void
unmount_tmpfs(void)
{
	if (unmount(MNT, MNT_FORCE) != 0)
		warn("unmount");
}

static void
create(const char *path)
{
	int fd;

	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
	ATF_REQUIRE_MSG(fd >= 0, "open %s: %s", path, strerror(errno));
	ATF_REQUIRE(close(fd) == 0);
}

static ssize_t
setea(const char *path, const char *name, size_t len)
{
	return (extattr_set_file(path, EXTATTR_NAMESPACE_USER, name, val,
	    len));
}

ATF_TC_WITH_CLEANUP(free_node);
ATF_TC_HEAD(free_node, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Removing a file releases the memory of its attributes");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(free_node, tc)
{
	int i;

	/* One attribute fits into easize, two do not. */
	mount_tmpfs("0", "4096");
	for (i = 0; i < 3; i++) {
		create(FILE1);
		ATF_REQUIRE_MSG(setea(FILE1, "a", VALSZ) == VALSZ,
		    "extattr_set_file: %s", strerror(errno));
		ATF_REQUIRE(unlink(FILE1) == 0);
	}
}
ATF_TC_CLEANUP(free_node, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(limit_lowered);
ATF_TC_HEAD(limit_lowered, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Removing attributes releases their memory when easize was "
	    "lowered below the usage");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(limit_lowered, tc)
{
	mount_tmpfs("0", "8192");
	create(FILE1);
	create(FILE2);
	ATF_REQUIRE_MSG(setea(FILE1, "a", VALSZ) == VALSZ,
	    "extattr_set_file: %s", strerror(errno));
	ATF_REQUIRE_MSG(setea(FILE2, "a", VALSZ) == VALSZ,
	    "extattr_set_file: %s", strerror(errno));

	/*
	 * Lower easize below the size of one attribute, so that the usage
	 * is still above it after the first removal.
	 */
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, "easize", "2048", NULL) == 0,
	    "nmount: %s", errmsg);
	ATF_REQUIRE(extattr_delete_file(FILE1, EXTATTR_NAMESPACE_USER,
	    "a") == 0);
	ATF_REQUIRE(extattr_delete_file(FILE2, EXTATTR_NAMESPACE_USER,
	    "a") == 0);
	ATF_REQUIRE_MSG(setea(FILE1, "b", VALSZ / 3) == VALSZ / 3,
	    "extattr_set_file: %s", strerror(errno));
}
ATF_TC_CLEANUP(limit_lowered, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(replace_fault);
ATF_TC_HEAD(replace_fault, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "A replacement that faults on the new value keeps the old "
	    "attribute charged, also on a full tmpfs");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(replace_fault, tc)
{
	ssize_t n;
	int fd;

	mount_tmpfs("1m", "8192");
	create(FILE1);
	ATF_REQUIRE_MSG(setea(FILE1, "a", VALSZ) == VALSZ,
	    "extattr_set_file: %s", strerror(errno));

	/* Fill tmpfs, so that no charge passes the free pages check. */
	fd = open(FILE2, O_WRONLY | O_CREAT | O_EXCL, 0644);
	ATF_REQUIRE_MSG(fd >= 0, "open %s: %s", FILE2, strerror(errno));
	while ((n = write(fd, val, FILLSZ)) == FILLSZ)
		continue;
	ATF_REQUIRE_ERRNO(ENOSPC, n == -1);
	ATF_REQUIRE(close(fd) == 0);

	/*
	 * The replacement by a smaller attribute releases the difference,
	 * which is charged back after the copyin of the value faults.
	 */
	ATF_REQUIRE_ERRNO(EFAULT, extattr_set_file(FILE1,
	    EXTATTR_NAMESPACE_USER, "a", NULL, 1) == -1);
	ATF_REQUIRE_INTEQ(VALSZ, extattr_get_file(FILE1,
	    EXTATTR_NAMESPACE_USER, "a", NULL, 0));
	ATF_REQUIRE(unlink(FILE2) == 0);

	/* The old attribute and the new one together exceed easize. */
	ATF_REQUIRE_ERRNO(ENOSPC, setea(FILE1, "b", 2 * VALSZ) == -1);
}
ATF_TC_CLEANUP(replace_fault, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(ro);
ATF_TC_HEAD(ro, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Attributes cannot be set or deleted on a read-only mount");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(ro, tc)
{
	struct sockaddr_un sa;
	int s;

	mount_tmpfs("0", "0");
	create(FILE1);
	s = socket(PF_LOCAL, SOCK_STREAM, 0);
	ATF_REQUIRE_MSG(s >= 0, "socket: %s", strerror(errno));
	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_LOCAL;
	strlcpy(sa.sun_path, SOCK, sizeof(sa.sun_path));
	ATF_REQUIRE_MSG(bind(s, (struct sockaddr *)&sa, SUN_LEN(&sa)) == 0,
	    "bind: %s", strerror(errno));
	ATF_REQUIRE(close(s) == 0);
	ATF_REQUIRE_MSG(extattr_set_file(FILE1, EXTATTR_NAMESPACE_SYSTEM, "a",
	    val, 1) == 1, "extattr_set_file: %s", strerror(errno));
	ATF_REQUIRE_MSG(setea(SOCK, "a", 1) == 1,
	    "extattr_set_file: %s", strerror(errno));
	ATF_REQUIRE_MSG(tmpfs_nmount(MNT_UPDATE, "ro", NULL, NULL) == 0,
	    "nmount: %s", errmsg);

	/*
	 * VOP_ACCESS(VWRITE) fails with EROFS for the user attributes of
	 * a regular file, but not for the system attributes, which only
	 * need the privilege, and not for a socket.
	 */
	ATF_CHECK_ERRNO(EROFS, extattr_set_file(FILE1,
	    EXTATTR_NAMESPACE_SYSTEM, "b", val, 1) == -1);
	ATF_CHECK_ERRNO(EROFS, extattr_delete_file(FILE1,
	    EXTATTR_NAMESPACE_SYSTEM, "a") == -1);
	ATF_CHECK_ERRNO(EROFS, setea(SOCK, "b", 1) == -1);
	ATF_CHECK_ERRNO(EROFS, extattr_delete_file(SOCK,
	    EXTATTR_NAMESPACE_USER, "a") == -1);
}
ATF_TC_CLEANUP(ro, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(device);
ATF_TC_HEAD(device, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Deleting an attribute of a device node fails with EOPNOTSUPP");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(device, tc)
{
	mount_tmpfs("0", "0");
	ATF_REQUIRE_MSG(mknod(CHR, S_IFCHR | 0644, makedev(0, 0)) == 0,
	    "mknod: %s", strerror(errno));

	/* The deletion is retried as VOP_SETEXTATTR() with a NULL uio. */
	ATF_CHECK_ERRNO(EOPNOTSUPP, extattr_delete_file(CHR,
	    EXTATTR_NAMESPACE_USER, "a") == -1);
}
ATF_TC_CLEANUP(device, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(overflow);
ATF_TC_HEAD(overflow, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Setting a value of SSIZE_MAX bytes fails");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(overflow, tc)
{
	mount_tmpfs("0", "4096");
	create(FILE1);

	/*
	 * A 64-bit process hits the INT_MAX limit.  For a 32-bit process,
	 * the charge fails, and on a 32-bit kernel it overflows ssize_t.  The
	 * value must not be copied in, and nothing must stay charged.
	 */
	ATF_CHECK_ERRNO(SSIZE_MAX > INT_MAX ? EINVAL : ENOSPC,
	    extattr_set_file(FILE1, EXTATTR_NAMESPACE_USER, "a", NULL,
	    SSIZE_MAX) == -1);
	ATF_CHECK_MSG(setea(FILE1, "a", VALSZ) == VALSZ,
	    "extattr_set_file: %s", strerror(errno));
}
ATF_TC_CLEANUP(overflow, tc)
{
	unmount_tmpfs();
}

ATF_TC_WITH_CLEANUP(int_max);
ATF_TC_HEAD(int_max, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Setting a value above INT_MAX bytes fails with EINVAL");
	atf_tc_set_md_var(tc, "require.user", "root");
}
ATF_TC_BODY(int_max, tc)
{
	mount_tmpfs("0", "4g");
	create(FILE1);

	/* easize allows the value, but uiomove() takes int length. */
	ATF_CHECK_ERRNO(EINVAL, extattr_set_file(FILE1,
	    EXTATTR_NAMESPACE_USER, "a", NULL, (size_t)INT_MAX + 1) == -1);
}
ATF_TC_CLEANUP(int_max, tc)
{
	unmount_tmpfs();
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, free_node);
	ATF_TP_ADD_TC(tp, limit_lowered);
	ATF_TP_ADD_TC(tp, replace_fault);
	ATF_TP_ADD_TC(tp, ro);
	ATF_TP_ADD_TC(tp, device);
	ATF_TP_ADD_TC(tp, overflow);
	ATF_TP_ADD_TC(tp, int_max);

	return (atf_no_error());
}
