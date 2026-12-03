/*
 * Copyright (c) 2026 Advanced Micro Devices, Inc.
 *
 * Author: Osvaldo Janeri Filho <ojanerif@amd.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * These tests issue PMC_OP_PMCALLOCATE directly, as libpmc does, with
 * config words that libpmc would never build, to exercise the config
 * validation in hwpmc_amd.c.
 *
 * Kernel validation path, amd_can_assign_pmc():
 *	config = a->pm_md.pm_amd.pm_amd_config;
 *	if ((config & ~amd_config_mask(subclass, caps)) != 0)
 *		return (EINVAL);
 *
 * For the CORE sub-class amd_config_mask() is AMD_VALID_BITS (CounterMask,
 * Invert, Enable, Int, PC, Edge, OS, USR, UnitMask, EventMask) on every
 * family, plus PRECISERETIRE (bit 43) only with PMC_CAP_PRECISE, plus the
 * kern.hwpmc.amd_core_extra_mask tunable.  HOST (bit 41), GUEST (bit 40)
 * and bits 44 and up must therefore be rejected.
 *
 * The L3, DF and UMC rows have fewer capabilities than the class (no
 * PMC_CAP_INTERRUPT, USER, SYSTEM, EDGE, THRESHOLD or INVERT), and the
 * legacy event table has only core events, so a request with one of those
 * capabilities or without PMC_F_EV_PMU must be rejected on them.
 */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/pmc.h>
#include <sys/sysctl.h>

#include <dev/hwpmc/hwpmc_amd.h>

#include <atf-c.h>

#include <errno.h>
#include <pmc.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "amd_pmc_test_common.h"

/* Find the hwpmc syscall number the same way pmc_init() does. */
static int
neg_get_pmc_syscall(void)
{
	struct module_stat ms;
	int mod_id;

	mod_id = modfind(PMC_MODULE_NAME);
	if (mod_id < 0)
		return (-1);

	ms.version = sizeof(ms);
	if (modstat(mod_id, &ms) < 0)
		return (-1);

	return (ms.data.intval);
}

static int
neg_raw_pmcallocate(int pmc_sc, struct pmc_op_pmcallocate *op)
{
	return (syscall(pmc_sc, PMC_OP_PMCALLOCATE, op));
}

static void
neg_raw_pmcrelease(int pmc_sc, pmc_id_t pmcid)
{
	struct pmc_op_simple op;

	memset(&op, 0, sizeof(op));
	op.pm_pmcid = pmcid;
	(void)syscall(pmc_sc, PMC_OP_PMCRELEASE, &op);
}

/*
 * Skip unless the raw allocation can be tested, and return the syscall
 * number together with a valid system-mode request for ex_ret_instr on
 * cpu0 (the event is in every amdzen* table).
 */
static void
neg_setup(int *sc, struct pmc_op_pmcallocate *op)
{
	struct amd_test_cpu cpu;
	uint64_t extra;
	size_t len;
	int error;

	amd_test_skip_unless_zen(&cpu);
	amd_test_skip_unless_hwpmc();

	len = sizeof(extra);
	if (sysctlbyname("kern.hwpmc.amd_core_extra_mask", &extra, &len,
	    NULL, 0) == 0 && extra != 0)
		atf_tc_skip("kern.hwpmc.amd_core_extra_mask=%#jx widens the "
		    "accepted CORE bits", (uintmax_t)extra);
	if (!pmc_pmu_enabled())
		atf_tc_skip("pmu-events not enabled");

	*sc = neg_get_pmc_syscall();
	if (*sc < 0)
		atf_tc_skip("cannot find the hwpmc syscall: %s",
		    strerror(errno));

	memset(op, 0, sizeof(*op));
	error = pmc_pmu_pmcallocate("ex_ret_instr", op);
	if (error != 0)
		atf_tc_skip("ex_ret_instr not resolvable: %s",
		    strerror(error));
	op->pm_mode = PMC_MODE_SC;
	op->pm_flags = PMC_F_EV_PMU;
	op->pm_cpu = 0;
	op->pm_pmcid = PMC_ID_INVALID;
}

/*
 * Check that the request with bits added to its config word is refused
 * with EINVAL.  hwpmc also answers EINVAL when no row is free, so the
 * unmodified request must be accepted first.
 */
static void
neg_expect_rejected(uint64_t bits, const char *what)
{
	struct pmc_op_pmcallocate op, valid;
	int sc;

	neg_setup(&sc, &valid);

	op = valid;
	if (neg_raw_pmcallocate(sc, &op) != 0)
		atf_tc_skip("the unmodified request is refused: %s",
		    strerror(errno));
	neg_raw_pmcrelease(sc, op.pm_pmcid);

	op = valid;
	op.pm_md.pm_amd.pm_amd_config |= bits;
	if (neg_raw_pmcallocate(sc, &op) == 0) {
		neg_raw_pmcrelease(sc, op.pm_pmcid);
		atf_tc_fail("config word with %s (0x%016jx) was accepted",
		    what, (uintmax_t)op.pm_md.pm_amd.pm_amd_config);
	}
	ATF_CHECK_MSG(errno == EINVAL,
	    "config word with %s: expected EINVAL, got %d (%s)",
	    what, errno, strerror(errno));
}

ATF_TC(pmu_neg_valid_config_accepted);
ATF_TC_HEAD(pmu_neg_valid_config_accepted, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG/SANITY] The unmodified ex_ret_instr request is accepted by "
	    "the raw PMC_OP_PMCALLOCATE path used by the rejection tests.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_valid_config_accepted, tc)
{
	struct pmc_op_pmcallocate op;
	int sc;

	neg_setup(&sc, &op);
	if (amd_test_count_core_rows(0, true) == 0)
		atf_tc_skip("no free core counter on cpu0");

	ATF_REQUIRE_MSG(neg_raw_pmcallocate(sc, &op) == 0,
	    "valid config word 0x%016jx was refused: %s",
	    (uintmax_t)op.pm_md.pm_amd.pm_amd_config, strerror(errno));
	neg_raw_pmcrelease(sc, op.pm_pmcid);
}

ATF_TC(pmu_neg_host_bit_rejected);
ATF_TC_HEAD(pmu_neg_host_bit_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A CORE config word with HOST (bit 41) set is refused "
	    "with EINVAL.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_host_bit_rejected, tc)
{
	neg_expect_rejected(AMD_PMC_HOST, "HOST (bit 41)");
}

ATF_TC(pmu_neg_guest_bit_rejected);
ATF_TC_HEAD(pmu_neg_guest_bit_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A CORE config word with GUEST (bit 40) set is refused "
	    "with EINVAL.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_guest_bit_rejected, tc)
{
	neg_expect_rejected(AMD_PMC_GUEST, "GUEST (bit 40)");
}

ATF_TC(pmu_neg_host_and_guest_bits_rejected);
ATF_TC_HEAD(pmu_neg_host_and_guest_bits_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A CORE config word with both HOST and GUEST set is "
	    "refused with EINVAL.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_host_and_guest_bits_rejected, tc)
{
	neg_expect_rejected(AMD_PMC_HOST | AMD_PMC_GUEST, "HOST|GUEST");
}

ATF_TC(pmu_neg_reserved_bits_rejected);
ATF_TC_HEAD(pmu_neg_reserved_bits_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A CORE config word with reserved bit 44 set is refused "
	    "with EINVAL.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_reserved_bits_rejected, tc)
{
	neg_expect_rejected(1ULL << 44, "reserved bit 44");
}

ATF_TC(pmu_neg_preciseretire_without_cap_rejected);
ATF_TC_HEAD(pmu_neg_preciseretire_without_cap_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A CORE config word with PRECISERETIRE (bit 43) set is "
	    "refused with EINVAL when PMC_CAP_PRECISE is not requested.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_preciseretire_without_cap_rejected, tc)
{
	/* libpmc requests only PMC_CAP_READ | PMC_CAP_WRITE. */
	neg_expect_rejected(AMD_PMC_PRECISERETIRE,
	    "PRECISERETIRE (bit 43) without PMC_CAP_PRECISE");
}

struct neg_uncore {
	const char		*prefix;	/* hwpmc row name prefix */
	const char *const	*events;	/* the first one found is used */
	size_t			nevents;
};

static const char *const neg_l3_events[] = {
	"l3_lookup_state.all_coherent_accesses_to_l3",	/* Zen 4+ */
	"l3_request_g1.caching_l3_cache_accesses",	/* Zen 1-3 */
};

static const char *const neg_umc_events[] = {
	"umc_mem_clk",					/* Zen 4+ */
};

static const struct neg_uncore neg_l3 = {
	"AMD-L3-", neg_l3_events, nitems(neg_l3_events)
};

static const struct neg_uncore neg_umc = {
	"AMD-UMC", neg_umc_events, nitems(neg_umc_events)
};

/* Capabilities of the core counters that the uncore rows lack. */
static const struct {
	uint32_t	caps;
	const char	*name;
} neg_core_caps[] = {
	{ PMC_CAP_INTERRUPT,	"PMC_CAP_INTERRUPT" },
	{ PMC_CAP_USER,		"PMC_CAP_USER" },
	{ PMC_CAP_SYSTEM,	"PMC_CAP_SYSTEM" },
	{ PMC_CAP_EDGE,		"PMC_CAP_EDGE" },
	{ PMC_CAP_THRESHOLD,	"PMC_CAP_THRESHOLD" },
	{ PMC_CAP_INVERT,	"PMC_CAP_INVERT" },
};

/* Return the error of a raw allocation, releasing the PMC on success. */
static int
neg_raw_try(int pmc_sc, struct pmc_op_pmcallocate *op)
{
	if (neg_raw_pmcallocate(pmc_sc, op) != 0)
		return (errno);
	neg_raw_pmcrelease(pmc_sc, op->pm_pmcid);
	return (0);
}

/*
 * Skip unless hwpmc has rows of this kind on cpu0 and this CPU has one of
 * the events, and return a system-mode counting request on cpu0 that has
 * been accepted once.
 */
static void
neg_uncore_setup(const struct neg_uncore *u, int *sc,
    struct pmc_op_pmcallocate *op)
{
	struct amd_test_cpu cpu;
	size_t i;
	int error;

	amd_test_skip_unless_zen(&cpu);
	amd_test_skip_unless_hwpmc();
	if (!pmc_pmu_enabled())
		atf_tc_skip("pmu-events not enabled");
	if (amd_test_count_pmc_rows_with_prefix(0, u->prefix) == 0)
		atf_tc_skip("hwpmc has no %s rows on cpu0", u->prefix);

	*sc = neg_get_pmc_syscall();
	if (*sc < 0)
		atf_tc_skip("cannot find the hwpmc syscall: %s",
		    strerror(errno));

	for (i = 0; i < u->nevents; i++) {
		memset(op, 0, sizeof(*op));
		if (pmc_pmu_pmcallocate(u->events[i], op) == 0)
			break;
	}
	if (i == u->nevents)
		atf_tc_skip("no known %s event in this CPU's pmu-events table",
		    u->prefix);
	op->pm_mode = PMC_MODE_SC;
	op->pm_cpu = 0;
	op->pm_pmcid = PMC_ID_INVALID;

	/* hwpmc also answers EINVAL when no row is free. */
	error = neg_raw_try(*sc, op);
	if (error != 0)
		atf_tc_skip("the unmodified %s request is refused: %s",
		    u->events[i], strerror(error));
}

static void
neg_uncore_caps_rejected(const struct neg_uncore *u)
{
	struct pmc_op_pmcallocate op, valid;
	size_t i;
	int error, sc;

	neg_uncore_setup(u, &sc, &valid);
	for (i = 0; i < nitems(neg_core_caps); i++) {
		op = valid;
		op.pm_caps |= neg_core_caps[i].caps;
		error = neg_raw_try(sc, &op);
		ATF_CHECK_MSG(error == EINVAL,
		    "%s row with %s: expected EINVAL, got %s", u->prefix,
		    neg_core_caps[i].name,
		    error == 0 ? "success" : strerror(error));
	}
}

static void
neg_uncore_legacy_rejected(const struct neg_uncore *u)
{
	struct pmc_op_pmcallocate op;
	int error, sc;

	neg_uncore_setup(u, &sc, &op);
	op.pm_ev = PMC_EV_K8_FP_DISPATCHED_FPU_OPS;
	op.pm_flags &= ~PMC_F_EV_PMU;
	op.pm_md.pm_amd.pm_amd_config = 0;
	error = neg_raw_try(sc, &op);
	ATF_CHECK_MSG(error == EINVAL,
	    "%s row with a legacy event: expected EINVAL, got %s", u->prefix,
	    error == 0 ? "success" : strerror(error));
}

ATF_TC(pmu_neg_l3_caps_rejected);
ATF_TC_HEAD(pmu_neg_l3_caps_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A system-mode L3 request with a capability that only the "
	    "core counters have is refused with EINVAL.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_l3_caps_rejected, tc)
{
	neg_uncore_caps_rejected(&neg_l3);
}

ATF_TC(pmu_neg_l3_legacy_event_rejected);
ATF_TC_HEAD(pmu_neg_l3_legacy_event_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A system-mode L3 request with a legacy (K8) event instead "
	    "of a pmu-events one is refused with EINVAL.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_l3_legacy_event_rejected, tc)
{
	neg_uncore_legacy_rejected(&neg_l3);
}

ATF_TC(pmu_neg_umc_caps_rejected);
ATF_TC_HEAD(pmu_neg_umc_caps_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A system-mode UMC request with a capability that only the "
	    "core counters have is refused with EINVAL.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_umc_caps_rejected, tc)
{
	neg_uncore_caps_rejected(&neg_umc);
}

ATF_TC(pmu_neg_umc_legacy_event_rejected);
ATF_TC_HEAD(pmu_neg_umc_legacy_event_rejected, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "[NEG] A system-mode UMC request with a legacy (K8) event instead "
	    "of a pmu-events one is refused with EINVAL.");
	atf_tc_set_md_var(tc, "require.user", "root");
}

ATF_TC_BODY(pmu_neg_umc_legacy_event_rejected, tc)
{
	neg_uncore_legacy_rejected(&neg_umc);
}

ATF_TP_ADD_TCS(tp)
{
	ATF_TP_ADD_TC(tp, pmu_neg_valid_config_accepted);
	ATF_TP_ADD_TC(tp, pmu_neg_host_bit_rejected);
	ATF_TP_ADD_TC(tp, pmu_neg_guest_bit_rejected);
	ATF_TP_ADD_TC(tp, pmu_neg_host_and_guest_bits_rejected);
	ATF_TP_ADD_TC(tp, pmu_neg_reserved_bits_rejected);
	ATF_TP_ADD_TC(tp, pmu_neg_preciseretire_without_cap_rejected);
	ATF_TP_ADD_TC(tp, pmu_neg_l3_caps_rejected);
	ATF_TP_ADD_TC(tp, pmu_neg_l3_legacy_event_rejected);
	ATF_TP_ADD_TC(tp, pmu_neg_umc_caps_rejected);
	ATF_TP_ADD_TC(tp, pmu_neg_umc_legacy_event_rejected);

	return (atf_no_error());
}
