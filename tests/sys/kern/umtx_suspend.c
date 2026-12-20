/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * do_lock_pi() checks for suspension requests while it holds references
 * on the umtx key and the PI state.  When execve(2) or a core dump
 * single-threads the process, the other threads exit next.  A thread
 * caught by the check must back out of the syscall before it exits,
 * otherwise the references leak.  Leaked PI states show in
 * debug.umtx.umtx_pi_allocated.
 */

#include <sys/param.h>
#include <sys/procctl.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/thr.h>
#include <sys/umtx.h>
#include <sys/wait.h>

#include <atf-c.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define	MAXTHREADS	16
#define	NCHILDREN	100
#define	NFAILEXECS	10

static struct umutex mtx[MAXTHREADS];
static atomic_uint spins[MAXTHREADS];

/*
 * ATF_REQUIRE() for the child.  The parent checks the exit status, the
 * message goes to stderr.
 */
#define	CHILD_REQUIRE(exp) do {						\
	if (!(exp))							\
		child_fail(__LINE__, #exp);				\
} while (0)

static void __dead2
child_fail(int line, const char *exp)
{
	char buf[256];

	snprintf(buf, sizeof(buf), "line %d: %s not met, errno %d\n", line,
	    exp, errno);
	(void)write(STDERR_FILENO, buf, strlen(buf));
	_exit(1);
}

static int
pi_allocated(void)
{
	size_t len;
	int n;

	len = sizeof(n);
	ATF_REQUIRE(sysctlbyname("debug.umtx.umtx_pi_allocated", &n, &len,
	    NULL, 0) == 0);
	return (n);
}

/*
 * The main thread owns the mutex, so the trylock fails with EBUSY after
 * do_lock_pi() checked for suspension.
 */
static void *
locker(void *arg)
{
	u_int i;

	i = (uintptr_t)arg;
	for (;;) {
		CHILD_REQUIRE(_umtx_op(&mtx[i], UMTX_OP_MUTEX_TRYLOCK, 0, NULL,
		    NULL) == -1);
		CHILD_REQUIRE(errno == EBUSY);
		atomic_fetch_add_explicit(&spins[i], 1, memory_order_relaxed);
	}
}

/*
 * Wait until each locker made progress, so that all of them loop in
 * _umtx_op(2) when the process is single-threaded.
 */
static void
wait_spins(u_int nthreads)
{
	u_int i, start[MAXTHREADS];

	for (i = 0; i < nthreads; i++)
		start[i] = atomic_load_explicit(&spins[i],
		    memory_order_relaxed);
	for (i = 0; i < nthreads; i++) {
		while (atomic_load_explicit(&spins[i],
		    memory_order_relaxed) == start[i])
			usleep(100);
	}
}

static void __dead2
child(u_int nthreads, bool coredump)
{
	struct rlimit rl;
	pthread_t thr;
	long tid;
	u_int i;
	int arg;

	if (coredump) {
		/* Only the single-threading for the dump is needed. */
		rl.rlim_cur = rl.rlim_max = 0;
		CHILD_REQUIRE(setrlimit(RLIMIT_CORE, &rl) == 0);
		arg = PROC_LOGSIGEXIT_CTL_FORCE_DISABLE;
		CHILD_REQUIRE(procctl(P_PID, 0, PROC_LOGSIGEXIT_CTL,
		    &arg) == 0);
	}

	CHILD_REQUIRE(thr_self(&tid) == 0);
	for (i = 0; i < nthreads; i++) {
		mtx[i].m_owner = tid;
		mtx[i].m_flags = UMUTEX_PRIO_INHERIT;
		errno = pthread_create(&thr, NULL, locker,
		    (void *)(uintptr_t)i);
		CHILD_REQUIRE(errno == 0);
	}

	if (coredump) {
		wait_spins(nthreads);
		abort();
	}

	/* The lockers must keep running after a failed execve(2). */
	for (i = 0; i < NFAILEXECS; i++) {
		wait_spins(nthreads);
		CHILD_REQUIRE(execl("/nonexistent", "nonexistent",
		    (char *)NULL) == -1);
		CHILD_REQUIRE(errno == ENOENT);
	}
	wait_spins(nthreads);
	execl("/usr/bin/true", "true", (char *)NULL);
	child_fail(__LINE__, "execl(\"/usr/bin/true\")");
}

/*
 * Each locker thread loops on UMTX_OP_MUTEX_TRYLOCK of its own PI mutex,
 * owned by the main thread.  The check in do_lock_pi() sees the request
 * only if it arrives in the part of the syscall before the check, so
 * this is repeated with many children.
 */
static void
run(bool coredump)
{
	pid_t pid;
	long ncpu;
	u_int i, nthreads;
	int after, before, status;

	ncpu = sysconf(_SC_NPROCESSORS_ONLN);
	ATF_REQUIRE(ncpu > 0);
	nthreads = MIN(ncpu, MAXTHREADS);

	before = pi_allocated();
	for (i = 0; i < NCHILDREN; i++) {
		pid = fork();
		ATF_REQUIRE(pid >= 0);
		if (pid == 0)
			child(nthreads, coredump);
		ATF_REQUIRE(waitpid(pid, &status, 0) == pid);
		if (coredump) {
			ATF_REQUIRE_MSG(WIFSIGNALED(status) &&
			    WTERMSIG(status) == SIGABRT,
			    "child status %#x", status);
		} else {
			ATF_REQUIRE_MSG(WIFEXITED(status) &&
			    WEXITSTATUS(status) == 0,
			    "child status %#x", status);
		}
	}

	/* Other processes might hold PI states for a moment. */
	for (i = 0; (after = pi_allocated()) > before && i < 100; i++)
		usleep(10000);
	ATF_REQUIRE_MSG(after <= before, "%d umtx_pi leaked", after - before);
}

/*
 * The main thread fails execve(2) several times, then executes
 * /usr/bin/true.
 */
ATF_TC_WITHOUT_HEAD(pi_exec);
ATF_TC_BODY(pi_exec, tc)
{
	run(false);
}

/*
 * The main thread aborts.  sigexit() suspends the other threads for the
 * core dump, then kern_exit() makes them exit.
 */
ATF_TC_WITHOUT_HEAD(pi_coredump);
ATF_TC_BODY(pi_coredump, tc)
{
	run(true);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, pi_exec);
	ATF_TP_ADD_TC(tp, pi_coredump);

	return (atf_no_error());
}
