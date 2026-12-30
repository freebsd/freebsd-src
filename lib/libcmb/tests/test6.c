/*
 * Copyright (c) 2018-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Combinatorial sum-to-target via libcmb(3) transform-find macros.
 * Equivalent to: cmb -X add -F 4 -r 3
 */

#include <cmb.h>
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(void)
{
	uint32_t n_items = 3;
	int retval;
	struct cmb_xitem x1 = { .cp = "1", .as.ld = 1 };
	struct cmb_xitem x2 = { .cp = "2", .as.ld = 2 };
	struct cmb_xitem x3 = { .cp = "3", .as.ld = 3 };
	char *items[] = {
		(char *)&x1,
		(char *)&x2,
		(char *)&x3,
	};
	struct cmb_xitem find = { .cp = "4", .as.ld = 4 };
	struct cmb_config config = {
		.action = cmb_add_find,
		.transform_find = &find,
	};

	printf("Finding combinations of [1, 2, 3] (%u) items that sum to 4:\n",
	    n_items);
	printf("NOTE: equivalent to `cmb -X add -F 4 -r 3'\n");
	printf("EXPECTED: 1 + 3 = 4\n");
	retval = cmb(&config, n_items, items);
	if (retval != 0) {
		printf("\tcmb returned %i\n", retval);
		printf("\tRESULT: 1\n");
		return (EXIT_FAILURE);
	}
	printf("\tRESULT: 0\n");

	return (EXIT_SUCCESS);
}
