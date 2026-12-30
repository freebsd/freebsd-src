/*
 * Copyright (c) 2018-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <cmb.h>
#include <stdio.h>
#include <stdlib.h>

static int num_calls = 0;
static int
afunc(struct cmb_config *config __unused, uint64_t seq __unused,
    uint32_t n_items __unused, char *items[] __unused)
{
	num_calls++;
	return (0);
}

int
main(void)
{
	uint32_t n_items = 4;
	int retval;
	uint64_t seq = 1;
	char *items[] = {
		__DECONST(char *, "a"),
		__DECONST(char *, "b"),
		__DECONST(char *, "c"),
		__DECONST(char *, "d"),
	};
	char itemstr[] = "a, b, c, d";
	static struct cmb_config config = {
		.options = CMB_OPT_NUMBERS,
		.delimiter = ",",
		.prefix = "\t[",
		.suffix = "]",
		.size_min = 2,
		.size_max = 3,
		.count = 6,
		.start = 4,
	};

	printf("config = {\n");
	printf("\t.options = 0x%08x,\n", config.options);
	printf("\t.delimiter = \"%s\",\n", config.delimiter);
	printf("\t.prefix = \"%s\",\n", config.prefix);
	printf("\t.suffix = \"%s\",\n", config.suffix);
	printf("\t.size_min = %u,\n", config.size_min);
	printf("\t.size_max = %u,\n", config.size_max);
	printf("\t.count = %ju,\n", (uintmax_t)config.count);
	printf("\t.start = %ju,\n", (uintmax_t)config.start);
	printf("}\n");

	printf("cmb_version(): %s\n", cmb_version());
	printf("size_min=%u size_max=%u\n", config.size_min, config.size_max);
	printf("cmb_count(config, %u) = %ju\n", n_items,
	    (uintmax_t)cmb_count(&config, n_items));
	printf("cmb_print(config, %ju, %u, [%s]):\n", (uintmax_t)seq,
	    n_items, itemstr);
	retval = cmb_print(&config, seq, n_items, items);
	printf("\tRESULT: %i\n", retval);
	printf("cmb(config, %u, [%s]):\n", n_items, itemstr);
	printf("NOTE: { .start = %ju, .count = %ju }\n",
	    (uintmax_t)config.start, (uintmax_t)config.count);
	retval = cmb(&config, n_items, items);
	printf("\tRESULT: %i\n", retval);

	/*
	 * Callbacks
	 */
	config.options = 0;
	config.action = afunc;
	printf("cmb_callback(config, %u, [%s], afunc):\n", n_items, itemstr);
	retval = cmb(&config, n_items, items);
	printf("\tnum_calls: %i\n", num_calls);
	printf("\tRESULT: %i\n", retval);

	return (EXIT_SUCCESS);
}
