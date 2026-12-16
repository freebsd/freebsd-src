/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * A stop requested while a thread sleeps uninterruptibly is acted upon
 * when the thread enters an interruptible sleep.  The thread must be
 * suspended there, and the sleep continue after SIGCONT, instead of
 * failing with EINTR.
 */

#include <sys/param.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/wait.h>

#include <atf-c.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#define	FILE_SIZE	(1024 * 1024)

static char buf[128 * 1024];

/*
 * Wait until the single-threaded process sleeps on wmesg.
 */
static void
wait_for_wmesg(pid_t pid, const char *wmesg)
{
	struct kinfo_proc kp;
	size_t len;
	int i, mib[4];

	mib[0] = CTL_KERN;
	mib[1] = KERN_PROC;
	mib[2] = KERN_PROC_PID;
	mib[3] = pid;
	for (i = 0; i < 10000; i++) {
		len = sizeof(kp);
		ATF_REQUIRE(sysctl(mib, nitems(mib), &kp, &len, NULL, 0) == 0);
		ATF_REQUIRE(kp.ki_stat != SZOMB);
		if (kp.ki_stat == SSLEEP &&
		    strncmp(kp.ki_wmesg, wmesg, WMESGLEN) == 0)
			return;
		usleep(1000);
	}
	atf_tc_fail("pid %d does not sleep on %s", pid, wmesg);
}

/*
 * sendfile(2) waits for the socket send I/O lock uninterruptibly.  Stop
 * the process while the lock is held by a writer waiting for buffer
 * space, then let the writer finish, so that sendfile(2) waits for the
 * space with the stop pending.
 */
ATF_TC_WITHOUT_HEAD(sendfile);
ATF_TC_BODY(sendfile, tc)
{
	ssize_t n;
	pid_t child, writer;
	int fd, s[2], status;

	fd = open("file", O_RDWR | O_CREAT | O_TRUNC, 0600);
	ATF_REQUIRE(fd >= 0);
	ATF_REQUIRE(ftruncate(fd, FILE_SIZE) == 0);
	ATF_REQUIRE(socketpair(PF_LOCAL, SOCK_STREAM, 0, s) == 0);

	while (send(s[0], buf, sizeof(buf), MSG_DONTWAIT) > 0)
		;
	ATF_REQUIRE(errno == EAGAIN);

	writer = fork();
	ATF_REQUIRE(writer >= 0);
	if (writer == 0)
		_exit(write(s[0], buf, 1) == 1 ? 0 : 1);
	wait_for_wmesg(writer, "sbwait");

	child = fork();
	ATF_REQUIRE(child >= 0);
	if (child == 0) {
		/* SIGTSTP is discarded for an orphaned process group. */
		if (setpgid(0, 0) != 0 ||
		    sendfile(fd, s[0], 0, 0, NULL, NULL, 0) != 0)
			_exit(errno);
		_exit(0);
	}
	wait_for_wmesg(child, "so_snd_sx");
	ATF_REQUIRE(kill(child, SIGTSTP) == 0);

	ATF_REQUIRE(read(s[1], buf, sizeof(buf)) > 0);
	ATF_REQUIRE(waitpid(child, &status, WUNTRACED) == child);
	ATF_REQUIRE(WIFSTOPPED(status));
	ATF_REQUIRE(kill(child, SIGCONT) == 0);

	ATF_REQUIRE(close(s[0]) == 0);
	while ((n = read(s[1], buf, sizeof(buf))) > 0)
		;
	ATF_REQUIRE(n == 0);

	ATF_REQUIRE(waitpid(writer, &status, 0) == writer);
	ATF_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	ATF_REQUIRE(waitpid(child, &status, 0) == child);
	ATF_REQUIRE(WIFEXITED(status));
	ATF_REQUIRE_MSG(WEXITSTATUS(status) == 0, "sendfile: %s",
	    strerror(WEXITSTATUS(status)));
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, sendfile);

	return (atf_no_error());
}
