/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 */

#include <sys/procdesc.h>
#include <sys/stat.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
usage(void)
{
	fprintf(stderr, "usage: procfdcat [-aes] [-o file] pid [fd]\n");
	exit(2);
}

static int pfd;

static void
cont_target(void)
{
	pdkill(pfd, SIGCONT);
}

int
main(int argc, char *argv[])
{
	FILE *out;
	const char *errstr, *mode, *outname;
	struct stat st;
	off_t offset;
	ssize_t n;
	int ch, fdnum, nfd, pid, rfd;
	char buf[4096];
	bool ebadf_workaround, executable, stop, verbose;

	mode = "w";
	executable = false;
	stop = false;
	outname = NULL;
	verbose = false;
	while ((ch = getopt(argc, argv, "aeso:v")) != -1) {
		switch (ch) {
		case 'a':
			mode = "a";
			break;
		case 'o':
			outname = optarg;
			break;
		case 's':
			stop = true;
			break;
		case 'e':
			executable = true;
			break;
		case 'v':
			/* not documented */
			verbose = true;
			break;
		case '?':
		default:
			usage();
			break;
		}
	}
	argc -= optind;
	argv += optind;
	if ((executable && argc != 1) || (!executable && argc != 2))
		usage();
	pid = strtonum(argv[0], 1, INT_MAX, &errstr);
	if (errstr != NULL)
		errx(1, "Invalid pid value %s: %s", argv[0], errstr);
	if (executable) {
		fdnum = PD_DUPFD_EXECUTABLE;
	} else {
		fdnum = strtonum(argv[1], 0, INT_MAX, &errstr);
		if (errstr != NULL)
			errx(1, "Invalid fd value %s: %s", argv[1], errstr);
	}

	pfd = pdopenpid(pid, PD_DAEMON);
	if (pfd == -1)
		err(1, "Cannot open pid %d", pid);
	if (stop) {
		if (pdkill(pfd, SIGSTOP) == -1)
			err(1, "Cannot stop process");
		atexit(cont_target);
	}

	rfd = pddupfd(pfd, fdnum, 0);
	if (rfd == -1) {
		if (executable)
			err(1, "Cannot create fd for remote executable");
		else
			err(1, "Cannot dup remote fd %d", fdnum);
	}

	if (fstat(rfd, &st) == -1)
		err(1, "Cannot stat remote fd");
	if (!S_ISREG(st.st_mode))
		errx(1, "Remote fd does not reference a regular file");

	if (outname == NULL || strcmp(outname, "-") == 0) {
		out = stdout;
	} else {
		out = fopen(outname, mode);
		if (out == NULL)
			err(1, "Cannot open %s", outname);
	}

	for (offset = 0, ebadf_workaround = false;;) {
		n = pread(rfd, buf, sizeof(buf), offset);
		if (n == -1) {
			if (ebadf_workaround || errno != EBADF)
				err(1, "Error reading from remote fd");
			nfd = openat(rfd, "", O_EMPTY_PATH | O_RDONLY);
			if (nfd == -1) {
				err(1,
			    "Cannot reopen remote fd for reading");
			}
			close(rfd);
			rfd = nfd;
			ebadf_workaround = true;
			if (verbose) {
				warnx(
	    "Process has the file opened write-only, reopened for read");
			}
			continue;
		}
		if (n == 0)
			break;
		if (fwrite(buf, 1, n, out) != (size_t)n)
			err(1, "Error writing output file");
		offset += n;
	}

	if (fclose(out) == EOF)
		err(1, "Flushing the output file failed");
	exit(0);
}
