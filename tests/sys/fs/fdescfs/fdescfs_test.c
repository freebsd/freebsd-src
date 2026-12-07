/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Nick Price
 */

#include <sys/param.h>
#include <sys/capsicum.h>
#include <sys/filio.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/time.h>

#include <atf-c.h>
#include <errno.h>
#include <fcntl.h>
#include <mntopts.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *const linrdlnk[] = { "linrdlnk", NULL };
static const char *const nodup[] = { "nodup", NULL };
static const char *const nodup_linrdlnk[] = { "nodup", "linrdlnk", NULL };

static void
mount_fdescfs(const char *const *opts)
{
	struct iovec *iov;
	char errmsg[256];
	int error, iovlen;

	ATF_REQUIRE_EQ(0, mkdir("mnt", 0755));
	iov = NULL;
	iovlen = 0;
	build_iovec(&iov, &iovlen, __DECONST(char *, "fstype"),
	    __DECONST(char *, "fdescfs"), (size_t)-1);
	build_iovec(&iov, &iovlen, __DECONST(char *, "fspath"),
	    __DECONST(char *, "mnt"), (size_t)-1);
	for (; opts != NULL && *opts != NULL; opts++)
		build_iovec(&iov, &iovlen, __DECONST(char *, *opts), NULL,
		    (size_t)-1);
	build_iovec(&iov, &iovlen, __DECONST(char *, "errmsg"), errmsg,
	    sizeof(errmsg));
	errmsg[0] = '\0';
	error = nmount(iov, iovlen, 0);
	if (error != 0 && errno == ENODEV)
		atf_tc_skip("fdescfs is not available");
	ATF_REQUIRE_MSG(error == 0, "nmount: %s",
	    errmsg[0] != '\0' ? errmsg : strerror(errno));
	free_iovec(&iov, &iovlen);
}

static void
fdpath(char *path, size_t size, int fd, const char *suffix)
{
	int len;

	len = snprintf(path, size, "mnt/%d%s", fd, suffix);
	ATF_REQUIRE(len > 0 && (size_t)len < size);
}

static void
create_directory(const char *path, char marker)
{
	int dirfd, fd;

	ATF_REQUIRE_EQ(0, mkdir(path, 0755));
	ATF_REQUIRE((dirfd = open(path, O_RDONLY | O_DIRECTORY)) >= 0);
	ATF_REQUIRE(
	    (fd = openat(dirfd, "marker", O_WRONLY | O_CREAT, 0644)) >= 0);
	ATF_REQUIRE_EQ(1, write(fd, &marker, 1));
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, close(dirfd));
}

static void
check_identity(const struct stat *expected, const struct stat *actual)
{
	ATF_CHECK_EQ(expected->st_dev, actual->st_dev);
	ATF_CHECK_EQ(expected->st_ino, actual->st_ino);
	ATF_CHECK_EQ(expected->st_mode & S_IFMT, actual->st_mode & S_IFMT);
}

static void
check_directory(int dirfd, const char *suffix)
{
	struct stat expected, actual;
	char path[64];
	int fd;

	fdpath(path, sizeof(path), dirfd, suffix);
	ATF_REQUIRE_EQ(0, fstat(dirfd, &expected));
	ATF_REQUIRE_MSG(stat(path, &actual) == 0, "stat(%s): %s", path,
	    strerror(errno));
	check_identity(&expected, &actual);
	ATF_REQUIRE_MSG((fd = open(path, O_RDONLY | O_DIRECTORY)) >= 0,
	    "open(%s): %s", path, strerror(errno));
	ATF_REQUIRE_EQ(0, fstat(fd, &actual));
	check_identity(&expected, &actual);
	ATF_REQUIRE_EQ(0, close(fd));
}

static void
check_marker(int dirfd, char expected)
{
	char path[64], actual;
	int fd;

	fdpath(path, sizeof(path), dirfd, "/marker");
	ATF_REQUIRE_MSG((fd = open(path, O_RDONLY)) >= 0, "open(%s): %s", path,
	    strerror(errno));
	ATF_REQUIRE_EQ(1, read(fd, &actual, 1));
	ATF_CHECK_EQ(expected, actual);
	ATF_REQUIRE_EQ(0, close(fd));
}

static void
check_bare(int fd, const char *target)
{
	struct stat sb;
	char path[64], expected[PATH_MAX], actual[PATH_MAX];
	ssize_t len;
	int copy, flags, actual_flags;

	fdpath(path, sizeof(path), fd, "");
	ATF_REQUIRE_EQ(0, lstat(path, &sb));
	ATF_CHECK(S_ISLNK(sb.st_mode));
	ATF_REQUIRE(realpath(target, expected) != NULL);
	ATF_REQUIRE((len = readlink(path, actual, sizeof(actual))) >= 0);
	ATF_REQUIRE_EQ(strlen(expected), (size_t)len);
	ATF_CHECK_EQ(0, memcmp(expected, actual, len));
	ATF_REQUIRE((copy = open(path, O_RDONLY)) >= 0);
	ATF_REQUIRE((flags = fcntl(fd, F_GETFL)) >= 0);
	ATF_REQUIRE_EQ(0, fcntl(copy, F_SETFL, flags ^ O_NONBLOCK));
	ATF_REQUIRE((actual_flags = fcntl(fd, F_GETFL)) >= 0);
	ATF_CHECK_EQ((flags ^ O_NONBLOCK) & O_NONBLOCK,
	    actual_flags & O_NONBLOCK);
	ATF_REQUIRE_EQ(0, fcntl(fd, F_SETFL, flags));
	ATF_REQUIRE_EQ(0, close(copy));
}

static void
check_open_offset(bool duplicate)
{
	char path[64], buf[2], byte;
	int fd, copy;

	ATF_REQUIRE((fd = open("file", O_RDWR | O_CREAT, 0644)) >= 0);
	ATF_REQUIRE_EQ(6, write(fd, "abcdef", 6));
	ATF_REQUIRE_EQ(0, lseek(fd, 0, SEEK_SET));
	ATF_REQUIRE_EQ(2, read(fd, buf, sizeof(buf)));
	ATF_REQUIRE_EQ(0, memcmp(buf, "ab", sizeof(buf)));
	fdpath(path, sizeof(path), fd, "");
	ATF_REQUIRE((copy = open(path, O_RDONLY)) >= 0);
	ATF_CHECK_EQ(duplicate ? 2 : 0, lseek(copy, 0, SEEK_CUR));
	ATF_REQUIRE_EQ(1, read(copy, &byte, 1));
	ATF_CHECK_EQ(duplicate ? 'c' : 'a', byte);
	ATF_CHECK_EQ(duplicate ? 3 : 2, lseek(fd, 0, SEEK_CUR));
	ATF_REQUIRE_EQ(0, close(copy));
	ATF_REQUIRE_EQ(0, close(fd));
}

static void
check_notdir(int fd)
{
	const char *suffixes[] = { "/child", "/" };
	char path[64];
	size_t i;

	for (i = 0; i < nitems(suffixes); i++) {
		fdpath(path, sizeof(path), fd, suffixes[i]);
		ATF_REQUIRE_ERRNO(ENOTDIR, open(path, O_RDONLY) == -1);
	}
}

static void
check_traverse(int flags)
{
	struct stat expected, actual;
	char path[64];
	int fd;

	mount_fdescfs(linrdlnk);
	ATF_REQUIRE_EQ(0, mkdir("parent", 0755));
	create_directory("parent/target", 'a');
	ATF_REQUIRE((fd = open("parent/target", flags | O_DIRECTORY)) >= 0);
	fdpath(path, sizeof(path), fd, "/..");
	ATF_REQUIRE_EQ(0, stat("parent", &expected));
	ATF_REQUIRE_MSG(stat(path, &actual) == 0, "stat(%s): %s", path,
	    strerror(errno));
	check_identity(&expected, &actual);
	check_marker(fd, 'a');
	fdpath(path, sizeof(path), fd, "/child");
	ATF_REQUIRE_MSG(mkdir(path, 0755) == 0, "mkdir(%s): %s", path,
	    strerror(errno));
	ATF_REQUIRE_EQ(0, stat("parent/target/child", &expected));
	ATF_REQUIRE_EQ(0, stat(path, &actual));
	ATF_CHECK(S_ISDIR(actual.st_mode));
	check_identity(&expected, &actual);
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

static void
check_cap_rights(const char *const *opts)
{
	cap_rights_t expected, actual;
	char path[64];
	int copy, fd;

	mount_fdescfs(opts);
	fd = open("file", O_RDONLY | O_CREAT, 0644);
	ATF_REQUIRE(fd >= 0);
	cap_rights_init(&expected, CAP_READ, CAP_FSTAT);
	ATF_REQUIRE_EQ(0, cap_rights_limit(fd, &expected));
	fdpath(path, sizeof(path), fd, "");
	copy = open(path, O_RDONLY);
	ATF_REQUIRE(copy >= 0);
	ATF_REQUIRE_EQ(0, cap_rights_get(copy, &actual));
	ATF_CHECK(cap_rights_contains(&actual, &expected));
	ATF_CHECK(cap_rights_contains(&expected, &actual));
	ATF_REQUIRE_EQ(0, close(copy));
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

static void
check_resolve_beneath(const char *const *opts, int oflags)
{
	char path[64];
	int copy, dirfd, fd;

	mount_fdescfs(opts);
	ATF_REQUIRE_EQ(0, mkdir("dir", 0755));
	dirfd = open("dir", O_RDONLY | O_DIRECTORY);
	ATF_REQUIRE(dirfd >= 0);
	ATF_REQUIRE_EQ(0, fcntl(dirfd, F_SETFD, FD_RESOLVE_BENEATH));
	fdpath(path, sizeof(path), dirfd, "");
	copy = open(path, oflags);
	ATF_REQUIRE(copy >= 0);
	fd = openat(copy, ".", O_RDONLY | O_DIRECTORY);
	ATF_REQUIRE(fd >= 0);
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_CHECK_ERRNO(ENOTCAPABLE,
	    openat(copy, "..", O_RDONLY | O_DIRECTORY) == -1);
	ATF_REQUIRE_EQ(0, close(copy));
	ATF_REQUIRE_EQ(0, close(dirfd));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

static void
check_ioctl_caps(const char *const *opts)
{
	cap_ioctl_t cmds[] = { FIOCLEX };
	char path[64];
	int copy, fd;

	mount_fdescfs(opts);
	fd = open("file", O_RDONLY | O_CREAT, 0644);
	ATF_REQUIRE(fd >= 0);
	ATF_REQUIRE_EQ(0, cap_ioctls_limit(fd, cmds, nitems(cmds)));
	fdpath(path, sizeof(path), fd, "");
	copy = open(path, O_RDONLY);
	ATF_REQUIRE(copy >= 0);
	ATF_REQUIRE_EQ(0, ioctl(copy, FIOCLEX, 0));
	ATF_CHECK_ERRNO(ENOTCAPABLE, ioctl(copy, FIONCLEX, 0) == -1);
	ATF_REQUIRE_EQ(0, close(copy));
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

#define FDESCFS_TC(name, description)                          \
	ATF_TC_WITH_CLEANUP(name);                             \
	ATF_TC_HEAD(name, tc)                                  \
	{                                                      \
		atf_tc_set_md_var(tc, "descr", description);   \
		atf_tc_set_md_var(tc, "require.user", "root"); \
		atf_tc_set_md_var(tc, "require.kmods", "fdescfs"); \
		atf_tc_set_md_var(tc, "timeout", "30");        \
	}                                                      \
	ATF_TC_CLEANUP(name, tc)                               \
	{                                                      \
		(void)unmount("mnt", 0);                       \
	}

FDESCFS_TC(traverse_dir, "Traverse a directory descriptor under linrdlnk");
ATF_TC_BODY(traverse_dir, tc)
{
	check_traverse(O_RDONLY);
}

FDESCFS_TC(traverse_path, "Traverse an O_PATH descriptor under linrdlnk");
ATF_TC_BODY(traverse_path, tc)
{
	check_traverse(O_PATH);
}

FDESCFS_TC(trailing_slash,
    "Trailing slashes resolve to the referenced directory");
ATF_TC_BODY(trailing_slash, tc)
{
	const int flags[] = { O_RDONLY, O_PATH };
	size_t i;
	int fd;

	mount_fdescfs(linrdlnk);
	create_directory("target", 'a');
	for (i = 0; i < nitems(flags); i++) {
		ATF_REQUIRE((fd = open("target", flags[i] | O_DIRECTORY)) >= 0);
		check_directory(fd, "/");
		ATF_REQUIRE_EQ(0, close(fd));
	}
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(last_component_dups,
    "Bare linrdlnk opens share the original offset");
ATF_TC_BODY(last_component_dups, tc)
{
	mount_fdescfs(linrdlnk);
	check_open_offset(true);
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(lookup_order,
    "Bare and traversing lookups do not affect each other");
ATF_TC_BODY(lookup_order, tc)
{
	int first, second;

	mount_fdescfs(linrdlnk);
	create_directory("target", 'a');
	ATF_REQUIRE((first = open("target", O_RDONLY | O_DIRECTORY)) >= 0);
	ATF_REQUIRE((second = open("target", O_RDONLY | O_DIRECTORY)) >= 0);
	check_bare(first, "target");
	check_marker(first, 'a');
	check_directory(first, "/");
	check_bare(first, "target");
	check_marker(second, 'a');
	check_directory(second, "/");
	check_bare(second, "target");
	check_marker(second, 'a');
	ATF_REQUIRE_EQ(0, close(second));
	ATF_REQUIRE_EQ(0, close(first));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(descriptor_reuse, "Reusing a descriptor selects its current target");
ATF_TC_BODY(descriptor_reuse, tc)
{
	int fd, replacement;

	mount_fdescfs(linrdlnk);
	create_directory("first", 'a');
	create_directory("second", 'b');
	ATF_REQUIRE((fd = open("first", O_RDONLY | O_DIRECTORY)) >= 0);
	check_bare(fd, "first");
	check_marker(fd, 'a');
	ATF_REQUIRE(
	    (replacement = open("second", O_RDONLY | O_DIRECTORY)) >= 0);
	ATF_REQUIRE_EQ(fd, dup2(replacement, fd));
	ATF_REQUIRE_EQ(0, close(replacement));
	check_marker(fd, 'b');
	check_directory(fd, "/");
	check_bare(fd, "second");
	ATF_REQUIRE((replacement = open("second/marker", O_RDONLY)) >= 0);
	ATF_REQUIRE_EQ(fd, dup2(replacement, fd));
	ATF_REQUIRE_EQ(0, close(replacement));
	check_notdir(fd);
	check_bare(fd, "second/marker");
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(traverse_nondir, "Files and pipes reject traversal");
ATF_TC_BODY(traverse_nondir, tc)
{
	int fd, pipes[2];

	mount_fdescfs(linrdlnk);
	ATF_REQUIRE((fd = open("file", O_RDONLY | O_CREAT, 0644)) >= 0);
	check_notdir(fd);
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, pipe(pipes));
	check_notdir(pipes[0]);
	ATF_REQUIRE_EQ(0, close(pipes[0]));
	ATF_REQUIRE_EQ(0, close(pipes[1]));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(plain_mount, "Plain mounts reject traversal");
ATF_TC_BODY(plain_mount, tc)
{
	int fd;

	mount_fdescfs(NULL);
	create_directory("target", 'a');
	ATF_REQUIRE((fd = open("target", O_RDONLY | O_DIRECTORY)) >= 0);
	check_notdir(fd);
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(nodup_linrdlnk_mount, "Linrdlnk preserves nodup behavior");
ATF_TC_BODY(nodup_linrdlnk_mount, tc)
{
	int fd;

	mount_fdescfs(nodup_linrdlnk);
	create_directory("target", 'a');
	ATF_REQUIRE((fd = open("target", O_RDONLY | O_DIRECTORY)) >= 0);
	check_marker(fd, 'a');
	check_directory(fd, "/");
	ATF_REQUIRE_EQ(0, close(fd));
	check_open_offset(false);
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(root_reference,
    "Traverse a descriptor referencing the fdescfs root");
ATF_TC_BODY(root_reference, tc)
{
	char suffix[32];
	int fd, len;

	mount_fdescfs(linrdlnk);
	ATF_REQUIRE((fd = open("mnt", O_RDONLY | O_DIRECTORY)) >= 0);
	check_directory(fd, "/");
	len = snprintf(suffix, sizeof(suffix), "/%d/", fd);
	ATF_REQUIRE(len > 0 && (size_t)len < sizeof(suffix));
	check_directory(fd, suffix);
	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(cap_rights, "fdescfs preserves capability rights");
ATF_TC_BODY(cap_rights, tc)
{
	check_cap_rights(NULL);
}

FDESCFS_TC(nodup_cap_rights, "nodup mounts preserve capability rights");
ATF_TC_BODY(nodup_cap_rights, tc)
{
	check_cap_rights(nodup);
}

FDESCFS_TC(resolve_beneath, "fdescfs preserves the FD_RESOLVE_BENEATH flag");
ATF_TC_BODY(resolve_beneath, tc)
{
	check_resolve_beneath(NULL, O_RDONLY);
}

FDESCFS_TC(nodup_resolve_beneath,
    "nodup mounts preserve the FD_RESOLVE_BENEATH flag");
ATF_TC_BODY(nodup_resolve_beneath, tc)
{
	check_resolve_beneath(nodup, O_RDONLY | O_DIRECTORY);
}

FDESCFS_TC(ioctl_caps, "fdescfs preserves ioctl capability restrictions");
ATF_TC_BODY(ioctl_caps, tc)
{
	check_ioctl_caps(NULL);
}

FDESCFS_TC(nodup_ioctl_caps,
    "nodup mounts preserve ioctl capability restrictions");
ATF_TC_BODY(nodup_ioctl_caps, tc)
{
	check_ioctl_caps(nodup);
}

FDESCFS_TC(nodup_ioctl_cap_intersection,
    "nodup mounts intersect ioctl caps from source fd and dirfd");
ATF_TC_BODY(nodup_ioctl_cap_intersection, tc)
{
	cap_ioctl_t fd_cmds[] = { FIOCLEX };
	cap_ioctl_t both_cmds[] = { FIOCLEX, FIONCLEX };
	cap_ioctl_t fionclex_cmds[] = { FIONCLEX };
	char fd_path[16];
	int copy, fd, len, mntfd;

	mount_fdescfs(nodup);
	fd = open("file", O_RDONLY | O_CREAT, 0644);
	ATF_REQUIRE(fd >= 0);
	ATF_REQUIRE_EQ(0, cap_ioctls_limit(fd, fd_cmds, nitems(fd_cmds)));
	len = snprintf(fd_path, sizeof(fd_path), "%d", fd);
	ATF_REQUIRE(len > 0 && (size_t)len < sizeof(fd_path));

	/*
	 * Non-empty intersection: loop removes FIONCLEX, leaving {FIOCLEX}.
	 */
	mntfd = open("mnt", O_RDONLY | O_DIRECTORY);
	ATF_REQUIRE(mntfd >= 0);
	ATF_REQUIRE_EQ(0, cap_ioctls_limit(mntfd, both_cmds, nitems(both_cmds)));
	copy = openat(mntfd, fd_path, O_RDONLY);
	ATF_REQUIRE(copy >= 0);
	ATF_REQUIRE_EQ(0, ioctl(copy, FIOCLEX, 0));
	ATF_CHECK_ERRNO(ENOTCAPABLE, ioctl(copy, FIONCLEX, 0) == -1);
	ATF_REQUIRE_EQ(0, close(copy));
	ATF_REQUIRE_EQ(0, close(mntfd));

	/*
	 * Empty intersection: loop removes FIONCLEX from {FIONCLEX} since fd
	 * only allows {FIOCLEX}, leaving an empty list.
	 */
	mntfd = open("mnt", O_RDONLY | O_DIRECTORY);
	ATF_REQUIRE(mntfd >= 0);
	ATF_REQUIRE_EQ(0,
	    cap_ioctls_limit(mntfd, fionclex_cmds, nitems(fionclex_cmds)));
	copy = openat(mntfd, fd_path, O_RDONLY);
	ATF_REQUIRE(copy >= 0);
	ATF_CHECK_ERRNO(ENOTCAPABLE, ioctl(copy, FIOCLEX, 0) == -1);
	ATF_CHECK_ERRNO(ENOTCAPABLE, ioctl(copy, FIONCLEX, 0) == -1);
	ATF_REQUIRE_EQ(0, close(copy));
	ATF_REQUIRE_EQ(0, close(mntfd));

	ATF_REQUIRE_EQ(0, close(fd));
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

#define TEXT "Hello, world!\n"
#define LEN 14

FDESCFS_TC(truncate_ro,
    "disallow truncating read-only files (plain)");
ATF_TC_BODY(truncate_ro, tc)
{
	struct stat sb;
	char fd_path[16];
	int fd;

	/* create read-only target file */
	ATF_REQUIRE((fd = open("file", O_RDWR | O_CREAT, 0400)) >= 0);
	ATF_REQUIRE_EQ(LEN, write(fd, TEXT, LEN));
	ATF_REQUIRE_EQ(0, close(fd));

	/* reopen the file read-only */
	ATF_REQUIRE((fd = open("file", O_RDONLY)) >= 0);

	/* mount fdescfs */
	mount_fdescfs(NULL);

	/* construct and stat path */
	snprintf(fd_path, sizeof(fd_path), "mnt/%d", fd);
	ATF_REQUIRE_EQ(0, stat(fd_path, &sb));
	ATF_CHECK_EQ(S_IFCHR, sb.st_mode & S_IFMT);
	ATF_CHECK_EQ(0555, sb.st_mode & ALLPERMS);
	ATF_CHECK_EQ(0, sb.st_size);

	/* attempt to truncate */
	ATF_CHECK(truncate(fd_path, 0) < 0);
	ATF_CHECK_EQ(LEN, lseek(fd, 0, SEEK_END));

	/* done */
	ATF_CHECK_EQ(0, close(fd));
}

FDESCFS_TC(nodup_truncate_ro,
    "allow truncating read-only files (nodup)");
ATF_TC_BODY(nodup_truncate_ro, tc)
{
	struct stat sb;
	char fd_path[16];
	int fd;

	/* create read-only target file */
	ATF_REQUIRE((fd = open("file", O_RDWR | O_CREAT, 0400)) >= 0);
	ATF_REQUIRE_EQ(LEN, write(fd, TEXT, LEN));
	ATF_REQUIRE_EQ(0, close(fd));

	/* reopen the file read-only */
	ATF_REQUIRE((fd = open("file", O_RDONLY)) >= 0);

	/* mount fdescfs */
	mount_fdescfs(nodup);

	/* construct and stat path */
	snprintf(fd_path, sizeof(fd_path), "mnt/%d", fd);
	ATF_REQUIRE_EQ(0, stat(fd_path, &sb));
	ATF_CHECK_EQ(S_IFREG, sb.st_mode & S_IFMT);
	ATF_CHECK_EQ(0400, sb.st_mode & ALLPERMS);
	ATF_CHECK_EQ(LEN, sb.st_size);

	/* attempt to truncate */
	ATF_CHECK(truncate(fd_path, LEN / 2) == 0);
	ATF_CHECK_EQ(LEN / 2, lseek(fd, 0, SEEK_END));

	/* done */
	ATF_CHECK_EQ(0, close(fd));
}

#define	CLOSE_RACE_SECS	3

struct close_race {
	const char *target;
	int oflags;
	int fd;
	int error;
	atomic_bool done;
};

static void *
close_race_thread(void *arg)
{
	struct close_race *cr;
	int fd;

	cr = arg;
	while (!atomic_load(&cr->done)) {
		fd = open(cr->target, cr->oflags);
		if (fd < 0 || dup2(fd, cr->fd) != cr->fd || close(fd) != 0) {
			cr->error = errno;
			break;
		}
	}
	return (NULL);
}

static void
check_close_race(const char *target, int oflags, const char *suffix)
{
	struct close_race cr;
	struct stat sb;
	struct timespec end, now;
	pthread_t thr;
	char path[64];
	int i;

	cr.target = target;
	cr.oflags = oflags;
	cr.error = 0;
	atomic_init(&cr.done, false);
	ATF_REQUIRE((cr.fd = open(target, oflags)) >= 0);
	fdpath(path, sizeof(path), cr.fd, suffix);
	ATF_REQUIRE_EQ(0, pthread_create(&thr, NULL, close_race_thread, &cr));
	ATF_REQUIRE_EQ(0, clock_gettime(CLOCK_MONOTONIC, &end));
	end.tv_sec += CLOSE_RACE_SECS;
	do {
		for (i = 0; i < 1000; i++)
			ATF_REQUIRE_MSG(stat(path, &sb) == 0, "stat(%s): %s",
			    path, strerror(errno));
		ATF_REQUIRE_EQ(0, clock_gettime(CLOCK_MONOTONIC, &now));
	} while (timespeccmp(&now, &end, <));
	atomic_store(&cr.done, true);
	ATF_REQUIRE_EQ(0, pthread_join(thr, NULL));
	ATF_REQUIRE_MSG(cr.error == 0, "closer: %s", strerror(cr.error));
	ATF_REQUIRE_EQ(0, close(cr.fd));
}

FDESCFS_TC(nodup_close_race,
    "nodup lookups racing with close(2) of the descriptor");
ATF_TC_BODY(nodup_close_race, tc)
{
	int fd;

	mount_fdescfs(nodup);
	ATF_REQUIRE((fd = open("file", O_RDONLY | O_CREAT, 0644)) >= 0);
	ATF_REQUIRE_EQ(0, close(fd));
	check_close_race("file", O_RDONLY, "");
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(traverse_close_race,
    "linrdlnk traversal racing with close(2) of the descriptor");
ATF_TC_BODY(traverse_close_race, tc)
{
	mount_fdescfs(linrdlnk);
	create_directory("target", 'a');
	check_close_race("target", O_RDONLY | O_DIRECTORY, "/");
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

FDESCFS_TC(root_close_race,
    "linrdlnk traversal of the fdescfs root racing with close(2)");
ATF_TC_BODY(root_close_race, tc)
{
	mount_fdescfs(linrdlnk);
	check_close_race("mnt", O_RDONLY | O_DIRECTORY, "/");
	ATF_REQUIRE_EQ(0, unmount("mnt", 0));
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, traverse_dir);
	ATF_TP_ADD_TC(tp, traverse_path);
	ATF_TP_ADD_TC(tp, trailing_slash);
	ATF_TP_ADD_TC(tp, last_component_dups);
	ATF_TP_ADD_TC(tp, lookup_order);
	ATF_TP_ADD_TC(tp, descriptor_reuse);
	ATF_TP_ADD_TC(tp, traverse_nondir);
	ATF_TP_ADD_TC(tp, plain_mount);
	ATF_TP_ADD_TC(tp, nodup_linrdlnk_mount);
	ATF_TP_ADD_TC(tp, root_reference);
	ATF_TP_ADD_TC(tp, cap_rights);
	ATF_TP_ADD_TC(tp, nodup_cap_rights);
	ATF_TP_ADD_TC(tp, resolve_beneath);
	ATF_TP_ADD_TC(tp, nodup_resolve_beneath);
	ATF_TP_ADD_TC(tp, ioctl_caps);
	ATF_TP_ADD_TC(tp, nodup_ioctl_caps);
	ATF_TP_ADD_TC(tp, nodup_ioctl_cap_intersection);
	ATF_TP_ADD_TC(tp, truncate_ro);
	ATF_TP_ADD_TC(tp, nodup_truncate_ro);
	ATF_TP_ADD_TC(tp, nodup_close_race);
	ATF_TP_ADD_TC(tp, traverse_close_race);
	ATF_TP_ADD_TC(tp, root_close_race);
	return (atf_no_error());
}
