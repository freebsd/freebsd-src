/*
 * Copyright (c) 2018-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <cmb.h>
#include <stdio.h>
#include <stdlib.h>

static int total = 0;

static int
afunc(struct cmb_config *config __unused, uint64_t seq __unused,
    uint32_t n_items __unused, char *items[] __unused)
{
	return (total++);
}

int
main(void)
{
	static struct cmb_config config = {
		.action = afunc,
	};
	int retval;
	uint32_t n_items = 3;
	uint64_t expected;
	char *items[] = {
		__DECONST(char *, "a"),
		__DECONST(char *, "b"),
		__DECONST(char *, "c"),
	};

	expected = cmb_count(&config, n_items);
	printf("Testing non-zero callback return:\n");
	printf("NOTE: callback returns 0 first call, then non-zero to stop\n");
	retval = cmb(&config, n_items, items);
	printf("\t%u of %ju callbacks executed\n", total,
	    (uintmax_t)expected);
	printf("\tcmb returned %i (expected early stop)\n", retval);
	if (total != 2 || retval != 1) {
		printf("\tEXPECTED: 2 callbacks, cmb returned 1\n");
		printf("\tRESULT: 1\n");
		return (EXIT_FAILURE);
	}
	printf("\tRESULT: 0\n");

	return (EXIT_SUCCESS);
}
