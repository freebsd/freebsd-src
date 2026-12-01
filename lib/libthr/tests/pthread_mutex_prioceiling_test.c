/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * pthread_mutex_setprioceiling(3) on an owned PTHREAD_PRIO_PROTECT
 * mutex re-sorts the owner's queue of held PP mutexes and the
 * sub-queue of the process-private ones.  The private sub-queue is
 * what fork(2) uses to hand mutex ownership to the child, so check its
 * consistency by forking and verifying which mutexes the child owns.
 */

#include <sys/param.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include <atf-c.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <unistd.h>

#define	CHILD_WAIT_MS	5000

enum {
	CHILD_OK,
	CHILD_OWNS_UNHELD,
	CHILD_LOST_HELD,
};

static pthread_mutex_t *
pp_mutex(bool pshared, int ceiling)
{
	pthread_mutexattr_t attr;
	pthread_mutex_t *m;

	m = mmap(NULL, sizeof(*m), PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_SHARED, -1, 0);
	ATF_REQUIRE(m != MAP_FAILED);
	ATF_REQUIRE_EQ(pthread_mutexattr_init(&attr), 0);
	ATF_REQUIRE_EQ(pthread_mutexattr_setprotocol(&attr,
			   PTHREAD_PRIO_PROTECT),
	    0);
	ATF_REQUIRE_EQ(pthread_mutexattr_setprioceiling(&attr, ceiling), 0);
	if (pshared) {
		ATF_REQUIRE_EQ(pthread_mutexattr_setpshared(&attr,
				   PTHREAD_PROCESS_SHARED),
		    0);
	}
	ATF_REQUIRE_EQ(pthread_mutex_init(m, &attr), 0);
	ATF_REQUIRE_EQ(pthread_mutexattr_destroy(&attr), 0);
	return (m);
}

static void
set_ceiling(pthread_mutex_t *m, int ceiling, int expected_old)
{
	int old;

	ATF_REQUIRE_EQ(pthread_mutex_setprioceiling(m, ceiling, &old), 0);
	ATF_REQUIRE_EQ(old, expected_old);
}

/*
 * Fork and check that the child owns exactly the mutexes in held[],
 * and none of those in unheld[].
 */
static void
check_fork(pthread_mutex_t **held, int nheld, pthread_mutex_t **unheld,
    int nunheld)
{
	pid_t pid;
	int i, status;

	pid = fork();
	ATF_REQUIRE(pid != -1);
	if (pid == 0) {
		for (i = 0; i < nunheld; i++) {
			if (pthread_mutex_unlock(unheld[i]) != EPERM)
				_exit(CHILD_OWNS_UNHELD);
		}
		for (i = 0; i < nheld; i++) {
			if (pthread_mutex_unlock(held[i]) != 0)
				_exit(CHILD_LOST_HELD);
		}
		_exit(CHILD_OK);
	}

	/* A corrupted queue can make the child spin inside fork(). */
	for (i = 0; i < CHILD_WAIT_MS; i++) {
		if (waitpid(pid, &status, WNOHANG) == pid)
			break;
		usleep(1000);
	}
	if (i == CHILD_WAIT_MS) {
		kill(pid, SIGKILL);
		waitpid(pid, &status, 0);
		atf_tc_fail("child did not return from fork()");
	}
	ATF_REQUIRE_MSG(!WIFSIGNALED(status), "child killed by signal %d",
	    WTERMSIG(status));
	ATF_REQUIRE_MSG(WEXITSTATUS(status) != CHILD_OWNS_UNHELD,
	    "child owns a mutex not held at fork time");
	ATF_REQUIRE_MSG(WEXITSTATUS(status) != CHILD_LOST_HELD,
	    "child does not own a mutex held at fork time");
	ATF_REQUIRE_EQ(WEXITSTATUS(status), CHILD_OK);
}

ATF_TC(setprioceiling_before_pshared);
ATF_TC_HEAD(setprioceiling_before_pshared, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Lower the ceiling of a held private PP mutex so that it moves "
	    "in front of a held pshared PP mutex");
}
ATF_TC_BODY(setprioceiling_before_pshared, tc)
{
	pthread_mutex_t *p, *s;

	s = pp_mutex(true, 10);
	p = pp_mutex(false, 15);

	/* Held queue is [s p]; moving p gives [p s]. */
	ATF_REQUIRE_EQ(pthread_mutex_lock(s), 0);
	ATF_REQUIRE_EQ(pthread_mutex_lock(p), 0);
	set_ceiling(p, 5, 15);
	ATF_REQUIRE_EQ(pthread_mutex_unlock(p), 0);
	ATF_REQUIRE_EQ(pthread_mutex_unlock(s), 0);

	check_fork(NULL, 0, (pthread_mutex_t *[]) { p, s }, 2);
}

ATF_TC(setprioceiling_before_pshared_and_private);
ATF_TC_HEAD(setprioceiling_before_pshared_and_private, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Move a held private PP mutex in front of a pshared PP mutex "
	    "which is followed by another private PP mutex, and fork while "
	    "both private mutexes are held");
}
ATF_TC_BODY(setprioceiling_before_pshared_and_private, tc)
{
	pthread_mutex_t *p1, *p2, *s;

	s = pp_mutex(true, 10);
	p1 = pp_mutex(false, 15);
	p2 = pp_mutex(false, 20);

	/* Held queue is [s p1 p2]; moving p2 gives [p2 s p1]. */
	ATF_REQUIRE_EQ(pthread_mutex_lock(s), 0);
	ATF_REQUIRE_EQ(pthread_mutex_lock(p1), 0);
	ATF_REQUIRE_EQ(pthread_mutex_lock(p2), 0);
	set_ceiling(p2, 5, 20);
	ATF_REQUIRE_EQ(pthread_mutex_unlock(s), 0);

	check_fork((pthread_mutex_t *[]) { p1, p2 }, 2,
	    (pthread_mutex_t *[]) { s }, 1);

	ATF_REQUIRE_EQ(pthread_mutex_unlock(p1), 0);
	ATF_REQUIRE_EQ(pthread_mutex_unlock(p2), 0);

	check_fork(NULL, 0, (pthread_mutex_t *[]) { p1, p2, s }, 3);
}

ATF_TC(setprioceiling_between_private_and_pshared);
ATF_TC_HEAD(setprioceiling_between_private_and_pshared, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Move a held private PP mutex between a private and a pshared "
	    "PP mutex");
}
ATF_TC_BODY(setprioceiling_between_private_and_pshared, tc)
{
	pthread_mutex_t *p1, *p2, *s;

	p1 = pp_mutex(false, 5);
	s = pp_mutex(true, 10);
	p2 = pp_mutex(false, 20);

	/* Held queue is [p1 s p2]; moving p2 gives [p1 p2 s]. */
	ATF_REQUIRE_EQ(pthread_mutex_lock(p1), 0);
	ATF_REQUIRE_EQ(pthread_mutex_lock(s), 0);
	ATF_REQUIRE_EQ(pthread_mutex_lock(p2), 0);
	set_ceiling(p2, 7, 20);
	ATF_REQUIRE_EQ(pthread_mutex_unlock(s), 0);

	check_fork((pthread_mutex_t *[]) { p1, p2 }, 2,
	    (pthread_mutex_t *[]) { s }, 1);

	ATF_REQUIRE_EQ(pthread_mutex_unlock(p2), 0);
	ATF_REQUIRE_EQ(pthread_mutex_unlock(p1), 0);

	check_fork(NULL, 0, (pthread_mutex_t *[]) { p1, p2, s }, 3);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, setprioceiling_before_pshared);
	ATF_TP_ADD_TC(tp, setprioceiling_before_pshared_and_private);
	ATF_TP_ADD_TC(tp, setprioceiling_between_private_and_pshared);
	return (atf_no_error());
}
