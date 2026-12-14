/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2023,2026 Chelsio Communications, Inc.
 * Written by: John Baldwin <jhb@FreeBSD.org>
 */

#include <errno.h>
#include <inttypes.h>
#include <libnvmf.h>
#include <netdb.h>
#include <stdlib.h>
#include <atf-c.h>

#include "nvmft_subr.h"

static void
nvmf_init_sqe(void *sqe, uint8_t opcode)
{
	struct nvme_command *cmd = sqe;

	memset(cmd, 0, sizeof(*cmd));
	cmd->opc = opcode;
}

static void
nvmf_init_fabrics_sqe(void *sqe, uint8_t fctype)
{
	struct nvmf_capsule_cmd *cmd = sqe;

	nvmf_init_sqe(sqe, NVME_OPC_FABRICS_COMMANDS);
	cmd->fctype = fctype;
}

static void
init_connect_cmd(const atf_tc_t *tc, uint16_t qid, uint32_t sqsize,
    struct nvmf_fabric_connect_cmd *cmd)
{
	nvmf_init_fabrics_sqe(cmd, NVMF_FABRIC_COMMAND_CONNECT);
	cmd->recfmt = htole16(0);
	cmd->qid = htole16(qid);

	cmd->sqsize = htole16(sqsize - 1);
	if (!atf_tc_get_config_var_as_bool_wd(tc, "nvmft.flow_control", false))
		cmd->cattr |= NVMF_CONNECT_ATTR_DISABLE_SQ_FC;
}

static void
init_connect_data(const atf_tc_t *tc, uint16_t cntlid, const uint8_t hostid[16],
    const char *hostnqn, struct nvmf_fabric_connect_data *data)
{
	memset(data, 0, sizeof(*data));
	memcpy(data->hostid, hostid, sizeof(data->hostid));
	data->cntlid = htole16(cntlid);
	strlcpy(data->subnqn, atf_tc_get_config_var(tc, "nvmft.nqn"),
	    sizeof(data->subnqn));
	strlcpy(data->hostnqn, hostnqn, sizeof(data->hostnqn));
}

static void
manual_connect(struct nvmf_qpair *qp, const struct nvmf_fabric_connect_cmd *cmd,
    const struct nvmf_fabric_connect_data *data,
    struct nvmf_fabric_connect_rsp *rsp)
{
	struct nvmf_capsule *cc, *rc;
	int error;

	cc = nvmf_allocate_command(qp, cmd);
	if (cc == NULL)
		atf_tc_fail("Failed to allocate command capsule: %s",
		    strerror(errno));

	error = nvmf_capsule_append_data(cc, __DECONST(void *, data),
	    sizeof(*data), true);
	if (error != 0)
		atf_tc_fail("Failed to append data to CONNECT capsule: %s",
		    strerror(error));

	error = nvmf_transmit_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit CONNECT capsule: %s",
		    strerror(errno));

	error = nvmf_receive_capsule(qp, &rc);
	if (error != 0)
		atf_tc_fail("Failed to receive CONNECT response: %s",
		    strerror(error));

	memcpy(rsp, nvmf_capsule_cqe(rc), sizeof(*rsp));
	nvmf_free_capsule(rc);
}

/*
 * Test that an I/O queue with a byte-swapped queue ID that is
 * out-of-bounds is correctly rejected.
 */
ATF_TC(invalid_qid);
ATF_TC_HEAD(invalid_qid, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_qid, tc)
{
	struct nvme_controller_data cdata;
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin, *io;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	struct addrinfo *ai, *list;
	int error, queues;
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, &ai, &list);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));

	error = nvmf_host_identify_controller(admin, &cdata);
	if (error != 0)
		atf_tc_fail("Failed to fetch controller data: %s",
		    strerror(error));
	nvmf_update_assocation(na, &cdata);

	error = nvmf_host_request_queues(admin, 1, &queues);
	if (error != 0)
		atf_tc_fail("Failed to request I/O queues: %s",
		    strerror(error));

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = false;
	qparams.tcp.fd = open_socket_ai(ai);
	freeaddrinfo(list);

	/*
	 * Manually construct queue pair and send CONNECT command to
	 * verify error from controller.
	 */
	io = nvmf_allocate_qpair(na, &qparams);
	if (io == NULL)
		atf_tc_fail("Failed to create I/O queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 0x100, NVME_MIN_IO_ENTRIES, &cmd);
	init_connect_data(tc, nvmf_cntlid(admin), hostid, hostnqn, &data);
	manual_connect(io, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 0);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_cmd, qid));

	nvmf_free_qpair(io);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(invalid_connect_recfmt);
ATF_TC_HEAD(invalid_connect_recfmt, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_connect_recfmt, tc)
{
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = nvmf_allocate_qpair(na, &qparams);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 0, NVMF_MIN_ADMIN_MAX_SQ_SIZE, &cmd);
	cmd.recfmt = htole16(1);

	init_connect_data(tc, parse_cntlid(tc), hostid, hostnqn, &data);
	manual_connect(admin, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) ==
	    NVMF_FABRIC_SC_INCOMPATIBLE_FORMAT);

	nvmf_free_qpair(admin);
}

static void
invalid_admin_sqsize(const atf_tc_t *tc, uint32_t sqsize)
{
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = nvmf_allocate_qpair(na, &qparams);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 0, sqsize, &cmd);
	init_connect_data(tc, parse_cntlid(tc), hostid, hostnqn, &data);
	manual_connect(admin, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 0);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_cmd, sqsize));

	nvmf_free_qpair(admin);
}

ATF_TC(admin_sqsize_small);
ATF_TC_HEAD(admin_sqsize_small, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(admin_sqsize_small, tc)
{
	invalid_admin_sqsize(tc, NVME_MIN_ADMIN_ENTRIES - 1);
}

ATF_TC(admin_sqsize_large);
ATF_TC_HEAD(admin_sqsize_large, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(admin_sqsize_large, tc)
{
	invalid_admin_sqsize(tc, NVME_MAX_ADMIN_ENTRIES + 1);
}

ATF_TC(io_sqsize_small);
ATF_TC_HEAD(io_sqsize_small, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(io_sqsize_small, tc)
{
	struct nvme_controller_data cdata;
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin, *io;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	struct addrinfo *ai, *list;
	int error, queues;
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, &ai, &list);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));

	error = nvmf_host_identify_controller(admin, &cdata);
	if (error != 0)
		atf_tc_fail("Failed to fetch controller data: %s",
		    strerror(error));
	nvmf_update_assocation(na, &cdata);

	error = nvmf_host_request_queues(admin, 1, &queues);
	if (error != 0)
		atf_tc_fail("Failed to request I/O queues: %s",
		    strerror(error));

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = false;
	qparams.tcp.fd = open_socket_ai(ai);
	freeaddrinfo(list);

	io = nvmf_allocate_qpair(na, &qparams);
	if (io == NULL)
		atf_tc_fail("Failed to create I/O queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 1, NVME_MIN_IO_ENTRIES - 1, &cmd);
	init_connect_data(tc, nvmf_cntlid(admin), hostid, hostnqn, &data);
	manual_connect(io, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 0);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_cmd, sqsize));

	nvmf_free_qpair(io);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(invalid_connect_attr_admin);
ATF_TC_HEAD(invalid_connect_attr_admin, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_connect_attr_admin, tc)
{
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = nvmf_allocate_qpair(na, &qparams);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 0, NVMF_MIN_ADMIN_MAX_SQ_SIZE, &cmd);

	/* Admin queues require a priority class of 0. */
	cmd.cattr |= 0x1;

	init_connect_data(tc, parse_cntlid(tc), hostid, hostnqn, &data);
	manual_connect(admin, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 0);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_cmd, cattr));

	nvmf_free_qpair(admin);
}

ATF_TC(invalid_connect_attr_io);
ATF_TC_HEAD(invalid_connect_attr_io, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_connect_attr_io, tc)
{
	struct nvme_controller_data cdata;
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin, *io;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	struct addrinfo *ai, *list;
	int error, queues;
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, &ai, &list);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));

	error = nvmf_host_identify_controller(admin, &cdata);
	if (error != 0)
		atf_tc_fail("Failed to fetch controller data: %s",
		    strerror(error));
	nvmf_update_assocation(na, &cdata);

	error = nvmf_host_request_queues(admin, 1, &queues);
	if (error != 0)
		atf_tc_fail("Failed to request I/O queues: %s",
		    strerror(error));

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = false;
	qparams.tcp.fd = open_socket_ai(ai);
	freeaddrinfo(list);

	/*
	 * Manually construct queue pair and send CONNECT command to
	 * verify error from controller.
	 */
	io = nvmf_allocate_qpair(na, &qparams);
	if (io == NULL)
		atf_tc_fail("Failed to create I/O queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 1, NVME_MIN_IO_ENTRIES, &cmd);

	/* Set a reserved bit in CATTR. */
	cmd.cattr |= 0x10;

	init_connect_data(tc, nvmf_cntlid(admin), hostid, hostnqn, &data);
	manual_connect(io, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 0);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_cmd, cattr));

	nvmf_free_qpair(io);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(io_kato_nonzero);
ATF_TC_HEAD(io_kato_nonzero, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(io_kato_nonzero, tc)
{
	struct nvme_controller_data cdata;
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin, *io;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	struct addrinfo *ai, *list;
	int error, queues;
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, &ai, &list);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));

	error = nvmf_host_identify_controller(admin, &cdata);
	if (error != 0)
		atf_tc_fail("Failed to fetch controller data: %s",
		    strerror(error));
	nvmf_update_assocation(na, &cdata);

	error = nvmf_host_request_queues(admin, 1, &queues);
	if (error != 0)
		atf_tc_fail("Failed to request I/O queues: %s",
		    strerror(error));

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = false;
	qparams.tcp.fd = open_socket_ai(ai);
	freeaddrinfo(list);

	io = nvmf_allocate_qpair(na, &qparams);
	if (io == NULL)
		atf_tc_fail("Failed to create I/O queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 1, NVME_MIN_IO_ENTRIES, &cmd);
	init_connect_data(tc, nvmf_cntlid(admin), hostid, hostnqn, &data);

	cmd.kato = htole32(NVMF_KATO_DEFAULT);

	manual_connect(io, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 0);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_cmd, kato));

	nvmf_free_qpair(io);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(invalid_connect_hostid);
ATF_TC_HEAD(invalid_connect_hostid, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_connect_hostid, tc)
{
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = nvmf_allocate_qpair(na, &qparams);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 0, NVMF_MIN_ADMIN_MAX_SQ_SIZE, &cmd);
	init_connect_data(tc, parse_cntlid(tc), hostid, hostnqn, &data);

	/* Zero the hostid. */
	memset(data.hostid, 0, sizeof(data.hostid));

	manual_connect(admin, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 1);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_data, hostid));

	nvmf_free_qpair(admin);
}

ATF_TC(invalid_connect_subnqn);
ATF_TC_HEAD(invalid_connect_subnqn, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_connect_subnqn, tc)
{
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = nvmf_allocate_qpair(na, &qparams);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 0, NVMF_MIN_ADMIN_MAX_SQ_SIZE, &cmd);
	init_connect_data(tc, parse_cntlid(tc), hostid, hostnqn, &data);

	/* Replace the SubNQN with one that is not null terminated. */
	memset(data.subnqn, 'a', sizeof(data.subnqn));

	manual_connect(admin, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 1);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_data, subnqn));

	nvmf_free_qpair(admin);
}

ATF_TC(unconfigured_connect_subnqn);
ATF_TC_HEAD(unconfigured_connect_subnqn, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(unconfigured_connect_subnqn, tc)
{
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = nvmf_allocate_qpair(na, &qparams);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 0, NVMF_MIN_ADMIN_MAX_SQ_SIZE, &cmd);
	init_connect_data(tc, parse_cntlid(tc), hostid, hostnqn, &data);

	/*
	 * Replace the SubNQN with one that is not enabled.
	 *
	 * NB: The strncpy() is on purpose to zero the rest of the
	 * array to ensure the previous value is fully replaced.
	 */
	strncpy(data.subnqn, "nqn.1994-09.org.freebsd:nonexistent",
	    sizeof(data.subnqn));

	manual_connect(admin, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 1);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_data, subnqn));

	nvmf_free_qpair(admin);
}

ATF_TC(invalid_connect_hostnqn);
ATF_TC_HEAD(invalid_connect_hostnqn, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_connect_hostnqn, tc)
{
	struct nvmf_fabric_connect_cmd cmd;
	struct nvmf_fabric_connect_data data;
	struct nvmf_fabric_connect_rsp rsp;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = nvmf_allocate_qpair(na, &qparams);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	init_connect_cmd(tc, 0, NVMF_MIN_ADMIN_MAX_SQ_SIZE, &cmd);
	init_connect_data(tc, parse_cntlid(tc), hostid, hostnqn, &data);

	/* Replace the HostNQN with one that is not null terminated. */
	memset(data.hostnqn, 'a', sizeof(data.hostnqn));

	manual_connect(admin, &cmd, &data, &rsp);

	status = le16toh(rsp.status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVMF_FABRIC_SC_INVALID_PARAM);
	ATF_REQUIRE(rsp.status_code_specific.invalid.iattr == 1);
	ATF_REQUIRE(rsp.status_code_specific.invalid.ipo ==
	    offsetof(struct nvmf_fabric_connect_data, hostnqn));

	nvmf_free_qpair(admin);
}

static struct nvmf_qpair *
connect_admin_only(const atf_tc_t *tc)
{
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	return (admin);
}

/* Fetch the HIP log page with a given offset and length. */
static uint16_t
fetch_log_page(struct nvmf_qpair *qp, uint8_t page, uint64_t offset,
    uint32_t numd, void *buf, size_t len)
{
	struct nvme_command cmd;
	const struct nvme_completion *cpl;
	struct nvmf_capsule *cc, *rc;
	int error;
	uint16_t status;

	nvmf_init_sqe(&cmd, NVME_OPC_GET_LOG_PAGE);
	cmd.cdw10 = htole32(numd << 16 | page);
	cmd.cdw11 = htole32(numd >> 16);
	cmd.cdw12 = htole32(offset);
	cmd.cdw13 = htole32(offset >> 32);

	cc = nvmf_allocate_command(qp, &cmd);
	if (cc == NULL)
		atf_tc_fail("failed to allocate command: %s",
		    strerror(errno));

	error = nvmf_capsule_append_data(cc, buf, len, false);
	if (error != 0) {
		nvmf_free_capsule(cc);
		atf_tc_fail("failed to append data buffer to command: %s",
		    strerror(error));
	}

	error = nvmf_host_transmit_command(cc);
	if (error != 0) {
		nvmf_free_capsule(cc);
		atf_tc_fail("failed to transmit command: %s", strerror(error));
	}

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("failed to receive response: %s", strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	nvmf_free_capsule(rc);
	return (status);
}

static void
fetch_hip_log_page_test(const atf_tc_t *tc, uint64_t offset, uint32_t numd,
    bool should_fail)
{
	struct nvmf_qpair *admin;
	char *buf;
	size_t len;
	uint16_t status;

	admin = connect_admin_only(tc);

	len = (numd + 1) * 4;
	buf = malloc(len);

	status = fetch_log_page(admin, NVME_LOG_HEALTH_INFORMATION, offset,
	    numd, buf, len);
	if (should_fail) {
		ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_GENERIC);
		ATF_REQUIRE(NVME_STATUS_GET_SC(status) ==
		    NVME_SC_INVALID_FIELD);
	} else {
		ATF_REQUIRE(status == 0);
	}

	free(buf);
	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

#define	LEN_TO_NUMD(len)	((len) / 4 - 1)

/*
 * Test various offsets and lengths for fetching a log page.
 */
ATF_TC(fetch_hip);
ATF_TC_HEAD(fetch_hip, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip, tc)
{
	fetch_hip_log_page_test(tc, 0,
	    LEN_TO_NUMD(sizeof(struct nvme_health_information_page)), false);
}

ATF_TC(fetch_hip_short);
ATF_TC_HEAD(fetch_hip_short, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_short, tc)
{
	fetch_hip_log_page_test(tc, 0,
	    LEN_TO_NUMD(sizeof(struct nvme_health_information_page) / 2),
	    false);
}

ATF_TC(fetch_hip_middle);
ATF_TC_HEAD(fetch_hip_middle, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_middle, tc)
{
	fetch_hip_log_page_test(tc,
	    sizeof(struct nvme_health_information_page) / 4,
	    LEN_TO_NUMD(sizeof(struct nvme_health_information_page) / 2),
	    false);
}

ATF_TC(fetch_hip_long);
ATF_TC_HEAD(fetch_hip_long, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_long, tc)
{
	fetch_hip_log_page_test(tc, 0,
	    LEN_TO_NUMD(sizeof(struct nvme_health_information_page) + 64),
	    false);
}

ATF_TC(fetch_hip_offset_1);
ATF_TC_HEAD(fetch_hip_offset_1, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_offset_1, tc)
{
	fetch_hip_log_page_test(tc, 1,
	    LEN_TO_NUMD(sizeof(struct nvme_health_information_page)), true);
}

ATF_TC(fetch_hip_offset_2);
ATF_TC_HEAD(fetch_hip_offset_2, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_offset_2, tc)
{
	fetch_hip_log_page_test(tc, 2,
	    LEN_TO_NUMD(sizeof(struct nvme_health_information_page)), true);
}

ATF_TC(fetch_hip_offset_3);
ATF_TC_HEAD(fetch_hip_offset_3, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_offset_3, tc)
{
	fetch_hip_log_page_test(tc, 3,
	    LEN_TO_NUMD(sizeof(struct nvme_health_information_page)), true);
}

ATF_TC(fetch_hip_offset_beyond_end);
ATF_TC_HEAD(fetch_hip_offset_beyond_end, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_offset_beyond_end, tc)
{
	fetch_hip_log_page_test(tc,
	    sizeof(struct nvme_health_information_page),
	    LEN_TO_NUMD(16), true);
}

ATF_TC(fetch_reserved_log_page);
ATF_TC_HEAD(fetch_reserved_log_page, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_reserved_log_page, tc)
{
	struct nvmf_qpair *admin;
	char buf[4];
	uint16_t status;

	admin = connect_admin_only(tc);

	status = fetch_log_page(admin, 0x00, 0, 0, buf, sizeof(buf));
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_COMMAND_SPECIFIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_INVALID_LOG_PAGE);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(fetch_hip_length_overflow);
ATF_TC_HEAD(fetch_hip_length_overflow, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_length_overflow, tc)
{
	struct nvmf_qpair *admin;
	char *buf;
	size_t len;
	uint16_t status;

	admin = connect_admin_only(tc);

	/*
	 * NB: NUMD below is intentionally larger than the data
	 * buffer.
	 */
	len = 8;
	buf = malloc(len);

	status = fetch_log_page(admin, NVME_LOG_HEALTH_INFORMATION, 0,
	    0x1fffffff, buf, len);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_GENERIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_INVALID_FIELD);

	free(buf);
	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

static size_t
fetch_mdts(struct nvmf_qpair *qp)
{
	struct nvme_controller_data cdata;
	uint64_t cap;
	u_int mpsmin;
	int error;

	error = nvmf_host_identify_controller(qp, &cdata);
	if (error != 0)
		atf_tc_fail("Failed to fetch controller data: %s",
		    strerror(error));

	if (cdata.mdts == 0)
		return (0);

	error = nvmf_read_property(qp, NVMF_PROP_CAP, 8, &cap);
	if (error != 0)
		atf_tc_fail("Failed to fetch CAP: %s", strerror(error));

	mpsmin = NVMEV(NVME_CAP_HI_REG_MPSMIN, cap >> 32);
	return ((size_t)1 << (cdata.mdts + mpsmin + NVME_MPS_SHIFT));
}

ATF_TC(fetch_hip_longer_than_mdts);
ATF_TC_HEAD(fetch_hip_longer_than_mdts, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(fetch_hip_longer_than_mdts, tc)
{
	struct nvmf_qpair *admin;
	char *buf;
	size_t mdts, len;
	uint16_t status;

	admin = connect_admin_only(tc);

	mdts = fetch_mdts(admin);
	if (mdts == 0)
		atf_tc_skip("Controller does not set a limit on transfers");

	len = mdts + 4;
	buf = malloc(len);

	status = fetch_log_page(admin, NVME_LOG_HEALTH_INFORMATION, 0,
	    mdts / 4, buf, len);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_GENERIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_INVALID_FIELD);

	free(buf);
	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

static void
identify_bad_size(const atf_tc_t *tc, size_t len)
{
	struct nvme_command cmd;
	const struct nvme_completion *cpl;
	struct nvmf_qpair *admin;
	struct nvmf_capsule *cc, *rc;
	char *buf;
	int error;
	uint16_t status;

	admin = connect_admin_only(tc);

	buf = malloc(len);
	nvmf_init_sqe(&cmd, NVME_OPC_IDENTIFY);
	cmd.cdw10 = htole32(1);

	cc = nvmf_allocate_command(admin, &cmd);
	if (cc == NULL)
		atf_tc_fail("Failed to allocate command capsule: %s",
		    strerror(errno));

	error = nvmf_capsule_append_data(cc, buf, len, false);
	if (error != 0)
		atf_tc_fail("Failed to append data to IDENTIFY capsule: %s",
		    strerror(error));

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit IDENTIFY capsule: %s",
		    strerror(errno));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to receive IDENTIFY response: %s",
		    strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	nvmf_free_capsule(rc);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_GENERIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_INVALID_FIELD);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(identify_short);
ATF_TC_HEAD(identify_short, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(identify_short, tc)
{
	identify_bad_size(tc, 4095);
}

ATF_TC(identify_long);
ATF_TC_HEAD(identify_long, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(identify_long, tc)
{
	identify_bad_size(tc, 4097);
}

static void
nvmf_init_set_features_sqe(void *sqe, uint32_t nsid, uint8_t fid,
    uint32_t cdw11)
{
	struct nvme_command *cmd = sqe;

	nvmf_init_sqe(cmd, NVME_OPC_SET_FEATURES);
	cmd->nsid = htole32(nsid);
	cmd->cdw10 = htole32(fid);
	cmd->cdw11 = htole32(cdw11);
}

static struct nvmf_capsule *
create_set_features_command(struct nvmf_qpair *admin, uint32_t nsid,
    uint8_t fid, uint32_t cdw11)
{
	struct nvme_command cmd;
	struct nvmf_capsule *cc;

	nvmf_init_set_features_sqe(&cmd, nsid, fid, cdw11);
	cc = nvmf_allocate_command(admin, &cmd);
	if (cc == NULL)
		atf_tc_fail("Failed to allocate command capsule: %s",
		    strerror(errno));

	return (cc);
}

static uint16_t
set_simple_feature(struct nvmf_qpair *admin, uint8_t fid, uint32_t cdw11)
{
	struct nvmf_capsule *cc, *rc;
	const struct nvme_completion *cpl;
	int error;
	uint16_t status;

	cc = create_set_features_command(admin, 0, fid, cdw11);
	error = nvmf_host_transmit_command(cc);
	if (error != 0) {
		nvmf_free_capsule(cc);
		atf_tc_fail("failed to transmit command: %s", strerror(error));
	}

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("failed to receive response: %s", strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	nvmf_free_capsule(rc);
	return (status);
}

static void
test_bad_queue_count(const atf_tc_t *tc, uint32_t cdw11)
{
	struct nvmf_qpair *admin;
	uint16_t status;

	admin = connect_admin_only(tc);

	status = set_simple_feature(admin, NVME_FEAT_NUMBER_OF_QUEUES, cdw11);

	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_GENERIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_INVALID_FIELD);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(invalid_queue_count);
ATF_TC_HEAD(invalid_queue_count, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_queue_count, tc)
{
	test_bad_queue_count(tc, 65535 << 16 | 65535);
}

ATF_TC(mismatched_queue_count);
ATF_TC_HEAD(mismatched_queue_count, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(mismatched_queue_count, tc)
{
	test_bad_queue_count(tc, 0 << 16 | 1);
}

ATF_TC(invalid_aer_mask);
ATF_TC_HEAD(invalid_aer_mask, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(invalid_aer_mask, tc)
{
	struct nvmf_qpair *admin;
	uint16_t status;

	admin = connect_admin_only(tc);

	/*
	 * XXX: This may prove invalid in the future if all reserved
	 * bits are assigned meaning.
	 */
	status = set_simple_feature(admin, NVME_FEAT_ASYNC_EVENT_CONFIGURATION,
	    0xffffffff);

	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_GENERIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_INVALID_FIELD);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(set_hostid);
ATF_TC_HEAD(set_hostid, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(set_hostid, tc)
{
	const struct nvme_completion *cpl;
	struct nvmf_capsule *cc, *rc;
	struct nvmf_qpair *admin;
	uint8_t hostid[16];
	int error;
	uint16_t status;

	memset(hostid, 'a', sizeof(hostid));

	admin = connect_admin_only(tc);

	cc = create_set_features_command(admin, 0, NVME_FEAT_HOST_IDENTIFIER,
	    1);
	error = nvmf_capsule_append_data(cc, hostid, sizeof(hostid), true);
	if (error != 0)
		atf_tc_fail("Failed to append data to command: %s",
		    strerror(error));

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("failed to transmit command: %s", strerror(error));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("failed to receive response: %s", strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_GENERIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) ==
	    NVME_SC_COMMAND_SEQUENCE_ERROR);

	nvmf_free_capsule(rc);
	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

static void
nvmf_init_get_features_sqe(void *sqe, uint32_t nsid, uint8_t fid,
    uint32_t cdw11)
{
	struct nvme_command *cmd = sqe;

	nvmf_init_sqe(cmd, NVME_OPC_GET_FEATURES);
	cmd->nsid = htole32(nsid);
	cmd->cdw10 = htole32(fid);
	cmd->cdw11 = htole32(cdw11);
}

static struct nvmf_capsule *
create_get_features_command(struct nvmf_qpair *admin, uint32_t nsid,
    uint8_t fid, uint32_t cdw11)
{
	struct nvme_command cmd;
	struct nvmf_capsule *cc;

	nvmf_init_get_features_sqe(&cmd, nsid, fid, cdw11);
	cc = nvmf_allocate_command(admin, &cmd);
	if (cc == NULL)
		atf_tc_fail("Failed to allocate command capsule: %s",
		    strerror(errno));

	return (cc);
}

static uint32_t
get_simple_feature(struct nvmf_qpair *admin, uint8_t fid)
{
	struct nvmf_capsule *cc, *rc;
	const struct nvme_completion *cpl;
	uint32_t cdw0;
	int error;

	cc = create_get_features_command(admin, 0, fid, 0);
	error = nvmf_host_transmit_command(cc);
	if (error != 0) {
		nvmf_free_capsule(cc);
		atf_tc_fail("failed to transmit command: %s", strerror(error));
	}

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("failed to receive response: %s", strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	ATF_REQUIRE(le16toh(cpl->status) == 0);
	cdw0 = le32toh(cpl->cdw0);
	nvmf_free_capsule(rc);
	return (cdw0);
}

ATF_TC(get_queue_count);
ATF_TC_HEAD(get_queue_count, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(get_queue_count, tc)
{
	struct nvmf_qpair *admin;
	uint32_t cdw0, raw_queues;
	int error, queues;

	admin = connect_admin_only(tc);

	error = nvmf_host_request_queues(admin, 4, &queues);
	if (error != 0)
		atf_tc_fail("Failed to request I/O queues: %s",
		    strerror(error));

	/* Convert to 0s based. */
	raw_queues = queues - 1;

	cdw0 = get_simple_feature(admin, NVME_FEAT_NUMBER_OF_QUEUES);
	ATF_REQUIRE(cdw0 == (raw_queues << 16 | raw_queues));

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(get_aer_mask);
ATF_TC_HEAD(get_aer_mask, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(get_aer_mask, tc)
{
	struct nvmf_qpair *admin;
	uint32_t cdw0, aer_mask;
	uint16_t status;

	admin = connect_admin_only(tc);

	/* Just SMART errors which should always be supported. */
	aer_mask = 0xff;
	status = set_simple_feature(admin, NVME_FEAT_ASYNC_EVENT_CONFIGURATION,
	    aer_mask);
	ATF_REQUIRE(status == 0);

	cdw0 = get_simple_feature(admin, NVME_FEAT_ASYNC_EVENT_CONFIGURATION);
	ATF_REQUIRE(cdw0 == aer_mask);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(get_kato);
ATF_TC_HEAD(get_kato, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(get_kato, tc)
{
	struct nvme_controller_data cdata;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	uint32_t kato;
	int error;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	/* Request a keep alive timeout of 500ms. */
	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 500);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	error = nvmf_host_identify_controller(admin, &cdata);
	if (error != 0)
		atf_tc_fail("Failed to fetch controller data: %s",
		    strerror(error));

	/* Query the actual KATO after rounding. */
	kato = get_simple_feature(admin, NVME_FEAT_KEEP_ALIVE_TIMER);

	ATF_REQUIRE_EQ((uint32_t)roundup(500, le16toh(cdata.kas) * 100), kato);

	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(get_hostid);
ATF_TC_HEAD(get_hostid, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(get_hostid, tc)
{
	struct nvmf_qpair_params qparams;
	const struct nvme_completion *cpl;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	struct nvmf_capsule *cc, *rc;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16], rx_hostid[16];
	int error;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	cc = create_get_features_command(admin, 0, NVME_FEAT_HOST_IDENTIFIER,
	    1);
	error = nvmf_capsule_append_data(cc, rx_hostid, sizeof(rx_hostid),
	    false);
	if (error != 0)
		atf_tc_fail("Failed to append data to command: %s",
		    strerror(error));

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("failed to transmit command: %s", strerror(error));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("failed to receive response: %s", strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	ATF_REQUIRE(cpl->status == 0);
	ATF_REQUIRE(memcmp(hostid, rx_hostid, sizeof(hostid)) == 0);

	nvmf_free_capsule(rc);
	shutdown_controller(admin);
	nvmf_free_qpair(admin);
}

ATF_TC(keepalive_timeout);
ATF_TC_HEAD(keepalive_timeout, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(keepalive_timeout, tc)
{
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	struct nvmf_capsule *cc, *rc;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	useconds_t delay;
	uint32_t kato;
	int error;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	/* Request a keep alive timeout of 100ms. */
	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 100);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	/* Query the actual KATO after rounding. */
	kato = get_simple_feature(admin, NVME_FEAT_KEEP_ALIVE_TIMER);
	ATF_REQUIRE(kato >= 100);

	/*
	 * The commands sent while establishing the association are
	 * sufficient to satisfy the first timeout, so wait for at
	 * least two and a half timeouts to ensure timeout expiration.
	 * The in-kernel terminate task might be delayed for a bit, so
	 * wait for at least 500 milliseconds.
	 */
	delay = kato * 5 / 2;
	if (delay < 500)
		delay = 500;
	usleep(delay * 1000);

	/* Try to send a keep alive command. */
	cc = nvmf_keepalive(admin);
	ATF_REQUIRE(cc != NULL);

	/*
	 * This send can succeed as only the remote host has closed
	 * the connection at this point, but the receive should
	 * definitely fail.
	 */
	error = nvmf_host_transmit_command(cc);
	if (error == 0)
		error = nvmf_host_wait_for_response(cc, &rc);
	ATF_REQUIRE(error == ECONNRESET);

	nvmf_free_capsule(cc);
	nvmf_free_qpair(admin);
}

ATF_TC(keepalive_timeout_after_reenable);
ATF_TC_HEAD(keepalive_timeout_after_reenable, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(keepalive_timeout_after_reenable, tc)
{
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin;
	struct nvmf_capsule *cc, *rc;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	useconds_t delay;
	uint32_t kato, kato_after;
	uint16_t status;
	int error;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, NULL, NULL);

	/* Request a keep alive timeout of 100ms. */
	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 100);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));
	nvmf_free_association(na);

	/* Query the actual KATO after rounding. */
	kato = get_simple_feature(admin, NVME_FEAT_KEEP_ALIVE_TIMER);
	ATF_REQUIRE(kato >= 100);

	/* Shut down and wait for the shutdown to complete. */
	shutdown_controller(admin);
	wait_for_shutdown(admin);

	/* Re-enable the controller. */
	enable_controller(admin);

	/* Verify the KATO has been reset to the default. */
	kato_after = get_simple_feature(admin, NVME_FEAT_KEEP_ALIVE_TIMER);
	ATF_REQUIRE(kato_after >= NVMF_KATO_DEFAULT);

	/* Reset back to the original timeout. */
	status = set_simple_feature(admin, NVME_FEAT_KEEP_ALIVE_TIMER, kato);
	ATF_REQUIRE(status == 0);
	kato_after = get_simple_feature(admin, NVME_FEAT_KEEP_ALIVE_TIMER);
	ATF_REQUIRE(kato == kato_after);

	/*
	 * Similar to the previous test, wait for at least two and a
	 * half timeouts to ensure timeout expiration.
	 */
	delay = kato * 5 / 2;
	if (delay < 500)
		delay = 500;
	usleep(delay * 1000);

	/* Try to send a keep alive command. */
	cc = nvmf_keepalive(admin);
	ATF_REQUIRE(cc != NULL);

	/*
	 * This send can succeed as only the remote host has closed
	 * the connection at this point, but the receive should
	 * definitely fail.
	 */
	error = nvmf_host_transmit_command(cc);
	if (error == 0)
		error = nvmf_host_wait_for_response(cc, &rc);
	ATF_REQUIRE(error == ECONNRESET);

	nvmf_free_capsule(cc);
	nvmf_free_qpair(admin);
}

static void
nvmf_init_read_sqe(void *sqe, uint32_t nsid, uint64_t lba, u_int nlb)
{
	struct nvme_command *cmd = sqe;

	nvmf_init_sqe(cmd, NVME_OPC_READ);
	cmd->nsid = htole32(nsid);
	cmd->cdw10 = htole32(lba);
	cmd->cdw11 = htole32(lba >> 32);
	cmd->cdw12 = htole16(nlb - 1);
}

static struct nvmf_capsule *
create_read_command(struct nvmf_qpair *io, uint32_t nsid, uint64_t lba,
    u_int nlb, void *buf, size_t len)
{
	struct nvme_command cmd;
	struct nvmf_capsule *cc;
	int error;

	nvmf_init_read_sqe(&cmd, nsid, lba, nlb);
	cc = nvmf_allocate_command(io, &cmd);
	if (cc == NULL)
		atf_tc_fail("Failed to allocate command capsule: %s",
		    strerror(errno));

	error = nvmf_capsule_append_data(cc, buf, len, false);
	if (error != 0)
		atf_tc_fail("Failed to append data to READ capsule: %s",
		    strerror(error));

	return (cc);
}

ATF_TC(read_block);
ATF_TC_HEAD(read_block, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(read_block, tc)
{
	const struct nvme_completion *cpl;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin, *io;
	struct nvmf_capsule *cc, *rc;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	struct addrinfo *ai, *list;
	char *buf;
	size_t len;
	u_int block_size, nsid;
	int error;
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, &ai, &list);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));

	require_nvm(admin);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = false;
	qparams.tcp.fd = open_socket_ai(ai);
	freeaddrinfo(list);

	io = connect_io_queue(tc, admin, na, &qparams, hostid, hostnqn);
	nvmf_free_association(na);

	nsid = validate_namespace(tc, admin, &block_size);

	len = block_size;
	buf = malloc(len);
	cc = create_read_command(io, nsid, 0, 1, buf, len);

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit READ capsule: %s",
		    strerror(errno));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to receive READ response: %s",
		    strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	ATF_REQUIRE(status == 0);
	nvmf_free_capsule(rc);

	shutdown_controller(admin);
	nvmf_free_qpair(io);
	nvmf_free_qpair(admin);
}

static void
nvmf_init_compare_sqe(void *sqe, uint32_t nsid, uint64_t lba, u_int nlb)
{
	struct nvme_command *cmd = sqe;

	nvmf_init_sqe(cmd, NVME_OPC_COMPARE);
	cmd->nsid = htole32(nsid);
	cmd->cdw10 = htole32(lba);
	cmd->cdw11 = htole32(lba >> 32);
	cmd->cdw12 = htole16(nlb - 1);
}

static struct nvmf_capsule *
create_compare_command(struct nvmf_qpair *io, uint32_t nsid, uint64_t lba,
    u_int nlb, void *buf, size_t len)
{
	struct nvme_command cmd;
	struct nvmf_capsule *cc;
	int error;

	nvmf_init_compare_sqe(&cmd, nsid, lba, nlb);
	cc = nvmf_allocate_command(io, &cmd);
	if (cc == NULL)
		atf_tc_fail("Failed to allocate command capsule: %s",
		    strerror(errno));

	error = nvmf_capsule_append_data(cc, buf, len, true);
	if (error != 0)
		atf_tc_fail("Failed to append data to COMPARE capsule: %s",
		    strerror(error));

	return (cc);
}

ATF_TC(compare_block);
ATF_TC_HEAD(compare_block, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(compare_block, tc)
{
	const struct nvme_completion *cpl;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin, *io;
	struct nvmf_capsule *cc, *rc;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	struct addrinfo *ai, *list;
	char *buf;
	size_t len;
	u_int block_size, nsid;
	int error;
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, &ai, &list);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));

	require_compare(admin);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = false;
	qparams.tcp.fd = open_socket_ai(ai);
	freeaddrinfo(list);

	io = connect_io_queue(tc, admin, na, &qparams, hostid, hostnqn);
	nvmf_free_association(na);

	nsid = validate_namespace(tc, admin, &block_size);

	/* First, read the first block. */
	len = block_size;
	buf = malloc(len);
	cc = create_read_command(io, nsid, 0, 1, buf, len);

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit READ capsule: %s",
		    strerror(errno));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to receive READ response: %s",
		    strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	ATF_REQUIRE(status == 0);
	nvmf_free_capsule(rc);

	/* Second, compare that block with the value just read. */
	cc = create_compare_command(io, nsid, 0, 1, buf, len);

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit COMPARE capsule: %s",
		    strerror(errno));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to receive COMPARE response: %s",
		    strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	ATF_REQUIRE(status == 0);
	nvmf_free_capsule(rc);

	shutdown_controller(admin);
	nvmf_free_qpair(io);
	nvmf_free_qpair(admin);
}

ATF_TC(compare_mismatch);
ATF_TC_HEAD(compare_mismatch, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(compare_mismatch, tc)
{
	const struct nvme_completion *cpl;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin, *io;
	struct nvmf_capsule *cc, *rc;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	struct addrinfo *ai, *list;
	char *buf;
	size_t len;
	u_int block_size, nsid;
	int error;
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, &ai, &list);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));

	require_compare(admin);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = false;
	qparams.tcp.fd = open_socket_ai(ai);
	freeaddrinfo(list);

	io = connect_io_queue(tc, admin, na, &qparams, hostid, hostnqn);
	nvmf_free_association(na);

	nsid = validate_namespace(tc, admin, &block_size);

	/* First, read the first block. */
	len = block_size;
	buf = malloc(len);
	cc = create_read_command(io, nsid, 0, 1, buf, len);

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit READ capsule: %s",
		    strerror(errno));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to receive READ response: %s",
		    strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	ATF_REQUIRE(status == 0);
	nvmf_free_capsule(rc);

	/* Second, flip some bits in the first byte of the block. */
	buf[0] ^= 0xaa;

	/* Third, compare that block with the altered values. */
	cc = create_compare_command(io, nsid, 0, 1, buf, len);

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit COMPARE capsule: %s",
		    strerror(errno));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to receive COMPARE response: %s",
		    strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_MEDIA_ERROR);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_COMPARE_FAILURE);
	nvmf_free_capsule(rc);

	/* Next, restore the first byte and flip some bits in the last byte. */
	buf[0] ^= 0xaa;
	buf[len - 1] ^= 0x55;

	/* Last, one more compare. */
	cc = create_compare_command(io, nsid, 0, 1, buf, len);

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit COMPARE capsule: %s",
		    strerror(errno));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to receive COMPARE response: %s",
		    strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	ATF_REQUIRE(status != 0);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_MEDIA_ERROR);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_COMPARE_FAILURE);
	nvmf_free_capsule(rc);

	shutdown_controller(admin);
	nvmf_free_qpair(io);
	nvmf_free_qpair(admin);
}

ATF_TC(read_longer_than_mdts);
ATF_TC_HEAD(read_longer_than_mdts, tc)
{
	require_nvmft(tc);
}
ATF_TC_BODY(read_longer_than_mdts, tc)
{
	const struct nvme_completion *cpl;
	struct nvmf_qpair_params qparams;
	struct nvmf_association *na;
	struct nvmf_qpair *admin, *io;
	struct nvmf_capsule *cc, *rc;
	char hostnqn[NVMF_NQN_MAX_LEN];
	uint8_t hostid[16];
	struct addrinfo *ai, *list;
	char *buf;
	size_t len, mdts, nlb;
	u_int block_size, nsid;
	int error;
	uint16_t status;

	init_hostid(hostid, hostnqn);

	na = create_association(tc);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = true;
	qparams.tcp.fd = open_socket(tc, &ai, &list);

	admin = connect_admin_queue(tc, na, &qparams, hostid, hostnqn, 0);
	if (admin == NULL)
		atf_tc_fail("Failed to create admin queue: %s",
		    nvmf_association_error(na));

	require_nvm(admin);

	memset(&qparams, 0, sizeof(qparams));
	qparams.admin = false;
	qparams.tcp.fd = open_socket_ai(ai);
	freeaddrinfo(list);

	io = connect_io_queue(tc, admin, na, &qparams, hostid, hostnqn);
	nvmf_free_association(na);

	nsid = validate_namespace(tc, admin, &block_size);

	mdts = fetch_mdts(admin);
	if (mdts == 0)
		atf_tc_skip("Controller does not set a limit on transfers");

	if (mdts < block_size)
		atf_tc_skip("Controller MDTS less than namespace block size");

	nlb = mdts / block_size;
	if (nlb > UINT32_MAX)
		atf_tc_skip("Cannot construct transfer larger than MDTS");

	len = (nlb + 1) * block_size;
	buf = malloc(len);
	cc = create_read_command(io, nsid, 0, nlb + 1, buf, len);

	error = nvmf_host_transmit_command(cc);
	if (error != 0)
		atf_tc_fail("Failed to transmit READ capsule: %s",
		    strerror(errno));

	error = nvmf_host_wait_for_response(cc, &rc);
	nvmf_free_capsule(cc);
	if (error != 0)
		atf_tc_fail("Failed to receive READ response: %s",
		    strerror(error));

	cpl = nvmf_capsule_cqe(rc);
	status = le16toh(cpl->status);
	nvmf_free_capsule(rc);
	ATF_REQUIRE(NVME_STATUS_GET_SCT(status) == NVME_SCT_GENERIC);
	ATF_REQUIRE(NVME_STATUS_GET_SC(status) == NVME_SC_INVALID_FIELD);

	shutdown_controller(admin);
	nvmf_free_qpair(io);
	nvmf_free_qpair(admin);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, invalid_qid);
	ATF_TP_ADD_TC(tp, invalid_connect_recfmt);
	ATF_TP_ADD_TC(tp, admin_sqsize_small);
	ATF_TP_ADD_TC(tp, admin_sqsize_large);
	ATF_TP_ADD_TC(tp, io_sqsize_small);
	ATF_TP_ADD_TC(tp, invalid_connect_attr_admin);
	ATF_TP_ADD_TC(tp, invalid_connect_attr_io);
	ATF_TP_ADD_TC(tp, io_kato_nonzero);
	ATF_TP_ADD_TC(tp, invalid_connect_hostid);
	ATF_TP_ADD_TC(tp, invalid_connect_subnqn);
	ATF_TP_ADD_TC(tp, unconfigured_connect_subnqn);
	ATF_TP_ADD_TC(tp, invalid_connect_hostnqn);
	ATF_TP_ADD_TC(tp, fetch_hip);
	ATF_TP_ADD_TC(tp, fetch_hip_short);
	ATF_TP_ADD_TC(tp, fetch_hip_middle);
	ATF_TP_ADD_TC(tp, fetch_hip_long);
	ATF_TP_ADD_TC(tp, fetch_hip_offset_1);
	ATF_TP_ADD_TC(tp, fetch_hip_offset_2);
	ATF_TP_ADD_TC(tp, fetch_hip_offset_3);
	ATF_TP_ADD_TC(tp, fetch_hip_offset_beyond_end);
	ATF_TP_ADD_TC(tp, fetch_reserved_log_page);
	ATF_TP_ADD_TC(tp, fetch_hip_length_overflow);
	ATF_TP_ADD_TC(tp, fetch_hip_longer_than_mdts);
	ATF_TP_ADD_TC(tp, identify_short);
	ATF_TP_ADD_TC(tp, identify_long);
	ATF_TP_ADD_TC(tp, invalid_queue_count);
	ATF_TP_ADD_TC(tp, mismatched_queue_count);
	ATF_TP_ADD_TC(tp, invalid_aer_mask);
	ATF_TP_ADD_TC(tp, set_hostid);
	ATF_TP_ADD_TC(tp, get_queue_count);
	ATF_TP_ADD_TC(tp, get_aer_mask);
	ATF_TP_ADD_TC(tp, get_kato);
	ATF_TP_ADD_TC(tp, get_hostid);
	ATF_TP_ADD_TC(tp, keepalive_timeout);
	ATF_TP_ADD_TC(tp, keepalive_timeout_after_reenable);
	ATF_TP_ADD_TC(tp, read_block);
	ATF_TP_ADD_TC(tp, compare_block);
	ATF_TP_ADD_TC(tp, compare_mismatch);
	ATF_TP_ADD_TC(tp, read_longer_than_mdts);

	return (atf_no_error());
}
