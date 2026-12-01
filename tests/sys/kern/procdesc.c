/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 ConnectWise
 * Copyright (c) 2026 Mark Johnston <markj@FreeBSD.org>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <sys/types.h>
#include <sys/capsicum.h>
#include <sys/elf_common.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/user.h>
#include <sys/proc.h>
#include <sys/procctl.h>
#include <sys/procdesc.h>
#include <sys/ptrace.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <machine/atomic.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <atf-c.h>
#include <kvm.h>

#include "freebsd_test_suite/macros.h"

/* Tests for procdesc(4) that aren't specific to any one syscall */

/*
 * Block until a thread in the specified process is sleeping in the specified
 * wait message.
 */
static void
wait_for_naptime(pid_t pid, const char *wmesg)
{
	kvm_t *kd;
	int count;

	kd = kvm_openfiles(NULL, "/dev/null", NULL, O_RDONLY, NULL);
	ATF_REQUIRE(kd != NULL);
	for (;;) {
		struct kinfo_proc *kip;
		int i;

		usleep(1000);
		kip = kvm_getprocs(kd, KERN_PROC_PID | KERN_PROC_INC_THREAD,
		    pid, &count);
		ATF_REQUIRE(kip != NULL);
		for (i = 0; i < count; i++) {
			ATF_REQUIRE(kip[i].ki_stat != SZOMB);
			if (kip[i].ki_stat == SSLEEP &&
			    strcmp(kip[i].ki_wmesg, wmesg) == 0)
				break;
		}
		if (i < count)
			break;
	}

	kvm_close(kd);
}

/*
 * Even after waiting on a process descriptor with waitpid(2), the kernel will
 * not recycle the pid until after the process descriptor is closed.  That is
 * important to prevent users from trying to wait() twice, the second time
 * using a dangling pid.
 *
 * Whether this same anti-recycling behavior is used with pdwait() is
 * unimportant, because pdwait _always_ uses a process descriptor.
 */
ATF_TC_WITHOUT_HEAD(pid_recycle);
ATF_TC_BODY(pid_recycle, tc)
{
	size_t len;
	int i, pd, pid_max;
	pid_t dangle_pid;

	len = sizeof(pid_max);
	ATF_REQUIRE_EQ_MSG(0,
	    sysctlbyname("kern.pid_max", &pid_max, &len, NULL, 0),
	    "sysctlbyname: %s", strerror(errno));

	/* Create a process descriptor */
	dangle_pid = pdfork(&pd, PD_CLOEXEC | PD_DAEMON);
	ATF_REQUIRE_MSG(dangle_pid >= 0, "pdfork: %s", strerror(errno));
	if (dangle_pid == 0) {
		// In child
		_exit(0);
	}
	/*
	 * Reap the child, but don't close the pd, creating a dangling pid.
	 * Notably, it isn't a Zombie, because the process is reaped.
	 */
	ATF_REQUIRE_EQ(dangle_pid, waitpid(dangle_pid, NULL, WEXITED));

	/*
	 * Now create and kill pid_max additional children.  Test to see if pid
	 * gets reused.  If not, that means the kernel is correctly reserving
	 * the dangling pid from reuse.
	 */
	for (i = 0; i < pid_max; i++) {
		pid_t pid;

		pid = vfork();
		ATF_REQUIRE_MSG(pid >= 0, "vfork: %s", strerror(errno));
		if (pid == 0)
			_exit(0);
		ATF_REQUIRE_MSG(pid != dangle_pid,
		    "pid got recycled after %d forks", i);
		ATF_REQUIRE_EQ(pid, waitpid(pid, NULL, WEXITED));
	}
	close(pd);
}

static void *
poll_procdesc(void *arg)
{
	struct pollfd pfd;

	pfd.fd = *(int *)arg;
	pfd.events = POLLHUP;
	(void)poll(&pfd, 1, 5000);
	return ((void *)(uintptr_t)pfd.revents);
}

/*
 * Regression test to exercise the case where a procdesc is closed while a
 * thread is poll()ing it.
 */
ATF_TC_WITHOUT_HEAD(poll_close_race);
ATF_TC_BODY(poll_close_race, tc)
{
	pthread_t thr;
	pid_t pid;
	uintptr_t revents;
	int error, pd;

	pid = pdfork(&pd, PD_DAEMON);
	ATF_REQUIRE_MSG(pid >= 0, "pdfork: %s", strerror(errno));
	if (pid == 0) {
		pause();
		_exit(0);
	}

	error = pthread_create(&thr, NULL, poll_procdesc, &pd);
	ATF_REQUIRE_MSG(error == 0, "pthread_create: %s", strerror(error));

	wait_for_naptime(getpid(), "select");

	ATF_REQUIRE_MSG(close(pd) == 0, "close: %s", strerror(errno));

	error = pthread_join(thr, (void *)&revents);
	ATF_REQUIRE_MSG(error == 0, "pthread_join: %s", strerror(error));
	ATF_REQUIRE_EQ(revents, POLLNVAL);
}

/*
 * Verify that poll(2) of a procdesc returns POLLHUP when the process exits.
 */
ATF_TC_WITHOUT_HEAD(poll_exit_wakeup);
ATF_TC_BODY(poll_exit_wakeup, tc)
{
	pthread_t thr;
	uintptr_t revents;
	pid_t pid;
	int error, pd;

	pid = pdfork(&pd, PD_DAEMON);
	ATF_REQUIRE_MSG(pid >= 0, "pdfork: %s", strerror(errno));
	if (pid == 0) {
		pause();
		_exit(0);
	}

	error = pthread_create(&thr, NULL, poll_procdesc, &pd);
	ATF_REQUIRE_MSG(error == 0, "pthread_create: %s", strerror(error));

	wait_for_naptime(getpid(), "select");

	ATF_REQUIRE_MSG(pdkill(pd, SIGKILL) == 0,
	    "pdkill: %s", strerror(errno));

	error = pthread_join(thr, (void *)&revents);
	ATF_REQUIRE_MSG(error == 0, "pthread_join: %s", strerror(error));
	ATF_REQUIRE_EQ(revents, POLLHUP);

	ATF_REQUIRE_MSG(close(pd) == 0, "close: %s", strerror(errno));
}

/* Tests for pdopenpid(2) */

/*
 * Basic: open a process descriptor for a child, verify pdgetpid() returns the
 * right pid.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_basic);
ATF_TC_BODY(pdopenpid_basic, tc)
{
	pid_t child, queried;
	int fd;

	child = fork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		for (;;)
			pause();
		_exit(0);
	}

	fd = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd >= 0, "pdopenpid: %s", strerror(errno));

	ATF_REQUIRE_MSG(pdgetpid(fd, &queried) == 0,
	    "pdgetpid: %s", strerror(errno));
	ATF_REQUIRE_EQ(child, queried);

	ATF_REQUIRE_MSG(pdkill(fd, SIGKILL) == 0,
	    "pdkill: %s", strerror(errno));
	ATF_REQUIRE_EQ(child, waitpid(child, NULL, 0));
	ATF_REQUIRE(close(fd) == 0);
}

/*
 * pdopenpid with PD_CLOEXEC should set the close-on-exec flag.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_cloexec);
ATF_TC_BODY(pdopenpid_cloexec, tc)
{
	pid_t child;
	int fd, flags;

	child = fork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		for (;;)
			pause();
		_exit(0);
	}

	fd = pdopenpid(child, PD_CLOEXEC);
	ATF_REQUIRE_MSG(fd >= 0, "pdopenpid: %s", strerror(errno));

	flags = fcntl(fd, F_GETFD);
	ATF_REQUIRE(flags >= 0);
	ATF_REQUIRE(flags & FD_CLOEXEC);

	ATF_REQUIRE_MSG(pdkill(fd, SIGKILL) == 0,
	    "pdkill: %s", strerror(errno));
	ATF_REQUIRE_EQ(child, waitpid(child, NULL, 0));
	ATF_REQUIRE(close(fd) == 0);
}

/*
 * Invalid flags should return EINVAL.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_einval);
ATF_TC_BODY(pdopenpid_einval, tc)
{
	ATF_REQUIRE_ERRNO(EINVAL, pdopenpid(getpid(), 0xdeadbeef) < 0);
	ATF_REQUIRE_ERRNO(EINVAL, pdopenpid(getpid(), ~PD_ALLOWED_AT_FORK) < 0);
}

/*
 * Validate handling of EMFILE.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_emfile);
ATF_TC_BODY(pdopenpid_emfile, tc)
{
	pid_t child;
	struct rlimit rl;
	int fd;

	child = fork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		for (;;)
			pause();
		_exit(0);
	}

	/*
	 * Determine the lowest unused fd, then set the fd limit to that
	 * value so that no new fds can be allocated.
	 */
	fd = dup(STDIN_FILENO);
	ATF_REQUIRE(fd >= 0);
	ATF_REQUIRE(close(fd) == 0);

	ATF_REQUIRE_EQ(getrlimit(RLIMIT_NOFILE, &rl), 0);
	rl.rlim_cur = fd;
	ATF_REQUIRE_EQ(setrlimit(RLIMIT_NOFILE, &rl), 0);

	ATF_REQUIRE_ERRNO(EMFILE, pdopenpid(child, 0) < 0);

	/*
	 * The child should not have been killed or reparented as a side
	 * effect of the failed syscall.
	 */
	ATF_REQUIRE_MSG(kill(child, 0) == 0,
	    "child was killed: %s", strerror(errno));
	ATF_REQUIRE_MSG(waitpid(child, NULL, WNOHANG) == 0,
	    "child was reparented");

	ATF_REQUIRE_MSG(kill(child, SIGKILL) == 0,
	    "kill: %s", strerror(errno));
	ATF_REQUIRE_EQ(child, waitpid(child, NULL, 0));
}

/*
 * Opening a nonexistent pid should return ESRCH.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_esrch);
ATF_TC_BODY(pdopenpid_esrch, tc)
{
	ATF_REQUIRE_ERRNO(ESRCH, pdopenpid(123456789, 0) < 0);
}

/*
 * pdopenpid works for children in capability mode.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_child);
ATF_TC_BODY(pdopenpid_child, tc)
{
	pid_t child, parent;

	ATF_REQUIRE_FEATURE("security_capability_mode");

	parent = getpid();
	child = fork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		while (getppid() == parent)
			sleep(1);
		_exit(0);
	}

	ATF_REQUIRE_MSG(cap_enter() == 0, "cap_enter: %s", strerror(errno));
	ATF_REQUIRE_MSG(pdopenpid(child, 0) >= 0, "pdopenpid: %s",
	    strerror(errno));
}

/*
 * pdopenpid should fail in capability mode.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_capmode);
ATF_TC_BODY(pdopenpid_capmode, tc)
{
	pid_t child;
	volatile pid_t grandchild;

	ATF_REQUIRE_FEATURE("security_capability_mode");

	child = vfork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		grandchild = fork();
		ATF_REQUIRE_MSG(grandchild >= 0, "fork: %s", strerror(errno));
		if (grandchild == 0) {
			for (;;)
				sleep(1);
		} else {
			_exit(0);
		}
	}

	ATF_REQUIRE_MSG(cap_enter() == 0, "cap_enter: %s", strerror(errno));
	ATF_REQUIRE_ERRNO(ECAPMODE, pdopenpid(grandchild, 0) < 0);
	kill(grandchild, SIGKILL);
}

/*
 * Open a process descriptor for a child that already has one from pdfork().
 * Both fds should refer to the same process.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_pdfork_then_open);
ATF_TC_BODY(pdopenpid_pdfork_then_open, tc)
{
	pid_t child, pid1, pid2;
	int fd1, fd2;

	child = pdfork(&fd1, PD_DAEMON);
	ATF_REQUIRE_MSG(child >= 0, "pdfork: %s", strerror(errno));
	if (child == 0) {
		for (;;)
			pause();
		_exit(0);
	}

	fd2 = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd2 >= 0, "pdopenpid: %s", strerror(errno));

	ATF_REQUIRE(pdgetpid(fd1, &pid1) == 0);
	ATF_REQUIRE(pdgetpid(fd2, &pid2) == 0);
	ATF_REQUIRE_EQ(pid1, pid2);
	ATF_REQUIRE_EQ(child, pid1);

	/* Kill via the second fd, wait via the first. */
	ATF_REQUIRE_MSG(pdkill(fd2, SIGKILL) == 0,
	    "pdkill: %s", strerror(errno));
	ATF_REQUIRE_MSG(pdwait(fd1, NULL, WEXITED, NULL, NULL) == 0,
	    "pdwait: %s", strerror(errno));

	ATF_REQUIRE(close(fd1) == 0);
	ATF_REQUIRE(close(fd2) == 0);
}

/*
 * Open a process descriptor for a child created with fork(), which has no
 * pre-existing procdesc.  Then use pdkill() and pdwait() on it.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_fork_then_open);
ATF_TC_BODY(pdopenpid_fork_then_open, tc)
{
	pid_t child;
	int fd, status;

	child = fork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		for (;;)
			pause();
		_exit(0);
	}

	fd = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd >= 0, "pdopenpid: %s", strerror(errno));

	ATF_REQUIRE_MSG(pdkill(fd, SIGKILL) == 0,
	    "pdkill: %s", strerror(errno));
	ATF_REQUIRE_MSG(pdwait(fd, &status, WEXITED, NULL, NULL) == 0,
	    "pdwait: %s", strerror(errno));
	ATF_REQUIRE(WIFSIGNALED(status));
	ATF_REQUIRE_EQ(WTERMSIG(status), SIGKILL);

	ATF_REQUIRE(close(fd) == 0);
}

/*
 * Closing one fd should not kill the process when another fd still references
 * the same procdesc.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_close_one_of_two);
ATF_TC_BODY(pdopenpid_close_one_of_two, tc)
{
	pid_t child, queried;
	int fd1, fd2, status;

	child = pdfork(&fd1, PD_DAEMON);
	ATF_REQUIRE_MSG(child >= 0, "pdfork: %s", strerror(errno));
	if (child == 0) {
		for (;;)
			pause();
		_exit(0);
	}

	fd2 = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd2 >= 0, "pdopenpid: %s", strerror(errno));

	/* Close the first fd; the process should remain alive. */
	ATF_REQUIRE(close(fd1) == 0);

	/*
	 * Verify the process is still reachable via the second fd and still
	 * alive.
	 */
	ATF_REQUIRE_EQ(0, pdgetpid(fd2, &queried));
	ATF_REQUIRE_EQ(child, queried);
	ATF_REQUIRE_MSG(pdkill(fd2, 0) == 0,
	    "pdkill(0) after closing first fd: %s", strerror(errno));

	/* Now kill and reap via the second fd. */
	ATF_REQUIRE_MSG(pdkill(fd2, SIGKILL) == 0,
	    "pdkill: %s", strerror(errno));
	ATF_REQUIRE_MSG(pdwait(fd2, &status, WEXITED, NULL, NULL) == 0,
	    "pdwait: %s", strerror(errno));
	ATF_REQUIRE(WIFSIGNALED(status));
	ATF_REQUIRE_EQ(WTERMSIG(status), SIGKILL);

	ATF_REQUIRE(close(fd2) == 0);
}

/*
 * Two calls to pdopenpid for the same process (no pdfork) should both work.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_open_twice);
ATF_TC_BODY(pdopenpid_open_twice, tc)
{
	pid_t child, pid1, pid2;
	int fd1, fd2;

	child = fork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		for (;;)
			pause();
		_exit(0);
	}

	fd1 = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd1 >= 0, "pdopenpid(1): %s", strerror(errno));

	fd2 = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd2 >= 0, "pdopenpid(2): %s", strerror(errno));

	ATF_REQUIRE_EQ(0, pdgetpid(fd1, &pid1));
	ATF_REQUIRE_EQ(0, pdgetpid(fd2, &pid2));
	ATF_REQUIRE_EQ(pid1, pid2);

	/* Close the first, process should survive. */
	ATF_REQUIRE(close(fd1) == 0);
	ATF_REQUIRE_MSG(pdkill(fd2, 0) == 0,
	    "pdkill(0) after closing first fd: %s", strerror(errno));

	ATF_REQUIRE_MSG(pdkill(fd2, SIGKILL) == 0,
	    "pdkill: %s", strerror(errno));
	ATF_REQUIRE_MSG(pdwait(fd2, NULL, WEXITED, NULL, NULL) == 0,
	    "pdwait: %s", strerror(errno));
	ATF_REQUIRE(close(fd2) == 0);
}

/*
 * When a process with two procdesc fds exits, only one pdwait should succeed
 * in collecting the exit status.  The other should get ESRCH.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_pdwait_only_one);
ATF_TC_BODY(pdopenpid_pdwait_only_one, tc)
{
	pid_t child;
	int fd1, fd2, pip[2], status;

	ATF_REQUIRE_EQ(pipe(pip), 0);

	child = pdfork(&fd1, PD_DAEMON);
	ATF_REQUIRE_MSG(child >= 0, "pdfork: %s", strerror(errno));
	if (child == 0) {
		char c;

		close(pip[1]);
		/* Block until the parent has opened the second fd. */
		(void)read(pip[0], &c, 1);
		_exit(42);
	}
	ATF_REQUIRE(close(pip[0]) == 0);

	/* Open the second fd while the child is still alive. */
	fd2 = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd2 >= 0, "pdopenpid: %s", strerror(errno));

	/* Release the child so that it exits. */
	ATF_REQUIRE(close(pip[1]) == 0);

	/* Collect via the first fd. */
	ATF_REQUIRE_MSG(pdwait(fd1, &status, WEXITED, NULL, NULL) == 0,
	    "pdwait(fd1): %s", strerror(errno));
	ATF_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 42);

	/* The second fd should be able to collect as well. */
	ATF_REQUIRE_MSG(pdwait(fd2, &status, WEXITED, NULL, NULL) == 0,
	    "pdwait(fd2): %s", strerror(errno));
	ATF_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 42);

	ATF_REQUIRE(close(fd1) == 0);
	ATF_REQUIRE(close(fd2) == 0);
}

/*
 * Opening a process descriptor for ourselves should work.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_self);
ATF_TC_BODY(pdopenpid_self, tc)
{
	pid_t child, queried;
	int childfd, fd, status;

	/*
	 * Closing self-referencing procdesc would steal the exit
	 * status from the parent.  Keep one more procdesc for the
	 * child in the parent so that we can query the state.
	 *
	 * For the same reason we must use fork() and test in the
	 * child, otherwise kyua does not get the SIGCHILD nor the
	 * exit status.
	 */
	child = pdfork(&childfd, 0);
	if (child == 0) {
		fd = pdopenpid(getpid(), PD_DAEMON);
		if (fd < 0)
			_exit(21);
		if (pdgetpid(fd, &queried) == -1)
			_exit(22);
		if (getpid() != queried)
			_exit(23);
		if (close(fd) != 0)
			_exit(24);
		_exit(0);
	}

	ATF_REQUIRE(pdgetpid(childfd, &queried) == 0);
	ATF_REQUIRE_EQ(queried, child);
	ATF_REQUIRE(pdwait(childfd, &status, WEXITED, NULL, NULL) == 0);

	ATF_REQUIRE(WIFEXITED(status));
	ATF_REQUIRE_EQ(WEXITSTATUS(status), 0);
	ATF_REQUIRE(close(childfd) == 0);
}

/*
 * pdopenpid for a process that is exiting (P_WEXIT set) should fail with EBUSY.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_exiting);
ATF_TC_BODY(pdopenpid_exiting, tc)
{
	pid_t child;
	int fd, pip[2], status;

	ATF_REQUIRE_EQ(pipe(pip), 0);

	child = fork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		char c;

		close(pip[1]);
		(void)read(pip[0], &c, 1);
		_exit(0);
	}
	ATF_REQUIRE(close(pip[0]) == 0);

	/* Tell the child to exit. */
	ATF_REQUIRE(close(pip[1]) == 0);

	/* Might still race. */
	usleep(1000);
	fd = pdopenpid(child, 0);
	if (fd >= 0) {
		ATF_REQUIRE(close(fd) == 0);
	} else {
		ATF_REQUIRE_MSG(errno == EBUSY,
		    "unexpected errno %d (%s)", errno, strerror(errno));
	}

	ATF_REQUIRE(waitpid(child, &status, 0) == child);
	ATF_REQUIRE(WIFEXITED(status));
	ATF_REQUIRE_EQ(WEXITSTATUS(status), 0);
}

/*
 * Make sure that opening a process descriptor doesn't cause a wakeup in the
 * target process.
 */
ATF_TC_WITHOUT_HEAD(pdopenpid_no_wakeup);
ATF_TC_BODY(pdopenpid_no_wakeup, tc)
{
	pid_t child;
	int fd, pip[2];

	ATF_REQUIRE(pipe(pip) == 0);

	child = fork();
	ATF_REQUIRE_MSG(child >= 0, "fork: %s", strerror(errno));
	if (child == 0) {
		char buf[1];

		close(pip[1]);
		(void)read(pip[0], buf, 1);
		_exit(0);
	}
	close(pip[0]);

	wait_for_naptime(child, "piperd");

	fd = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd >= 0, "pdopenpid: %s", strerror(errno));

	/*
	 * If pdopenpid() caused a wakeup, read() returned and the child exited.
	 */
	wait_for_naptime(child, "piperd");

	ATF_REQUIRE(close(pip[1]) == 0);
	ATF_REQUIRE(close(fd) == 0);
}

/*
 * basic pddupfd functionality
 */

#define	EXPECTED_OFFSET		123

ATF_TC_WITHOUT_HEAD(pddupfd_basic);
ATF_TC_BODY(pddupfd_basic, tc)
{
	int *comm;
	struct __wrusage wu;
	struct __siginfo si;
	int fd, pp, rfd, status, workfd, r, r1;
	off_t off;
	pid_t child;

	comm = mmap(NULL, sizeof(int), PROT_READ | PROT_WRITE, MAP_SHARED |
	    MAP_ANONYMOUS, -1, 0);
	ATF_REQUIRE(comm != MAP_FAILED);
	atomic_store_int(comm, -1);

	child = fork();
	ATF_REQUIRE(child != -1);
	if (child == 0) {
		workfd = open("/etc/passwd", O_RDONLY);
		ATF_REQUIRE(workfd != -1);
		atomic_store_int(comm, workfd);
		while ((r = (int)atomic_load_int(comm)) >= 0)
			sleep(1);
		lseek(workfd, EXPECTED_OFFSET, SEEK_SET);
		r -= 1;
		atomic_store_int(comm, r);
		while (r == (int)atomic_load_int(comm))
			sleep(1);
		_exit(0x23);
	}

	fd = pdopenpid(child, 0);
	ATF_REQUIRE(fd != -1);
	ATF_REQUIRE(pdgetpid(fd, &pp) == 0);

	while ((rfd = (int)atomic_load_int(comm)) == -1)
		;
	ATF_REQUIRE(rfd >= 0);
	workfd = pddupfd(fd, rfd, 0);
	ATF_REQUIRE(workfd != -1);

	/*
	 * pddupfd-ed file must dup-ed, i.e. the underlying file must
	 * be same between the remote and local filedescriptors.
	 * Check that the initial seek offset is zero.  Then observe
	 * the updated offset, which is only possible if the file is
	 * indeed shared.
	 */
	off = lseek(workfd, 0, SEEK_CUR);
	ATF_REQUIRE_EQ(off, 0);
	r = -1;
	atomic_store_int(comm, r);
	while ((r1 = (int)atomic_load_int(comm)) == r)
		sleep(1);
	off = lseek(workfd, 0, SEEK_CUR);
	ATF_REQUIRE_EQ(off, EXPECTED_OFFSET);
	r1 -= 1;
	atomic_store_int(comm, r1);
	ATF_REQUIRE(close(workfd) == 0);

	ATF_REQUIRE(pdwait(fd, &status, WEXITED, &wu, &si) != -1);
	ATF_REQUIRE(close(fd) == 0);
}

/*
 * The following tests close the last descriptor of a PD_NOWAITPID child
 * whose parent is also its reaper.  Since nobody else can collect the
 * child after that, the reaper must be able to do it with waitpid(2).
 */

/*
 * Untraced child: the close kills the child, and the reaper collects it.
 */
ATF_TC_WITHOUT_HEAD(reaper_child_close);
ATF_TC_BODY(reaper_child_close, tc)
{
	pid_t child;
	int fd, pip[2], status;
	char c;

	ATF_REQUIRE_MSG(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == 0,
	    "PROC_REAP_ACQUIRE: %s", strerror(errno));
	ATF_REQUIRE_EQ(pipe(pip), 0);

	child = pdfork(&fd, PD_NOWAITPID);
	ATF_REQUIRE_MSG(child >= 0, "pdfork: %s", strerror(errno));
	if (child == 0) {
		/* Let the parent's close be the last one. */
		close(fd);
		close(pip[0]);
		c = 0;
		(void)write(pip[1], &c, 1);
		for (;;)
			pause();
		_exit(0);
	}
	ATF_REQUIRE(close(pip[1]) == 0);
	ATF_REQUIRE_EQ(read(pip[0], &c, 1), 1);

	ATF_REQUIRE(close(fd) == 0);

	ATF_REQUIRE_EQ_MSG(child, waitpid(child, &status, WEXITED),
	    "waitpid: %s", strerror(errno));
	ATF_REQUIRE(WIFSIGNALED(status));
	ATF_REQUIRE_EQ(WTERMSIG(status), SIGKILL);
}

/*
 * In a child created by pdfork(2): drop the inherited descriptor, so
 * that the parent's close is the last one, become traced, signal the
 * tracer through readyfd, and stop.  The signal is needed because a
 * PD_NOWAITPID child is invisible to waitpid(2) until it is traced.
 */
static void
traceme_and_stop(int fd, int readyfd)
{
	char c = 0;

	close(fd);
	if (ptrace(PT_TRACE_ME, 0, NULL, 0) != 0)
		_exit(1);
	if (write(readyfd, &c, 1) != 1)
		_exit(2);
	close(readyfd);
	raise(SIGSTOP);
	for (;;)
		pause();
	_exit(0);
}

/*
 * Child traced by its reaper: the reaper closes the descriptor, detaches,
 * kills the child and collects it.
 */
ATF_TC_WITHOUT_HEAD(reaper_child_close_traced);
ATF_TC_BODY(reaper_child_close_traced, tc)
{
	pid_t child;
	int fd, pip[2], status;
	char c;

	ATF_REQUIRE_MSG(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == 0,
	    "PROC_REAP_ACQUIRE: %s", strerror(errno));
	ATF_REQUIRE_EQ(pipe(pip), 0);

	/* PD_DAEMON keeps the child alive over the close. */
	child = pdfork(&fd, PD_DAEMON | PD_NOWAITPID);
	ATF_REQUIRE_MSG(child >= 0, "pdfork: %s", strerror(errno));
	if (child == 0) {
		close(pip[0]);
		traceme_and_stop(fd, pip[1]);
	}
	ATF_REQUIRE(close(pip[1]) == 0);

	/* Do not wait for the traced stop before the child is traced. */
	ATF_REQUIRE_EQ(read(pip[0], &c, 1), 1);

	ATF_REQUIRE_EQ(child, waitpid(child, &status, 0));
	ATF_REQUIRE(WIFSTOPPED(status));

	ATF_REQUIRE(close(fd) == 0);
	ATF_REQUIRE_MSG(ptrace(PT_DETACH, child, (caddr_t)1, 0) == 0,
	    "PT_DETACH: %s", strerror(errno));

	ATF_REQUIRE(kill(child, SIGKILL) == 0);
	ATF_REQUIRE_EQ_MSG(child, waitpid(child, &status, WEXITED),
	    "waitpid: %s", strerror(errno));
	ATF_REQUIRE(WIFSIGNALED(status));
	ATF_REQUIRE_EQ(WTERMSIG(status), SIGKILL);
}

/*
 * Child traced by its reaper, which exits after closing the descriptor:
 * the child goes to the next reaper up, which must be able to collect it.
 */
ATF_TC_WITHOUT_HEAD(reaper_child_close_traced_exit);
ATF_TC_BODY(reaper_child_close_traced_exit, tc)
{
	pid_t child, helper;
	int fd, pip[2], rdy[2], status;
	char c;

	/* Inherit the helper's children when it exits. */
	ATF_REQUIRE_MSG(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == 0,
	    "PROC_REAP_ACQUIRE: %s", strerror(errno));
	ATF_REQUIRE_EQ(pipe(pip), 0);

	helper = fork();
	ATF_REQUIRE_MSG(helper >= 0, "fork: %s", strerror(errno));
	if (helper == 0) {
		close(pip[0]);
		if (procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) != 0)
			_exit(1);
		if (pipe(rdy) != 0)
			_exit(6);
		child = pdfork(&fd, PD_DAEMON | PD_NOWAITPID);
		if (child < 0)
			_exit(2);
		if (child == 0) {
			close(rdy[0]);
			traceme_and_stop(fd, rdy[1]);
		}
		close(rdy[1]);

		/* Do not wait for the traced stop before the child is traced. */
		if (read(rdy[0], &c, 1) != 1)
			_exit(7);
		if (waitpid(child, &status, 0) != child || !WIFSTOPPED(status))
			_exit(3);
		if (close(fd) != 0)
			_exit(4);
		if (write(pip[1], &child, sizeof(child)) != sizeof(child))
			_exit(5);
		/* Exit while still tracing the child. */
		_exit(0);
	}
	ATF_REQUIRE(close(pip[1]) == 0);

	ATF_REQUIRE_EQ(helper, waitpid(helper, &status, WEXITED));
	ATF_REQUIRE_MSG(WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "helper failed, status %#x", status);
	ATF_REQUIRE_EQ(read(pip[0], &child, sizeof(child)),
	    (ssize_t)sizeof(child));

	/*
	 * The debugger's exit killed the child, unless
	 * kern.kill_on_debugger_exit is turned off.
	 */
	(void)kill(child, SIGKILL);
	ATF_REQUIRE_EQ_MSG(child, waitpid(child, &status, WEXITED),
	    "waitpid: %s", strerror(errno));
	ATF_REQUIRE(WIFSIGNALED(status));
	ATF_REQUIRE_EQ(WTERMSIG(status), SIGKILL);
}

/*
 * Child traced by its parent, which is not its reaper.  The parent exits
 * with the descriptor still open, so its exit closes the descriptor and
 * then gives the child to the reaper, which must be able to collect it.
 */
ATF_TC_WITHOUT_HEAD(reaper_grandchild_close_traced_exit);
ATF_TC_BODY(reaper_grandchild_close_traced_exit, tc)
{
	pid_t child, helper;
	int fd, pip[2], rdy[2], status;
	char c;

	/* Become the reaper of the helper's child. */
	ATF_REQUIRE_MSG(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == 0,
	    "PROC_REAP_ACQUIRE: %s", strerror(errno));
	ATF_REQUIRE_EQ(pipe(pip), 0);

	helper = fork();
	ATF_REQUIRE_MSG(helper >= 0, "fork: %s", strerror(errno));
	if (helper == 0) {
		close(pip[0]);
		if (pipe(rdy) != 0)
			_exit(1);
		child = pdfork(&fd, PD_DAEMON | PD_NOWAITPID);
		if (child < 0)
			_exit(2);
		if (child == 0) {
			close(rdy[0]);
			traceme_and_stop(fd, rdy[1]);
		}
		close(rdy[1]);

		/* The child is invisible to waitpid(2) until traced. */
		if (read(rdy[0], &c, 1) != 1)
			_exit(3);
		if (waitpid(child, &status, 0) != child || !WIFSTOPPED(status))
			_exit(4);
		if (write(pip[1], &child, sizeof(child)) != sizeof(child))
			_exit(5);
		/* Exit with the descriptor open, still tracing the child. */
		_exit(0);
	}
	ATF_REQUIRE(close(pip[1]) == 0);

	ATF_REQUIRE_EQ(helper, waitpid(helper, &status, WEXITED));
	ATF_REQUIRE_MSG(WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "helper failed, status %#x", status);
	ATF_REQUIRE_EQ(read(pip[0], &child, sizeof(child)),
	    (ssize_t)sizeof(child));

	/*
	 * The debugger's exit killed the child, unless
	 * kern.kill_on_debugger_exit is turned off.
	 */
	(void)kill(child, SIGKILL);
	ATF_REQUIRE_EQ_MSG(child, waitpid(child, &status, WEXITED),
	    "waitpid: %s", strerror(errno));
	ATF_REQUIRE(WIFSIGNALED(status));
	ATF_REQUIRE_EQ(WTERMSIG(status), SIGKILL);
}

/*
 * Child traced by its parent, which is not its reaper.  The parent closes
 * the descriptor and kills the child.  As the debugger, it must be able to
 * wait for the child, which then goes to the reaper.
 */
ATF_TC_WITHOUT_HEAD(reaper_grandchild_close_traced_wait);
ATF_TC_BODY(reaper_grandchild_close_traced_wait, tc)
{
	pid_t child, helper;
	int fd, pip[2], rdy[2], status;
	char c;

	/* Become the reaper of the helper's child. */
	ATF_REQUIRE_MSG(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == 0,
	    "PROC_REAP_ACQUIRE: %s", strerror(errno));
	ATF_REQUIRE_EQ(pipe(pip), 0);

	helper = fork();
	ATF_REQUIRE_MSG(helper >= 0, "fork: %s", strerror(errno));
	if (helper == 0) {
		close(pip[0]);
		if (pipe(rdy) != 0)
			_exit(1);
		child = pdfork(&fd, PD_DAEMON | PD_NOWAITPID);
		if (child < 0)
			_exit(2);
		if (child == 0) {
			close(rdy[0]);
			traceme_and_stop(fd, rdy[1]);
		}
		close(rdy[1]);

		/* The child is invisible to waitpid(2) until traced. */
		if (read(rdy[0], &c, 1) != 1)
			_exit(3);
		if (waitpid(child, &status, 0) != child || !WIFSTOPPED(status))
			_exit(4);
		if (close(fd) != 0)
			_exit(5);
		/* A stopped tracee does not act on kill(2). */
		if (ptrace(PT_KILL, child, NULL, 0) != 0)
			_exit(6);
		if (waitpid(child, &status, 0) != child ||
		    !WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL)
			_exit(7);
		if (write(pip[1], &child, sizeof(child)) != sizeof(child))
			_exit(8);
		_exit(0);
	}
	ATF_REQUIRE(close(pip[1]) == 0);

	ATF_REQUIRE_EQ(helper, waitpid(helper, &status, WEXITED));
	ATF_REQUIRE_MSG(WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "helper failed, status %#x", status);
	ATF_REQUIRE_EQ(read(pip[0], &child, sizeof(child)),
	    (ssize_t)sizeof(child));

	/* The debugger's wait handed the zombie over to us. */
	ATF_REQUIRE_EQ_MSG(child, waitpid(child, &status, WEXITED),
	    "waitpid: %s", strerror(errno));
	ATF_REQUIRE(WIFSIGNALED(status));
	ATF_REQUIRE_EQ(WTERMSIG(status), SIGKILL);
}

/*
 * The following tests attach a debugger, which is not the parent, to a
 * PD_NOWAITPID child.  The child exits, and the parent closes the last
 * descriptor, before the debugger waits for the child.  The test names
 * give the order of the exit and the close.  In the "release" variants,
 * the parent is the reaper of the child until it closes the descriptor,
 * so the child gets the next reaper up while it sits at the debugger.
 * In the "reaped" variants, the parent stays the reaper and exits after
 * the close, and the child gets the next reaper up once the test process
 * reaps the parent.
 *
 * The child exits on its own instead of being killed: kill(2) only
 * stops a traced process for its debugger.
 */

#define	NWP_SUBREAPER	0x01	/* the parent is the reaper of the child */
#define	NWP_CLOSE_LIVE	0x02	/* the parent closes before the child exits */
#define	NWP_REAPED	0x04	/* the parent exits instead of the release */

/*
 * In a helper process: create a PD_NOWAITPID child, which exits once it
 * reads a byte from gofd, and report its pid through reportfd.  Once the
 * child exited, or with NWP_CLOSE_LIVE once a byte arrives on cmdfd, close
 * the descriptor, and report that through reportfd too.  Then exit with
 * NWP_REAPED, or otherwise only when cmdfd is closed, so that the helper
 * stays the real parent until the test is done.
 */
static void
nowaitpid_parent(int reportfd, int cmdfd, int gofd, int flags)
{
	pid_t child;
	ssize_t n;
	int fd, status;
	char c;

	if ((flags & NWP_SUBREAPER) != 0 &&
	    procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) != 0)
		_exit(6);
	/* PD_DAEMON keeps the child alive over the close. */
	child = pdfork(&fd, PD_NOWAITPID |
	    ((flags & NWP_CLOSE_LIVE) != 0 ? PD_DAEMON : 0));
	if (child < 0)
		_exit(1);
	if (child == 0) {
		/* Let the parent's close be the last one. */
		close(fd);
		/* Do not keep the pipes open if the helper fails. */
		close(reportfd);
		close(cmdfd);
		/* A non-transparent PT_ATTACH can interrupt the read. */
		do {
			n = read(gofd, &c, 1);
		} while (n == -1 && errno == EINTR);
		_exit(n == 1 ? 0 : 1);
	}
	if (write(reportfd, &child, sizeof(child)) != sizeof(child))
		_exit(2);

	if ((flags & NWP_CLOSE_LIVE) != 0) {
		if (read(cmdfd, &c, 1) != 1)
			_exit(3);
	} else {
		/* Unlike close(2), pdwait(2) leaves the zombie in place. */
		if (pdwait(fd, &status, WEXITED, NULL, NULL) == -1 ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			_exit(3);
	}
	if (close(fd) != 0)
		_exit(4);
	/*
	 * Pass the child to the next reaper up.  With NWP_REAPED, our
	 * reap does it.
	 */
	if ((flags & (NWP_SUBREAPER | NWP_REAPED)) == NWP_SUBREAPER &&
	    procctl(P_PID, getpid(), PROC_REAP_RELEASE, NULL) != 0)
		_exit(7);
	c = 0;
	if (write(reportfd, &c, 1) != 1)
		_exit(5);

	if ((flags & NWP_REAPED) == 0)
		(void)read(cmdfd, &c, 1);
	_exit(0);
}

/*
 * Create the pipes, and fork the helper which creates the child.  Return
 * the pid of the helper, and the pid of the child through *childp.
 */
static pid_t
fork_nowaitpid_parent(int rep[2], int cmd[2], int go[2], int flags,
    pid_t *childp)
{
	pid_t helper;

	ATF_REQUIRE_EQ(pipe(rep), 0);
	ATF_REQUIRE_EQ(pipe(cmd), 0);
	ATF_REQUIRE_EQ(pipe(go), 0);

	helper = fork();
	ATF_REQUIRE_MSG(helper >= 0, "fork: %s", strerror(errno));
	if (helper == 0) {
		close(rep[0]);
		close(cmd[1]);
		close(go[1]);
		nowaitpid_parent(rep[1], cmd[0], go[0], flags);
	}
	ATF_REQUIRE(close(rep[1]) == 0);
	ATF_REQUIRE(close(cmd[0]) == 0);
	ATF_REQUIRE(close(go[0]) == 0);
	ATF_REQUIRE_EQ_MSG(read(rep[0], childp, sizeof(*childp)),
	    (ssize_t)sizeof(*childp), "helper failed");
	return (helper);
}

/*
 * Reap the helper, which must have exited successfully.
 */
static void
reap_nowaitpid_parent(pid_t helper)
{
	int status;

	ATF_REQUIRE_EQ(helper, waitpid(helper, &status, WEXITED));
	ATF_REQUIRE_MSG(WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "helper failed, status %#x", status);
}

/*
 * Attach to the child, and let it continue.
 */
static bool
attach_child(pid_t child)
{
	int status;

	if (ptrace(PT_ATTACH, child, NULL, 0) != 0)
		return (false);
	if (waitpid(child, &status, 0) != child || !WIFSTOPPED(status))
		return (false);
	return (ptrace(PT_CONTINUE, child, (caddr_t)1, 0) == 0);
}

/*
 * Let the child exit, and have the helper close the descriptor, after the
 * exit or, with NWP_CLOSE_LIVE, before it.  With NWP_REAPED, reap the
 * helper right after the close.
 */
static void
exit_child_and_close(pid_t helper, int rep[2], int cmd[2], int go[2],
    int flags)
{
	char c;

	c = 0;
	if ((flags & NWP_CLOSE_LIVE) != 0)
		ATF_REQUIRE_EQ(write(cmd[1], &c, 1), 1);
	else
		ATF_REQUIRE_EQ(write(go[1], &c, 1), 1);
	ATF_REQUIRE_EQ_MSG(read(rep[0], &c, 1), 1, "helper failed");
	if ((flags & NWP_REAPED) != 0)
		reap_nowaitpid_parent(helper);
	if ((flags & NWP_CLOSE_LIVE) != 0)
		ATF_REQUIRE_EQ(write(go[1], &c, 1), 1);
}

/*
 * The debugger is neither the parent nor the reaper.  It must still be able
 * to wait for the child, which then goes to the reaper.
 */
static void
grandchild_attached_wait(int flags)
{
	struct {
		pid_t	pid;
		int	status;
		int	error;
	} res;
	pid_t child, debugger, helper;
	int cmd[2], dcmd[2], drep[2], go[2], rep[2], status;
	char c;

	/* Become the reaper of the helper's child. */
	ATF_REQUIRE_MSG(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == 0,
	    "PROC_REAP_ACQUIRE: %s", strerror(errno));
	helper = fork_nowaitpid_parent(rep, cmd, go, flags, &child);

	ATF_REQUIRE_EQ(pipe(drep), 0);
	ATF_REQUIRE_EQ(pipe(dcmd), 0);
	debugger = fork();
	ATF_REQUIRE_MSG(debugger >= 0, "fork: %s", strerror(errno));
	if (debugger == 0) {
		close(rep[0]);
		close(cmd[1]);
		close(go[1]);
		close(drep[0]);
		close(dcmd[1]);
		if (!attach_child(child))
			_exit(1);
		c = 0;
		if (write(drep[1], &c, 1) != 1)
			_exit(2);

		/* Do not wait before the parent closed the descriptor. */
		if (read(dcmd[0], &c, 1) != 1)
			_exit(3);
		res.pid = waitpid(child, &res.status, 0);
		res.error = errno;
		if (write(drep[1], &res, sizeof(res)) != sizeof(res))
			_exit(4);
		_exit(0);
	}
	ATF_REQUIRE(close(drep[1]) == 0);
	ATF_REQUIRE(close(dcmd[0]) == 0);

	ATF_REQUIRE_EQ_MSG(read(drep[0], &c, 1), 1, "debugger failed");
	exit_child_and_close(helper, rep, cmd, go, flags);

	c = 0;
	ATF_REQUIRE_EQ(write(dcmd[1], &c, 1), 1);
	ATF_REQUIRE_EQ_MSG(read(drep[0], &res, sizeof(res)),
	    (ssize_t)sizeof(res), "debugger failed");
	ATF_REQUIRE_EQ_MSG(child, res.pid, "debugger's waitpid: %s",
	    strerror(res.error));
	ATF_REQUIRE(WIFEXITED(res.status) && WEXITSTATUS(res.status) == 0);

	/* The debugger's wait handed the zombie over to us. */
	ATF_REQUIRE_EQ_MSG(child, waitpid(child, &status, WEXITED),
	    "waitpid: %s", strerror(errno));
	ATF_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	/* Reported is not enough, the zombie must be gone. */
	ATF_REQUIRE_ERRNO(ESRCH, kill(child, 0) == -1);

	ATF_REQUIRE_EQ(debugger, waitpid(debugger, &status, WEXITED));
	ATF_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	ATF_REQUIRE(close(cmd[1]) == 0);
	if ((flags & NWP_REAPED) == 0)
		reap_nowaitpid_parent(helper);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_exit_close_attached_wait);
ATF_TC_BODY(reaper_grandchild_exit_close_attached_wait, tc)
{
	grandchild_attached_wait(0);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_exit_close_release_attached_wait);
ATF_TC_BODY(reaper_grandchild_exit_close_release_attached_wait, tc)
{
	grandchild_attached_wait(NWP_SUBREAPER);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_close_release_exit_attached_wait);
ATF_TC_BODY(reaper_grandchild_close_release_exit_attached_wait, tc)
{
	grandchild_attached_wait(NWP_SUBREAPER | NWP_CLOSE_LIVE);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_exit_close_reaped_attached_wait);
ATF_TC_BODY(reaper_grandchild_exit_close_reaped_attached_wait, tc)
{
	grandchild_attached_wait(NWP_SUBREAPER | NWP_REAPED);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_close_reaped_exit_attached_wait);
ATF_TC_BODY(reaper_grandchild_close_reaped_exit_attached_wait, tc)
{
	grandchild_attached_wait(NWP_SUBREAPER | NWP_CLOSE_LIVE | NWP_REAPED);
}

/*
 * The reaper is the debugger.  It must be able to collect the child.
 */
static void
grandchild_reaper_attached(int flags)
{
	pid_t child, helper;
	int cmd[2], go[2], rep[2], status;

	/* Become the reaper of the helper's child. */
	ATF_REQUIRE_MSG(procctl(P_PID, getpid(), PROC_REAP_ACQUIRE, NULL) == 0,
	    "PROC_REAP_ACQUIRE: %s", strerror(errno));
	helper = fork_nowaitpid_parent(rep, cmd, go, flags, &child);

	ATF_REQUIRE_MSG(attach_child(child), "attach: %s", strerror(errno));
	/* Do not wait before the parent closed the descriptor. */
	exit_child_and_close(helper, rep, cmd, go, flags);

	ATF_REQUIRE_EQ_MSG(child, waitpid(child, &status, WEXITED),
	    "waitpid: %s", strerror(errno));
	ATF_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	/* Reported is not enough, the zombie must be gone. */
	ATF_REQUIRE_ERRNO(ESRCH, kill(child, 0) == -1);

	ATF_REQUIRE(close(cmd[1]) == 0);
	if ((flags & NWP_REAPED) == 0)
		reap_nowaitpid_parent(helper);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_exit_close_reaper_attached);
ATF_TC_BODY(reaper_grandchild_exit_close_reaper_attached, tc)
{
	grandchild_reaper_attached(0);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_exit_close_release_reaper_attached);
ATF_TC_BODY(reaper_grandchild_exit_close_release_reaper_attached, tc)
{
	grandchild_reaper_attached(NWP_SUBREAPER);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_close_release_exit_reaper_attached);
ATF_TC_BODY(reaper_grandchild_close_release_exit_reaper_attached, tc)
{
	grandchild_reaper_attached(NWP_SUBREAPER | NWP_CLOSE_LIVE);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_exit_close_reaped_reaper_attached);
ATF_TC_BODY(reaper_grandchild_exit_close_reaped_reaper_attached, tc)
{
	grandchild_reaper_attached(NWP_SUBREAPER | NWP_REAPED);
}

ATF_TC_WITHOUT_HEAD(reaper_grandchild_close_reaped_exit_reaper_attached);
ATF_TC_BODY(reaper_grandchild_close_reaped_exit_reaper_attached, tc)
{
	grandchild_reaper_attached(NWP_SUBREAPER | NWP_CLOSE_LIVE | NWP_REAPED);
}

static void
sigchld_handler(int sig __unused)
{
}

static long
rusage_usec(const struct rusage *ru)
{
	return (((long)ru->ru_utime.tv_sec + ru->ru_stime.tv_sec) * 1000000 +
	    ru->ru_utime.tv_usec + ru->ru_stime.tv_usec);
}

/*
 * The parent waits for its pdfork(2) child, and then another process, which
 * inherited the descriptor over fork(2), closes the last descriptor and so
 * reaps the zombie.  The child's SIGCHLD must be dequeued from the parent,
 * and the child's resource usage accounted to the parent, not to the closer.
 */
ATF_TC_WITHOUT_HEAD(pdfork_close_nonparent);
ATF_TC_BODY(pdfork_close_nonparent, tc)
{
	struct sigaction sa;
	struct rusage ru;
	sigset_t set;
	pid_t child, closer;
	int cmd[2], fd, rep[2], status;
	char c;

	/* Keep the child's SIGCHLD queued. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sigchld_handler;
	ATF_REQUIRE(sigaction(SIGCHLD, &sa, NULL) == 0);
	ATF_REQUIRE(sigemptyset(&set) == 0);
	ATF_REQUIRE(sigaddset(&set, SIGCHLD) == 0);
	ATF_REQUIRE(sigprocmask(SIG_BLOCK, &set, NULL) == 0);
	ATF_REQUIRE_EQ(pipe(rep), 0);
	ATF_REQUIRE_EQ(pipe(cmd), 0);

	child = pdfork(&fd, 0);
	ATF_REQUIRE_MSG(child >= 0, "pdfork: %s", strerror(errno));
	if (child == 0) {
		/* Let the closer's close be the last one. */
		close(fd);
		/* Use some CPU time, to be accounted to the parent. */
		do {
			if (getrusage(RUSAGE_SELF, &ru) != 0)
				_exit(1);
		} while (rusage_usec(&ru) < 200000);
		_exit(0);
	}

	closer = fork();
	ATF_REQUIRE_MSG(closer >= 0, "fork: %s", strerror(errno));
	if (closer == 0) {
		close(rep[0]);
		close(cmd[1]);
		if (read(cmd[0], &c, 1) != 1)
			_exit(1);
		if (close(fd) != 0)
			_exit(2);
		if (getrusage(RUSAGE_CHILDREN, &ru) != 0)
			_exit(3);
		if (write(rep[1], &ru, sizeof(ru)) != sizeof(ru))
			_exit(4);
		/* Do not signal the parent by exiting before told to. */
		(void)read(cmd[0], &c, 1);
		_exit(0);
	}
	ATF_REQUIRE(close(rep[1]) == 0);
	ATF_REQUIRE(close(cmd[0]) == 0);
	ATF_REQUIRE(close(fd) == 0);

	/* The descriptor of the closer keeps the zombie around. */
	ATF_REQUIRE_EQ_MSG(child, waitpid(child, &status, WEXITED),
	    "waitpid: %s", strerror(errno));
	ATF_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);

	c = 0;
	ATF_REQUIRE_EQ(write(cmd[1], &c, 1), 1);
	ATF_REQUIRE_EQ_MSG(read(rep[0], &ru, sizeof(ru)), (ssize_t)sizeof(ru),
	    "closer failed");
	ATF_REQUIRE_MSG(rusage_usec(&ru) < 100000,
	    "closer got %ld us of the child's usage", rusage_usec(&ru));

	ATF_REQUIRE(getrusage(RUSAGE_CHILDREN, &ru) == 0);
	ATF_REQUIRE_MSG(rusage_usec(&ru) >= 100000,
	    "parent got only %ld us of the child's usage", rusage_usec(&ru));
	ATF_REQUIRE(sigpending(&set) == 0);
	ATF_REQUIRE_MSG(sigismember(&set, SIGCHLD) == 0,
	    "SIGCHLD for the reaped child is still pending");

	ATF_REQUIRE(close(cmd[1]) == 0);
	ATF_REQUIRE_EQ(closer, waitpid(closer, &status, WEXITED));
	ATF_REQUIRE_MSG(WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "closer failed, status %#x", status);
}

/*
 * pddupfd(PD_DUPFD_ME) duplicates a file descriptor of the calling process.
 */
ATF_TC_WITHOUT_HEAD(pddupfd_me);
ATF_TC_BODY(pddupfd_me, tc)
{
	int fd, workfd;

	fd = open("/etc/passwd", O_RDONLY);
	ATF_REQUIRE(fd != -1);
	ATF_REQUIRE_EQ(lseek(fd, EXPECTED_OFFSET, SEEK_SET), EXPECTED_OFFSET);

	workfd = pddupfd(PD_DUPFD_ME, fd, 0);
	ATF_REQUIRE_MSG(workfd != -1, "pddupfd: %s", strerror(errno));
	ATF_REQUIRE(workfd != fd);
	ATF_REQUIRE_EQ(fcntl(workfd, F_GETFD), FD_CLOEXEC);

	/*
	 * The underlying file is shared, check that the seek offset
	 * is shared as well.
	 */
	ATF_REQUIRE_EQ(lseek(workfd, 0, SEEK_CUR), EXPECTED_OFFSET);
	ATF_REQUIRE_EQ(lseek(workfd, 0, SEEK_SET), 0);
	ATF_REQUIRE_EQ(lseek(fd, 0, SEEK_CUR), 0);

	ATF_REQUIRE(close(workfd) == 0);
	ATF_REQUIRE(close(fd) == 0);
	ATF_REQUIRE_ERRNO(EBADF, pddupfd(PD_DUPFD_ME, fd, 0) == -1);
}

/*
 * Check that efd references the same file as sb, is close-on-exec,
 * read-only, and has the limited capability rights.
 */
static void
check_executable_fd(int efd, const struct stat *sb)
{
	struct stat esb;
	cap_rights_t rights;
	char buf[SELFMAG];

	ATF_REQUIRE_FEATURE("security_capabilities");

	ATF_REQUIRE(fstat(efd, &esb) == 0);
	ATF_REQUIRE_EQ(esb.st_dev, sb->st_dev);
	ATF_REQUIRE_EQ(esb.st_ino, sb->st_ino);
	ATF_REQUIRE_EQ(fcntl(efd, F_GETFD), FD_CLOEXEC);

	ATF_REQUIRE(pread(efd, buf, sizeof(buf), 0) == sizeof(buf));
	ATF_REQUIRE(memcmp(buf, ELFMAG, SELFMAG) == 0);
	ATF_REQUIRE_ERRNO(ENOTCAPABLE, write(efd, buf, sizeof(buf)) == -1);

	ATF_REQUIRE(cap_rights_get(efd, &rights) == 0);
	ATF_REQUIRE(cap_rights_is_set(&rights, CAP_READ, CAP_FSTAT,
	    CAP_FEXECVE, CAP_MMAP_R, CAP_MMAP_X));
	ATF_REQUIRE(!cap_rights_is_set(&rights, CAP_WRITE));
}

/*
 * pddupfd(PD_DUPFD_EXECUTABLE) for the calling process returns the
 * test program binary.
 */
ATF_TC_WITHOUT_HEAD(pddupfd_executable_self);
ATF_TC_BODY(pddupfd_executable_self, tc)
{
	char path[PATH_MAX];
	struct stat sb;
	size_t len;
	int efd, mib[4];

	mib[0] = CTL_KERN;
	mib[1] = KERN_PROC;
	mib[2] = KERN_PROC_PATHNAME;
	mib[3] = -1;
	len = sizeof(path);
	ATF_REQUIRE(sysctl(mib, nitems(mib), path, &len, NULL, 0) == 0);
	ATF_REQUIRE(stat(path, &sb) == 0);

	efd = pddupfd(PD_DUPFD_ME, PD_DUPFD_EXECUTABLE, 0);
	ATF_REQUIRE_MSG(efd != -1, "pddupfd: %s", strerror(errno));
	check_executable_fd(efd, &sb);
	ATF_REQUIRE(close(efd) == 0);
}

/*
 * pddupfd(PD_DUPFD_EXECUTABLE) returns the executable of the target
 * process even after the binary was unlinked.
 */
ATF_TC_WITHOUT_HEAD(pddupfd_executable_unlinked);
ATF_TC_BODY(pddupfd_executable_unlinked, tc)
{
	struct __wrusage wu;
	struct __siginfo si;
	struct stat sb;
	char buf[4096];
	ssize_t n;
	pid_t child;
	int efd, fd, ifd, ofd, status;

	/* Make a private copy of a binary which can be unlinked. */
	ifd = open("/bin/sleep", O_RDONLY);
	ATF_REQUIRE(ifd != -1);
	ofd = open("sleep", O_WRONLY | O_CREAT | O_TRUNC, 0755);
	ATF_REQUIRE(ofd != -1);
	while ((n = read(ifd, buf, sizeof(buf))) > 0)
		ATF_REQUIRE(write(ofd, buf, n) == n);
	ATF_REQUIRE(n == 0);
	ATF_REQUIRE(close(ifd) == 0);
	ATF_REQUIRE(close(ofd) == 0);
	ATF_REQUIRE(stat("sleep", &sb) == 0);

	child = fork();
	ATF_REQUIRE(child != -1);
	if (child == 0) {
		execl("./sleep", "sleep", "60000", NULL);
		_exit(1);
	}

	fd = pdopenpid(child, 0);
	ATF_REQUIRE_MSG(fd != -1, "pdopenpid: %s", strerror(errno));

	/* Wait for the child to exec and start sleeping. */
	wait_for_naptime(child, "nanslp");
	ATF_REQUIRE(unlink("sleep") == 0);

	efd = pddupfd(fd, PD_DUPFD_EXECUTABLE, 0);
	ATF_REQUIRE_MSG(efd != -1, "pddupfd: %s", strerror(errno));
	check_executable_fd(efd, &sb);
	ATF_REQUIRE(fstat(efd, &sb) == 0);
	ATF_REQUIRE_EQ(sb.st_nlink, 0);
	ATF_REQUIRE(close(efd) == 0);

	ATF_REQUIRE(pdkill(fd, SIGKILL) == 0);
	ATF_REQUIRE(pdwait(fd, &status, WEXITED, &wu, &si) != -1);
	ATF_REQUIRE(WIFSIGNALED(status));
	ATF_REQUIRE(close(fd) == 0);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, pid_recycle);
	ATF_TP_ADD_TC(tp, poll_close_race);
	ATF_TP_ADD_TC(tp, poll_exit_wakeup);

	ATF_TP_ADD_TC(tp, pdopenpid_basic);
	ATF_TP_ADD_TC(tp, pdopenpid_cloexec);
	ATF_TP_ADD_TC(tp, pdopenpid_einval);
	ATF_TP_ADD_TC(tp, pdopenpid_emfile);
	ATF_TP_ADD_TC(tp, pdopenpid_esrch);
	ATF_TP_ADD_TC(tp, pdopenpid_child);
	ATF_TP_ADD_TC(tp, pdopenpid_capmode);
	ATF_TP_ADD_TC(tp, pdopenpid_pdfork_then_open);
	ATF_TP_ADD_TC(tp, pdopenpid_fork_then_open);
	ATF_TP_ADD_TC(tp, pdopenpid_close_one_of_two);
	ATF_TP_ADD_TC(tp, pdopenpid_open_twice);
	ATF_TP_ADD_TC(tp, pdopenpid_pdwait_only_one);
	ATF_TP_ADD_TC(tp, pdopenpid_self);
	ATF_TP_ADD_TC(tp, pdopenpid_exiting);
	ATF_TP_ADD_TC(tp, pdopenpid_no_wakeup);

	ATF_TP_ADD_TC(tp, pddupfd_basic);
	ATF_TP_ADD_TC(tp, pddupfd_me);
	ATF_TP_ADD_TC(tp, pddupfd_executable_self);
	ATF_TP_ADD_TC(tp, pddupfd_executable_unlinked);

	ATF_TP_ADD_TC(tp, reaper_child_close);
	ATF_TP_ADD_TC(tp, reaper_child_close_traced);
	ATF_TP_ADD_TC(tp, reaper_child_close_traced_exit);
	ATF_TP_ADD_TC(tp, reaper_grandchild_close_traced_exit);
	ATF_TP_ADD_TC(tp, reaper_grandchild_close_traced_wait);
	ATF_TP_ADD_TC(tp, reaper_grandchild_exit_close_attached_wait);
	ATF_TP_ADD_TC(tp, reaper_grandchild_exit_close_release_attached_wait);
	ATF_TP_ADD_TC(tp, reaper_grandchild_close_release_exit_attached_wait);
	ATF_TP_ADD_TC(tp, reaper_grandchild_exit_close_reaped_attached_wait);
	ATF_TP_ADD_TC(tp, reaper_grandchild_close_reaped_exit_attached_wait);
	ATF_TP_ADD_TC(tp, reaper_grandchild_exit_close_reaper_attached);
	ATF_TP_ADD_TC(tp, reaper_grandchild_exit_close_release_reaper_attached);
	ATF_TP_ADD_TC(tp, reaper_grandchild_close_release_exit_reaper_attached);
	ATF_TP_ADD_TC(tp, reaper_grandchild_exit_close_reaped_reaper_attached);
	ATF_TP_ADD_TC(tp, reaper_grandchild_close_reaped_exit_reaper_attached);

	ATF_TP_ADD_TC(tp, pdfork_close_nonparent);

	return (atf_no_error());
}
