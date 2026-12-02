/*-
 * Copyright (c) 2026 Kyle Evans <kevans@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Helper for binmisc_test, covering what binmiscctl(8) can't do:
 *
 * exec path [args...]
 *	execve(2) path directly so that ENOEXEC is reported rather than
 *	falling back to sh(1) as execvp(3) would.
 */

#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
usage(void)
{
	fprintf(stderr, "usage: binmisc_helper exec path [args...]\n");
	exit(1);
}

int
main(int argc, char *argv[])
{
	if (argc < 3)
		usage();

	if (strcmp(argv[1], "exec") == 0) {
		execv(argv[2], &argv[2]);
		err(1, "execve");
	}

	usage();
}
