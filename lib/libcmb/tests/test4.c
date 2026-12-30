/*
 * Copyright (c) 2018-2026 Devin Teske <dteske@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/types.h>
#include <sys/wait.h>

#include <cmb.h>
#include <err.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHOICE 2
#define NITEMS 5000

static int pfd[2] = { 0, 0 };
static uint64_t nseen = 0;
static uint32_t expect_i = 0;
static uint32_t expect_j = 1;
static int bad = 0;
static int use_bsdpv = 0;

static int
have_bsdpv(void)
{
	const char *path, *use;
	char *copy, *dir;
	char cand[PATH_MAX];
	int found = 0;

	path = getenv("PATH");
	if (path == NULL || path[0] == '\0')
		path = "/usr/bin:/bin";
	copy = strdup(path);
	if (copy == NULL)
		return (0);
	for (dir = strtok(copy, ":"); dir != NULL; dir = strtok(NULL, ":")) {
		use = dir[0] == '\0' ? "." : dir;
		(void)snprintf(cand, sizeof(cand), "%s/bsdpv", use);
		if (access(cand, X_OK) == 0) {
			found = 1;
			break;
		}
	}
	free(copy);
	return (found);
}

static int
afunc(struct cmb_config *config __unused, uint64_t seq __unused,
    uint32_t n_items, char *items[])
{
	char left[11];
	char right[11];
	uint32_t i;

	if (n_items != CHOICE || items == NULL || items[0] == NULL ||
	    items[1] == NULL) {
		bad = 1;
		return (-1);
	}
	(void)snprintf(left, sizeof(left), "%u", expect_i);
	(void)snprintf(right, sizeof(right), "%u", expect_j);
	if (strcmp(items[0], left) != 0 || strcmp(items[1], right) != 0) {
		bad = 1;
		return (-1);
	}
	nseen++;
	expect_j++;
	if (expect_j == NITEMS) {
		expect_i++;
		expect_j = expect_i + 1;
	}

	if (use_bsdpv) {
		for (i = 0; i < n_items; i++)
			printf("%s%s", items[i],
			    i < (n_items - 1) ? " " : "");
		printf("\n");
	}

	return (0);
}

int
main(void)
{
	uint32_t i;
	pid_t pid = -1;
	int status = 0;
	int retval;
	uint64_t expected;
	static struct cmb_config config = {
		.size_min = CHOICE,
		.size_max = CHOICE,
		.action = afunc,
	};
	char *items[NITEMS];
	char count_arg[23];

	use_bsdpv = have_bsdpv();
	if (use_bsdpv)
		printf("Enumerating choose-%u from %u via bsdpv(1) line mode:\n",
		    CHOICE, NITEMS);
	else
		printf("Enumerating choose-%u from %u items:\n", CHOICE,
		    NITEMS);

	if (use_bsdpv) {
		if (pipe(pfd) != 0)
			err(EXIT_FAILURE, "pipe");

		pid = fork();
		if (pid < 0)
			err(EXIT_FAILURE, "fork");
		if (pid == 0) { /* child */
			dup2(pfd[0], STDIN_FILENO);
			close(pfd[0]);
			close(pfd[1]);
			(void)snprintf(count_arg, sizeof(count_arg),
			    "%ju:c", (uintmax_t)cmb_count(&config, NITEMS));
			execlp("bsdpv", "bsdpv", "-l", count_arg, NULL);
			err(EXIT_FAILURE, "bsdpv");
			/* NOTREACHED */
		}
		/* parent */

		dup2(pfd[1], STDOUT_FILENO);
		close(pfd[0]);
		close(pfd[1]);
	}

	for (i = 0; i < NITEMS; i++) {
		items[i] = (char *)calloc(1, 11);
		if (items[i] == NULL)
			errx(EXIT_FAILURE, "Out of memory?!");
		(void)snprintf(items[i], 11, "%u", i);
	}
	expected = cmb_count(&config, NITEMS);
	retval = cmb(&config, NITEMS, items);

	if (use_bsdpv) {
		fflush(stdout);
		close(STDOUT_FILENO);
		if (waitpid(pid, &status, 0) < 0)
			err(EXIT_FAILURE, "waitpid");
	}
	for (i = 0; i < NITEMS; i++)
		free(items[i]);
	if (retval != 0 || bad || nseen != expected) {
		fprintf(stderr,
		    "\tRESULT: FAIL (cmb %d, seen %ju, expected %ju)\n",
		    retval, (uintmax_t)nseen, (uintmax_t)expected);
		return (EXIT_FAILURE);
	}
	if (use_bsdpv && (!WIFEXITED(status) || WEXITSTATUS(status) != 0)) {
		fprintf(stderr, "\tRESULT: FAIL (bsdpv status %d)\n", status);
		return (EXIT_FAILURE);
	}

	if (!use_bsdpv)
		printf("\t%ju combinations enumerated\n", (uintmax_t)nseen);
	fprintf(stderr, "\tRESULT: 0\n");
	return (EXIT_SUCCESS);
}
