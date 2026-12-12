/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2023 The FreeBSD Foundation
 *
 * This software was developed by Mark Johnston under sponsorship from
 * the FreeBSD Foundation.
 */

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <netinet/in.h>

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atf-c.h>

struct close_test_params {
	struct sockaddr_storage sa;
	size_t msglen;
	int count;
	int af, type, proto;
};

static void *
close_test_client(void *arg)
{
	struct close_test_params *p = arg;
	char *buf;
	size_t buflen;

	buflen = p->msglen + 1;
	buf = malloc(buflen);
	ATF_REQUIRE(buf != NULL);

	while (p->count-- > 0) {
		ssize_t n;
		int error, s;

		s = socket(p->af, p->type, p->proto);
		ATF_REQUIRE_MSG(s >= 0, "socket: %s", strerror(errno));

		error = connect(s, (struct sockaddr *)&p->sa, p->sa.ss_len);
		ATF_REQUIRE_MSG(error == 0, "connect: %s", strerror(errno));

		n = recv(s, buf, buflen, MSG_WAITALL);
		ATF_REQUIRE_MSG(n == (ssize_t)p->msglen,
		    "recv: got %zd expected %zd", n, (ssize_t)p->msglen);

		ATF_REQUIRE(close(s) == 0);
	}
	free(buf);

	return (NULL);
}

static void
close_test(struct sockaddr *sa, unsigned int count, int af, int type, int proto)
{
	struct close_test_params p;
	const char *msg;
	pthread_t t;
	size_t msglen;
	int error, s;

	s = socket(af, type, proto);
	ATF_REQUIRE_MSG(s >= 0, "socket %s", strerror(errno));

	ATF_REQUIRE_MSG(bind(s, sa, sa->sa_len) == 0,
	    "bind: %s", strerror(errno));
	ATF_REQUIRE_MSG(listen(s, 1) == 0,
	    "listen: %s", strerror(errno));
	ATF_REQUIRE_MSG(getsockname(s, sa, &(socklen_t){ sa->sa_len }) == 0,
	    "getsockname: %s", strerror(errno));

	msg = "hello bonjour";
	msglen = strlen(msg) + 1;
	p = (struct close_test_params){
		.count = count,
		.msglen = msglen,
		.af = af,
		.type = type,
		.proto = proto,
	};
	memcpy(&p.sa, sa, sa->sa_len);
	error = pthread_create(&t, NULL, close_test_client, &p);
	ATF_REQUIRE_MSG(error == 0, "pthread_create: %s", strerror(error));

	while (count-- > 0) {
		ssize_t n;
		int cs;

		cs = accept(s, NULL, NULL);
		ATF_REQUIRE_MSG(cs >= 0, "accept: %s", strerror(errno));

		n = send(cs, msg, msglen, 0);
		ATF_REQUIRE_MSG(n == (ssize_t)msglen,
		    "send: %s", strerror(errno));

		ATF_REQUIRE(close(cs) == 0);
	}

	ATF_REQUIRE(close(s) == 0);
	ATF_REQUIRE(pthread_join(t, NULL) == 0);
}

/*
 * Make sure that closing a connection kicks a MSG_WAITALL recv() out of the
 * syscall.  See bugzilla PR 212716.
 */
ATF_TC(close_tcp);
ATF_TC_HEAD(close_tcp, tc)
{
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(close_tcp, tc)
{
	struct sockaddr_in sin;

	sin = (struct sockaddr_in){
		.sin_len = sizeof(sin),
		.sin_family = AF_INET,
		.sin_addr = { htonl(INADDR_LOOPBACK) },
		.sin_port = htons(0),
	};
	close_test((struct sockaddr *)&sin, 1000, AF_INET, SOCK_STREAM,
	    IPPROTO_TCP);
}

/* A variant of the above test for UNIX domain stream sockets. */
ATF_TC(close_unix_stream);
ATF_TC_HEAD(close_unix_stream, tc)
{
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(close_unix_stream, tc)
{
	struct sockaddr_un sun;

	sun = (struct sockaddr_un){
		.sun_len = sizeof(sun),
		.sun_family = AF_UNIX,
		.sun_path = "socket_msg_waitall_unix",
	};
	close_test((struct sockaddr *)&sun, 1000, AF_UNIX, SOCK_STREAM, 0);
	ATF_REQUIRE_MSG(unlink(sun.sun_path) == 0,
	    "unlink: %s", strerror(errno));
}

/* A variant of the above test for UNIX domain seqpacket sockets. */
ATF_TC(close_unix_seqpacket);
ATF_TC_HEAD(close_unix_seqpacket, tc)
{
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(close_unix_seqpacket, tc)
{
	struct sockaddr_un sun;

	sun = (struct sockaddr_un){
		.sun_len = sizeof(sun),
		.sun_family = AF_UNIX,
		.sun_path = "socket_msg_waitall_unix",
	};
	close_test((struct sockaddr *)&sun, 1000, AF_UNIX, SOCK_SEQPACKET, 0);
	ATF_REQUIRE_MSG(unlink(sun.sun_path) == 0,
	    "unlink: %s", strerror(errno));
}

#define	PEEK_DATALEN	64

static void
peek_test_pair(int af, int sv[2])
{
	struct sockaddr_in sin;
	int s;

	if (af == AF_UNIX) {
		ATF_REQUIRE_MSG(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0,
		    "socketpair: %s", strerror(errno));
		return;
	}

	sin = (struct sockaddr_in){
		.sin_len = sizeof(sin),
		.sin_family = AF_INET,
		.sin_addr = { htonl(INADDR_LOOPBACK) },
		.sin_port = htons(0),
	};
	s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	ATF_REQUIRE_MSG(s >= 0, "socket: %s", strerror(errno));
	ATF_REQUIRE_MSG(bind(s, (struct sockaddr *)&sin, sizeof(sin)) == 0,
	    "bind: %s", strerror(errno));
	ATF_REQUIRE_MSG(listen(s, 1) == 0, "listen: %s", strerror(errno));
	ATF_REQUIRE_MSG(getsockname(s, (struct sockaddr *)&sin,
	    &(socklen_t){ sizeof(sin) }) == 0,
	    "getsockname: %s", strerror(errno));

	sv[0] = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	ATF_REQUIRE_MSG(sv[0] >= 0, "socket: %s", strerror(errno));
	ATF_REQUIRE_MSG(connect(sv[0], (struct sockaddr *)&sin,
	    sizeof(sin)) == 0, "connect: %s", strerror(errno));
	sv[1] = accept(s, NULL, NULL);
	ATF_REQUIRE_MSG(sv[1] >= 0, "accept: %s", strerror(errno));
	ATF_REQUIRE(close(s) == 0);
}

enum peek_test_mode {
	PEEK_MORE,	/* The rest of the request arrives later. */
	PEEK_EOF,	/* The sender shuts down. */
	PEEK_HIWAT,	/* More than sb_hiwat is buffered. */
};

struct peek_test_send {
	const unsigned char *data;
	size_t len;
	int s;
};

static void *
peek_test_sender(void *arg)
{
	struct peek_test_send *p = arg;
	ssize_t n;

	/* Let the peek find only the first part buffered. */
	usleep(100000);
	n = send(p->s, p->data, p->len, 0);
	ATF_REQUIRE_MSG(n == (ssize_t)p->len, "send: %s", strerror(errno));
	return (NULL);
}

/*
 * Peek with MSG_WAITALL for more than is buffered.  The peek must copy
 * the data out once, without repeating it to fill the buffer, and leave
 * it for the next recv().
 */
static void
peek_test(int af, enum peek_test_mode mode)
{
	unsigned char buf[4 * PEEK_DATALEN], data[4 * PEEK_DATALEN];
	struct peek_test_send p;
	struct pollfd pfd;
	struct timeval tv;
	pthread_t t;
	size_t sent;
	ssize_t n;
	int error, lowat, rcvbuf, sv[2];

	for (size_t i = 0; i < sizeof(data); i++)
		data[i] = i % 251 + 1;
	peek_test_pair(af, sv);

	/*
	 * Make the peek wait for the first part, and time out instead of
	 * hanging if it waits for more than arrives.
	 */
	lowat = PEEK_DATALEN;
	ATF_REQUIRE_MSG(setsockopt(sv[1], SOL_SOCKET, SO_RCVLOWAT, &lowat,
	    sizeof(lowat)) == 0, "setsockopt: %s", strerror(errno));
	tv = (struct timeval){ .tv_sec = 5 };
	ATF_REQUIRE_MSG(setsockopt(sv[1], SOL_SOCKET, SO_RCVTIMEO, &tv,
	    sizeof(tv)) == 0, "setsockopt: %s", strerror(errno));

	n = send(sv[0], data, PEEK_DATALEN, 0);
	ATF_REQUIRE_MSG(n == PEEK_DATALEN, "send: %s", strerror(errno));
	sent = PEEK_DATALEN;
	switch (mode) {
	case PEEK_MORE:
		p = (struct peek_test_send){
			.data = data + sent,
			.len = sizeof(data) - sent,
			.s = sv[0],
		};
		error = pthread_create(&t, NULL, peek_test_sender, &p);
		ATF_REQUIRE_MSG(error == 0, "pthread_create: %s",
		    strerror(error));
		sent = sizeof(data);
		break;
	case PEEK_EOF:
		ATF_REQUIRE_MSG(shutdown(sv[0], SHUT_WR) == 0,
		    "shutdown: %s", strerror(errno));
		break;
	case PEEK_HIWAT:
		/*
		 * Shrink sb_hiwat below what is buffered, instead of
		 * filling the buffer up to it.
		 */
		pfd = (struct pollfd){ .fd = sv[1], .events = POLLIN };
		ATF_REQUIRE_MSG(poll(&pfd, 1, 5000) == 1,
		    "poll: %s", strerror(errno));
		rcvbuf = PEEK_DATALEN / 2;
		ATF_REQUIRE_MSG(setsockopt(sv[1], SOL_SOCKET, SO_RCVBUF,
		    &rcvbuf, sizeof(rcvbuf)) == 0,
		    "setsockopt: %s", strerror(errno));
		break;
	}

	/*
	 * soreceive_stream() waits for the whole request or sb_hiwat
	 * bytes, the other receive paths return what is buffered.
	 */
	memset(buf, 0, sizeof(buf));
	n = recv(sv[1], buf, sizeof(buf), MSG_PEEK | MSG_WAITALL);
	ATF_REQUIRE_MSG(n >= PEEK_DATALEN && (size_t)n <= sent,
	    "recv peek: got %zd, sent %zu", n, sent);
	ATF_REQUIRE(memcmp(buf, data, (size_t)n) == 0);

	if (mode == PEEK_MORE)
		ATF_REQUIRE(pthread_join(t, NULL) == 0);
	memset(buf, 0, sizeof(buf));
	n = recv(sv[1], buf, sent, MSG_WAITALL);
	ATF_REQUIRE_MSG(n == (ssize_t)sent,
	    "recv: got %zd expected %zu", n, sent);
	ATF_REQUIRE(memcmp(buf, data, sent) == 0);
	if (mode == PEEK_EOF) {
		n = recv(sv[1], buf, sizeof(buf), 0);
		ATF_REQUIRE_MSG(n == 0, "recv at EOF: got %zd", n);
	}

	ATF_REQUIRE(close(sv[0]) == 0);
	ATF_REQUIRE(close(sv[1]) == 0);
}

/*
 * The TCP cases go through soreceive_stream() instead of
 * soreceive_generic() if the net.inet.tcp.soreceive_stream tunable is
 * set.
 */
ATF_TC(peek_tcp);
ATF_TC_HEAD(peek_tcp, tc)
{
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(peek_tcp, tc)
{
	peek_test(AF_INET, PEEK_MORE);
}

ATF_TC(peek_tcp_eof);
ATF_TC_HEAD(peek_tcp_eof, tc)
{
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(peek_tcp_eof, tc)
{
	peek_test(AF_INET, PEEK_EOF);
}

ATF_TC(peek_tcp_hiwat);
ATF_TC_HEAD(peek_tcp_hiwat, tc)
{
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(peek_tcp_hiwat, tc)
{
	peek_test(AF_INET, PEEK_HIWAT);
}

ATF_TC(peek_unix_stream);
ATF_TC_HEAD(peek_unix_stream, tc)
{
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(peek_unix_stream, tc)
{
	peek_test(AF_UNIX, PEEK_MORE);
}

ATF_TC(peek_unix_stream_eof);
ATF_TC_HEAD(peek_unix_stream_eof, tc)
{
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(peek_unix_stream_eof, tc)
{
	peek_test(AF_UNIX, PEEK_EOF);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, close_tcp);
	ATF_TP_ADD_TC(tp, close_unix_stream);
	ATF_TP_ADD_TC(tp, close_unix_seqpacket);
	ATF_TP_ADD_TC(tp, peek_tcp);
	ATF_TP_ADD_TC(tp, peek_tcp_eof);
	ATF_TP_ADD_TC(tp, peek_tcp_hiwat);
	ATF_TP_ADD_TC(tp, peek_unix_stream);
	ATF_TP_ADD_TC(tp, peek_unix_stream_eof);

	return (atf_no_error());
}
