/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Maxim Konovalov <maxim@FreeBSD.org>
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

/*
 * Checks of IP_FW_NAT44_XCONFIG requests.
 */

#include <sys/param.h>
#include <sys/socket.h>

#include <net/if.h>
#include <netinet/in.h>
#include <netinet/ip_fw.h>
#include <arpa/inet.h>

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <atf-c.h>

#define	NAT_KMODS	"ipfw ipfw_nat"

struct req {
	char	*buf;
	size_t	len;
	struct nat44_cfg_nat *ucfg;
};

static int
fw_socket(void)
{
	int s;

	s = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
	ATF_REQUIRE_MSG(s >= 0, "socket: %s", strerror(errno));
	return (s);
}

static void
fill_oh(ipfw_obj_header *oh, uint16_t op, const char *name)
{
	oh->opheader.opcode = op;
	oh->opheader.version = IP_FW3_OPVER;
	oh->ntlv.head.type = IPFW_TLV_EACTION_NAME(1);
	oh->ntlv.head.length = sizeof(oh->ntlv);
	oh->ntlv.idx = 1;
	strlcpy(oh->ntlv.name, name, sizeof(oh->ntlv.name));
}

/* Start an XCONFIG request for the instance, with room for extra bytes. */
static void
req_init(struct req *rq, const char *name, uint32_t redir_cnt, size_t extra)
{
	ipfw_obj_header *oh;

	rq->len = sizeof(*oh) + sizeof(*rq->ucfg);
	rq->buf = calloc(1, rq->len + extra);
	ATF_REQUIRE(rq->buf != NULL);
	oh = (ipfw_obj_header *)(void *)rq->buf;
	fill_oh(oh, IP_FW_NAT44_XCONFIG, name);
	rq->ucfg = (struct nat44_cfg_nat *)(oh + 1);
	strlcpy(rq->ucfg->name, name, sizeof(rq->ucfg->name));
	rq->ucfg->redir_cnt = redir_cnt;
}

/* Append a redirect_addr redir that claims spool_cnt spool entries. */
static void
req_add_redir(struct req *rq, uint16_t spool_cnt)
{
	struct nat44_cfg_redir *r;

	r = (struct nat44_cfg_redir *)(void *)(rq->buf + rq->len);
	r->mode = NAT44_REDIR_ADDR;
	inet_pton(AF_INET, "192.0.2.1", &r->laddr);
	inet_pton(AF_INET, "198.51.100.1", &r->paddr);
	r->spool_cnt = spool_cnt;
	rq->len += sizeof(*r);
}

/* Append one spool entry. */
static void
req_add_spool(struct req *rq, const char *addr, uint16_t port)
{
	struct nat44_cfg_spool *sp;

	sp = (struct nat44_cfg_spool *)(void *)(rq->buf + rq->len);
	inet_pton(AF_INET, addr, &sp->addr);
	sp->port = port;
	rq->len += sizeof(*sp);
}

/* Send the request; return 0 or errno. */
static int
req_send(int s, struct req *rq)
{
	int rv;

	rv = setsockopt(s, IPPROTO_IP, IP_FW3, rq->buf, rq->len);
	free(rq->buf);
	rq->buf = NULL;
	return (rv == 0 ? 0 : errno);
}

static void
nat_destroy(int s, const char *name)
{
	ipfw_obj_header oh;

	memset(&oh, 0, sizeof(oh));
	fill_oh(&oh, IP_FW_NAT44_DESTROY, name);
	(void)setsockopt(s, IPPROTO_IP, IP_FW3, &oh, sizeof(oh));
}

static void
nat_head(atf_tc_t *tc, const char *descr)
{
	atf_tc_set_md_var(tc, "descr", descr);
	atf_tc_set_md_var(tc, "require.user", "root");
	atf_tc_set_md_var(tc, "require.kmods", NAT_KMODS);
}

ATF_TC(spool_missing);
ATF_TC_HEAD(spool_missing, tc)
{
	nat_head(tc, "A redir whose spool entries are not in the request "
	    "is rejected");
}
ATF_TC_BODY(spool_missing, tc)
{
	struct req rq;
	int error, s;

	s = fw_socket();
	req_init(&rq, "101", 1, sizeof(struct nat44_cfg_redir));
	req_add_redir(&rq, 16);
	error = req_send(s, &rq);
	nat_destroy(s, "101");
	ATF_CHECK_EQ_MSG(EINVAL, error, "XCONFIG returned %d (%s)", error,
	    strerror(error));
}

ATF_TC(spool_short);
ATF_TC_HEAD(spool_short, tc)
{
	nat_head(tc, "A request one spool entry short of the last redir "
	    "is rejected");
}
ATF_TC_BODY(spool_short, tc)
{
	struct req rq;
	int error, s;

	s = fw_socket();
	req_init(&rq, "102", 2, 2 * sizeof(struct nat44_cfg_redir) +
	    2 * sizeof(struct nat44_cfg_spool));
	req_add_redir(&rq, 1);
	req_add_spool(&rq, "192.0.2.10", 0);
	req_add_redir(&rq, 2);
	req_add_spool(&rq, "192.0.2.20", 0);
	error = req_send(s, &rq);
	nat_destroy(s, "102");
	ATF_CHECK_EQ_MSG(EINVAL, error, "XCONFIG returned %d (%s)", error,
	    strerror(error));
}

ATF_TC(redir_cnt_overflow);
ATF_TC_HEAD(redir_cnt_overflow, tc)
{
	nat_head(tc, "A redir_cnt that wraps the request size computation "
	    "on 32-bit platforms is rejected");
}
ATF_TC_BODY(redir_cnt_overflow, tc)
{
	struct req rq;
	int error, s;

	s = fw_socket();
	/* 0x08000000 * sizeof(struct nat44_cfg_redir) == 2^32 */
	req_init(&rq, "103", 0x08000000, sizeof(struct nat44_cfg_redir));
	req_add_redir(&rq, 0);
	error = req_send(s, &rq);
	nat_destroy(s, "103");
	ATF_CHECK_EQ_MSG(EINVAL, error, "XCONFIG returned %d (%s)", error,
	    strerror(error));
}

/* Configure the instance with one redirect_addr redir and two servers. */
static void
nat_config_lsnat(int s, const char *name)
{
	struct req rq;
	int error;

	req_init(&rq, name, 1, sizeof(struct nat44_cfg_redir) +
	    2 * sizeof(struct nat44_cfg_spool));
	req_add_redir(&rq, 2);
	req_add_spool(&rq, "192.0.2.10", 0);
	req_add_spool(&rq, "192.0.2.11", 0);
	error = req_send(s, &rq);
	ATF_REQUIRE_EQ_MSG(0, error, "XCONFIG returned %d (%s)", error,
	    strerror(error));
}

/* Read the instance back and check it is what nat_config_lsnat() set. */
static void
nat_check_lsnat(int s, const char *name)
{
	struct nat44_cfg_nat *ucfg;
	struct nat44_cfg_redir *r;
	struct nat44_cfg_spool *sp;
	ipfw_obj_header *oh;
	socklen_t sz;
	char *buf;
	in_addr_t a1, a2;
	int seen;

	/* Room for more than expected, so that extra entries show up. */
	sz = sizeof(*oh) + sizeof(*ucfg) + 4 * sizeof(*r) + 8 * sizeof(*sp);
	buf = calloc(1, sz);
	ATF_REQUIRE(buf != NULL);
	oh = (ipfw_obj_header *)(void *)buf;
	fill_oh(oh, IP_FW_NAT44_XGETCONFIG, name);
	ucfg = (struct nat44_cfg_nat *)(oh + 1);
	strlcpy(ucfg->name, name, sizeof(ucfg->name));
	ATF_REQUIRE_MSG(getsockopt(s, IPPROTO_IP, IP_FW3, buf, &sz) == 0,
	    "XGETCONFIG: %s", strerror(errno));

	r = (struct nat44_cfg_redir *)(ucfg + 1);
	sp = (struct nat44_cfg_spool *)(r + 1);
	ATF_REQUIRE_EQ(1, ucfg->redir_cnt);
	ATF_CHECK_EQ(sizeof(*oh) + sizeof(*ucfg) + sizeof(*r) +
	    2 * sizeof(*sp), ucfg->size);
	ATF_REQUIRE_EQ(2, r->spool_cnt);
	/* The kernel keeps spool entries in reverse order. */
	a1 = inet_addr("192.0.2.10");
	a2 = inet_addr("192.0.2.11");
	seen = 0;
	for (int i = 0; i < 2; i++) {
		if (sp[i].addr.s_addr == a1)
			seen |= 1;
		else if (sp[i].addr.s_addr == a2)
			seen |= 2;
	}
	ATF_CHECK_EQ_MSG(3, seen, "spool entries did not round-trip");
	free(buf);
}

ATF_TC(spool_roundtrip);
ATF_TC_HEAD(spool_roundtrip, tc)
{
	nat_head(tc, "A complete LSNAT redir is accepted and read back "
	    "unchanged");
}
ATF_TC_BODY(spool_roundtrip, tc)
{
	int s;

	s = fw_socket();
	nat_config_lsnat(s, "104");
	nat_check_lsnat(s, "104");
	nat_destroy(s, "104");
}

ATF_TC(reject_keeps_config);
ATF_TC_HEAD(reject_keeps_config, tc)
{
	nat_head(tc, "A truncated request for an existing instance is "
	    "rejected and leaves its configuration unchanged");
}
ATF_TC_BODY(reject_keeps_config, tc)
{
	struct req rq;
	int error, s;

	s = fw_socket();
	nat_config_lsnat(s, "105");

	/* The last of two spool entries is missing. */
	req_init(&rq, "105", 1, sizeof(struct nat44_cfg_redir) +
	    sizeof(struct nat44_cfg_spool));
	req_add_redir(&rq, 2);
	req_add_spool(&rq, "192.0.2.20", 0);
	error = req_send(s, &rq);
	ATF_CHECK_EQ_MSG(EINVAL, error, "XCONFIG returned %d (%s)", error,
	    strerror(error));

	/* The second redir, after the first one's spool, is one byte short. */
	req_init(&rq, "105", 2, 2 * sizeof(struct nat44_cfg_redir) +
	    sizeof(struct nat44_cfg_spool));
	req_add_redir(&rq, 1);
	req_add_spool(&rq, "192.0.2.20", 0);
	req_add_redir(&rq, 0);
	rq.len--;
	error = req_send(s, &rq);
	ATF_CHECK_EQ_MSG(EINVAL, error, "XCONFIG returned %d (%s)", error,
	    strerror(error));

	nat_check_lsnat(s, "105");
	nat_destroy(s, "105");
}

/* Read the instance back; check its size and return its redir_cnt. */
static uint32_t
nat_redir_cnt(int s, const char *name)
{
	struct nat44_cfg_nat *ucfg;
	ipfw_obj_header *oh;
	socklen_t sz;
	char *buf;
	uint32_t cnt;

	sz = sizeof(*oh) + sizeof(*ucfg) + 4 * sizeof(struct nat44_cfg_redir);
	buf = calloc(1, sz);
	ATF_REQUIRE(buf != NULL);
	oh = (ipfw_obj_header *)(void *)buf;
	fill_oh(oh, IP_FW_NAT44_XGETCONFIG, name);
	ucfg = (struct nat44_cfg_nat *)(oh + 1);
	strlcpy(ucfg->name, name, sizeof(ucfg->name));
	ATF_REQUIRE_MSG(getsockopt(s, IPPROTO_IP, IP_FW3, buf, &sz) == 0,
	    "XGETCONFIG: %s", strerror(errno));
	cnt = ucfg->redir_cnt;
	ATF_CHECK_EQ_MSG(sizeof(*oh) + sizeof(*ucfg) +
	    cnt * sizeof(struct nat44_cfg_redir), ucfg->size,
	    "%u redirs in a reply of %u bytes", cnt, ucfg->size);
	free(buf);
	return (cnt);
}

ATF_TC(bad_redir_reported);
ATF_TC_HEAD(bad_redir_reported, tc)
{
	nat_head(tc, "A redir that cannot be set up is reported, and the "
	    "instance counts only the redirs ahead of it");
}
ATF_TC_BODY(bad_redir_reported, tc)
{
	struct nat44_cfg_redir *r;
	struct req rq;
	int error, s;

	s = fw_socket();
	/* A redirect_addr, then a redirect_port without ports. */
	req_init(&rq, "106", 2, 2 * sizeof(struct nat44_cfg_redir));
	req_add_redir(&rq, 0);
	r = (struct nat44_cfg_redir *)(void *)(rq.buf + rq.len);
	req_add_redir(&rq, 0);
	r->mode = NAT44_REDIR_PORT;
	r->pport_cnt = 0;
	error = req_send(s, &rq);
	ATF_CHECK_EQ_MSG(EINVAL, error, "XCONFIG returned %d (%s)", error,
	    strerror(error));
	ATF_CHECK_EQ(1, nat_redir_cnt(s, "106"));
	nat_destroy(s, "106");
}

/* Configure the instance with one redir of the given mode and protocol. */
static int
nat_config_proto(int s, const char *name, uint16_t mode, uint32_t proto)
{
	struct nat44_cfg_redir *r;
	struct req rq;

	req_init(&rq, name, 1, sizeof(struct nat44_cfg_redir));
	r = (struct nat44_cfg_redir *)(void *)(rq.buf + rq.len);
	req_add_redir(&rq, 0);
	r->mode = mode;
	r->proto = proto;
	if (mode == NAT44_REDIR_PORT) {
		r->lport = 80;
		r->pport = 8080;
		r->pport_cnt = 1;
		r->rport_cnt = 1;
	}
	return (req_send(s, &rq));
}

/* Read the instance back and return the protocol of its only redir. */
static uint32_t
nat_redir_proto(int s, const char *name)
{
	struct nat44_cfg_nat *ucfg;
	struct nat44_cfg_redir *r;
	ipfw_obj_header *oh;
	socklen_t sz;
	char *buf;
	uint32_t proto;

	sz = sizeof(*oh) + sizeof(*ucfg) + sizeof(*r);
	buf = calloc(1, sz);
	ATF_REQUIRE(buf != NULL);
	oh = (ipfw_obj_header *)(void *)buf;
	fill_oh(oh, IP_FW_NAT44_XGETCONFIG, name);
	ucfg = (struct nat44_cfg_nat *)(oh + 1);
	strlcpy(ucfg->name, name, sizeof(ucfg->name));
	ATF_REQUIRE_MSG(getsockopt(s, IPPROTO_IP, IP_FW3, buf, &sz) == 0,
	    "XGETCONFIG: %s", strerror(errno));
	ATF_REQUIRE_EQ(1, ucfg->redir_cnt);
	r = (struct nat44_cfg_redir *)(ucfg + 1);
	proto = r->proto;
	free(buf);
	return (proto);
}

/*
 * Configure a redir with each protocol: those in good[] must be accepted
 * and read back unchanged, those in bad[] rejected.
 */
static void
check_redir_proto(const char *name, uint16_t mode, const uint32_t *good,
    size_t ngood, const uint32_t *bad, size_t nbad)
{
	size_t i;
	int error, s;

	s = fw_socket();
	for (i = 0; i < ngood; i++) {
		error = nat_config_proto(s, name, mode, good[i]);
		ATF_CHECK_EQ_MSG(0, error, "proto %u: XCONFIG returned %d (%s)",
		    good[i], error, strerror(error));
		if (error == 0)
			ATF_CHECK_EQ_MSG(good[i], nat_redir_proto(s, name),
			    "proto %u was not read back", good[i]);
	}
	for (i = 0; i < nbad; i++) {
		error = nat_config_proto(s, name, mode, bad[i]);
		ATF_CHECK_EQ_MSG(EINVAL, error,
		    "proto %u: XCONFIG returned %d (%s)", bad[i], error,
		    strerror(error));
	}
	nat_destroy(s, name);
}

ATF_TC(redir_port_proto);
ATF_TC_HEAD(redir_port_proto, tc)
{
	nat_head(tc, "A redirect_port for a protocol above 255 is refused");
}
ATF_TC_BODY(redir_port_proto, tc)
{
	const uint32_t good[] = { IPPROTO_TCP, IPPROTO_UDP, IPPROTO_SCTP };
	const uint32_t bad[] = { IPPROTO_TCP + 256, IPPROTO_UDP + 256,
	    IPPROTO_SCTP + 256, IPPROTO_TCP + 65536 };

	check_redir_proto("107", NAT44_REDIR_PORT, good, nitems(good), bad,
	    nitems(bad));
}

ATF_TC(redir_proto_proto);
ATF_TC_HEAD(redir_proto_proto, tc)
{
	nat_head(tc, "A redirect_proto is accepted for protocol numbers "
	    "below 256 only");
}
ATF_TC_BODY(redir_proto_proto, tc)
{
	const uint32_t good[] = { IPPROTO_GRE, IPPROTO_ESP, 255 };
	const uint32_t bad[] = { 256, IPPROTO_GRE + 256, UINT32_MAX };

	check_redir_proto("108", NAT44_REDIR_PROTO, good, nitems(good), bad,
	    nitems(bad));
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, spool_missing);
	ATF_TP_ADD_TC(tp, spool_short);
	ATF_TP_ADD_TC(tp, redir_cnt_overflow);
	ATF_TP_ADD_TC(tp, spool_roundtrip);
	ATF_TP_ADD_TC(tp, reject_keeps_config);
	ATF_TP_ADD_TC(tp, bad_redir_reported);
	ATF_TP_ADD_TC(tp, redir_port_proto);
	ATF_TP_ADD_TC(tp, redir_proto_proto);

	return (atf_no_error());
}
