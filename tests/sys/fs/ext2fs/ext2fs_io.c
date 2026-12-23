/*
 * Copyright (c) 2026 David Bidner
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/mman.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(void) __dead2;

static void
usage(void)
{
	errx(2, "usage: ext2fs_io pwrite|write|mmap path offset length byte\n"
	    "       ext2fs_io check path offset length byte\n"
	    "       ext2fs_io seek path offset data|hole expected");
}

static size_t
parse_size(const char *s)
{
	char *end;
	unsigned long long v;

	errno = 0;
	v = strtoull(s, &end, 0);
	if (errno != 0 || *s == '\0' || *end != '\0')
		errx(2, "invalid number: %s", s);
	return ((size_t)v);
}

static off_t
parse_off(const char *s)
{
	char *end;
	long long v;

	errno = 0;
	v = strtoll(s, &end, 0);
	if (errno != 0 || *s == '\0' || *end != '\0' || v < 0)
		errx(2, "invalid offset: %s", s);
	return ((off_t)v);
}

static unsigned char
parse_byte(const char *s)
{
	char *end;
	unsigned long v;

	errno = 0;
	v = strtoul(s, &end, 0);
	if (errno != 0 || *s == '\0' || *end != '\0' || v > 255)
		errx(2, "invalid byte: %s", s);
	return ((unsigned char)v);
}

static int
do_pwrite(int fd, const unsigned char *buf, size_t len, off_t off)
{
	size_t done;
	ssize_t n;

	done = 0;
	while (done < len) {
		n = pwrite(fd, buf + done, len - done, off + done);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			warn("pwrite");
			return (1);
		}
		if (n == 0) {
			warnx("pwrite: short write");
			return (1);
		}
		done += n;
	}
	return (0);
}

static int
do_write(int fd, const unsigned char *buf, size_t len, off_t off)
{
	size_t done;
	ssize_t n;

	if (lseek(fd, off, SEEK_SET) < 0) {
		warn("lseek");
		return (1);
	}
	done = 0;
	while (done < len) {
		n = write(fd, buf + done, len - done);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			warn("write");
			return (1);
		}
		if (n == 0) {
			warnx("write: short write");
			return (1);
		}
		done += n;
	}
	return (0);
}

static int
cmd_write(const char *method, const char *path, off_t off, size_t len,
    unsigned char byte)
{
	unsigned char *buf;
	int fd, rc;

	buf = malloc(len == 0 ? 1 : len);
	if (buf == NULL)
		err(1, "malloc");
	memset(buf, byte, len);
	if (strcmp(method, "mmap") == 0) {
		off_t base;
		size_t maplen, poff;
		long pagesize;
		void *map;

		fd = open(path, O_RDWR);
		if (fd < 0)
			err(1, "open %s", path);
		pagesize = sysconf(_SC_PAGESIZE);
		base = off & ~((off_t)pagesize - 1);
		poff = (size_t)(off - base);
		maplen = poff + len;
		map = mmap(NULL, maplen, PROT_READ | PROT_WRITE, MAP_SHARED,
		    fd, base);
		if (map == MAP_FAILED)
			err(1, "mmap %s", path);
		memcpy((char *)map + poff, buf, len);
		if (msync(map, maplen, MS_SYNC) != 0)
			err(1, "msync %s", path);
		munmap(map, maplen);
		close(fd);
		free(buf);
		return (0);
	}
	fd = open(path, O_WRONLY);
	if (fd < 0)
		err(1, "open %s", path);
	if (strcmp(method, "pwrite") == 0)
		rc = do_pwrite(fd, buf, len, off);
	else
		rc = do_write(fd, buf, len, off);
	if (rc == 0 && fsync(fd) != 0) {
		warn("fsync %s", path);
		rc = 1;
	}
	close(fd);
	free(buf);
	return (rc);
}

static int
cmd_check(const char *path, off_t off, size_t len, unsigned char byte)
{
	unsigned char buf[4096];
	size_t chunk, done, i;
	ssize_t n;
	int fd;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		err(1, "open %s", path);
	done = 0;
	while (done < len) {
		chunk = len - done;
		if (chunk > sizeof(buf))
			chunk = sizeof(buf);
		n = pread(fd, buf, chunk, off + done);
		if (n < 0) {
			warn("pread %s", path);
			close(fd);
			return (1);
		}
		if (n == 0) {
			warnx("check %s: unexpected EOF at offset %lld",
			    path, (long long)(off + done));
			close(fd);
			return (1);
		}
		for (i = 0; i < (size_t)n; i++) {
			if (buf[i] != byte) {
				warnx("check %s: offset %lld is 0x%02x, "
				    "expected 0x%02x", path,
				    (long long)(off + done + i), buf[i], byte);
				close(fd);
				return (1);
			}
		}
		done += n;
	}
	close(fd);
	return (0);
}

static int
cmd_seek(const char *path, off_t off, const char *whence_name,
    const char *expected)
{
	off_t r, want;
	int fd, want_enxio, whence;

	want = 0;
	if (strcmp(whence_name, "data") == 0)
		whence = SEEK_DATA;
	else if (strcmp(whence_name, "hole") == 0)
		whence = SEEK_HOLE;
	else
		errx(2, "invalid whence: %s", whence_name);
	want_enxio = strcmp(expected, "enxio") == 0;
	if (!want_enxio)
		want = parse_off(expected);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		err(1, "open %s", path);
	errno = 0;
	r = lseek(fd, off, whence);
	if (r < 0) {
		if (want_enxio && errno == ENXIO) {
			close(fd);
			return (0);
		}
		warn("seek %s %s at %lld", path, whence_name,
		    (long long)off);
		close(fd);
		return (1);
	}
	close(fd);
	if (want_enxio) {
		warnx("seek %s %s at %lld: got %lld, expected ENXIO", path,
		    whence_name, (long long)off, (long long)r);
		return (1);
	}
	if (r != want) {
		warnx("seek %s %s at %lld: got %lld, expected %lld", path,
		    whence_name, (long long)off, (long long)r,
		    (long long)want);
		return (1);
	}
	return (0);
}

int
main(int argc, char **argv)
{
	const char *cmd;

	if (argc < 2)
		usage();
	cmd = argv[1];
	if (strcmp(cmd, "pwrite") == 0 || strcmp(cmd, "write") == 0 ||
	    strcmp(cmd, "mmap") == 0) {
		if (argc != 6)
			usage();
		return (cmd_write(cmd, argv[2], parse_off(argv[3]),
		    parse_size(argv[4]), parse_byte(argv[5])));
	}
	if (strcmp(cmd, "check") == 0) {
		if (argc != 6)
			usage();
		return (cmd_check(argv[2], parse_off(argv[3]),
		    parse_size(argv[4]), parse_byte(argv[5])));
	}
	if (strcmp(cmd, "seek") == 0) {
		if (argc != 6)
			usage();
		return (cmd_seek(argv[2], parse_off(argv[3]), argv[4],
		    argv[5]));
	}
	usage();
}
