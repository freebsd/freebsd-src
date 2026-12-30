/*
 * Copyright (c) 2002-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cmb.h"
#ifdef HAVE_LIBCRYPTO
#include "cmb_bn.h"
#endif
#include "cmb_private.h"

#if CMB_DEBUG
#include <stdarg.h>
#include <termcap.h>
#include <unistd.h>
#define CMB_DEBUG_PREFIX	"DEBUG: "
#define CMB_DEBUG_PREFIX_LEN	7
#ifndef CMB_DEBUG_BUFSIZE
#define CMB_DEBUG_BUFSIZE	2048
#endif
#endif

#ifndef CMB_PARSE_FRAGSIZE
#define CMB_PARSE_FRAGSIZE 512
#endif

#define CMB_STR(x)	#x
#define CMB_XSTR(x)	CMB_STR(x)
#define CMB_VERSION_STR \
	CMB_XSTR(CMB_H_VERSION_MAJOR) "." \
	CMB_XSTR(CMB_H_VERSION_MINOR) "." \
	CMB_XSTR(CMB_H_VERSION_PATCH)

static const char version[] __used = CMB_H_VERSION;

/*
 * Build info
 */
struct cmb_build_info cmb_build_info = {
	.debug = CMB_DEBUG,
};

/*
 * Map IEEE -0 and negative totals that format as signed zero at the
 * transform precision in config onto +0 so printing and find matching
 * agree with a zero target.
 */
long double
cmb_transform_canonical_total(struct cmb_config *config, long double total)
{
	char buf[64];
	char *out;
	const char *cp;
	int len;
	int need;
	int precision = 0;

	if (total == 0)
		return (0);
	if (total > 0)
		return (total);
	if (config != NULL)
		precision = config->transform_precision;
	if (precision > CMB_PRECISION_MAX)
		return (total);
	if (total < -0.5L)
		return (total);
	need = snprintf(NULL, 0, "%.*Lf", precision, total);
	if (need < 0)
		return (total);
	out = buf;
	if (need >= (int)sizeof(buf)) {
		out = malloc((size_t)need + 1);
		if (out == NULL)
			return (total);
	}
	len = snprintf(out, (size_t)need + 1, "%.*Lf", precision, total);
	if (len < 1 || out[0] != '-') {
		if (out != buf)
			free(out);
		return (total);
	}
	for (cp = out + 1; *cp != '\0'; cp++) {
		if (*cp >= '1' && *cp <= '9') {
			if (out != buf)
				free(out);
			return (total);
		}
	}
	if (out != buf)
		free(out);
	return (0);
}

/*
 * Compare a canonical total with config->transform_find->as.ld at the
 * formatted precision in config. Returns 1 on match, 0 on mismatch, or -1
 * with errno set on error.
 */
int
cmb_transform_find_equal(struct cmb_config *config, long double total)
{
	char buf[64];
	char obuf[64];
	char *out;
	char *target;
	long double find_ld;
	int match;
	int need;
	int precision;
	int tneed;

	if (config == NULL || config->transform_find == NULL) {
		errno = EINVAL;
		return (-1);
	}
	precision = config->transform_precision;
	if (precision > CMB_PRECISION_MAX) {
		errno = EOVERFLOW;
		return (-1);
	}
	total = cmb_transform_canonical_total(config, total);
	find_ld = cmb_transform_canonical_total(config,
	    config->transform_find->as.ld);
	need = snprintf(NULL, 0, "%.*Lf", precision, total);
	if (need < 0)
		return (-1);
	tneed = snprintf(NULL, 0, "%.*Lf", precision, find_ld);
	if (tneed < 0)
		return (-1);
	if (tneed != need)
		return (0);
	out = obuf;
	if (need >= (int)sizeof(obuf)) {
		out = malloc((size_t)need + 1);
		if (out == NULL)
			return (-1);
	}
	(void)snprintf(out, (size_t)need + 1, "%.*Lf", precision, total);
	target = buf;
	if (tneed >= (int)sizeof(buf))
		target = malloc((size_t)tneed + 1);
	if (target == NULL || snprintf(target, (size_t)tneed + 1, "%.*Lf",
	    precision, find_ld) < 0)
		match = -1;
	else
		match = strcmp(out, target) == 0;
	if (target != buf)
		free(target);
	if (out != obuf)
		free(out);
	return (match);
}

#if CMB_DEBUG
__attribute__((__format__ (__printf__, 1, 2)))
static void
cmb_debug(const char *fmt, ...)
{
	int avail, len;
	va_list ap;
	char buf[CMB_DEBUG_BUFSIZE];

	avail = (int)(sizeof(buf) - CMB_DEBUG_PREFIX_LEN - 1);
	memcpy(buf, CMB_DEBUG_PREFIX, CMB_DEBUG_PREFIX_LEN);
	va_start(ap, fmt);
	len = vsnprintf(&buf[CMB_DEBUG_PREFIX_LEN], (size_t)avail, fmt, ap);
	va_end(ap);
	if (len < 0)
		len = 0;
	else if (len >= avail)
		len = avail - 1;
	len += CMB_DEBUG_PREFIX_LEN;
	buf[len++] = '\n';
	write(2, buf, (size_t)len);
}

#define CMB_DEBUG_PRINT(...) do {					\
	if (debug)							\
		cmb_debug(__VA_ARGS__);					\
} while (0)

static bool debug_reverse;
static char *debug_mr;
static char *debug_se;

static int
cmb_debug_putc(int c)
{
	char ch;

	ch = (char)c;
	return (write(STDERR_FILENO, &ch, 1) == 1 ? c : EOF);
}

static void
cmb_debug_termcap_init(void)
{
	static bool ready = false;
	static char strings[256];
	char termcapbuf[1024];
	char *bp;
	char *term;

	if (ready)
		return;
	ready = true;
	if (isatty(STDERR_FILENO) == 0)
		return;
	if ((term = getenv("TERM")) == NULL)
		return;
	if (tgetent(termcapbuf, term) != 1)
		return;
	bp = strings;
	debug_mr = tgetstr("mr", &bp);
	if (debug_mr == NULL)
		debug_mr = tgetstr("so", &bp);
	/*
	 * Prefer `se' (on xterm, reverse-off "\E[27m") over `me' / sgr0,
	 * which would also clear attributes we did not set.
	 */
	debug_se = tgetstr("se", &bp);
	if (debug_mr != NULL && debug_se != NULL)
		debug_reverse = true;
}

static void
cmb_debug_mark(uint32_t n)
{
	if (debug_reverse) {
		tputs(debug_mr, 1, cmb_debug_putc);
		fprintf(stderr, "%u", n);
		tputs(debug_se, 1, cmb_debug_putc);
	} else
		fprintf(stderr, "*%u", n);
}
#else
#define CMB_DEBUG_PRINT(...) ((void)0)
#endif

/*
 * Returns the library version (e.g. "x.y.z").
 */
const char *
cmb_version(void)
{
	return (CMB_VERSION_STR);
}

/*
 * Takes pointer to `struct cmb_config' options, file path to read items from,
 * pointer to uint32_t (written-to, containing number of items read), and
 * uint32_t to optionally maximum number of items read from file. Returns
 * allocated array of allocated char * items read from file. The caller
 * must free each items[n] and then free the array.
 */
char **
cmb_parse_file(struct cmb_config *config, const char *path,
    uint32_t *restrict n_items, uint32_t max)
{
#if CMB_DEBUG
	bool debug = false;
#endif
	char **items;
	int fd, saved_errno;

#if CMB_DEBUG
	if (config != NULL && (config->options & CMB_OPT_DEBUG) != 0)
		debug = true;
#endif

	*n_items = 0;

	if (path == NULL || (path[0] == '-' && path[1] == '\0')) {
		CMB_DEBUG_PRINT("%s: reading stdin fd=%u",
		    __func__, STDIN_FILENO);
		return (cmb_parse(config, STDIN_FILENO, n_items, max));
	}

	/* Open the file */
	if ((fd = open(path, O_RDONLY)) < 0)
		return (NULL);
	CMB_DEBUG_PRINT("%s: opened `%s' fd=%u", __func__, path, fd);

	items = cmb_parse(config, fd, n_items, max);
	saved_errno = errno;
	close(fd);
	errno = saved_errno;
	return (items);
}

/*
 * Takes pointer to `struct cmb_config' options, file descriptor to read items
 * from, pointer to uint32_t (written-to, containing number of items read), and
 * uint32_t to optionally maximum number of items read from file. Returns
 * allocated array of allocated char * items read from file. The caller
 * must free each items[n] and then free the array.
 */
char **
cmb_parse(struct cmb_config *config, int fd, uint32_t *restrict n_items,
    uint32_t max)
{
	char d = '\n';
#if CMB_DEBUG
	bool debug = false;
#endif
	bool have_stat;
	char **items = NULL;
	char *b, *buf;
	char *p;
	uint32_t ndelim;
	uint64_t n;
	size_t bufsize, buflen;
	size_t datasize = 0;
	size_t leftover;
	size_t nitems;
	ssize_t r = 1;
	struct stat sb;

	*n_items = 0;
	errno = 0;

	/* Process config options */
	if (config != NULL) {
		if ((config->options & CMB_OPT_NULPARSE) != 0)
			d = '\0';
#if CMB_DEBUG
		if ((config->options & CMB_OPT_DEBUG) != 0)
			debug = true;
#endif
	}

	/* Use output block size as buffer size if available */
	have_stat = fstat(fd, &sb) == 0;
	ndelim = 0;
	if (have_stat) {
		if (S_ISREG(sb.st_mode)) {
			if (sysconf(_SC_PHYS_PAGES) >
			    PHYSPAGES_THRESHOLD)
				bufsize = MIN(BUFSIZE_MAX, MAXPHYS * 8);
			else
				bufsize = BUFSIZE_SMALL;
		} else
			bufsize = (size_t)MAX(sb.st_blksize,
			    (blksize_t)sysconf(_SC_PAGESIZE));
	} else
		bufsize = MIN(BUFSIZE_MAX, MAXPHYS * 8);

	/* Initialize buffer/pointers (reserve 1 byte for trailing NUL) */
	CMB_DEBUG_PRINT("%s: reading fd=%u bufsize=%zu",
	    __func__, fd, bufsize);
	buflen = bufsize + 1;
	if ((buf = malloc(buflen)) == NULL)
		return (NULL);
	if ((items = reallocarray(NULL, CMB_PARSE_FRAGSIZE,
	    sizeof(*items))) == NULL) {
		free(buf);
		return (NULL);
	}

	/*
	 * Read until EOF, or until max complete items when max is non-zero.
	 */
	b = buf;
	while ((r = read(fd, b, bufsize)) != 0) {
		if (r < 0) {
			if (errno == EINTR)
				continue;
			free(buf);
			free(items);
			items = NULL;
			*n_items = 0;
			goto cmb_parse_return;
		}

		/* Resize the buffer if necessary */
		datasize += (size_t)r;
		if (buflen - datasize <= bufsize) {
			char *tmp;

			if (bufsize > SIZE_MAX - buflen) {
				free(buf);
				free(items);
				items = NULL;
				*n_items = 0;
				errno = ENOMEM;
				goto cmb_parse_return;
			}
			buflen += bufsize;
			CMB_DEBUG_PRINT("%s: increasing buffer to %zu bytes",
			    __func__, buflen);
			if ((tmp = reallocf(buf, buflen)) == NULL) {
				free(items);
				items = NULL;
				*n_items = 0;
				goto cmb_parse_return;
			}
			buf = tmp;
		}
		if (max > 0) {
			for (n = datasize - (size_t)r; n < datasize; n++) {
				if (buf[n] != d)
					continue;
				if (++ndelim < max)
					continue;
				leftover = datasize - (n + 1);
				datasize = n + 1;
				/*
				 * NB: The last read may have gone past the
				 * max-th delimiter. The caller still owns fd,
				 * so on a regular file seek back to let a
				 * later read start at the next item.
				 */
				if (leftover > 0 && have_stat &&
				    S_ISREG(sb.st_mode) &&
				    lseek(fd, -(off_t)leftover,
				    SEEK_CUR) < 0) {
					free(buf);
					free(items);
					items = NULL;
					*n_items = 0;
					goto cmb_parse_return;
				}
				goto cmb_parse_got_max;
			}
		}
		b = &buf[datasize];
	}

cmb_parse_got_max:
	if (datasize == 0) {
		CMB_DEBUG_PRINT("%s: n_items=%u datasize=%zu",
		    __func__, *n_items, datasize);
		free(buf);
		free(items);
		errno = 0;
		return (NULL);
	}

	/* Ensure NUL-termination for trailing item */
	buf[datasize] = '\0';

	/*
	 * Chomp a trailing newline when newline-delimited and the read
	 * reached EOF. A max-limited stop keeps the max-th delimiter.
	 */
	if ((max == 0 || ndelim < max) &&
	    d == '\n' && buf[datasize - 1] == '\n')
		buf[datasize - 1] = '\0';

	/* Look for delimiter */
	p = buf;
	for (n = 0; n < datasize; n++) {
		if (buf[n] != d)
			continue;
		items[(*n_items)++] = p;
		buf[n] = '\0';
		p = buf + n + 1;
		if (max > 0 && *n_items >= max)
			goto cmb_parse_return;
		if (*n_items == UINT32_MAX && n + 1 < datasize) {
			free(buf);
			free(items);
			items = NULL;
			*n_items = 0;
			errno = EFBIG;
			goto cmb_parse_return;
		} else if (*n_items % CMB_PARSE_FRAGSIZE == 0) {
			char **tmp;

			nitems = (size_t)*n_items + CMB_PARSE_FRAGSIZE;
			if ((tmp = reallocarray(items, nitems,
			    sizeof(*items))) == NULL) {
				free(buf);
				free(items);
				items = NULL;
				*n_items = 0;
				goto cmb_parse_return;
			}
			items = tmp;
		}
	}
	if (p < buf + datasize) {
		if (*n_items >= UINT32_MAX) {
			free(buf);
			free(items);
			items = NULL;
			*n_items = 0;
			errno = EFBIG;
			goto cmb_parse_return;
		}
		items[(*n_items)++] = p;
	}

cmb_parse_return:
	/*
	 * On success, item pointers alias buf. Copy each string so the
	 * caller can free items[n] independently, then release buf.
	 * Error paths arrive here with items already NULL.
	 */
	if (items == NULL)
		*n_items = 0;
	else {
		for (n = 0; n < *n_items; n++) {
			if ((p = strdup(items[n])) == NULL) {
				while (n > 0)
					free(items[--n]);
				free(items);
				free(buf);
				items = NULL;
				*n_items = 0;
				errno = ENOMEM;
				break;
			}
			items[n] = p;
		}
		if (items != NULL)
			free(buf);
	}
	CMB_DEBUG_PRINT("%s: n_items=%u datasize=%zu",
	    __func__, *n_items, datasize);
	return (items);
}

/*
 * Greatest common divisor via Euclidean algorithm.
 */
static uint64_t
cmb_gcd_u64(uint64_t a, uint64_t b)
{
	uint64_t t;

	while (b != 0) {
		t = a % b;
		a = b;
		b = t;
	}
	return (a);
}

/*
 * Multiply *val by num / denominator without intermediate overflow (where
 * denominator is known to divide (*val) * num exactly). Reduces by greatest
 * common divisor before multiplying. Returns 0 on success or -1 with
 * errno = ERANGE.
 *
 * NB: Only needed for fixed-width uint64_t arithmetic, where (*val) * num can
 * overflow even when the quotient fits; BIGNUM multiplies are arbitrary
 * precision and divide directly without pre-reduction.
 */
static int
cmb_choose_muldiv_u64(uint64_t *val, uint64_t num, uint64_t den)
{
	uint64_t g, v = *val;

	g = cmb_gcd_u64(v, den);
	v /= g;
	den /= g;
	num /= den;
	if (num > UINT64_MAX / v) {
		errno = ERANGE;
		return (-1);
	}
	*val = v * num;
	return (0);
}

/*
 * Exact binomial coefficient C(n, k) in uint64_t without intermediate
 * overflow. Reduces each factor by greatest common divisor before multiplying
 * so any result fitting in uint64_t succeeds. Returns 0 on success or -1 with
 * errno = ERANGE.
 */
static int
cmb_choose_u64(uint32_t n, uint32_t k, uint64_t *res)
{
	uint64_t j, val = 1;

	if (k > n) {
		*res = 0;
		return (0);
	}
	if (k > n - k)
		k = n - k;
	for (j = 1; j <= k; j++) {
		if (cmb_choose_muldiv_u64(&val,
		    (uint64_t)(n - k) + j, j) != 0)
			return (-1);
	}
	*res = val;
	return (0);
}

/*
 * Compute C(n, curset) in O(min(setinit, n - setinit)) on the initial set and
 * update incrementally in O(1) on each subsequent ascending/descending step.
 */
static int
cmb_choose_next_u64(uint32_t n, uint32_t curset, uint32_t setinit,
    bool inc, uint64_t *val)
{
	if (curset == setinit)
		return (cmb_choose_u64(n, curset, val));
	if (inc)
		return (cmb_choose_muldiv_u64(val,
		    (uint64_t)(n - curset) + 1, curset));
	return (cmb_choose_muldiv_u64(val,
	    (uint64_t)curset + 1, (uint64_t)(n - curset)));
}

/*
 * Takes pointer to `struct cmb_config' options and number of items. Returns
 * total number of combinations according to config options.
 */
uint64_t
cmb_count(struct cmb_config *config, uint32_t n_items)
{
	bool show_empty = false;
	int8_t nextset = 1;
	uint32_t curset;
	uint32_t maxbits;
	uint32_t setdone = n_items;
	uint32_t setinit = 1;
	uint64_t count = 0;
	uint64_t ncombos;

	errno = 0;

	/* Process config options */
	if (config != NULL) {
		if ((config->options & CMB_OPT_EMPTY) != 0)
			show_empty = true;
		if (config->size_min != 0 || config->size_max != 0) {
			setinit = config->size_min;
			setdone = config->size_max;
		}
	}

	if (n_items == 0)
		return (show_empty ? 1 : 0);

	/* Adjust values to be non-zero (mathematical constraint) */
	if (setinit == 0)
		setinit = 1;
	if (setdone == 0)
		setdone = 1;

	/* Return empty-set count (or zero) if the request is out of range */
	if (setinit > n_items && setdone > n_items)
		return (show_empty ? 1 : 0);

	/* Enforce limits so we don't run over bounds */
	if (setinit > n_items)
		setinit = n_items;
	if (setdone > n_items)
		setdone = n_items;

	/* Check for integer overflow */
	maxbits = sizeof(uint64_t) * NBBY;
	if ((setinit > setdone && setinit - setdone >= maxbits) ||
	    (setinit < setdone && setdone - setinit >= maxbits)) {
		errno = ERANGE;
		return (0);
	}

	/* If entire set is requested, return 2^N[-1] */
	if ((setinit == 1 && setdone == n_items) ||
	    (setinit == n_items && setdone == 1)) {
		if (show_empty) {
			if (n_items >= maxbits) {
				errno = ERANGE;
				return (0);
			}
			return (1ULL << n_items);
		} else
			return (UINT64_MAX >> (maxbits - n_items));
	}

	/* Set the direction of flow (incrementing vs. decrementing) */
	if (setinit > setdone)
		nextset = -1;

	/*
	 * Loop over each `set' in the configured direction until we are done
	 */
	if (show_empty)
		count++;
	for (curset = setinit;;) {
		if (cmb_choose_next_u64(n_items, curset, setinit,
		    nextset > 0, &ncombos) != 0)
			return (0);
		if (ncombos > UINT64_MAX - count) {
			errno = ERANGE;
			return (0);
		}
		count += ncombos;
		if (curset == setdone)
			break;
		curset += (uint32_t)nextset;
	}

	return (count);
}

/*
 * Takes pointer to `struct cmb_config' options, number of items, and array of
 * `char *' items. Calculates combinations according to options and either
 * prints combinations to stdout (default) or runs `action' if passed-in as
 * function pointer member of `config' argument.
 */
int
cmb(struct cmb_config *config, uint32_t n_items, char *items[])
{
#if CMB_DEBUG
	bool debug = false;
#endif
	bool docount = false;
	bool doseek = false;
	bool show_empty = false;
	int8_t nextset = 1;
	int retval = 0;
	uint32_t curset;
	uint32_t n;
	uint32_t p;
	uint32_t seed;
	uint32_t setdone = n_items;
	uint32_t setinit = 1;
	uint32_t setmax;
	uint32_t setnums_last;
	uint32_t setpos;
	uint32_t setpos_backend;
	uint64_t combo;
	uint64_t count = 0;
	uint64_t ncombos;
	uint64_t seek = 0;
	uint64_t seq = 1;
	char **curitems;
	uint32_t *setnums;
	uint32_t *setnums_backend;
	CMB_ACTION((*action)) = cmb_print;

	errno = 0;

	/* Process config options */
	if (config != NULL) {
		if (config->action != NULL)
			action = config->action;
		if (config->count != 0) {
			docount = true;
			count = config->count;
		}
#if CMB_DEBUG
		if ((config->options & CMB_OPT_DEBUG) != 0) {
			debug = true;
			cmb_debug_termcap_init();
		}
#endif
		if ((config->options & CMB_OPT_EMPTY) != 0)
			show_empty = true;
		if (config->size_min != 0 || config->size_max != 0) {
			setinit = config->size_min;
			setdone = config->size_max;
		}
		if (config->start > 1) {
			doseek = true;
			seek = config->start;
			seq = seek;
		}
	}

	if (n_items == 0) {
		if (show_empty) {
			CMB_DEBUG_PRINT(">>> 0-item combinations <<<");
			if (!doseek)
				retval = action(config, seq++, 0, NULL);
		}
		return (retval);
	}

	/* Adjust values to be non-zero (mathematical constraint) */
	if (setinit == 0)
		setinit = 1;
	if (setdone == 0)
		setdone = 1;

	/* Handle out-of-range size requests consistently with cmb_count() */
	if (setinit > n_items && setdone > n_items) {
		if (show_empty) {
			CMB_DEBUG_PRINT(">>> 0-item combinations <<<");
			if (!doseek)
				retval = action(config, seq++, 0, NULL);
		}
		return (retval);
	}

	if (cmb_count(config, n_items) == 0) {
		if (errno != 0)
			return (-1);
		if (!show_empty)
			return (0);
	}

	/* Enforce limits so we don't run over bounds */
	if (setinit > n_items)
		setinit = n_items;
	if (setdone > n_items)
		setdone = n_items;

	/* Set the direction of flow (incrementing vs. decrementing) */
	if (setinit > setdone)
		nextset = -1;

	/* Show the empty set consisting of a single combination of no-items */
	if (nextset > 0 && show_empty) {
		CMB_DEBUG_PRINT(">>> 0-item combinations <<<");
		if (!doseek) {
			retval = action(config, seq++, 0, NULL);
			if (retval != 0)
				return (retval);
			if (docount && --count == 0)
				return (retval);
		} else {
			seek--;
			if (seek == 1)
				doseek = false;
		}
	}

	/* Allocate memory */
	setmax = setdone > setinit ? setdone : setinit;
	curitems = reallocarray(NULL, setmax, sizeof(*curitems));
	setnums = reallocarray(NULL, setmax, sizeof(*setnums));
	setnums_backend = reallocarray(NULL, setmax, sizeof(*setnums_backend));
	if (curitems == NULL || setnums == NULL || setnums_backend == NULL) {
		free(curitems);
		free(setnums);
		free(setnums_backend);
		errno = ENOMEM;
		return (-1);
	}

	/*
	 * Loop over each `set' in the configured direction until we are done.
	 * NB: Each `set' can represent a single item or multiple items.
	 */
	for (curset = setinit;;) {
		CMB_DEBUG_PRINT(">>> %u-item combinations <<<", curset);

		/* Calculate exact number of combinations in this set */
		if (cmb_choose_next_u64(n_items, curset, setinit,
		    nextset > 0, &ncombos) != 0) {
			retval = -1;
			goto cmb_return;
		}

		/* Jump to next set if requested start is beyond this one */
		if (doseek) {
			if (seek > ncombos) {
				seek -= ncombos;
				if (curset == setdone)
					break;
				curset += (uint32_t)nextset;
				continue;
			} else if (seek == 1) {
				doseek = false;
			}
		}

		/* Fill array with the initial positional arguments */
#if CMB_DEBUG
		if (debug)
			fprintf(stderr, CMB_DEBUG_PREFIX "setnums=[");
#endif
		for (n = 0; n < curset; n++) {
#if CMB_DEBUG
			if (debug) {
				if (n == curset - 1)
					cmb_debug_mark(n);
				else
					fprintf(stderr, "%u", n);
				if (n + 1 < curset)
					fprintf(stderr, ",");
			}
#endif
			curitems[n] = items[n];
		}
#if CMB_DEBUG
		if (debug)
			fprintf(stderr, "] seq=%ju\n", (uintmax_t)seq);
#endif

		/* Produce results with the first set of items */
		if (!doseek) {
			retval = action(config, seq++, curset, curitems);
			if (retval != 0)
				goto cmb_return;
			if (docount && --count == 0)
				goto cmb_return;
		}

		/*
		 * Prefill two arrays used for matrix calculations.
		 *
		 * The first array (setnums) is a linear sequence starting at
		 * one (1) and ending at N (where N is the same integer as the
		 * current set we're operating on). For example, if we are
		 * currently on a set-of-2, setnums is 1, 2.
		 *
		 * The second array (setnums_backend) is a linear sequence
		 * starting at n_items-N and ending at n_items (again, N is the
		 * same integer as the current set we are operating on; n_items
		 * is the total number of items). For example, if we are
		 * operating on a set-of-2, and n_items is 8, setnums_backend is
		 * set to 7, 8.
		 */
		for (n = 0; n < curset; n++)
			setnums[n] = n;
		p = 0;
		for (n = curset; n > 0; n--)
			setnums_backend[p++] = n_items - n;

		/*
		 * Process remaining self-similar combinations in the set.
		 */
		for (combo = 1; combo < ncombos; combo++) {
			setnums_last = curset;

			/*
			 * Using self-similarity (matrix) theorem, determine
			 * (by comparing the [sliding] setnums to the stored
			 * setnums_backend) the number of arguments that remain
			 * available for shifting into a new setnums value
			 * (for later mapping into curitems).
			 *
			 * In essence, determine when setnums has slid into
			 * setnums_backend in which case we can mathematically
			 * use the last item to find the next-new item.
			 */
			for (n = curset; n > 0; n--) {
				setpos = setnums[n - 1];
				setpos_backend = setnums_backend[n - 1];
				/*
				 * If setpos is equal to or greater than
				 * setpos_backend then we keep iterating over
				 * the current set's list of argument positions
				 * until otherwise; each time incrementing the
				 * amount of numbers we must produce from
				 * formulae rather than stored position.
				 */
				setnums_last = n - 1;
				if (setpos < setpos_backend)
					break;
			}

			/*
			 * The next few stanzas are dedicated to rebuilding the
			 * setnums array for mapping positional items
			 * [immediately following] into curitems.
			 */

			/*
			 * Get the generator number used to populate unknown
			 * positions in the matrix (using self-similarity).
			 */
			seed = setnums[setnums_last];

			/*
			 * Use the generator number to populate any position
			 * numbers that weren't carried over from previous
			 * combination run -- using self-similarity theorem.
			 */
			for (n = setnums_last; n < curset; n++)
				setnums[n] = seed + n - setnums_last + 1;
#if CMB_DEBUG
			if (debug) {
				fprintf(stderr, CMB_DEBUG_PREFIX "setnums=[");
				for (n = 0; n < curset; n++) {
					if (n == setnums_last)
						cmb_debug_mark(setnums[n]);
					else
						fprintf(stderr, "%u",
						    setnums[n]);
					if (n + 1 < curset)
						fprintf(stderr, ",");
				}
				fprintf(stderr, "] seq=%ju\n", (uintmax_t)seq);
			}
#endif

			/* Now map new setnums into values stored in items */
			for (n = 0; n < curset; n++)
				curitems[n] = items[setnums[n]];

			/* Produce results with this set of items */
			if (doseek) {
				seek--;
				if (seek == 1)
					doseek = false;
			}
			if (!doseek || seek == 1) {
				doseek = false;
				retval = action(config, seq++, curset,
				    curitems);
				if (retval != 0)
					goto cmb_return;
				if (docount && --count == 0)
					goto cmb_return;
			}

		} /* for combo */

		if (curset == setdone)
			break;
		curset += (uint32_t)nextset;
	} /* for curset */

	/* Show the empty set consisting of a single combination of no-items */
	if (nextset < 0 && show_empty) {
		if ((!doseek || seek == 1) && (!docount || count > 0)) {
			retval = action(config, seq++, 0, NULL);
		}
	}

cmb_return:
	free(curitems);
	free(setnums);
	free(setnums_backend);

	return (retval);
}

CMB_ACTION(cmb_print)
{
	bool nul = false;
	bool show_numbers = false;
	uint32_t n;
	const char *delimiter = " ";
	const char *prefix = NULL;
	const char *suffix = NULL;

	/* Process config options */
	if (config != NULL) {
		if (config->delimiter != NULL)
			delimiter = config->delimiter;
		if ((config->options & CMB_OPT_NULPRINT) != 0)
			nul = true;
		if ((config->options & CMB_OPT_NUMBERS) != 0)
			show_numbers = true;
		prefix = config->prefix;
		suffix = config->suffix;
	}

	if (show_numbers)
		printf("%ju ", (uintmax_t)seq);
	if (prefix != NULL)
		printf("%s", prefix);
	for (n = 0; n < n_items; n++) {
		printf("%s", items[n]);
		if (n < n_items - 1)
			printf("%s", delimiter);
	}
	printf("%s%c", suffix != NULL ? suffix : "", nul ? '\0' : '\n');

	return (0);
}

CMB_TRANSFORM_OP(*, cmb_mul)
CMB_TRANSFORM_OP(/, cmb_div)
CMB_TRANSFORM_OP(+, cmb_add)
CMB_TRANSFORM_OP(-, cmb_sub)
CMB_TRANSFORM_OP_FIND(*, cmb_mul_find)
CMB_TRANSFORM_OP_FIND(/, cmb_div_find)
CMB_TRANSFORM_OP_FIND(+, cmb_add_find)
CMB_TRANSFORM_OP_FIND(-, cmb_sub_find)

#ifdef HAVE_LIBCRYPTO
/*
 * Compute C(n, k) into val using k = min(k, n - k) symmetry.
 * Returns 0 on success or -1 on BIGNUM error.
 */
static int
cmb_choose_bn(uint32_t n, uint32_t k, BIGNUM *val)
{
	uint32_t j;

	if (k > n) {
		BN_zero(val);
		return (0);
	}
	if (k > n - k)
		k = n - k;
	if (!BN_one(val))
		return (-1);
	for (j = 1; j <= k; j++) {
		if (!BN_mul_word(val, (BN_ULONG)((n - k) + j)) ||
		    BN_div_word(val, (BN_ULONG)j) == (BN_ULONG)-1)
			return (-1);
	}
	return (0);
}

/*
 * Compute C(n, curset) in O(min(setinit, n - setinit)) on the initial set and
 * update incrementally in O(1) BN-word ops on each subsequent step.
 */
static int
cmb_choose_next_bn(uint32_t n, uint32_t curset, uint32_t setinit,
    bool inc, BIGNUM *val)
{
	if (curset == setinit)
		return (cmb_choose_bn(n, curset, val));
	if (inc) {
		if (!BN_mul_word(val, (BN_ULONG)((n - curset) + 1)) ||
		    BN_div_word(val, (BN_ULONG)curset) == (BN_ULONG)-1)
			return (-1);
		return (0);
	}
	if (!BN_mul_word(val, (BN_ULONG)(curset + 1)) ||
	    BN_div_word(val, (BN_ULONG)(n - curset)) == (BN_ULONG)-1)
		return (-1);
	return (0);
}

/*
 * Takes pointer to `struct cmb_config' options and number of items. Returns
 * total number of combinations according to config options. Numbers formatted
 * as openssl bn(3) BIGNUM type.
 */
BIGNUM *
cmb_count_bn(struct cmb_config *config, uint32_t n_items)
{
	bool show_empty = false;
	int8_t nextset = 1;
	uint32_t curset;
	uint32_t setdone = n_items;
	uint32_t setinit = 1;
	BIGNUM *count = NULL;
	BIGNUM *ncombos = NULL;

	errno = 0;

	/* Process config options */
	if (config != NULL) {
		if ((config->options & CMB_OPT_EMPTY) != 0)
			show_empty = true;
		if (config->size_min != 0 || config->size_max != 0) {
			setinit = config->size_min;
			setdone = config->size_max;
		}
	}

	if (n_items == 0) {
		if (!show_empty)
			return (NULL);
		if ((count = BN_new()) == NULL) {
			errno = ENOMEM;
			return (NULL);
		}
		if (!BN_one(count))
			goto cmb_count_bn_error;
		return (count);
	}

	/* Adjust values to be non-zero (mathematical constraint) */
	if (setinit == 0)
		setinit = 1;
	if (setdone == 0)
		setdone = 1;

	/* Return empty-set count (or NULL) if the request is out of range */
	if (setinit > n_items && setdone > n_items) {
		if (!show_empty)
			return (NULL);
		if ((count = BN_new()) == NULL) {
			errno = ENOMEM;
			return (NULL);
		}
		if (!BN_one(count))
			goto cmb_count_bn_error;
		return (count);
	}

	/* Enforce limits so we don't run over bounds */
	if (setinit > n_items)
		setinit = n_items;
	if (setdone > n_items)
		setdone = n_items;

	/* Set the direction of flow (incrementing vs decrementing) */
	if (setinit > setdone)
		nextset = -1;

	/* Initialize count */
	if ((count = BN_new()) == NULL) {
		errno = ENOMEM;
		return (NULL);
	}
	BN_zero(count);

	/* If entire set is requested, return 2^N[-1] */
	if (n_items <= INT_MAX &&
	    ((setinit == 1 && setdone == n_items) ||
	    (setinit == n_items && setdone == 1))) {
		if (!BN_lshift(count, BN_value_one(), (int)n_items))
			goto cmb_count_bn_error;
		if (!show_empty && !BN_sub_word(count, 1))
			goto cmb_count_bn_error;
		goto cmb_count_bn_return;
	}

	/* Allocate memory */
	if ((ncombos = BN_new()) == NULL)
		goto cmb_count_bn_error;
	if (!BN_one(ncombos))
		goto cmb_count_bn_error;

	/*
	 * Loop over each `set' in the configured direction until we are done
	 */
	if (show_empty && !BN_add_word(count, 1))
		goto cmb_count_bn_error;
	for (curset = setinit;;) {
		if (cmb_choose_next_bn(n_items, curset, setinit,
		    nextset > 0, ncombos) != 0)
			goto cmb_count_bn_error;

		/* Add number of combinations in this set to total */
		if (!BN_add(count, count, ncombos))
			goto cmb_count_bn_error;

		if (curset == setdone)
			break;
		curset += (uint32_t)nextset;
	}

cmb_count_bn_return:
	BN_free(ncombos);

	return (count);

cmb_count_bn_error:
	if (errno == 0)
		errno = ENOMEM;
	BN_free(ncombos);
	BN_free(count);

	return (NULL);
}

/*
 * Takes pointer to `struct cmb_config' options, number of items, and array
 * of `char *' items. Calculates combinations according to options and either
 * prints combinations to stdout (default) or runs `action_bn' if passed-in as
 * function pointer member of `config' argument. Numbers formatted as openssl
 * bn(3) BIGNUM type.
 */
int
cmb_bn(struct cmb_config *config, uint32_t n_items, char *items[])
{
#if CMB_DEBUG
	bool debug = false;
#endif
	bool docount = false;
	bool doseek = false;
	bool show_empty = false;
	int8_t nextset = 1;
	int retval = 0;
	uint32_t curset;
	uint32_t n;
	uint32_t p;
	uint32_t seed;
	uint32_t setdone = n_items;
	uint32_t setinit = 1;
	uint32_t setmax;
	uint32_t setnums_last;
	uint32_t setpos;
	uint32_t setpos_backend;
	char **curitems = NULL;
#if CMB_DEBUG
	char *seq_str;
#endif
	uint32_t *setnums = NULL;
	uint32_t *setnums_backend = NULL;
	BIGNUM *combo = NULL;
	BIGNUM *count = NULL;
	BIGNUM *ncombos = NULL;
	BIGNUM *seek = NULL;
	BIGNUM *seq = NULL;
	CMB_ACTION_BN((*action_bn)) = cmb_print_bn;

	errno = 0;

	/* Process config options */
	if (config != NULL) {
		if (config->action_bn != NULL)
			action_bn = config->action_bn;
		if (config->count_bn != NULL &&
		    !BN_is_negative(config->count_bn) &&
		    !BN_is_zero(config->count_bn))
		{
			docount = true;
			if ((count = BN_dup(config->count_bn)) == NULL) {
				retval = -1;
				errno = ENOMEM;
				goto cmb_bn_return;
			}
		}
#if CMB_DEBUG
		if ((config->options & CMB_OPT_DEBUG) != 0) {
			debug = true;
			cmb_debug_termcap_init();
		}
#endif
		if ((config->options & CMB_OPT_EMPTY) != 0)
			show_empty = true;
		if (config->size_min != 0 || config->size_max != 0) {
			setinit = config->size_min;
			setdone = config->size_max;
		}
		if (config->start_bn != NULL &&
		    !BN_is_negative(config->start_bn) &&
		    !BN_is_zero(config->start_bn) &&
		    !BN_is_one(config->start_bn))
		{
			doseek = true;
			if ((seek = BN_dup(config->start_bn)) == NULL) {
				retval = -1;
				errno = ENOMEM;
				goto cmb_bn_return;
			}
			if ((seq = BN_dup(seek)) == NULL) {
				retval = -1;
				errno = ENOMEM;
				goto cmb_bn_return;
			}
		}
	}

	/* Initialize sequence number */
	if (seq == NULL) {
		if ((seq = BN_new()) == NULL) {
			retval = -1;
			errno = ENOMEM;
			goto cmb_bn_return;
		}
		if (!BN_one(seq)) {
			retval = -1;
			goto cmb_bn_return;
		}
	}

	if (n_items == 0) {
		if (show_empty) {
			CMB_DEBUG_PRINT(">>> 0-item combinations <<<");
			if (!doseek)
				retval = action_bn(config, seq, 0, NULL);
		}
		goto cmb_bn_return;
	}

	/* Adjust values to be non-zero (mathematical constraint) */
	if (setinit == 0)
		setinit = 1;
	if (setdone == 0)
		setdone = 1;

	/* Handle out-of-range size requests consistently w/ cmb_count_bn() */
	if (setinit > n_items && setdone > n_items) {
		if (show_empty) {
			CMB_DEBUG_PRINT(">>> 0-item combinations <<<");
			if (!doseek)
				retval = action_bn(config, seq, 0, NULL);
		}
		goto cmb_bn_return;
	}

	/* Enforce limits so we don't run over bounds */
	if (setinit > n_items)
		setinit = n_items;
	if (setdone > n_items)
		setdone = n_items;

	/* Set the direction of flow (incrementing vs. decrementing) */
	if (setinit > setdone)
		nextset = -1;

	/* Show the empty set consisting of a single combination of no-items */
	if (nextset > 0 && show_empty) {
		CMB_DEBUG_PRINT(">>> 0-item combinations <<<");
		if (!doseek) {
			retval = action_bn(config, seq, 0, NULL);
			if (retval != 0)
				goto cmb_bn_return;
			if (!BN_add_word(seq, 1)) {
				retval = -1;
				goto cmb_bn_return;
			}
			if (docount) {
				if (!BN_sub_word(count, 1)) {
					retval = -1;
					goto cmb_bn_return;
				}
				if (BN_is_zero(count))
					goto cmb_bn_return;
			}
		} else {
			if (!BN_sub_word(seek, 1)) {
				retval = -1;
				goto cmb_bn_return;
			}
			if (BN_is_one(seek))
				doseek = false;
		}
	}

	/* Allocate memory */
	if ((combo = BN_new()) == NULL) {
		retval = -1;
		errno = ENOMEM;
		goto cmb_bn_return;
	}
	if ((ncombos = BN_new()) == NULL) {
		retval = -1;
		errno = ENOMEM;
		goto cmb_bn_return;
	}
	if (!BN_one(ncombos)) {
		retval = -1;
		goto cmb_bn_return;
	}
	setmax = setdone > setinit ? setdone : setinit;
	curitems = reallocarray(NULL, setmax, sizeof(*curitems));
	setnums = reallocarray(NULL, setmax, sizeof(*setnums));
	setnums_backend = reallocarray(NULL, setmax, sizeof(*setnums_backend));
	if (curitems == NULL || setnums == NULL || setnums_backend == NULL) {
		retval = -1;
		errno = ENOMEM;
		goto cmb_bn_return;
	}

	/*
	 * Loop over each `set' in the configured direction until we are done.
	 * NB: Each `set' can represent a single item or multiple items.
	 */
	for (curset = setinit;;) {
		CMB_DEBUG_PRINT(">>> %u-item combinations <<<", curset);

		if (cmb_choose_next_bn(n_items, curset, setinit,
		    nextset > 0, ncombos) != 0) {
			retval = -1;
			goto cmb_bn_return;
		}

		/* Jump to next set if requested start is beyond this one */
		if (doseek) {
			if (BN_ucmp(seek, ncombos) > 0) {
				if (!BN_sub(seek, seek, ncombos)) {
					retval = -1;
					goto cmb_bn_return;
				}
				if (curset == setdone)
					break;
				curset += (uint32_t)nextset;
				continue;
			} else if (BN_is_one(seek)) {
				doseek = false;
			}
		}

		/* Fill array with the initial positional arguments */
#if CMB_DEBUG
		if (debug)
			fprintf(stderr, CMB_DEBUG_PREFIX "setnums=[");
#endif
		for (n = 0; n < curset; n++) {
#if CMB_DEBUG
			if (debug) {
				if (n == curset - 1)
					cmb_debug_mark(n);
				else
					fprintf(stderr, "%u", n);
				if (n + 1 < curset)
					fprintf(stderr, ",");
			}
#endif
			curitems[n] = items[n];
		}
#if CMB_DEBUG
		if (debug) {
			if ((seq_str = BN_bn2dec(seq)) != NULL) {
				fprintf(stderr, "] seq=%s\n", seq_str);
				OPENSSL_free(seq_str);
			} else
				fprintf(stderr, "] seq=?\n");
		}
#endif

		/* Produce results with the first set of items */
		if (!doseek) {
			retval = action_bn(config, seq, curset, curitems);
			if (retval != 0)
				goto cmb_bn_return;
			if (!BN_add_word(seq, 1)) {
				retval = -1;
				goto cmb_bn_return;
			}
			if (docount) {
				if (!BN_sub_word(count, 1)) {
					retval = -1;
					goto cmb_bn_return;
				}
				if (BN_is_zero(count))
					goto cmb_bn_return;
			}
		}

		/*
		 * Prefill two arrays used for matrix calculations.
		 *
		 * The first array (setnums) is a linear sequence starting at
		 * one (1) and ending at N (where N is the same integer as the
		 * current set we're operating on). For example, if we are
		 * currently on a set-of-2, setnums is 1, 2.
		 *
		 * The second array (setnums_backend) is a linear sequence
		 * starting at n_items-N and ending at n_items (again, N is the
		 * same integer as the current set we are operating on; n_items
		 * is the total number of items). For example, if we are
		 * operating on a set-of-2, and n_items is 8, setnums_backend is
		 * set to 7, 8.
		 */
		p = 0;
		for (n = 0; n < curset; n++)
			setnums[n] = n;
		for (n = curset; n > 0; n--)
			setnums_backend[p++] = n_items - n;

		/*
		 * Process remaining self-similar combinations in the set.
		 */
		if (!BN_one(combo)) {
			retval = -1;
			goto cmb_bn_return;
		}
		for (; BN_ucmp(combo, ncombos) < 0; ) {
			setnums_last = curset;

			/*
			 * Using self-similarity (matrix) theorem, determine
			 * (by comparing the [sliding] setnums to the stored
			 * setnums_backend) the number of arguments that remain
			 * available for shifting into a new setnums value
			 * (for later mapping into curitems).
			 *
			 * In essence, determine when setnums has slid into
			 * setnums_backend in which case we can mathematically
			 * use the last item to find the next-new item.
			 */
			for (n = curset; n > 0; n--) {
				setpos = setnums[n - 1];
				setpos_backend = setnums_backend[n - 1];
				/*
				 * If setpos is equal to or greater than
				 * setpos_backend then we keep iterating over
				 * the current set's list of argument positions
				 * until otherwise; each time incrementing the
				 * amount of numbers we must produce from
				 * formulae rather than stored position.
				 */
				setnums_last = n - 1;
				if (setpos < setpos_backend)
					break;
			}

			/*
			 * The next few stanzas are dedicated to rebuilding the
			 * setnums array for mapping positional items
			 * [immediately following] into curitems.
			 */

			/*
			 * Get the generator number used to populate unknown
			 * positions in the matrix (using self-similarity).
			 */
			seed = setnums[setnums_last];

			/*
			 * Use the generator number to populate any position
			 * numbers that weren't carried over from previous
			 * combination run -- using self-similarity theorem.
			 */
			for (n = setnums_last; n < curset; n++)
				setnums[n] = seed + n - setnums_last + 1;
#if CMB_DEBUG
			if (debug) {
				fprintf(stderr, CMB_DEBUG_PREFIX "setnums=[");
				for (n = 0; n < curset; n++) {
					if (n == setnums_last)
						cmb_debug_mark(setnums[n]);
					else
						fprintf(stderr, "%u",
						    setnums[n]);
					if (n + 1 < curset)
						fprintf(stderr, ",");
				}
				if ((seq_str = BN_bn2dec(seq)) != NULL) {
					fprintf(stderr, "] seq=%s\n", seq_str);
					OPENSSL_free(seq_str);
				} else
					fprintf(stderr, "] seq=?\n");
			}
#endif

			/* Now map new setnums into values stored in items */
			for (n = 0; n < curset; n++)
				curitems[n] = items[setnums[n]];

			/* Produce results with this set of items */
			if (doseek) {
				if (!BN_sub_word(seek, 1)) {
					retval = -1;
					goto cmb_bn_return;
				}
				if (BN_is_one(seek))
					doseek = false;
			}
			if (!doseek || BN_is_one(seek)) {
				doseek = false;
				retval = action_bn(config, seq, curset,
				    curitems);
				if (retval != 0)
					goto cmb_bn_return;
				if (!BN_add_word(seq, 1)) {
					retval = -1;
					goto cmb_bn_return;
				}
				if (docount) {
					if (!BN_sub_word(count, 1)) {
						retval = -1;
						goto cmb_bn_return;
					}
					if (BN_is_zero(count))
						goto cmb_bn_return;
				}
			}

			if (!BN_add_word(combo, 1)) {
				retval = -1;
				goto cmb_bn_return;
			}

		} /* for combo */

		if (curset == setdone)
			break;
		curset += (uint32_t)nextset;

	} /* for curset */

	/* Show the empty set consisting of a single combination of no-items */
	if (nextset < 0 && show_empty) {
		if ((!doseek || BN_is_one(seek)) &&
		    (!docount || !BN_is_zero(count)))
			retval = action_bn(config, seq, 0, NULL);
	}

cmb_bn_return:
	if (retval == -1 && errno == 0)
		errno = ENOMEM;
	free(curitems);
	free(setnums);
	free(setnums_backend);
	BN_free(combo);
	BN_free(count);
	BN_free(ncombos);
	BN_free(seek);
	BN_free(seq);

	return (retval);
}

CMB_ACTION_BN(cmb_print_bn)
{
	bool nul = false;
	bool show_numbers = false;
	uint32_t n;
	char *seq_str;
	const char *delimiter = " ";
	const char *prefix = NULL;
	const char *suffix = NULL;

	/* Process config options */
	if (config != NULL) {
		if (config->delimiter != NULL)
			delimiter = config->delimiter;
		if ((config->options & CMB_OPT_NULPRINT) != 0)
			nul = true;
		if ((config->options & CMB_OPT_NUMBERS) != 0)
			show_numbers = true;
		prefix = config->prefix;
		suffix = config->suffix;
	}

	if (show_numbers) {
		if ((seq_str = BN_bn2dec(seq)) == NULL) {
			errno = ENOMEM;
			return (-1);
		}
		printf("%s ", seq_str);
		OPENSSL_free(seq_str);
	}
	if (prefix != NULL)
		printf("%s", prefix);
	for (n = 0; n < n_items; n++) {
		printf("%s", items[n]);
		if (n < n_items - 1)
			printf("%s", delimiter);
	}
	printf("%s%c", suffix != NULL ? suffix : "", nul ? '\0' : '\n');

	return (0);
}

CMB_TRANSFORM_OP_BN(*, cmb_mul_bn)
CMB_TRANSFORM_OP_BN(/, cmb_div_bn)
CMB_TRANSFORM_OP_BN(+, cmb_add_bn)
CMB_TRANSFORM_OP_BN(-, cmb_sub_bn)
CMB_TRANSFORM_OP_FIND_BN(*, cmb_mul_find_bn)
CMB_TRANSFORM_OP_FIND_BN(/, cmb_div_find_bn)
CMB_TRANSFORM_OP_FIND_BN(+, cmb_add_find_bn)
CMB_TRANSFORM_OP_FIND_BN(-, cmb_sub_find_bn)
#endif /* HAVE_LIBCRYPTO */
