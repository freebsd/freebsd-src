/*-
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * This software was developed by Konstantin Belousov <kib@FreeBSD.org>
 * under sponsorship from the FreeBSD Foundation.
 */

/*
 * poll(2) must not report a kqueue as readable when its queued knotes
 * have no events that kevent(2) would return.
 */

#include <sys/types.h>
#include <sys/event.h>

#include <atf-c.h>
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

static void
kq_change(int kq, uintptr_t ident, short filter, u_short flags, u_int fflags)
{
	struct kevent kev;

	EV_SET(&kev, ident, filter, flags, fflags, 0, NULL);
	ATF_REQUIRE_MSG(kevent(kq, &kev, 1, NULL, 0, NULL) == 0,
	    "kevent: %s", strerror(errno));
}

static int
kq_get(int kq, struct kevent *kev)
{
	struct timespec ts;
	int n;

	ts.tv_sec = 0;
	ts.tv_nsec = 0;
	n = kevent(kq, NULL, 0, kev, 1, &ts);
	ATF_REQUIRE_MSG(n != -1, "kevent: %s", strerror(errno));
	return (n);
}

static void
kq_poll(int kq, bool readable)
{
	struct pollfd pfd;
	int n;

	pfd.fd = kq;
	pfd.events = POLLIN;
	pfd.revents = 0;
	n = poll(&pfd, 1, 0);
	ATF_REQUIRE_MSG(n != -1, "poll: %s", strerror(errno));
	if (readable) {
		ATF_REQUIRE_MSG(n == 1 && pfd.revents == POLLIN,
		    "kqueue with an event is not readable, revents %#x",
		    pfd.revents);
	} else {
		ATF_REQUIRE_MSG(n == 0,
		    "kqueue without events is readable, revents %#x",
		    pfd.revents);
	}
}

ATF_TC_WITHOUT_HEAD(user_clear);
ATF_TC_BODY(user_clear, tc)
{
	struct kevent kev;
	int kq;

	kq = kqueue();
	ATF_REQUIRE(kq != -1);
	kq_change(kq, 1, EVFILT_USER, EV_ADD | EV_CLEAR, 0);
	kq_change(kq, 1, EVFILT_USER, 0, NOTE_TRIGGER);
	kq_poll(kq, true);

	/* Reset the triggered event, the knote stays queued. */
	kq_change(kq, 1, EVFILT_USER, EV_CLEAR, 0);
	kq_poll(kq, false);
	ATF_REQUIRE_EQ(0, kq_get(kq, &kev));

	/* poll(2) leaves the event to kevent(2). */
	kq_change(kq, 1, EVFILT_USER, 0, NOTE_TRIGGER);
	kq_poll(kq, true);
	ATF_REQUIRE_EQ(1, kq_get(kq, &kev));
	ATF_REQUIRE(kev.ident == 1 && kev.filter == EVFILT_USER);
	kq_poll(kq, false);

	ATF_REQUIRE(close(kq) == 0);
}

ATF_TC_WITHOUT_HEAD(user_dispatch);
ATF_TC_BODY(user_dispatch, tc)
{
	struct kevent kev;
	int kq;

	kq = kqueue();
	ATF_REQUIRE(kq != -1);
	kq_change(kq, 1, EVFILT_USER, EV_ADD | EV_DISPATCH, 0);
	kq_change(kq, 1, EVFILT_USER, 0, NOTE_TRIGGER);

	/* Only kevent(2) disables the knote. */
	kq_poll(kq, true);
	ATF_REQUIRE_EQ(1, kq_get(kq, &kev));
	ATF_REQUIRE(kev.ident == 1 && kev.filter == EVFILT_USER);
	kq_poll(kq, false);

	ATF_REQUIRE(close(kq) == 0);
}

ATF_TC_WITHOUT_HEAD(user_oneshot);
ATF_TC_BODY(user_oneshot, tc)
{
	struct kevent kev;
	int kq;

	kq = kqueue();
	ATF_REQUIRE(kq != -1);
	kq_change(kq, 1, EVFILT_USER, EV_ADD | EV_ONESHOT, 0);
	kq_change(kq, 1, EVFILT_USER, 0, NOTE_TRIGGER);

	/* Only kevent(2) drops the knote. */
	kq_poll(kq, true);
	ATF_REQUIRE_EQ(1, kq_get(kq, &kev));
	ATF_REQUIRE(kev.ident == 1 && kev.filter == EVFILT_USER);
	kq_poll(kq, false);

	ATF_REQUIRE(close(kq) == 0);
}

ATF_TC_WITHOUT_HEAD(user_disable);
ATF_TC_BODY(user_disable, tc)
{
	struct kevent kev;
	int kq;

	kq = kqueue();
	ATF_REQUIRE(kq != -1);
	kq_change(kq, 1, EVFILT_USER, EV_ADD, 0);
	kq_change(kq, 1, EVFILT_USER, 0, NOTE_TRIGGER);
	kq_poll(kq, true);

	/* Disable the knote with the event, it stays queued. */
	kq_change(kq, 1, EVFILT_USER, EV_DISABLE, 0);
	kq_poll(kq, false);
	ATF_REQUIRE_EQ(0, kq_get(kq, &kev));

	/* The event is reported again after the knote is enabled. */
	kq_change(kq, 1, EVFILT_USER, EV_ENABLE, 0);
	kq_poll(kq, true);
	ATF_REQUIRE_EQ(1, kq_get(kq, &kev));
	ATF_REQUIRE(kev.ident == 1 && kev.filter == EVFILT_USER);

	ATF_REQUIRE(close(kq) == 0);
}

ATF_TC_WITHOUT_HEAD(pipe_drained);
ATF_TC_BODY(pipe_drained, tc)
{
	struct kevent kev;
	int kq, p[2];
	char c;

	ATF_REQUIRE(pipe(p) == 0);
	kq = kqueue();
	ATF_REQUIRE(kq != -1);
	kq_change(kq, p[0], EVFILT_READ, EV_ADD, 0);
	kq_poll(kq, false);

	c = 'x';
	ATF_REQUIRE(write(p[1], &c, 1) == 1);
	kq_poll(kq, true);

	/* Drain the pipe, the knote stays queued. */
	ATF_REQUIRE(read(p[0], &c, 1) == 1);
	kq_poll(kq, false);
	ATF_REQUIRE_EQ(0, kq_get(kq, &kev));

	ATF_REQUIRE(write(p[1], &c, 1) == 1);
	kq_poll(kq, true);
	ATF_REQUIRE_EQ(1, kq_get(kq, &kev));
	ATF_REQUIRE(kev.ident == (uintptr_t)p[0] && kev.filter == EVFILT_READ);
	ATF_REQUIRE_EQ(1, kev.data);

	ATF_REQUIRE(close(kq) == 0);
	ATF_REQUIRE(close(p[0]) == 0);
	ATF_REQUIRE(close(p[1]) == 0);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, user_clear);
	ATF_TP_ADD_TC(tp, user_dispatch);
	ATF_TP_ADD_TC(tp, user_oneshot);
	ATF_TP_ADD_TC(tp, user_disable);
	ATF_TP_ADD_TC(tp, pipe_drained);

	return (atf_no_error());
}
