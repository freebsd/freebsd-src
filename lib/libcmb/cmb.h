/*
 * Copyright (c) 2002-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _CMB_H_
#define _CMB_H_

#include <sys/cdefs.h>
#include <sys/types.h>

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CMB_DEBUG
#define CMB_DEBUG false
#endif

/*
 * Header version info
 */
#define CMB_H_VERSION_MAJOR	3
#define CMB_H_VERSION_MINOR	11
#define CMB_H_VERSION_PATCH	0
#define CMB_H_VERSION		"$Version: 3.11.0 $"

/*
 * Macros for cmb_config options bitmask
 */
#define CMB_OPT_DEBUG		0x00000001U /* Enable debugging */
#define CMB_OPT_NULPARSE	0x00000002U /* NUL delimit cmb_parse*() */
#define CMB_OPT_NULPRINT	0x00000004U /* NUL delimit cmb_print*() */
#define CMB_OPT_EMPTY		0x00000008U /* Show empty set with no items */
#define CMB_OPT_NUMBERS		0x00000010U /* Show sequence numbers */
#define CMB_OPT_RESERVED	0x00000020U /* Reserved for future by cmb(3) */
#define CMB_OPT_OPTION1		0x00000040U /* Available (unused by cmb(3)) */
#define CMB_OPT_OPTION2		0x00000080U /* Available (unused by cmb(3)) */

/*
 * Largest transform precision for which "%.*Lf" of any finite value is shorter
 * than INT_MAX, allowing for the sign, integer digits, and decimal point. Test
 * against this before formatting; printf(3) need not report the overflow.
 */
#define CMB_PRECISION_MAX \
	(INT_MAX - 1 - (1 + LDBL_MAX_10_EXP + 1 + MB_LEN_MAX))

/*
 * Macros for defining call-back functions/pointers
 */
#define CMB_ACTION(x) \
    int x(struct cmb_config *config, uint64_t seq, uint32_t n_items, \
        char *items[])

/*
 * Forward declaration for OpenSSL BIGNUM (typedef struct bignum_st BIGNUM) so
 * struct cmb_config has a fixed ABI layout regardless of OpenSSL headers.
 */
struct bignum_st;

struct cmb_xitem;

/*
 * Build info
 */
struct cmb_build_info {
	bool debug;	/* CMB_DEBUG */
};

/*
 * Anatomy of config option to pass as cmb*() config argument
 */
struct cmb_config {
	uint32_t options;	/* CMB_OPT_* bitmask. Default 0 */
	const char *delimiter;	/* Item separator (default is " ") */
	const char *prefix;	/* Prefix for each combination */
	const char *suffix;	/* Suffix for each combination */
	uint32_t size_min;	/* Minimum number of elements in combination */
	uint32_t size_max;	/* Maximum number of elements in combination */

	uint64_t count;		/* Number of combinations */
	uint64_t start;		/* Starting combination */

	void *data;		/* Reserved for action callback */

	/*
	 * cmb(3) function callback; called for each combination (default is
	 * cmb_print()). If the return from action() is non-zero, cmb() will
	 * stop calculation. Returns -1 with errno set on internal error, the
	 * first non-zero result from action(), or zero on success.
	 */
	CMB_ACTION((*action));

	struct bignum_st *count_bn;	/* bn(3) number of combinations */
	struct bignum_st *start_bn;	/* bn(3) starting combination */

	/*
	 * cmb_bn(3) function callback; called for each combination (default is
	 * cmb_print_bn()). If the return from action_bn() is non-zero,
	 * cmb_bn() will stop calculation. Returns -1 with errno set on
	 * internal error, the first non-zero result from action_bn(), or zero
	 * on success.
	 */
	int (*action_bn)(struct cmb_config *, struct bignum_st *,
	    uint32_t, char *[]);

	/* Transform state used by the CMB_TRANSFORM_*() callbacks */
	struct cmb_xitem *transform_find;	/* Target of find transforms */
	int transform_precision;		/* Digits after decimal point */
	bool transform_explicit_precision;	/* Honor precision of zero */
	bool transform_quiet;			/* Print only the total */
	bool transform_silent;			/* Print nothing */
};

__BEGIN_DECLS
extern struct cmb_build_info cmb_build_info;

int		cmb(struct cmb_config *_config, uint32_t _n_items,
		    char *_items[]);
uint64_t	cmb_count(struct cmb_config *_config, uint32_t _n_items);
char **		cmb_parse(struct cmb_config *_config, int _fd,
		    uint32_t * __restrict _n_items, uint32_t _max);
char **		cmb_parse_file(struct cmb_config *_config, const char *_path,
		    uint32_t * __restrict _n_items, uint32_t _max);
int		cmb_print(struct cmb_config *_config, uint64_t _seq,
		    uint32_t _n_items, char *_items[]);
const char *	cmb_version(void);
CMB_ACTION(cmb_add);
CMB_ACTION(cmb_sub);
CMB_ACTION(cmb_mul);
CMB_ACTION(cmb_div);
CMB_ACTION(cmb_add_find);
CMB_ACTION(cmb_sub_find);
CMB_ACTION(cmb_mul_find);
CMB_ACTION(cmb_div_find);
/*
 * Helpers used by CMB_TRANSFORM_EQ and CMB_TRANSFORM_EQ_FIND.
 * Callers should use the transform macros rather than these functions.
 */
long double	cmb_transform_canonical_total(struct cmb_config *_config,
		    long double _total);
int		cmb_transform_find_equal(struct cmb_config *_config,
		    long double _total);

/* Inline functions */
static inline int
cmb_print_seq(uint64_t seq)
{
	printf("%ju ", (uintmax_t)seq);
	return (0);
}
__END_DECLS

/*
 * Transformations
 */

struct cmb_xitem {
	const char *cp;			/* original item */
	union cmb_xitem_type {
		long double ld;		/* item as long double */
		void *ptr;		/* item as pointer */
	} as;
};

#define CMB_TRANSFORM_EQ(eq, op, x, seqt, seqp) \
    int                                                                      \
    x(struct cmb_config *config, seqt seq, uint32_t n_items, char *items[])  \
    {                                                                        \
	bool nul = false;                                                    \
	bool quiet = false;                                                  \
	bool show_numbers = false;                                           \
	bool silent = false;                                                 \
	int precision = 0;                                                   \
	uint32_t n;                                                          \
	long double ld;                                                      \
	long double total = 0;                                               \
	const char *delimiter = " ";                                         \
	const char *prefix = NULL;                                           \
	const char *suffix = NULL;                                           \
	struct cmb_xitem *xitem = NULL;                                      \
	                                                                     \
	if (config != NULL) {                                                \
		if (config->delimiter != NULL)                               \
			delimiter = config->delimiter;                       \
		if ((config->options & CMB_OPT_NULPRINT) != 0)               \
			nul = true;                                          \
		if ((config->options & CMB_OPT_NUMBERS) != 0)                \
			show_numbers = true;                                 \
		prefix = config->prefix;                                     \
		suffix = config->suffix;                                     \
		precision = config->transform_precision;                     \
		quiet = config->transform_quiet;                             \
		silent = config->transform_silent;                           \
	}                                                                    \
	if (precision > CMB_PRECISION_MAX) {                                 \
		errno = EOVERFLOW;                                           \
		return (-1);                                                 \
	}                                                                    \
	if (!silent) {                                                       \
		if (show_numbers && seqp(seq) != 0)                          \
			return (-1);                                         \
		if (prefix != NULL && !quiet)                                \
			printf("%s", prefix);                                \
	}                                                                    \
	if (n_items > 0) {                                                   \
		memcpy(&xitem, &items[0], sizeof(struct cmb_xitem *));       \
		total = xitem->as.ld;                                        \
		if (!silent && !quiet) {                                     \
			printf("%s", xitem->cp);                             \
			if (n_items > 1)                                     \
				printf("%s%s%s", delimiter, #op, delimiter); \
		}                                                            \
	}                                                                    \
	for (n = 1; n < n_items; n++) {                                      \
		memcpy(&xitem, &items[n], sizeof(struct cmb_xitem *));       \
		ld = xitem->as.ld;                                           \
		total = eq;                                                  \
		if (!silent && !quiet) {                                     \
			printf("%s", xitem->cp);                             \
			if (n < n_items - 1)                                 \
				printf("%s%s%s", delimiter, #op, delimiter); \
		}                                                            \
	}                                                                    \
	total = cmb_transform_canonical_total(config, total);                \
	if (!silent) {                                                       \
		if (suffix != NULL && !quiet)                                \
			printf("%s", suffix);                                \
		printf("%s%.*Lf%c", quiet ? "" : " = ",                      \
		    precision, total, nul ? '\0' : '\n');                    \
	}                                                                    \
	return (0);                                                          \
    }

#define CMB_TRANSFORM_OP(op, x) \
	CMB_TRANSFORM_EQ(total op ld, op, x, uint64_t, cmb_print_seq)
#define CMB_TRANSFORM_FN(op, fn, x) \
	CMB_TRANSFORM_EQ(fn(total, ld), op, x, uint64_t, cmb_print_seq)

/*
 * Example transformations
 */

#if 0
CMB_TRANSFORM_OP(+, cmb_add);			/* creates cmb_add() */
CMB_TRANSFORM_FN(/, div, cmb_div);		/* creates cmb_div() */
#endif

/*
 * Find transformations
 */

#define CMB_TRANSFORM_EQ_FIND(eq, op, x, seqt, seqp) \
    int                                                                      \
    x(struct cmb_config *config, seqt seq, uint32_t n_items, char *items[])  \
    {                                                                        \
	bool nul = false;                                                    \
	bool quiet;                                                          \
	bool show_numbers = false;                                           \
	bool silent;                                                         \
	int precision;                                                       \
	uint32_t n;                                                          \
	int match;                                                           \
	long double ld;                                                      \
	long double total = 0;                                               \
	const char *delimiter = " ";                                         \
	const char *prefix;                                                  \
	const char *suffix;                                                  \
	struct cmb_xitem *xitem = NULL;                                      \
	                                                                     \
	if (config == NULL || config->transform_find == NULL) {              \
		errno = EINVAL;                                              \
		return (-1);                                                 \
	}                                                                    \
	precision = config->transform_precision;                             \
	quiet = config->transform_quiet;                                     \
	silent = config->transform_silent;                                   \
	if (n_items > 0) {                                                   \
		memcpy(&xitem, &items[0], sizeof(struct cmb_xitem *));       \
		total = xitem->as.ld;                                        \
	}                                                                    \
	for (n = 1; n < n_items; n++) {                                      \
		memcpy(&xitem, &items[n], sizeof(struct cmb_xitem *));       \
		ld = xitem->as.ld;                                           \
		total = eq;                                                  \
	}                                                                    \
	if (total == 0)                                                      \
		total = 0;                                                   \
	if (precision <= 0 && !config->transform_explicit_precision) {       \
		if (total != config->transform_find->as.ld)                  \
			return (0);                                          \
	} else {                                                             \
		total = cmb_transform_canonical_total(config, total);        \
		match = cmb_transform_find_equal(config, total);             \
		if (match <= 0)                                              \
			return (match);                                      \
	}                                                                    \
	total = cmb_transform_canonical_total(config, total);                \
	if (config->delimiter != NULL)                                       \
		delimiter = config->delimiter;                               \
	if ((config->options & CMB_OPT_NULPRINT) != 0)                       \
		nul = true;                                                  \
	if ((config->options & CMB_OPT_NUMBERS) != 0)                        \
		show_numbers = true;                                         \
	prefix = config->prefix;                                             \
	suffix = config->suffix;                                             \
	if (!silent) {                                                       \
		if (show_numbers && seqp(seq) != 0)                          \
			return (-1);                                         \
		if (prefix != NULL && !quiet)                                \
			printf("%s", prefix);                                \
	}                                                                    \
	if (n_items > 0) {                                                   \
		memcpy(&xitem, &items[0], sizeof(struct cmb_xitem *));       \
		if (!silent && !quiet) {                                     \
			printf("%s", xitem->cp);                             \
			if (n_items > 1)                                     \
				printf("%s%s%s", delimiter, #op, delimiter); \
		}                                                            \
	}                                                                    \
	for (n = 1; n < n_items; n++) {                                      \
		memcpy(&xitem, &items[n], sizeof(struct cmb_xitem *));       \
		if (!silent && !quiet) {                                     \
			printf("%s", xitem->cp);                             \
			if (n < n_items - 1)                                 \
				printf("%s%s%s", delimiter, #op, delimiter); \
		}                                                            \
	}                                                                    \
	if (!silent) {                                                       \
		if (suffix != NULL && !quiet)                                \
			printf("%s", suffix);                                \
		printf("%s%.*Lf%c", quiet ? "" : " = ",                      \
		    precision, total, nul ? '\0' : '\n');                    \
	}                                                                    \
	return (0);                                                          \
    }

#define CMB_TRANSFORM_OP_FIND(op, x) \
	CMB_TRANSFORM_EQ_FIND(total op ld, op, x, uint64_t, cmb_print_seq)
#define CMB_TRANSFORM_FN_FIND(op, fn, x) \
	CMB_TRANSFORM_EQ_FIND(fn(total, ld), op, x, uint64_t, cmb_print_seq)

/*
 * Example find transformations
 */

#if 0
CMB_TRANSFORM_OP_FIND(+, cmb_add_find);		/* creates cmb_add_find() */
CMB_TRANSFORM_FN_FIND(/, div, cmb_div_find);	/* creates cmb_div_find() */
#endif

#endif /* !_CMB_H_ */
