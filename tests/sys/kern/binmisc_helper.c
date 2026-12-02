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
 *
 * add-unterminated name|interp name
 *	Try to add a (disabled) entry whose name or interpreter fills its
 *	field with no terminating NUL.
 */

#include <sys/types.h>
#include <sys/imgact_binmisc.h>
#include <sys/sysctl.h>

#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void
usage(void)
{
	fprintf(stderr,
	    "usage: binmisc_helper exec path [args...]\n"
	    "       binmisc_helper add-unterminated name|interp name\n");
	exit(1);
}

static int
add_unterminated(const char *which, const char *name)
{
	ximgact_binmisc_entry_t xbe;
	size_t namelen;

	memset(&xbe, 0, sizeof(xbe));
	xbe.xbe_version = IBE_VERSION;
	xbe.xbe_msize = 1;

	if (strcmp(which, "name") == 0) {
		/*
		 * The name is padded out with 'a'.  The interpreter is left
		 * empty, since its first byte terminated the name in the old
		 * length check.
		 */
		namelen = strlen(name);
		if (namelen > sizeof(xbe.xbe_name))
			errx(1, "name too long");
		memset(xbe.xbe_name, 'a', sizeof(xbe.xbe_name));
		memcpy(xbe.xbe_name, name, namelen);
	} else if (strcmp(which, "interp") == 0) {
		/* Likewise, xbe_magic[0] == 0 terminated the interpreter. */
		strlcpy(xbe.xbe_name, name, sizeof(xbe.xbe_name));
		memset(xbe.xbe_interpreter, 'a', sizeof(xbe.xbe_interpreter));
	} else {
		usage();
	}

	if (sysctlbyname(IBE_SYSCTL_NAME_ADD, NULL, NULL, &xbe,
	    sizeof(xbe)) != 0)
		err(1, "add");
	return (0);
}

int
main(int argc, char *argv[])
{
	if (argc < 3)
		usage();

	if (strcmp(argv[1], "exec") == 0) {
		execv(argv[2], &argv[2]);
		err(1, "execve");
	} else if (strcmp(argv[1], "add-unterminated") == 0 && argc == 4) {
		return (add_unterminated(argv[2], argv[3]));
	}

	usage();
}
