/*
 * Copyright (c) 2018-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <cmb.h>
#include <stdio.h>
#include <stdlib.h>

#define CHOICE 2
#define NITEMS 10000

static int total = 0;

static int
afunc(struct cmb_config *config __unused, uint64_t seq __unused,
    uint32_t n_items __unused, char *items[] __unused)
{
	total++;
	return (0);
}

int
main(void)
{
	static struct cmb_config config = {
		.size_min = CHOICE,
		.size_max = CHOICE,
		.action = afunc,
	};
	char *items[NITEMS];
	int retval;
	uint64_t expected;

	expected = cmb_count(&config, NITEMS);
	printf("Silently enumerating choose-%u from %u items:\n", CHOICE,
	    NITEMS);
	retval = cmb(&config, NITEMS, items);
	printf("\t%ju combinations enumerated\n", (uintmax_t)total);
	if (retval != 0 || (uint64_t)total != expected) {
		printf("\tEXPECTED: %ju combinations, cmb returned 0\n",
		    (uintmax_t)expected);
		printf("\tGOT:      %ju combinations, cmb returned %i\n",
		    (uintmax_t)total, retval);
		printf("\tRESULT: 1\n");
		return (EXIT_FAILURE);
	}
	printf("\tRESULT: 0\n");

	return (EXIT_SUCCESS);
}
