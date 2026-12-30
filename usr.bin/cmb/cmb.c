/*
 * Copyright (c) 2018-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>

#include <cmb.h>
#ifdef HAVE_LIBCRYPTO
#include <cmb_bn.h>
#include <openssl/err.h>
#endif
#include <ctype.h>
#include <err.h>
#include <errno.h>
#include <limits.h>
#include <stdnoreturn.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char version[] = "$Version: 3.10.1 $";

#ifdef HAVE_LIBCRYPTO
static void
openssl_err(const char *label)
{
	unsigned long e;
	char errbuf[256];

	e = ERR_get_error();
	if (e == 0)
		errx(EXIT_FAILURE, "%s", label);
	ERR_error_string_n(e, errbuf, sizeof(errbuf));
	errx(EXIT_FAILURE, "%s: %s", label, errbuf);
}
#endif

/* Globals */
static const char digit[11] = "0123456789";

/* Function prototypes */
noreturn static void	cmb_usage(void);
static uint64_t	cmb_rand_range(uint64_t range);
static		CMB_ACTION(cmb_nop);
#ifdef HAVE_LIBCRYPTO
static		CMB_ACTION_BN(cmb_nop_bn);
#endif
static size_t	numlen(const char *s);
static size_t	rangelen(const char *s, size_t nlen, size_t slen);
static size_t	unumlen(const char *s);
static size_t	urangelen(const char *s, size_t nlen, size_t slen);
static bool	parse_range(const char *s, uint32_t *min, uint32_t *max,
    bool *min_neg, bool *max_neg);
static bool	parse_unum(const char *s, uint32_t *n);
static bool	parse_urange(const char *s, uint32_t *min, uint32_t *max);
static int	fracprec(const char *s);
static uint32_t	range_char(uint32_t start, uint32_t stop, uint32_t idx,
    char *dst[]);
static uint32_t	range_float(uint32_t start, uint32_t stop, uint32_t idx,
    char *dst[]);

/*
 * Transformations (-X op)
 */
struct cmb_xfdef
{
	const char *opname;
	CMB_ACTION((*action));
	CMB_ACTION((*action_find));
};
static struct cmb_xfdef cmb_xforms[] = {
	/* opname    action */
	{"multiply", cmb_mul, cmb_mul_find},
	{"divide",   cmb_div, cmb_div_find},
	{"add",      cmb_add, cmb_add_find},
	{"subtract", cmb_sub, cmb_sub_find},
	{NULL,       NULL,    NULL},
};
#ifdef HAVE_LIBCRYPTO
struct cmb_xfdef_bn
{
	const char *opname;
	CMB_ACTION_BN((*action_bn));
	CMB_ACTION_BN((*action_find_bn));
};
static struct cmb_xfdef_bn cmb_xforms_bn[] = {
	/* opname    action_bn */
	{"multiply", cmb_mul_bn, cmb_mul_find_bn},
	{"divide",   cmb_div_bn, cmb_div_find_bn},
	{"add",      cmb_add_bn, cmb_add_find_bn},
	{"subtract", cmb_sub_bn, cmb_sub_find_bn},
	{NULL,       NULL,       NULL},
};
#endif

int
main(int argc, char *argv[])
{
	bool opt_empty = false;
	bool opt_file = false;
	bool opt_find = false;
#ifdef HAVE_LIBCRYPTO
	bool opt_nossl = false;
#endif
	bool opt_nulparse = false;
	bool opt_nulprint = false;
	bool opt_precision = false;
	bool opt_randi = false;
	bool opt_range = false;
	bool opt_total = false;
	bool opt_version = false;
	bool size_min_neg = false;
	bool size_max_neg = false;
	const char *cp;
	const char *opt_count = NULL;
	const char *opt_start = NULL;
	char *cmdver = version;
	char *endptr = NULL;
	char **items = NULL;
	char **items_tmp = NULL;
	const char *libver = cmb_version();
	char *opt_transform = NULL;
	int ch;
	int len;
	int retval = EXIT_SUCCESS;
	uint32_t i;
	uint32_t n;
	uint32_t n_items = 0;
	uint32_t rstart = 0;
	uint32_t rstop = 0;
	size_t config_size = sizeof(struct cmb_config);
	size_t cp_size = sizeof(char *);
	size_t optlen;
	struct cmb_config *config = NULL;
	struct cmb_xitem *xitem = NULL;
#ifdef HAVE_LIBCRYPTO
	BIGNUM *count_bn;
#endif
	uint64_t count;
	uint64_t fitems = 0;
	uint64_t nstart = 0; /* negative start */
	uint64_t ritems = 0;
	uint64_t ull;
	unsigned long ul;

	/* Allocate config structure */
	if ((config = malloc(config_size)) == NULL)
		errx(EXIT_FAILURE, "Out of memory?!");
	bzero(config, sizeof(struct cmb_config));

	/*
	 * Process command-line options
	 */
#define OPTSTRING "0c:Dd:eF:fi:k:Nn:oP:p:qrSs:tvX:z"
	while ((ch = getopt(argc, argv, OPTSTRING)) != -1) {
		switch(ch) {
		case '0': /* NUL terminate */
			config->options |= CMB_OPT_NULPARSE;
			opt_nulparse = true;
			break;
		case 'c': /* count */
			if ((optlen = strlen(optarg)) == 0 ||
			    unumlen(optarg) != optlen) {
				errx(EXIT_FAILURE, "-c: invalid count `%s'",
				    optarg);
				/* NOTREACHED */
			}
			opt_count = optarg;
			break;
		case 'D': /* debug */
			config->options |= CMB_OPT_DEBUG;
			break;
		case 'd': /* delimiter */
			config->delimiter = optarg;
			break;
		case 'e': /* empty */
			opt_empty = true;
			config->options |= CMB_OPT_EMPTY;
			break;
		case 'F': /* find */
			opt_find = true;
			if (config->transform_find != NULL)
				free(config->transform_find);
			if ((config->transform_find =
			    malloc(sizeof(struct cmb_xitem))) == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			config->transform_find->cp = optarg;
			endptr = NULL;
			errno = 0;
			config->transform_find->as.ld = strtold(optarg,
			    &endptr);
			if (config->transform_find->as.ld == 0)
				config->transform_find->as.ld = 0;
			if (endptr == NULL || endptr == optarg ||
			    *endptr != '\0' || errno != 0) {
				if (errno == 0)
					errno = EINVAL;
				errx(EXIT_FAILURE, "-F: %s `%s'",
				    strerror(errno), optarg);
				/* NOTREACHED */
			}
			break;
		case 'f': /* file */
			opt_file = true;
			opt_range = false;
			break;
		case 'i': /* start */
			if ((optlen = strlen(optarg)) > 0 &&
			    strncmp("random", optarg, optlen) == 0) {
				opt_randi = true;
				opt_start = NULL;
			} else if (optlen == 0 || numlen(optarg) != optlen) {
				errx(EXIT_FAILURE, "-i: invalid number `%s'",
				    optarg);
				/* NOTREACHED */
			} else {
				opt_randi = false;
				opt_start = optarg;
			}
			break;
		case 'k': /* size */
			if (!parse_range(optarg, &(config->size_min),
			    &(config->size_max), &size_min_neg,
			    &size_max_neg)) {
				err(EXIT_FAILURE, "-k: invalid range `%s'",
				    optarg);
				/* NOTREACHED */
			}
			break;
		case 'N': /* numbers */
			config->options |= CMB_OPT_NUMBERS;
			break;
		case 'n': /* n-args */
			if (!parse_unum(optarg, &n_items)) {
				errx(EXIT_FAILURE, "-n: %s `%s'",
				    strerror(errno), optarg);
				/* NOTREACHED */
			}
			break;
		case 'o': /* disable openssl */
#ifdef HAVE_LIBCRYPTO
			opt_nossl = true;
#endif
			break;
		case 'P': /* precision */
		{
			uint32_t prec = 0;

			if (!parse_unum(optarg, &prec) ||
			    prec > CMB_PRECISION_MAX) {
				if (prec > CMB_PRECISION_MAX)
					errno = ERANGE;
				errx(EXIT_FAILURE, "-P: %s `%s'",
				    strerror(errno), optarg);
				/* NOTREACHED */
			}
			config->transform_precision = (int)prec;
			config->transform_explicit_precision = true;
			opt_precision = true;
			break;
		}
		case 'p': /* prefix */
			config->prefix = optarg;
			break;
		case 'q': /* quiet */
			config->transform_quiet = true;
			break;
		case 'r': /* range */
			opt_range = true;
			opt_file = false;
			break;
		case 'S': /* silent */
			config->transform_silent = true;
			break;
		case 's': /* suffix */
			config->suffix = optarg;
			break;
		case 't': /* total */
			opt_total = true;
			break;
		case 'v': /* version */
			opt_version = true;
			break;
		case 'X': /* transform */
			opt_transform = optarg;
			break;
		case 'z': /* zero */
			opt_nulprint = true;
			config->options |= CMB_OPT_NULPRINT;
			break;
		default: /* unhandled argument (based on switch) */
			cmb_usage();
			/* NOTREACHED */
		}
	}
	argc -= optind;
	argv += optind;

	/*
	 * Convert deferred -c and -i numeric arguments now that -o is known
	 */
	if (opt_count != NULL) {
#ifdef HAVE_LIBCRYPTO
		if (!opt_nossl &&
		    BN_dec2bn(&(config->count_bn), opt_count) == 0)
			openssl_err("OpenSSL error");
		if (opt_nossl) {
#endif
			errno = 0;
			config->count = strtoull(opt_count,
			    (char **)NULL, 10);
			if (errno != 0)
				err(EXIT_FAILURE, "-c: invalid count `%s'",
				    opt_count);
#ifdef HAVE_LIBCRYPTO
		}
#endif
	}
	if (opt_start != NULL) {
#ifdef HAVE_LIBCRYPTO
		if (!opt_nossl &&
		    BN_dec2bn(&(config->start_bn), opt_start) == 0)
			openssl_err("OpenSSL error");
		if (opt_nossl) {
#endif
			errno = 0;
			if (*opt_start == '-') {
				nstart = strtoull(&opt_start[1],
				    (char **)NULL, 10);
			} else {
				config->start = strtoull(opt_start,
				    (char **)NULL, 10);
			}
			if (errno != 0)
				err(EXIT_FAILURE, "-i: invalid start `%s'",
				    opt_start);
#ifdef HAVE_LIBCRYPTO
		}
#endif
	}

	/*
	 * Process `-v' command-line option
	 */
	if (opt_version) {
		cmdver += 10; /* Seek past "$Version: " */
		cmdver[strlen(cmdver)-2] = '\0'; /* Place NUL before "$" */
#ifdef HAVE_LIBCRYPTO
		printf("%s: %s (libcmb %s; %s)", getprogname(), cmdver, libver,
		    OpenSSL_version(OPENSSL_VERSION));
#else
		printf("%s: %s (libcmb %s)", getprogname(), cmdver, libver);
#endif
		if (cmb_build_info.debug)
			printf(" [debug]");
		printf("\n");
		if (fflush(stdout) == EOF || ferror(stdout))
			err(EXIT_FAILURE, "stdout");
		exit(EXIT_SUCCESS);
	}

	/*
	 * At least one non-option argument is required unless `-e' is given
	 */
	if (argc == 0 && !opt_empty) {
		warnx("argument required unless `-e'");
		cmb_usage();
		/* NOTREACHED */
	}

	/*
	 * `-X op' required if given `-F num'
	 */
	if (opt_find && opt_transform == NULL) {
		errx(EXIT_FAILURE, "`-X op' required when using `-F num'");
		/* NOTREACHED */
	}

	/*
	 * `-X op' required if given `-P num'
	 */
	if (opt_precision && opt_transform == NULL) {
		errx(EXIT_FAILURE, "`-X op' required when using `-P num'");
		/* NOTREACHED */
	}

	/*
	 * `-f' required if given `-0'
	 */
	if (opt_nulparse && !opt_file) {
		errx(EXIT_FAILURE, "`-f' required when using `-0'");
		/* NOTREACHED */
	}

	/*
	 * Calculate number of items
	 */
	if (n_items == 0 || n_items > (uint32_t)argc)
		n_items = (uint32_t)argc;
	if (opt_range) {
		for (n = 0; n < n_items; n++) {
			if (!parse_urange(argv[n], &rstart, &rstop)) {
				errx(EXIT_FAILURE, "-r: %s `%s'",
				    strerror(errno), argv[n]);
				/* NOTREACHED */
			}
			if (unumlen(argv[n]) == strlen(argv[n])) {
				rstop = rstart;
				rstart = 1;
			}
			if (rstart < rstop)
				ull = (uint64_t)rstop - rstart + 1;
			else
				ull = (uint64_t)rstart - rstop + 1;
			if (ritems + ull > UINT32_MAX) {
				errx(EXIT_FAILURE, "-r: Too many items");
				/* NOTREACHED */
			}
			ritems += ull;
		}
	}

	/*
	 * Print total for num items and exit if given `-t -r'
	 */
	if (opt_total && opt_range) {
		if (size_min_neg)
			config->size_min = (uint32_t)ritems;
		if (size_max_neg)
			config->size_max = (uint32_t)ritems;
#ifdef HAVE_LIBCRYPTO
		if (!opt_nossl) {
			char *count_str;

			count_bn = cmb_count_bn(config, (uint32_t)ritems);
			if (count_bn == NULL &&
			    (errno != 0 || ERR_peek_error() != 0)) {
				if (ERR_peek_error() != 0)
					openssl_err("OpenSSL error");
				err(EXIT_FAILURE, NULL);
			}
			if (config->transform_silent) {
				BN_free(count_bn);
				if (fflush(stdout) == EOF || ferror(stdout))
					err(EXIT_FAILURE, "stdout");
				exit(EXIT_SUCCESS);
			}
			if (count_bn != NULL) {
				count_str = BN_bn2dec(count_bn);
				if (count_str == NULL)
					errx(EXIT_FAILURE, "Out of memory?!");
				printf("%s%s", count_str,
				    opt_nulprint ? "" : "\n");
				OPENSSL_free(count_str);
				BN_free(count_bn);
			} else
				printf("0%s", opt_nulprint ? "" : "\n");
		} else {
#endif
			count = cmb_count(config, (uint32_t)ritems);
			if (errno) {
				err(EXIT_FAILURE, NULL);
				/* NOTREACHED */
			}
			if (config->transform_silent) {
				if (fflush(stdout) == EOF || ferror(stdout))
					err(EXIT_FAILURE, "stdout");
				exit(EXIT_SUCCESS);
			}
			printf("%ju%s", (uintmax_t)count,
			    opt_nulprint ? "" : "\n");
#ifdef HAVE_LIBCRYPTO
		}
#endif
		if (fflush(stdout) == EOF || ferror(stdout))
			err(EXIT_FAILURE, "stdout");
		exit(EXIT_SUCCESS);
	}

	/*
	 * Read arguments ...
	 */
	if (opt_file) {
		/* ... as a series of files if given `-f' */
		for (n = 0; n < n_items; n++) {
			items_tmp = cmb_parse_file(config, argv[n], &i, 0);
			if (items_tmp == NULL) {
				if (errno != 0)
					err(EXIT_FAILURE, "%s", argv[n]);
				continue;
			}
			if (i == 0) {
				free(items_tmp);
				continue;
			}
			if (fitems + i > UINT32_MAX) {
				errx(EXIT_FAILURE, "-f: Too many items");
				/* NOTREACHED */
			}
			fitems += (uint64_t)i;
			if (fitems > SIZE_MAX) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			items = reallocarray(items, (size_t)fitems, cp_size);
			if (items == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			(void)memcpy(&items[fitems - i], items_tmp,
			    i * cp_size);
			free(items_tmp);
		}
		n_items = (uint32_t)fitems;
	} else if (opt_range) {
		/* ... as a series of ranges if given `-r' */
		if ((items = calloc(ritems, sizeof(char *))) == NULL) {
			errx(EXIT_FAILURE, "Out of memory?!");
			/* NOTREACHED */
		}
		i = 0;
		for (n = 0; n < n_items; n++) {
			parse_urange(argv[n], &rstart, &rstop);
			if (unumlen(argv[n]) == strlen(argv[n])) {
				rstop = rstart;
				rstart = 1;
			}
			if (opt_transform != NULL)
				i = range_float(rstart, rstop, i, items);
			else
				i = range_char(rstart, rstop, i, items);
		}
		n_items = (uint32_t)ritems;
	} else {
		/* ... as a series of strings or numbers if given `-X op' */
		items = argv;
	}

	/* Resolve negative `-k' endpoints now that n_items is known */
	if (size_min_neg)
		config->size_min = n_items;
	if (size_max_neg)
		config->size_max = n_items;

	/*
	 * Time-based benchmarking (-S for silent) and transforms (-X op).
	 *
	 * NB: For benchmarking, the call-stack is still incremented into the
	 *     action, while using a nop function allows us to benchmark
	 *     various action overhead.
	 */
	if (opt_total) {
		/* -S, -X, and -F setup is skipped when only counting (-t) */
	} else if (config->transform_silent && opt_transform == NULL) {
#ifdef HAVE_LIBCRYPTO
		if (opt_nossl)
			config->action = cmb_nop;
		else
			config->action_bn = cmb_nop_bn;
#else
		config->action = cmb_nop;
#endif
		config->options &= ~CMB_OPT_NUMBERS;
	} else if (opt_transform != NULL) {
		if ((optlen = strlen(opt_transform)) == 0) {
			errx(EXIT_FAILURE, "-X: %s `'", strerror(EINVAL));
			/* NOTREACHED */
		}
		ch = -1;
#ifdef HAVE_LIBCRYPTO
		if (opt_nossl) {
			while ((cp = cmb_xforms[++ch].opname) != NULL) {
				if (strncmp(cp, opt_transform, optlen) != 0)
					continue;
				if (opt_find)
					config->action =
					    cmb_xforms[ch].action_find;
				else
					config->action = cmb_xforms[ch].action;
				break;
			}
		} else {
			while ((cp = cmb_xforms_bn[++ch].opname) != NULL) {
				if (strncmp(cp, opt_transform, optlen) != 0)
					continue;
				if (opt_find)
					config->action_bn =
					    cmb_xforms_bn[ch].action_find_bn;
				else
					config->action_bn =
					    cmb_xforms_bn[ch].action_bn;
				break;
			}
		}
		if (config->action == NULL && config->action_bn == NULL) {
			errx(EXIT_FAILURE, "-X: %s `%s'", strerror(EINVAL),
			    opt_transform);
			/* NOTREACHED */
		}
#else
		while ((cp = cmb_xforms[++ch].opname) != NULL) {
			if (strncmp(cp, opt_transform, optlen) != 0)
				continue;
			if (opt_find)
				config->action = cmb_xforms[ch].action_find;
			else
				config->action = cmb_xforms[ch].action;
			break;
		}
		if (config->action == NULL) {
			errx(EXIT_FAILURE, "-X: %s `%s'", strerror(EINVAL),
			    opt_transform);
			/* NOTREACHED */
		}
#endif

		/*
		 * Convert items into array of struct pointers
		 * NB: Transformation function does not perform conversions
		 */
		if (!opt_range) {
			ul = sizeof(struct cmb_xitem *);
			if ((items_tmp = calloc(n_items, ul)) == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			for (n = 0; n < n_items; n++) {
				if ((xitem = malloc(sizeof(struct cmb_xitem)))
				    == NULL) {
					errx(EXIT_FAILURE, "Out of memory?!");
					/* NOTREACHED */
				}
				xitem->cp = items[n];
				endptr = NULL;
				errno = 0;
				xitem->as.ld = strtold(items[n], &endptr);
				if (xitem->as.ld == 0)
					xitem->as.ld = 0;
				if (endptr == NULL || endptr == items[n] ||
				    *endptr != '\0' || errno != 0) {
					if (errno == 0)
						errno = EINVAL;
					errx(EXIT_FAILURE, "-X: %s `%s'",
					    strerror(errno), items[n]);
					/* NOTREACHED */
				}
				items_tmp[n] = (char *)xitem;
				if (opt_precision)
					continue;
				len = fracprec(items[n]);
				if (len > config->transform_precision)
					config->transform_precision = len;
			}
			if (opt_file)
				free(items);
			items = items_tmp;
		}
	}

	/*
	 * Adjust precision based on `-F num'
	 */
	if (!opt_total && opt_find) {
		if (!opt_precision) {
			len = fracprec(config->transform_find->cp);
			if (len > config->transform_precision)
				config->transform_precision = len;
		}
	}

	/*
	 * Calculate combinations
	 */
	if (opt_total) {
#ifdef HAVE_LIBCRYPTO
		if (!opt_nossl) {
			char *count_str;

			count_bn = cmb_count_bn(config, n_items);
			if (count_bn == NULL &&
			    (errno != 0 || ERR_peek_error() != 0)) {
				if (ERR_peek_error() != 0)
					openssl_err("OpenSSL error");
				err(EXIT_FAILURE, NULL);
			}
			if (config->transform_silent) {
				BN_free(count_bn);
				exit(EXIT_SUCCESS);
			}
			if (count_bn != NULL) {
				count_str = BN_bn2dec(count_bn);
				if (count_str == NULL)
					errx(EXIT_FAILURE, "Out of memory?!");
				printf("%s%s", count_str,
				    opt_nulprint ? "" : "\n");
				OPENSSL_free(count_str);
				BN_free(count_bn);
			} else
				printf("0%s", opt_nulprint ? "" : "\n");
		} else {
#endif
			count = cmb_count(config, n_items);
			if (errno) {
				err(EXIT_FAILURE, NULL);
				/* NOTREACHED */
			}
			if (config->transform_silent)
				exit(EXIT_SUCCESS);
			printf("%ju%s", (uintmax_t)count,
			    opt_nulprint ? "" : "\n");
#ifdef HAVE_LIBCRYPTO
		}
	} else if (!opt_nossl) {
		if (opt_randi) {
			count_bn = cmb_count_bn(config, n_items);
			if (count_bn == NULL &&
			    (errno != 0 || ERR_peek_error() != 0)) {
				if (ERR_peek_error() != 0)
					openssl_err("OpenSSL error");
				err(EXIT_FAILURE, NULL);
			}
			if (count_bn != NULL) {
				if (config->start_bn == NULL &&
				    (config->start_bn = BN_new()) == NULL)
					openssl_err("OpenSSL error");
				if (!BN_rand_range(config->start_bn,
				    count_bn) ||
				    !BN_add_word(config->start_bn, 1))
					openssl_err("OpenSSL error");
				BN_free(count_bn);
			}
		} else if (config->start_bn != NULL &&
		    BN_is_negative(config->start_bn)) {
			count_bn = cmb_count_bn(config, n_items);
			if (count_bn == NULL &&
			    (errno != 0 || ERR_peek_error() != 0)) {
				if (ERR_peek_error() != 0)
					openssl_err("OpenSSL error");
				err(EXIT_FAILURE, NULL);
			}
			if (count_bn != NULL) {
				if (!BN_add(config->start_bn,
				    count_bn, config->start_bn) ||
				    !BN_add_word(config->start_bn, 1))
					openssl_err("OpenSSL error");
				if (BN_is_negative(config->start_bn))
					BN_zero(config->start_bn);
				BN_free(count_bn);
			}
		}
		retval = cmb_bn(config, n_items, items);
		if (retval < 0) {
			if (ERR_peek_error() != 0)
				openssl_err("OpenSSL error");
			err(EXIT_FAILURE, NULL);
		}
#endif
	} else {
		if (opt_randi) {
			count = cmb_count(config, n_items);
			if (errno) {
				err(EXIT_FAILURE, NULL);
				/* NOTREACHED */
			}
			config->start = cmb_rand_range(count) + 1;
		} else if (nstart != 0) {
			count = cmb_count(config, n_items);
			if (errno) {
				err(EXIT_FAILURE, NULL);
				/* NOTREACHED */
			}
			if (count > nstart)
				config->start = count - nstart + 1;
			else
				config->start = 0;
		}
		retval = cmb(config, n_items, items);
		if (retval < 0) {
			err(EXIT_FAILURE, NULL);
			/* NOTREACHED */
		}
	}

	/*
	 * Clean up
	 */
	if (!opt_total && opt_transform != NULL) {
		for (n = 0; n < n_items; n++) {
			memcpy(&xitem, &items[n], sizeof(struct cmb_xitem *));
			if (opt_file || opt_range)
				free(__DECONST(char *, xitem->cp));
			free(xitem);
		}
		free(items);
	} else if (opt_file || opt_range) {
		for (n = 0; n < n_items; n++)
			free(items[n]);
		free(items);
	}
	if (opt_find)
		free(config->transform_find);
#ifdef HAVE_LIBCRYPTO
	BN_free(config->count_bn);
	BN_free(config->start_bn);
#endif
	free(config);

	if (fflush(stdout) == EOF || ferror(stdout))
		err(EXIT_FAILURE, "stdout");

	return (retval);
}

/*
 * Print short usage statement to stderr and exit with error status.
 */
static void
cmb_usage(void)
{
	fprintf(stderr, "usage: %s [options] [item ...]\n", getprogname());
#define OPTFMT		"\t%-10s %s\n"
#define OPTFMT_1U	"\t%-10s %s%u%s\n"
	fprintf(stderr, "OPTIONS:\n");
	fprintf(stderr, OPTFMT, "-0",
	    "Read items terminated by NUL when given `-f'.");
	fprintf(stderr, OPTFMT, "-c num",
	    "Produce num combinations (default `0' for all).");
	fprintf(stderr, OPTFMT, "-D",
	    "Enable debugging information on stderr."
	);
	fprintf(stderr, OPTFMT, "-d text", "Item delimiter (default is ` ').");
	fprintf(stderr, OPTFMT, "-e", "Show empty set with no items.");
	fprintf(stderr, OPTFMT, "-F num",
	    "Find `-X op' results matching num.");
	fprintf(stderr, OPTFMT, "-f",
	    "Treat arguments as files to read items from; `-' for stdin.");
	fprintf(stderr, OPTFMT, "-i num",
	    "Skip the first num-1 combinations.");
	fprintf(stderr, OPTFMT, "-k size",
	    "Number or range (`min..max' or `min-max') of items.");
	fprintf(stderr, OPTFMT, "-N", "Show combination sequence numbers.");
	fprintf(stderr, OPTFMT, "-n num",
	    "Limit arguments taken from the command-line.");
	fprintf(stderr, OPTFMT, "-o",
	    "Disable OpenSSL (limits calculations to 64-bits).");
	fprintf(stderr, OPTFMT, "-P num",
	    "Set floating point precision when given `-X op'.");
	fprintf(stderr, OPTFMT, "-p text", "Prefix text for each line.");
	fprintf(stderr, OPTFMT, "-q",
	    "Quiet. Do not print items from set when given `-X op'.");
	fprintf(stderr, OPTFMT_1U, "-r",
	    "Treat arguments as ranges of up-to ", UINT32_MAX, " items.");
	fprintf(stderr, OPTFMT, "-S", "Silent (for performance benchmarks).");
	fprintf(stderr, OPTFMT, "-s text", "Suffix text for each line.");
	fprintf(stderr, OPTFMT, "-t",
	    "Print number of combinations and exit.");
	fprintf(stderr, OPTFMT, "-v",
	    "Print version info to stdout and exit.");
	fprintf(stderr, OPTFMT, "-X op",
	    "Perform math on items where `op' is add, sub, div, or mul.");
	fprintf(stderr, OPTFMT, "-z",
	    "Print combinations NUL terminated (use with `xargs -0').");
	exit(EXIT_FAILURE);
}

/*
 * Full 64x64 -> 128-bit unsigned product in base 2^32 (positional long
 * multiplication in radix b, tracing to Al-Khwarizmi and Fibonacci's
 * "Liber Abaci", formalized by Donald E. Knuth, "The Art of Computer
 * Programming", Vol. 2, Section 4.3.1, Algorithm M).  Avoids __uint128_t
 * so 32-bit targets compile identically.
 */
static void
mul64x64(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo)
{
	uint64_t a0, a1, b0, b1;
	uint64_t mid, p00, p01, p10, p11;

	a0 = (uint32_t)a;
	a1 = a >> 32;
	b0 = (uint32_t)b;
	b1 = b >> 32;

	p00 = a0 * b0;
	p01 = a0 * b1;
	p10 = a1 * b0;
	p11 = a1 * b1;

	mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
	*lo = (uint32_t)p00 | (mid << 32);
	*hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}

/*
 * Uniform integer in [0, range).  Lemire's nearly-divisionless method,
 * the same one arc4random_uniform(3) uses, widened to 64 bits.
 */
static uint64_t
cmb_rand_range(uint64_t range)
{
	uint64_t hi, lo, r;

	if (range <= 1)
		return (0);

	r = arc4random();
	r |= (uint64_t)arc4random() << 32;
	mul64x64(range, r, &hi, &lo);
	if (lo < range) {
		uint64_t threshold;

		/* threshold = (2^64 - range) % range */
		threshold = -range % range;
		while (lo < threshold) {
			r = arc4random();
			r |= (uint64_t)arc4random() << 32;
			mul64x64(range, r, &hi, &lo);
		}
	}
	return (hi);
}

static size_t
numlen(const char *s)
{
	size_t len;

	if (s == NULL || *s == '\0')
		return (0);
	else if (*s == '-') {
		if ((len = strspn(&s[1], digit)) == 0)
			return (0);
		return (len + 1);
	} else
		return (strspn(s, digit));
}

static size_t
rangelen(const char *s, size_t nlen, size_t slen)
{
	size_t rlen;
	const char *cp = s;

	if (nlen == 0)
		return (0);
	else if (nlen == slen)
		return (nlen);

	cp += nlen;
	if (*cp == '-') {
		cp += 1;
		if (*cp == '\0')
			return (0);
		return (nlen + strspn(cp, digit) + 1);
	} else if (strncmp(cp, "..", 2) == 0) {
		cp += 2;
		if ((rlen = numlen(cp)) == 0)
			return (0);
		return (nlen + rlen + 2);
	} else
		return (0);
}

static bool
parse_range(const char *s, uint32_t *min, uint32_t *max,
    bool *min_neg, bool *max_neg)
{
	const char *cp;
	size_t nlen;
	size_t optlen;
	unsigned long ul;

	errno = 0;

	if (s == NULL || *s == '\0' ||
	    ((nlen = numlen(s)) != (optlen = strlen(s)) &&
	    rangelen(s, nlen, optlen) != optlen)) {
		errno = EINVAL;
		return (false);
	}

	if (*s == '-') {
		ul = strtoul(&s[1], (char **)NULL, 10);
		if (errno == 0 && ul != 1) {
			errno = EINVAL;
			return (false);
		}
		*min = 0;
		*min_neg = true;
	} else {
		ul = strtoul(s, (char **)NULL, 10);
		*min = (uint32_t)ul;
		*min_neg = false;
	}
	if (errno != 0)
		return (false);
#if ULONG_MAX > UINT32_MAX
	else if (ul > UINT32_MAX) {
		errno = ERANGE;
		return (false);
	}
#endif

	cp = &s[nlen];
	if (*cp == '\0') {
		*max = *s == '-' ? (uint32_t)ul : *min;
		*max_neg = false;
	} else if ((strncmp(cp, "..", 2)) == 0) {
		cp += 2;
		if (*cp == '-') {
			ul = strtoul(&cp[1], (char **)NULL, 10);
			if (errno == 0 && ul != 1) {
				errno = EINVAL;
				return (false);
			}
			*max = 0;
			*max_neg = true;
		} else {
			ul = strtoul(cp, (char **)NULL, 10);
			*max = (uint32_t)ul;
			*max_neg = false;
		}
		if (errno != 0)
			return (false);
#if ULONG_MAX > UINT32_MAX
		else if (ul > UINT32_MAX) {
			errno = ERANGE;
			return (false);
		}
#endif
	} else if (*cp == '-') {
		ul = strtoul(&cp[1], (char **)NULL, 10);
		if (errno != 0)
			return (false);
#if ULONG_MAX > UINT32_MAX
		else if (ul > UINT32_MAX) {
			errno = ERANGE;
			return (false);
		}
#endif
		*max = (uint32_t)ul;
		*max_neg = false;
	} else {
		errno = EINVAL;
		return (false);
	}

	return (true);
}

static size_t
unumlen(const char *s)
{
	if (s == NULL)
		return (0);
	return (strspn(s, digit));
}

/*
 * Count digits after '.' in s, stopping at a scientific (e/E) or
 * hexadecimal floating (p/P) exponent. A negative exponent then
 * increases that count by the magnitude of the exponent, ignoring
 * trailing zeroes in the fraction, so 1.0e-10 and 0x1p-10 both need
 * precision 10.
 */
static int
fracprec(const char *s)
{
	const char *cp;
	long exp;
	int hex = 0;
	int n = 0;
	int neg = 0;
	int zeros = 0;

	if (s == NULL)
		return (0);
	cp = s;
	while (isspace((unsigned char)*cp))
		cp++;
	if (*cp == '+' || *cp == '-')
		cp++;
	if (cp[0] == '0' && (cp[1] == 'x' || cp[1] == 'X'))
		hex = 1;
	if ((cp = strchr(s, '.')) != NULL) {
		for (cp++; n < INT_MAX; cp++) {
			if (*cp >= '0' && *cp <= '9')
				n++;
			else if (hex && ((*cp >= 'a' && *cp <= 'f') ||
			    (*cp >= 'A' && *cp <= 'F')))
				n++;
			else
				break;
			if (*cp == '0')
				zeros++;
			else
				zeros = 0;
		}
	}

	for (cp = s; *cp != '\0'; cp++) {
		if (hex && (*cp == 'p' || *cp == 'P'))
			break;
		if (!hex && (*cp == 'e' || *cp == 'E'))
			break;
	}
	if (*cp == '\0')
		return (n);
	cp++;
	if (*cp == '+')
		cp++;
	else if (*cp == '-') {
		neg = 1;
		cp++;
	}
	exp = 0;
	while (*cp >= '0' && *cp <= '9') {
		if (exp > (LONG_MAX - 9) / 10)
			exp = LONG_MAX;
		else
			exp = exp * 10 + (*cp - '0');
		cp++;
	}
	if (!neg || exp == 0)
		return (n);
	n -= zeros;
	if (exp > INT_MAX - n)
		return (INT_MAX);
	return (n + (int)exp);
}

static size_t
urangelen(const char *s, size_t nlen, size_t slen)
{
	size_t rlen;
	const char *cp = s;

	if (nlen == 0)
		return (0);
	else if (nlen == slen)
		return (nlen);

	cp += nlen;
	if (*cp == '-') {
		cp += 1;
		if (*cp == '\0')
			return (0);
		return (nlen + strspn(cp, digit) + 1);
	} else if (strncmp(cp, "..", 2) == 0) {
		cp += 2;
		if ((rlen = unumlen(cp)) == 0)
			return (0);
		return (nlen + rlen + 2);
	} else
		return (0);
}

static bool
parse_unum(const char *s, uint32_t *n)
{
	unsigned long ul;

	errno = 0;

	if (s == NULL || *s == '\0' || unumlen(s) != strlen(s)) {
		errno = EINVAL;
		return (false);
	}

	ul = strtoul(s, (char **)NULL, 10);
	if (errno != 0)
		return (false);
#if ULONG_MAX > UINT32_MAX
	else if (ul > UINT32_MAX) {
		errno = ERANGE;
		return (false);
	}
#endif

	*n = (uint32_t)ul;

	return (true);
}

static bool
parse_urange(const char *s, uint32_t *min, uint32_t *max)
{
	const char *cp;
	size_t nlen;
	size_t optlen;
	unsigned long ul;

	errno = 0;

	if (s == NULL || *s == '\0' ||
	    ((nlen = unumlen(s)) != (optlen = strlen(s)) &&
	    urangelen(s, nlen, optlen) != optlen) || *s == '-') {
		errno = EINVAL;
		return (false);
	}

	ul = strtoul(s, (char **)NULL, 10);
	*min = *max = (uint32_t)ul;
	if (errno != 0)
		return (false);
#if ULONG_MAX > UINT32_MAX
	else if (ul > UINT32_MAX) {
		errno = ERANGE;
		return (false);
	}
#endif

	cp = &s[nlen];
	if (*cp == '\0')
		*max = *min;
	else if ((strncmp(cp, "..", 2)) == 0) {
		cp += 2;
		ul = strtoul(cp, (char **)NULL, 10);
		*max = (uint32_t)ul;
		if (errno != 0)
			return (false);
#if ULONG_MAX > UINT32_MAX
		else if (ul > UINT32_MAX) {
			errno = ERANGE;
			return (false);
		}
#endif
	} else if (*cp == '-') {
		ul = strtoul(&cp[1], (char **)NULL, 10);
		if (errno != 0)
			return (false);
#if ULONG_MAX > UINT32_MAX
		else if (ul > UINT32_MAX) {
			errno = ERANGE;
			return (false);
		}
#endif
		*max = (uint32_t)ul;
	} else {
		errno = EINVAL;
		return (false);
	}

	return (true);
}

static uint32_t
range_char(uint32_t start, uint32_t stop, uint32_t idx, char *dst[])
{
	int len;
	uint32_t num;

	if (start <= stop) {
		for (num = start; ; num++) {
			len = snprintf(NULL, 0, "%u", num) + 1;
			if ((dst[idx] = malloc((unsigned long)len)) == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			(void)snprintf(dst[idx], (size_t)len, "%u", num);
			idx++;
			if (num == stop)
				break;
		}
	} else {
		for (num = start; ; num--) {
			len = snprintf(NULL, 0, "%u", num) + 1;
			if ((dst[idx] = malloc((unsigned long)len)) == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			(void)snprintf(dst[idx], (size_t)len, "%u", num);
			idx++;
			if (num == stop)
				break;
		}
	}

	return (idx);
}

static uint32_t
range_float(uint32_t start, uint32_t stop, uint32_t idx, char *dst[])
{
	int len;
	uint32_t num;
	size_t size;
	char *cp;
	struct cmb_xitem *xitem;

	size = sizeof(struct cmb_xitem);
	if (start <= stop) {
		for (num = start; ; num++) {
			if ((xitem = malloc(size)) == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			len = snprintf(NULL, 0, "%u", num) + 1;
			if ((cp = malloc((unsigned long)len)) == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			(void)snprintf(cp, (size_t)len, "%u", num);
			xitem->cp = cp;
			xitem->as.ld = (long double)num;
			dst[idx] = (char *)xitem;
			idx++;
			if (num == stop)
				break;
		}
	} else {
		for (num = start; ; num--) {
			if ((xitem = malloc(size)) == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			len = snprintf(NULL, 0, "%u", num) + 1;
			if ((cp = malloc((unsigned long)len)) == NULL) {
				errx(EXIT_FAILURE, "Out of memory?!");
				/* NOTREACHED */
			}
			(void)snprintf(cp, (size_t)len, "%u", num);
			xitem->cp = cp;
			xitem->as.ld = (long double)num;
			dst[idx] = (char *)xitem;
			idx++;
			if (num == stop)
				break;
		}
	}

	return (idx);
}

/*
 * For performance benchmarking
 */
static
CMB_ACTION(cmb_nop)
{
	(void)config;
	(void)seq;
	(void)n_items;
	(void)items;
	return (0);
}
#ifdef HAVE_LIBCRYPTO
static
CMB_ACTION_BN(cmb_nop_bn)
{
	(void)config;
	(void)seq;
	(void)n_items;
	(void)items;
	return (0);
}
#endif
