/*
 * Copyright (c) 2026 Maxim Konovalov <maxim@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Tests for the checks IP_FW_XADD applies to new rules.  The rules are
 * built from raw instructions, since ipfw(8) never generates most of
 * them.
 */

#include <sys/param.h>
#include <sys/socket.h>

#include <net/if.h>
#include <netinet/in.h>
#include <netinet/ip_fw.h>

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atf-c.h>

#define	RULENUM		100

/* Returns an instruction header as a 32-bit command word. */
static uint32_t
insn(int opcode, int len, int arg1)
{
	ipfw_insn cmd;
	uint32_t w;

	memset(&cmd, 0, sizeof(cmd));
	cmd.opcode = opcode;
	cmd.len = len;
	cmd.arg1 = arg1;
	memcpy(&w, &cmd, sizeof(w));
	return (w);
}

static void
del_rule(int s)
{
	ipfw_range_header rh;

	memset(&rh, 0, sizeof(rh));
	rh.opheader.opcode = IP_FW_XDEL;
	rh.opheader.version = IP_FW3_OPVER;
	rh.range.head.type = IPFW_TLV_RANGE;
	rh.range.head.length = sizeof(rh.range);
	rh.range.flags = IPFW_RCFLAG_RANGE;
	rh.range.start_rule = RULENUM;
	rh.range.end_rule = RULENUM;
	ATF_CHECK_MSG(setsockopt(s, IPPROTO_IP, IP_FW3, &rh, sizeof(rh)) == 0,
	    "IP_FW_XDEL: %s", strerror(errno));
}

/*
 * Adds rule RULENUM made of the ncmd command words in cmd, with the
 * action at act_ofs.  An accepted rule is deleted again.  Returns 0 or
 * the errno value from IP_FW_XADD.
 */
static int
add_rule(uint16_t act_ofs, const uint32_t *cmd, size_t ncmd)
{
	ip_fw3_opheader *op3;
	ipfw_obj_ctlv *ctlv;
	struct ip_fw_rule *r;
	size_t len, rlen;
	char *buf;
	int error, s;

	rlen = roundup2(sizeof(*r) + (ncmd - 1) * sizeof(uint32_t),
	    sizeof(uint64_t));
	len = sizeof(*op3) + sizeof(*ctlv) + rlen;
	buf = calloc(1, len);
	ATF_REQUIRE(buf != NULL);

	op3 = (ip_fw3_opheader *)(void *)buf;
	op3->opcode = IP_FW_XADD;
	op3->version = IP_FW3_OPVER;

	ctlv = (ipfw_obj_ctlv *)(void *)(op3 + 1);
	ctlv->head.type = IPFW_TLV_RULE_LIST;
	ctlv->head.length = sizeof(*ctlv) + rlen;
	ctlv->count = 1;
	r = (struct ip_fw_rule *)(void *)(ctlv + 1);
	r->rulenum = RULENUM;
	r->act_ofs = act_ofs;
	r->cmd_len = ncmd;
	memcpy((char *)r + offsetof(struct ip_fw_rule, cmd), cmd,
	    ncmd * sizeof(uint32_t));

	s = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
	ATF_REQUIRE_MSG(s >= 0, "socket: %s", strerror(errno));
	error = 0;
	if (setsockopt(s, IPPROTO_IP, IP_FW3, buf, len) != 0)
		error = errno;
	else
		del_rule(s);
	close(s);
	free(buf);
	return (error);
}

#define	CHECK_ADD(expect, act_ofs, cmd) do {				\
	int _error = add_rule((act_ofs), (cmd), nitems(cmd));		\
	ATF_CHECK_EQ_MSG((expect), _error, "expected %d, got %d",	\
	    (expect), _error);						\
} while (0)

ATF_TC(skipto_range);
ATF_TC_HEAD(skipto_range, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "skipto targets above the default rule number are rejected");
	atf_tc_set_md_var(tc, "require.user", "root");
	atf_tc_set_md_var(tc, "require.kmods", "ipfw");
}
ATF_TC_BODY(skipto_range, tc)
{
	uint32_t cmd[2];

	cmd[0] = insn(O_SKIPTO, F_INSN_SIZE(ipfw_insn_u32), 0);
	cmd[1] = IPFW_DEFAULT_RULE;
	CHECK_ADD(0, 0, cmd);
	cmd[1] = IPFW_DEFAULT_RULE + 1;
	CHECK_ADD(EINVAL, 0, cmd);
	cmd[1] = INT32_MAX + 1U;
	CHECK_ADD(EINVAL, 0, cmd);
	cmd[1] = UINT32_MAX;
	CHECK_ADD(EINVAL, 0, cmd);

	/* F_NOT does not exempt skipto, only "return". */
	cmd[0] = insn(O_SKIPTO, F_INSN_SIZE(ipfw_insn_u32) | F_NOT, 0);
	cmd[1] = UINT32_MAX;
	CHECK_ADD(EINVAL, 0, cmd);
}

ATF_TC(call_range);
ATF_TC_HEAD(call_range, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "call targets above the default rule number are rejected");
	atf_tc_set_md_var(tc, "require.user", "root");
	atf_tc_set_md_var(tc, "require.kmods", "ipfw");
}
ATF_TC_BODY(call_range, tc)
{
	uint32_t cmd[2];

	cmd[0] = insn(O_CALLRETURN, F_INSN_SIZE(ipfw_insn_u32), 0);
	cmd[1] = IPFW_DEFAULT_RULE;
	CHECK_ADD(0, 0, cmd);
	cmd[1] = IPFW_DEFAULT_RULE + 1;
	CHECK_ADD(EINVAL, 0, cmd);
	cmd[1] = INT32_MAX + 1U;
	CHECK_ADD(EINVAL, 0, cmd);
	cmd[1] = UINT32_MAX;
	CHECK_ADD(EINVAL, 0, cmd);

	/* "return" carries no rule number, so its value is not checked. */
	cmd[0] = insn(O_CALLRETURN, F_INSN_SIZE(ipfw_insn_u32) | F_NOT,
	    RETURN_NEXT_RULENUM);
	cmd[1] = UINT32_MAX;
	CHECK_ADD(0, 0, cmd);
}

ATF_TC(setmark_value);
ATF_TC_HEAD(setmark_value, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "setmark takes any 32-bit value, not a rule number");
	atf_tc_set_md_var(tc, "require.user", "root");
	atf_tc_set_md_var(tc, "require.kmods", "ipfw");
}
ATF_TC_BODY(setmark_value, tc)
{
	uint32_t cmd[2];

	cmd[0] = insn(O_SETMARK, F_INSN_SIZE(ipfw_insn_u32), 0);
	cmd[1] = IPFW_DEFAULT_RULE + 1;
	CHECK_ADD(0, 0, cmd);
	cmd[1] = UINT32_MAX;
	CHECK_ADD(0, 0, cmd);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, skipto_range);
	ATF_TP_ADD_TC(tp, call_range);
	ATF_TP_ADD_TC(tp, setmark_value);

	return (atf_no_error());
}
