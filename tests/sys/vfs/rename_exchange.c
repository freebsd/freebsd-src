/*-
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 */

/*
 * renameat2(2) with AT_RENAME_EXCHANGE.  The source is looked up with the
 * RENAME namei op, for which UFS needs the directory locked exclusively,
 * and the vnodes must be unlocked on every return from kern_renameat().
 */

#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <atf-c.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define	MNT	"mnt"
#define	SUBMNT	MNT "/sub"
#define	MDFILE	"md.unit"

static void xsystem(const char *, ...) __printflike(1, 2);

static void
xsystem(const char *fmt, ...)
{
	char cmd[256];
	va_list ap;
	int rv;

	va_start(ap, fmt);
	vsnprintf(cmd, sizeof(cmd), fmt, ap);
	va_end(ap);
	rv = system(cmd);
	ATF_REQUIRE_MSG(rv == 0, "\"%s\" failed: %d", cmd, rv);
}

/*
 * Mount UFS on a swap-backed md(4) at MNT.  The md unit is recorded in
 * MDFILE for cleanup().
 */
static void
ufs_mount(void)
{
	char md[64];
	FILE *fp;
	size_t len;

	fp = popen("mdconfig -a -t swap -s 16m", "r");
	ATF_REQUIRE(fp != NULL);
	ATF_REQUIRE(fgets(md, sizeof(md), fp) != NULL);
	ATF_REQUIRE_EQ(0, pclose(fp));
	len = strcspn(md, "\n");
	md[len] = '\0';
	ATF_REQUIRE(len > 0);

	fp = fopen(MDFILE, "w");
	ATF_REQUIRE(fp != NULL);
	fprintf(fp, "%s\n", md);
	ATF_REQUIRE_EQ(0, fclose(fp));

	xsystem("newfs /dev/%s >/dev/null", md);
	ATF_REQUIRE_EQ(0, mkdir(MNT, 0755));
	xsystem("mount /dev/%s " MNT, md);
}

static void
tmpfs_mount(const char *path)
{
	xsystem("mount -t tmpfs tmpfs %s", path);
}

static void
cleanup(void)
{
	char cmd[128], md[64];
	FILE *fp;

	(void)unmount(SUBMNT, MNT_FORCE);
	(void)unmount(MNT, MNT_FORCE);
	fp = fopen(MDFILE, "r");
	if (fp == NULL)
		return;
	if (fgets(md, sizeof(md), fp) != NULL) {
		md[strcspn(md, "\n")] = '\0';
		snprintf(cmd, sizeof(cmd), "mdconfig -d -u %s", md);
		(void)system(cmd);
	}
	fclose(fp);
}

static void
create_file(const char *path)
{
	int fd;

	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
	ATF_REQUIRE_MSG(fd >= 0, "open %s: %s", path, strerror(errno));
	ATF_REQUIRE_EQ(0, close(fd));
}

static ino_t
file_ino(const char *path)
{
	struct stat sb;

	ATF_REQUIRE_MSG(lstat(path, &sb) == 0, "lstat %s: %s", path,
	    strerror(errno));
	return (sb.st_ino);
}

/* Create and remove an entry, which locks the directory. */
static void
check_dir(const char *dir)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/new", dir);
	create_file(path);
	ATF_REQUIRE_EQ(0, unlink(path));
}

/* Exchange "from" and "to", or check that nothing changed on error. */
static void
exchange(const char *from, const char *to, int experr)
{
	ino_t fino, tino;
	int rv;

	fino = file_ino(from);
	tino = file_ino(to);
	rv = renameat2(AT_FDCWD, from, AT_FDCWD, to, AT_RENAME_EXCHANGE);
	if (experr == 0) {
		ATF_REQUIRE_MSG(rv == 0, "renameat2 %s %s: %s", from, to,
		    strerror(errno));
		ATF_CHECK_EQ(tino, file_ino(from));
		ATF_CHECK_EQ(fino, file_ino(to));
	} else {
		ATF_REQUIRE_ERRNO(experr, rv == -1);
		ATF_CHECK_EQ(fino, file_ino(from));
		ATF_CHECK_EQ(tino, file_ino(to));
	}
}

static void
missing_from(void)
{
	create_file(MNT "/to");
	ATF_REQUIRE_ERRNO(ENOENT, renameat2(AT_FDCWD, MNT "/from", AT_FDCWD,
	    MNT "/to", AT_RENAME_EXCHANGE) == -1);
	check_dir(MNT);
}

#define	RENAME_TC(name, descr, progs)					\
ATF_TC_WITH_CLEANUP(name);						\
ATF_TC_HEAD(name, tc)							\
{									\
	atf_tc_set_md_var(tc, "descr", descr);				\
	atf_tc_set_md_var(tc, "require.user", "root");			\
	atf_tc_set_md_var(tc, "require.progs", progs);			\
}									\
ATF_TC_CLEANUP(name, tc)						\
{									\
	cleanup();							\
}

RENAME_TC(ufs_missing_from, "Exchange with a missing source on UFS",
    "mdconfig newfs mount")
ATF_TC_BODY(ufs_missing_from, tc)
{
	ufs_mount();
	missing_from();
}

RENAME_TC(ufs_exchange, "Exchange on UFS, which does not support it",
    "mdconfig newfs mount")
ATF_TC_BODY(ufs_exchange, tc)
{
	ufs_mount();
	create_file(MNT "/from");
	create_file(MNT "/to");
	exchange(MNT "/from", MNT "/to", EOPNOTSUPP);
	check_dir(MNT);
}

RENAME_TC(ufs_mountpoint_from, "Exchange with a mount point as the source",
    "mdconfig newfs mount")
ATF_TC_BODY(ufs_mountpoint_from, tc)
{
	ufs_mount();
	ATF_REQUIRE_EQ(0, mkdir(SUBMNT, 0755));
	tmpfs_mount(SUBMNT);
	create_file(MNT "/to");
	ATF_REQUIRE_ERRNO(EBUSY, renameat2(AT_FDCWD, SUBMNT, AT_FDCWD,
	    MNT "/to", AT_RENAME_EXCHANGE) == -1);
	check_dir(SUBMNT);
	check_dir(MNT);
}

RENAME_TC(tmpfs_exchange, "Exchange files and directories on tmpfs",
    "mount")
ATF_TC_BODY(tmpfs_exchange, tc)
{
	ATF_REQUIRE_EQ(0, mkdir(MNT, 0755));
	tmpfs_mount(MNT);
	missing_from();
	ATF_REQUIRE_ERRNO(ENOENT, renameat2(AT_FDCWD, MNT "/to", AT_FDCWD,
	    MNT "/noto", AT_RENAME_EXCHANGE) == -1);

	create_file(MNT "/f1");
	create_file(MNT "/f2");
	exchange(MNT "/f1", MNT "/f2", 0);

	ATF_REQUIRE_EQ(0, mkdir(MNT "/d1", 0755));
	ATF_REQUIRE_EQ(0, mkdir(MNT "/d2", 0755));
	exchange(MNT "/d1", MNT "/d2", 0);

	/*
	 * A directory target makes kern_renameat() redo the source lookup
	 * with WILLBEDIR.  After the first exchange, "file" is the directory.
	 */
	create_file(MNT "/file");
	ATF_REQUIRE_EQ(0, mkdir(MNT "/dir", 0755));
	exchange(MNT "/file", MNT "/dir", 0);
	exchange(MNT "/file", MNT "/dir", 0);
	check_dir(MNT);
}

/*
 * mac_bsdextended implements vnode_check_rename_from, so the source is
 * looked up by kern_renameat_mac().
 */
ATF_TC_WITH_CLEANUP(mac_missing_from);
ATF_TC_HEAD(mac_missing_from, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Exchange with a missing source, with a MAC rename check");
	atf_tc_set_md_var(tc, "require.user", "root");
	atf_tc_set_md_var(tc, "require.progs", "mount");
	atf_tc_set_md_var(tc, "require.kmods", "mac_bsdextended");
}
ATF_TC_BODY(mac_missing_from, tc)
{
	ATF_REQUIRE_EQ(0, mkdir(MNT, 0755));
	tmpfs_mount(MNT);
	missing_from();
	create_file(MNT "/from");
	exchange(MNT "/from", MNT "/to", 0);
}
ATF_TC_CLEANUP(mac_missing_from, tc)
{
	cleanup();
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, ufs_missing_from);
	ATF_TP_ADD_TC(tp, ufs_exchange);
	ATF_TP_ADD_TC(tp, ufs_mountpoint_from);
	ATF_TP_ADD_TC(tp, tmpfs_exchange);
	ATF_TP_ADD_TC(tp, mac_missing_from);
	return (atf_no_error());
}
