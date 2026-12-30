/*
 * Copyright (c) 2018-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <cmb.h>
#include <stdio.h>
#include <stdlib.h>

static int
afunc(struct cmb_config *config __unused, uint64_t seq __unused,
    uint32_t n_items, char *items[])
{
	int i;

	printf("\t");
	for (i = 0; i < (int)n_items; i++)
		printf("%s%s", items[i], i < (int)(n_items - 1) ? " " : "");
	printf("\n");

	return (0);
}

int
main(void)
{
	uint32_t n_items = 4;
	char *items[] = {
		__DECONST(char *, "a"),
		__DECONST(char *, "b"),
		__DECONST(char *, "c"),
		__DECONST(char *, "d"),
	};
	static struct cmb_config config = {
		.size_min = 2,
		.size_max = 2,
		.action = afunc,
	};

	printf("Enumerating choose-2 from [a, b, c, d] (%u) items:\n", n_items);
	(void)cmb(&config, n_items, items);

	return (EXIT_SUCCESS);
}
