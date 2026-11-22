/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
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

#include <sys/param.h>
#include <sys/capsicum.h>
#include <sys/procctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <atf-c.h>

#include "freebsd_test_suite/macros.h"

/*
 * Fork a child that waits until *wfdp is closed.  It serves as a
 * target that is not the calling process.
 */
static pid_t
spawn_target(int *wfdp)
{
	pid_t pid;
	int fds[2];
	char c;

	ATF_REQUIRE(pipe(fds) == 0);
	pid = fork();
	ATF_REQUIRE(pid != -1);
	if (pid == 0) {
		close(fds[1]);
		(void)read(fds[0], &c, 1);
		_exit(0);
	}
	close(fds[0]);
	*wfdp = fds[1];
	return (pid);
}

static void
reap_target(pid_t pid, int wfd)
{
	int status;

	ATF_REQUIRE(close(wfd) == 0);
	ATF_REQUIRE(waitpid(pid, &status, 0) == pid);
	ATF_REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/*
 * Status queries on the calling process work in capability mode, with
 * both the zero shortcut and the explicit process ID.
 */
ATF_TC_WITHOUT_HEAD(capmode_self_status);
ATF_TC_BODY(capmode_self_status, tc)
{
	pid_t ids[2];
	u_int i;
	int st;

	ATF_REQUIRE_FEATURE("security_capability_mode");
	ATF_REQUIRE(cap_enter() == 0);

	ids[0] = 0;
	ids[1] = getpid();
	for (i = 0; i < nitems(ids); i++) {
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_TRACE_STATUS,
		    &st) == 0);
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_TRAPCAP_STATUS,
		    &st) == 0);
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_PDEATHSIG_STATUS,
		    &st) == 0);
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_ASLR_STATUS,
		    &st) == 0);
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_PROTMAX_STATUS,
		    &st) == 0);
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_STACKGAP_STATUS,
		    &st) == 0);
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_NO_NEW_PRIVS_STATUS,
		    &st) == 0);
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_WXMAP_STATUS,
		    &st) == 0);
		ATF_REQUIRE(procctl(P_PID, ids[i], PROC_LOGSIGEXIT_STATUS,
		    &st) == 0);
	}
}

/*
 * Control requests on the calling process work in capability mode.
 */
ATF_TC_WITHOUT_HEAD(capmode_self_ctl);
ATF_TC_BODY(capmode_self_ctl, tc)
{
	int arg, st;

	ATF_REQUIRE_FEATURE("security_capability_mode");
	ATF_REQUIRE(cap_enter() == 0);

	arg = SIGUSR1;
	ATF_REQUIRE(procctl(P_PID, 0, PROC_PDEATHSIG_CTL, &arg) == 0);
	ATF_REQUIRE(procctl(P_PID, getpid(), PROC_PDEATHSIG_STATUS,
	    &st) == 0);
	ATF_REQUIRE_EQ(st, SIGUSR1);
	arg = 0;
	ATF_REQUIRE(procctl(P_PID, getpid(), PROC_PDEATHSIG_CTL, &arg) == 0);
	ATF_REQUIRE(procctl(P_PID, 0, PROC_PDEATHSIG_STATUS, &st) == 0);
	ATF_REQUIRE_EQ(st, 0);

	arg = PROC_TRAPCAP_CTL_ENABLE;
	ATF_REQUIRE(procctl(P_PID, 0, PROC_TRAPCAP_CTL, &arg) == 0);
	ATF_REQUIRE(procctl(P_PID, 0, PROC_TRAPCAP_STATUS, &st) == 0);
	ATF_REQUIRE_EQ(st, PROC_TRAPCAP_CTL_ENABLE);
	arg = PROC_TRAPCAP_CTL_DISABLE;
	ATF_REQUIRE(procctl(P_PID, getpid(), PROC_TRAPCAP_CTL, &arg) == 0);
	ATF_REQUIRE(procctl(P_PID, getpid(), PROC_TRAPCAP_STATUS, &st) == 0);
	ATF_REQUIRE_EQ(st, PROC_TRAPCAP_CTL_DISABLE);

	arg = PROC_NO_NEW_PRIVS_ENABLE;
	ATF_REQUIRE(procctl(P_PID, 0, PROC_NO_NEW_PRIVS_CTL, &arg) == 0);
	ATF_REQUIRE(procctl(P_PID, 0, PROC_NO_NEW_PRIVS_STATUS, &st) == 0);
	ATF_REQUIRE_EQ(st, PROC_NO_NEW_PRIVS_ENABLE);
}

/*
 * The reaper and OOM protection requests are refused in capability
 * mode even for the calling process.
 */
ATF_TC_WITHOUT_HEAD(capmode_self_denied);
ATF_TC_BODY(capmode_self_denied, tc)
{
	struct procctl_reaper_kill rk;
	struct procctl_reaper_pids rp;
	struct procctl_reaper_status rs;
	pid_t ids[2];
	u_int i;
	int flags;

	ATF_REQUIRE_FEATURE("security_capability_mode");
	ATF_REQUIRE(cap_enter() == 0);

	ids[0] = 0;
	ids[1] = getpid();
	for (i = 0; i < nitems(ids); i++) {
		flags = PPROT_SET;
		ATF_REQUIRE_ERRNO(ECAPMODE,
		    procctl(P_PID, ids[i], PROC_SPROTECT, &flags) == -1);
		ATF_REQUIRE_ERRNO(ECAPMODE,
		    procctl(P_PID, ids[i], PROC_REAP_ACQUIRE, NULL) == -1);
		ATF_REQUIRE_ERRNO(ECAPMODE,
		    procctl(P_PID, ids[i], PROC_REAP_RELEASE, NULL) == -1);
		ATF_REQUIRE_ERRNO(ECAPMODE,
		    procctl(P_PID, ids[i], PROC_REAP_STATUS, &rs) == -1);
		memset(&rp, 0, sizeof(rp));
		ATF_REQUIRE_ERRNO(ECAPMODE,
		    procctl(P_PID, ids[i], PROC_REAP_GETPIDS, &rp) == -1);
		/*
		 * Signal 0 is invalid for PROC_REAP_KILL, so the request
		 * cannot kill anything even if it were not refused.
		 */
		memset(&rk, 0, sizeof(rk));
		ATF_REQUIRE_ERRNO(ECAPMODE,
		    procctl(P_PID, ids[i], PROC_REAP_KILL, &rk) == -1);
	}
}

/*
 * Other processes and process groups cannot be targeted in capability
 * mode.
 */
ATF_TC_WITHOUT_HEAD(capmode_other_denied);
ATF_TC_BODY(capmode_other_denied, tc)
{
	pid_t pgid, pid;
	int st, wfd;

	ATF_REQUIRE_FEATURE("security_capability_mode");
	pid = spawn_target(&wfd);
	pgid = getpgrp();

	/* Outside capability mode, the target is reachable. */
	ATF_REQUIRE(procctl(P_PID, pid, PROC_TRACE_STATUS, &st) == 0);

	ATF_REQUIRE(cap_enter() == 0);
	ATF_REQUIRE_ERRNO(ECAPMODE,
	    procctl(P_PID, pid, PROC_TRACE_STATUS, &st) == -1);
	ATF_REQUIRE_ERRNO(ECAPMODE,
	    procctl(P_PID, pid, PROC_TRAPCAP_STATUS, &st) == -1);
	ATF_REQUIRE_ERRNO(ECAPMODE,
	    procctl(P_PID, getppid(), PROC_TRACE_STATUS, &st) == -1);
	ATF_REQUIRE_ERRNO(ECAPMODE,
	    procctl(P_PGID, pgid, PROC_TRACE_STATUS, &st) == -1);

	reap_target(pid, wfd);
}

/*
 * Machine-dependent requests are refused for other processes.  On
 * amd64 and powerpc64, the status requests work for the calling process.
 */
ATF_TC_WITHOUT_HEAD(capmode_md);
ATF_TC_BODY(capmode_md, tc)
{
	pid_t pid;
	int st, wfd;

	ATF_REQUIRE_FEATURE("security_capability_mode");
	pid = spawn_target(&wfd);
	ATF_REQUIRE(cap_enter() == 0);

	/* An invalid argument, should the request get through. */
	st = 0;
	ATF_REQUIRE_ERRNO(ECAPMODE,
	    procctl(P_PID, pid, PROC_PROCCTL_MD_MIN, &st) == -1);
#if defined(__amd64__) || defined(__powerpc64__)
	ATF_REQUIRE_ERRNO(ECAPMODE,
	    procctl(P_PID, pid, PROC_LA_STATUS, &st) == -1);
	ATF_REQUIRE(procctl(P_PID, 0, PROC_LA_STATUS, &st) == 0);
	ATF_REQUIRE(procctl(P_PID, getpid(), PROC_LA_STATUS, &st) == 0);
#endif
#ifdef __amd64__
	ATF_REQUIRE(procctl(P_PID, 0, PROC_KPTI_STATUS, &st) == 0);
#endif

	reap_target(pid, wfd);
}

static volatile sig_atomic_t trapped;

static void
sigtrap_handler(int sig __unused)
{
	trapped = 1;
}

/*
 * A refused request delivers SIGTRAP when PROC_TRAPCAP_CTL is enabled.
 */
ATF_TC_WITHOUT_HEAD(capmode_trapcap);
ATF_TC_BODY(capmode_trapcap, tc)
{
	struct sigaction sa;
	int arg, st;

	ATF_REQUIRE_FEATURE("security_capability_mode");
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sigtrap_handler;
	ATF_REQUIRE(sigemptyset(&sa.sa_mask) == 0);
	ATF_REQUIRE(sigaction(SIGTRAP, &sa, NULL) == 0);

	ATF_REQUIRE(cap_enter() == 0);
	arg = PROC_TRAPCAP_CTL_ENABLE;
	ATF_REQUIRE(procctl(P_PID, 0, PROC_TRAPCAP_CTL, &arg) == 0);
	ATF_REQUIRE_EQ(trapped, 0);
	ATF_REQUIRE_ERRNO(ECAPMODE,
	    procctl(P_PID, getppid(), PROC_TRACE_STATUS, &st) == -1);
	ATF_REQUIRE_EQ(trapped, 1);

	arg = PROC_TRAPCAP_CTL_DISABLE;
	ATF_REQUIRE(procctl(P_PID, 0, PROC_TRAPCAP_CTL, &arg) == 0);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, capmode_self_status);
	ATF_TP_ADD_TC(tp, capmode_self_ctl);
	ATF_TP_ADD_TC(tp, capmode_self_denied);
	ATF_TP_ADD_TC(tp, capmode_other_denied);
	ATF_TP_ADD_TC(tp, capmode_md);
	ATF_TP_ADD_TC(tp, capmode_trapcap);

	return (atf_no_error());
}
