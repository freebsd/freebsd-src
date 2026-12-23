/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Helper for msdosfs_test.sh:
 * futimes	sets the times of the file on the standard input to now
 * getfh path	prints the file handle of path in the hex form of stat -H
 * rename from to	rename(2), which mv(1) does not do over a directory
 */

#include <sys/param.h>
#include <sys/mount.h>
#include <sys/time.h>

#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
usage(void)
{
	fprintf(stderr, "usage: msdosfs_helper futimes\n"
	    "       msdosfs_helper getfh path\n"
	    "       msdosfs_helper rename from to\n");
	exit(2);
}

int
main(int argc, char *argv[])
{
	fhandle_t fh;
	const u_char *p;
	size_t i;

	if (argc == 2 && strcmp(argv[1], "futimes") == 0) {
		if (futimes(STDIN_FILENO, NULL) == -1)
			err(1, "futimes");
	} else if (argc == 3 && strcmp(argv[1], "getfh") == 0) {
		if (getfh(argv[2], &fh) == -1)
			err(1, "getfh %s", argv[2]);
		p = (const u_char *)&fh;
		for (i = 0; i < sizeof(fh); i++)
			printf("%02x", p[i]);
		printf("\n");
	} else if (argc == 4 && strcmp(argv[1], "rename") == 0) {
		if (rename(argv[2], argv[3]) == -1)
			err(1, "rename %s %s", argv[2], argv[3]);
	} else
		usage();
	return (0);
}
