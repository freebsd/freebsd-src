/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2003-2008 Joseph Koshy
 * Copyright (c) 2007 The FreeBSD Foundation
 * All rights reserved.
 *
 * Portions of this software were developed by A. Joseph Koshy under
 * sponsorship from the FreeBSD Foundation and Google, Inc.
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
 * Support for 64-bit AMD processors:
 *  - Zen families of microarchitectures
 *  - (legacy) K8-K10, up to Bulldozer and Jaguar families
 */

#include <sys/param.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/pcpu.h>
#include <sys/pmc.h>
#include <sys/pmckern.h>
#include <sys/smp.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

#define	EXTERR_CATEGORY	EXTERR_CAT_HWPMC_AMD
#include <sys/exterrvar.h>

#include <machine/atomic.h>
#include <machine/cpu.h>
#include <machine/cpufunc.h>
#include <machine/md_var.h>
#include <machine/specialreg.h>
#include <machine/smp.h>

#define	OVERFLOW_WAIT_COUNT	50

DPCPU_DEFINE_STATIC(uint32_t, nmi_counter);

/* AMD PMC decriptors */
struct amd_descr {
	struct pmc_descr pm_descr;   /* "base class" */
	uint32_t	pm_evsel;    /* address of EVSEL register */
	uint32_t	pm_perfctr;  /* address of PERFCTR register */
	enum sub_class	pm_subclass; /* register subclass */
};

static struct amd_descr *amd_pmcdesc;

static int amd_npmcs;
static int amd_core_npmcs, amd_l3_npmcs, amd_df_npmcs, amd_umc_npmcs;
static u_int amd_umc_nchannels;
static uint32_t *amd_umc_gate_evsel;	/* [amd_umc_nchannels] */
static u_int amd_umc_pkg_shift;
static u_int amd_umc_npkgs;
static u_int *amd_umc_gate_refcnt;	/* [amd_umc_npkgs] */
/* First row index of the AMD core counters in the hwpmc row space. */
static int amd_core_pmc_baseri;
/* True if the CPU supports merging counter pairs (family 17h and later). */
static bool amd_merge_event_supported;

struct amd_event_code_map {
	enum pmc_event	pe_ev;	 /* enum value */
	uint16_t	pe_code; /* encoded event mask */
	uint8_t		pe_mask; /* bits allowed in unit mask */
};

const struct amd_event_code_map amd_event_codes[] = {
	{ PMC_EV_K8_FP_DISPATCHED_FPU_OPS,		0x00, 0x3F },
	{ PMC_EV_K8_FP_CYCLES_WITH_NO_FPU_OPS_RETIRED,	0x01, 0x00 },
	{ PMC_EV_K8_FP_DISPATCHED_FPU_FAST_FLAG_OPS,	0x02, 0x00 },

	{ PMC_EV_K8_LS_SEGMENT_REGISTER_LOAD, 		0x20, 0x7F },
	{ PMC_EV_K8_LS_MICROARCHITECTURAL_RESYNC_BY_SELF_MODIFYING_CODE,
	  						0x21, 0x00 },
	{ PMC_EV_K8_LS_MICROARCHITECTURAL_RESYNC_BY_SNOOP, 0x22, 0x00 },
	{ PMC_EV_K8_LS_BUFFER2_FULL,			0x23, 0x00 },
	{ PMC_EV_K8_LS_LOCKED_OPERATION,		0x24, 0x07 },
	{ PMC_EV_K8_LS_MICROARCHITECTURAL_LATE_CANCEL,	0x25, 0x00 },
	{ PMC_EV_K8_LS_RETIRED_CFLUSH_INSTRUCTIONS,	0x26, 0x00 },
	{ PMC_EV_K8_LS_RETIRED_CPUID_INSTRUCTIONS,	0x27, 0x00 },

	{ PMC_EV_K8_DC_ACCESS,				0x40, 0x00 },
	{ PMC_EV_K8_DC_MISS,				0x41, 0x00 },
	{ PMC_EV_K8_DC_REFILL_FROM_L2,			0x42, 0x1F },
	{ PMC_EV_K8_DC_REFILL_FROM_SYSTEM,		0x43, 0x1F },
	{ PMC_EV_K8_DC_COPYBACK,			0x44, 0x1F },
	{ PMC_EV_K8_DC_L1_DTLB_MISS_AND_L2_DTLB_HIT,	0x45, 0x00 },
	{ PMC_EV_K8_DC_L1_DTLB_MISS_AND_L2_DTLB_MISS,	0x46, 0x00 },
	{ PMC_EV_K8_DC_MISALIGNED_DATA_REFERENCE,	0x47, 0x00 },
	{ PMC_EV_K8_DC_MICROARCHITECTURAL_LATE_CANCEL,	0x48, 0x00 },
	{ PMC_EV_K8_DC_MICROARCHITECTURAL_EARLY_CANCEL, 0x49, 0x00 },
	{ PMC_EV_K8_DC_ONE_BIT_ECC_ERROR,		0x4A, 0x03 },
	{ PMC_EV_K8_DC_DISPATCHED_PREFETCH_INSTRUCTIONS, 0x4B, 0x07 },
	{ PMC_EV_K8_DC_DCACHE_ACCESSES_BY_LOCKS,	0x4C, 0x03 },

	{ PMC_EV_K8_BU_CPU_CLK_UNHALTED,		0x76, 0x00 },
	{ PMC_EV_K8_BU_INTERNAL_L2_REQUEST,		0x7D, 0x1F },
	{ PMC_EV_K8_BU_FILL_REQUEST_L2_MISS,		0x7E, 0x07 },
	{ PMC_EV_K8_BU_FILL_INTO_L2,			0x7F, 0x03 },

	{ PMC_EV_K8_IC_FETCH,				0x80, 0x00 },
	{ PMC_EV_K8_IC_MISS,				0x81, 0x00 },
	{ PMC_EV_K8_IC_REFILL_FROM_L2,			0x82, 0x00 },
	{ PMC_EV_K8_IC_REFILL_FROM_SYSTEM,		0x83, 0x00 },
	{ PMC_EV_K8_IC_L1_ITLB_MISS_AND_L2_ITLB_HIT,	0x84, 0x00 },
	{ PMC_EV_K8_IC_L1_ITLB_MISS_AND_L2_ITLB_MISS,	0x85, 0x00 },
	{ PMC_EV_K8_IC_MICROARCHITECTURAL_RESYNC_BY_SNOOP, 0x86, 0x00 },
	{ PMC_EV_K8_IC_INSTRUCTION_FETCH_STALL,		0x87, 0x00 },
	{ PMC_EV_K8_IC_RETURN_STACK_HIT,		0x88, 0x00 },
	{ PMC_EV_K8_IC_RETURN_STACK_OVERFLOW,		0x89, 0x00 },

	{ PMC_EV_K8_FR_RETIRED_X86_INSTRUCTIONS,	0xC0, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_UOPS,			0xC1, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_BRANCHES,		0xC2, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_BRANCHES_MISPREDICTED,	0xC3, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_TAKEN_BRANCHES,		0xC4, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_TAKEN_BRANCHES_MISPREDICTED, 0xC5, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_FAR_CONTROL_TRANSFERS,	0xC6, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_RESYNCS,			0xC7, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_NEAR_RETURNS,		0xC8, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_NEAR_RETURNS_MISPREDICTED, 0xC9, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_TAKEN_BRANCHES_MISPREDICTED_BY_ADDR_MISCOMPARE,
							0xCA, 0x00 },
	{ PMC_EV_K8_FR_RETIRED_FPU_INSTRUCTIONS,	0xCB, 0x0F },
	{ PMC_EV_K8_FR_RETIRED_FASTPATH_DOUBLE_OP_INSTRUCTIONS,
							0xCC, 0x07 },
	{ PMC_EV_K8_FR_INTERRUPTS_MASKED_CYCLES,	0xCD, 0x00 },
	{ PMC_EV_K8_FR_INTERRUPTS_MASKED_WHILE_PENDING_CYCLES, 0xCE, 0x00 },
	{ PMC_EV_K8_FR_TAKEN_HARDWARE_INTERRUPTS,	0xCF, 0x00 },

	{ PMC_EV_K8_FR_DECODER_EMPTY,			0xD0, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALLS,			0xD1, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_FROM_BRANCH_ABORT_TO_RETIRE,
							0xD2, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_FOR_SERIALIZATION, 0xD3, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_FOR_SEGMENT_LOAD,	0xD4, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_WHEN_REORDER_BUFFER_IS_FULL,
							0xD5, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_WHEN_RESERVATION_STATIONS_ARE_FULL,
							0xD6, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_WHEN_FPU_IS_FULL,	0xD7, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_WHEN_LS_IS_FULL,	0xD8, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_WHEN_WAITING_FOR_ALL_TO_BE_QUIET,
							0xD9, 0x00 },
	{ PMC_EV_K8_FR_DISPATCH_STALL_WHEN_FAR_XFER_OR_RESYNC_BRANCH_PENDING,
							0xDA, 0x00 },
	{ PMC_EV_K8_FR_FPU_EXCEPTIONS,			0xDB, 0x0F },
	{ PMC_EV_K8_FR_NUMBER_OF_BREAKPOINTS_FOR_DR0,	0xDC, 0x00 },
	{ PMC_EV_K8_FR_NUMBER_OF_BREAKPOINTS_FOR_DR1,	0xDD, 0x00 },
	{ PMC_EV_K8_FR_NUMBER_OF_BREAKPOINTS_FOR_DR2,	0xDE, 0x00 },
	{ PMC_EV_K8_FR_NUMBER_OF_BREAKPOINTS_FOR_DR3,	0xDF, 0x00 },

	{ PMC_EV_K8_NB_MEMORY_CONTROLLER_PAGE_ACCESS_EVENT, 0xE0, 0x7 },
	{ PMC_EV_K8_NB_MEMORY_CONTROLLER_PAGE_TABLE_OVERFLOW, 0xE1, 0x00 },
	{ PMC_EV_K8_NB_MEMORY_CONTROLLER_DRAM_COMMAND_SLOTS_MISSED,
							0xE2, 0x00 },
	{ PMC_EV_K8_NB_MEMORY_CONTROLLER_TURNAROUND,	0xE3, 0x07 },
	{ PMC_EV_K8_NB_MEMORY_CONTROLLER_BYPASS_SATURATION, 0xE4, 0x0F },
	{ PMC_EV_K8_NB_SIZED_COMMANDS,			0xEB, 0x7F },
	{ PMC_EV_K8_NB_PROBE_RESULT,			0xEC, 0x0F },
	{ PMC_EV_K8_NB_HT_BUS0_BANDWIDTH,		0xF6, 0x0F },
	{ PMC_EV_K8_NB_HT_BUS1_BANDWIDTH,		0xF7, 0x0F },
	{ PMC_EV_K8_NB_HT_BUS2_BANDWIDTH,		0xF8, 0x0F }

};

const int amd_event_codes_size = nitems(amd_event_codes);

/*
 * This struct holds per-processor information.
 *
 * pc_global_mask marks the core counters that must run on this CPU now.
 * pc_virtual_mask marks per-process counters that wait to start at the
 * next context switch.  The switch clears this mask each time, so it
 * never holds a system-wide counter.  System counters and per-process
 * counters always use different row indices.  They never share one
 * GLOBAL_CTL bit.
 */
struct amd_cpu {
	struct pmc_hw	*pc_amdpmcs;
	volatile u_int	pc_global_mask;
	volatile u_int	pc_virtual_mask;
	volatile u_int	pc_gate_depth;
};
static struct amd_cpu **amd_pcpu;

/* Populated by amd_init_policy(); PRECISERETIRE is OR-ed in per-allocation. */
static uint64_t amd_core_allowed_mask;
static uint64_t amd_l3_allowed_mask;
static uint64_t amd_df_allowed_mask;
static uint64_t amd_umc_allowed_mask;

static uint64_t amd_core_extra_mask;
static uint64_t amd_l3_extra_mask;
static uint64_t amd_df_extra_mask;
static uint64_t amd_umc_extra_mask;

static bool amd_perfmon_v2;
/* Mask with one bit for each core counter */
static uint64_t amd_global_cntr_mask;

/*
 * Number of process-mode merge PMCs using each odd core row as their
 * partner counter. Lets amd_can_assign_pmc() keep other events off a
 * reserved odd row. Protected by pmc_sx.
 */
static u_int amd_process_mode_merge_table[AMD_PMC_CORE_MAX];

SYSCTL_DECL(_kern_hwpmc);

SYSCTL_U64(_kern_hwpmc, OID_AUTO, amd_core_extra_mask, CTLFLAG_RDTUN,
    &amd_core_extra_mask, 0,
    "Extra allowed bits in AMD core PMU PERFEVTSEL (override; default 0)");

SYSCTL_U64(_kern_hwpmc, OID_AUTO, amd_l3_extra_mask, CTLFLAG_RDTUN,
    &amd_l3_extra_mask, 0,
    "Extra allowed bits in AMD L3 PMU control (override; default 0)");

SYSCTL_U64(_kern_hwpmc, OID_AUTO, amd_df_extra_mask, CTLFLAG_RDTUN,
    &amd_df_extra_mask, 0,
    "Extra allowed bits in AMD DF PMU control (override; default 0)");

SYSCTL_U64(_kern_hwpmc, OID_AUTO, amd_umc_extra_mask, CTLFLAG_RDTUN,
    &amd_umc_extra_mask, 0,
    "Extra allowed bits in AMD UMC PMU control (override; default 0)");

SYSCTL_BOOL(_kern_hwpmc, OID_AUTO, amd_perfmon_v2, CTLFLAG_RD,
    &amd_perfmon_v2, 0,
    "AMD PerfMonV2 global-control path selected (read-only)");

/*
 * Return true if 'config' on row 'ri' selects an event that needs a
 * merged counter pair.  Used only when deciding at allocation time.
 */
static __inline bool
amd_is_merge_event(int ri, uint64_t config)
{
	return (amd_merge_event_supported &&
	    amd_pmcdesc[ri].pm_subclass == PMC_AMD_SUB_CLASS_CORE &&
	    (config & AMD_PMC_EVENTMASK) == AMD_PMC_FPRETSSSEAVXOPS);
}

/*
 * Return true if 'pm' was allocated as a merge event and owns a
 * placeholder for its odd counter.  False for the placeholder itself.
 */
static __inline bool
amd_pmc_is_merge(const struct pmc *pm)
{
	return ((pm->pm_md.pm_amd.pmc_merge_event != NULL) &&
	    (pm->pm_flags & PMC_F_MERGE_EVENT) == 0);
}

/* True if pm's placeholder holds the odd counter on this CPU. */
static __inline bool
amd_merge_installed(int cpu, int ri, const struct pmc *pm)
{
	return (amd_pmc_is_merge(pm) &&
	    amd_pcpu[cpu]->pc_amdpmcs[ri + 1].phw_pmc ==
	    pm->pm_md.pm_amd.pmc_merge_event);
}

/*
 * Check whether a merge event on even core row 'ri' may also use the
 * odd counter ri + 1.  A system-mode merge needs that counter free on
 * its own CPU.  A process-mode merge can run on any CPU, so the whole
 * odd row may only be shared with other process-mode merges.
 */
static bool
amd_merge_can_reserve(int cpu, int ri, struct pmc *pm)
{
	struct pmc_hw *phw_odd;
	int disp, odd;

	odd = ri + 1;
	if ((ri & 1) != 0 || odd >= amd_core_npmcs)
		return (false);

	disp = pmc_getrowdisp(amd_core_pmc_baseri + odd);

	if (PMC_IS_SYSTEM_MODE(PMC_TO_MODE(pm))) {
		phw_odd = &amd_pcpu[cpu]->pc_amdpmcs[odd];
		if ((phw_odd->phw_state & PMC_PHW_FLAG_IS_ENABLED) == 0 ||
		    phw_odd->phw_pmc != NULL ||
		    disp > 0 ||
		    amd_process_mode_merge_table[odd] != 0)
			return (false);
	} else {
		/*
		 * Each process-mode merge adds one thread mark and
		 * one table count, so the row is free for us only if
		 * every thread mark belongs to a merge.
		 */
		if (disp != (int)amd_process_mode_merge_table[odd])
			return (false);
	}
	return (true);
}

static void
amd_merge_reserve(int ri, struct pmc *pm)
{
	pmc_markrowdisp(amd_core_pmc_baseri + ri + 1, PMC_TO_MODE(pm));
	if (PMC_IS_VIRTUAL_MODE(PMC_TO_MODE(pm)))
		amd_process_mode_merge_table[ri + 1]++;
}

static void
amd_merge_unreserve(int ri, struct pmc *pm)
{
	pmc_unmarkrowdisp(amd_core_pmc_baseri + ri + 1, PMC_TO_MODE(pm));
	if (PMC_IS_VIRTUAL_MODE(PMC_TO_MODE(pm)))
		amd_process_mode_merge_table[ri + 1]--;
}

static void
amd_init_policy(void)
{
	int family;

	family = CPUID_TO_FAMILY(cpu_id);

	amd_core_allowed_mask = AMD_VALID_BITS;

	amd_l3_allowed_mask = (family <= 0x17) ?
	    AMD_PMC_L3_FAMILY17_MASK : AMD_PMC_L3_FAMILY19_MASK;

	amd_df_allowed_mask = (family <= 0x19 && !amd_perfmon_v2) ?
	    AMD_PMC_DF_FAMILY17_MASK : AMD_PMC_DF_FAMILY1A_MASK;

	amd_umc_allowed_mask = AMD_PMC_UMC_MASK;
}

static uint64_t
amd_config_mask(enum sub_class subclass, uint64_t caps)
{

	switch (subclass) {
	case PMC_AMD_SUB_CLASS_CORE:
		return (amd_core_allowed_mask | amd_core_extra_mask |
		    (((caps & PMC_CAP_PRECISE) != 0) ?
		    AMD_PMC_PRECISERETIRE : 0));
	case PMC_AMD_SUB_CLASS_L3_CACHE:
		return (amd_l3_allowed_mask | amd_l3_extra_mask);
	case PMC_AMD_SUB_CLASS_DATA_FABRIC:
		return (amd_df_allowed_mask | amd_df_extra_mask);
	case PMC_AMD_SUB_CLASS_UMC:
		return (amd_umc_allowed_mask | amd_umc_extra_mask);
	default:
		return (0);
	}
}

static __inline u_int
amd_v2_counter_mask(int ri)
{
	KASSERT(ri >= 0 && ri < amd_core_npmcs,
	    ("[amd,%d] illegal core row-index %d", __LINE__, ri));
	return (1U << ri);
}

static __inline void
amd_v2_assert_mask(u_int mask)
{
	KASSERT((mask & ~(u_int)amd_global_cntr_mask) == 0,
	    ("[amd,%d] invalid GLOBAL_CTL mask %#x", __LINE__, mask));
}

static __inline void
amd_v2_publish_mask(int cpu)
{
	struct amd_cpu *pac;
	u_int mask;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	pac = amd_pcpu[cpu];
	KASSERT(pac != NULL,
	    ("[amd,%d] null per-cpu, cpu %d", __LINE__, cpu));
	mask = atomic_load_acq_int(&pac->pc_global_mask);
	amd_v2_assert_mask(mask);
	if (atomic_load_acq_int(&pac->pc_gate_depth) == 0)
		wrmsr(AMD_PMC_GLOBAL_CTL, mask);
}

static void
amd_v2_stage_virtual(int cpu, int ri)
{
	struct amd_cpu *pac;
	u_int mask;

	pac = amd_pcpu[cpu];
	mask = amd_v2_counter_mask(ri);
	atomic_set_int(&pac->pc_virtual_mask, mask);
}

static int
amd_start_pmc_all_v2(int cpu)
{
	struct amd_cpu *pac;
	u_int mask;

	pac = amd_pcpu[cpu];
	mask = atomic_load_acq_int(&pac->pc_virtual_mask);
	if (mask == 0)
		return (0);
	amd_v2_assert_mask(mask);
	atomic_set_int(&pac->pc_global_mask, mask);
	amd_v2_publish_mask(cpu);
	return (0);
}

/* Clear only the staged virtual bits.  System-wide counters keep running. */
static int
amd_stop_pmc_all_v2(int cpu)
{
	struct amd_cpu *pac;
	u_int mask;

	pac = amd_pcpu[cpu];
	mask = atomic_readandclear_int(&pac->pc_virtual_mask);
	if (mask == 0)
		return (0);
	amd_v2_assert_mask(mask);
	atomic_clear_int(&pac->pc_global_mask, mask);
	amd_v2_publish_mask(cpu);
	return (0);
}

static void
amd_v2_forget_core(int cpu, int ri, struct pmc *pm)
{
	struct amd_cpu *pac;
	u_int mask;

	pac = amd_pcpu[cpu];
	mask = amd_v2_counter_mask(ri);
	if (PMC_IS_VIRTUAL_MODE(PMC_TO_MODE(pm)))
		atomic_clear_int(&pac->pc_virtual_mask, mask);
	if ((atomic_load_acq_int(&pac->pc_global_mask) & mask) != 0) {
		atomic_clear_int(&pac->pc_global_mask, mask);
		amd_v2_publish_mask(cpu);
	}
}

static __inline void
amd_v2_disable_all(void)
{
	wrmsr(AMD_PMC_GLOBAL_CTL, 0);
}

static void
amd_v2_freeze_core(int cpu)
{
	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	atomic_add_int(&amd_pcpu[cpu]->pc_gate_depth, 1);
	amd_v2_disable_all();
}

static void
amd_v2_thaw_core(int cpu)
{
	u_int old;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	old = atomic_fetchadd_int(&amd_pcpu[cpu]->pc_gate_depth, -1);
	KASSERT(old > 0,
	    ("AMD PMC gate-depth underflow on CPU %d", cpu));
	if (old == 1) {
		u_int mask;

		mask = atomic_load_acq_int(&amd_pcpu[cpu]->pc_global_mask);
		amd_v2_assert_mask(mask);
		wrmsr(AMD_PMC_GLOBAL_CTL, mask);
	}
}

/*
 * Read a PMC value from the MSR.
 */
static int
amd_read_pmc(int cpu, int ri, struct pmc *pm, pmc_value_t *v)
{
	const struct amd_descr *pd;
	struct pmc_pcpu_state *pps;
	pmc_value_t tmp;
	enum pmc_mode mode;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row-index %d", __LINE__, ri));
	KASSERT(amd_pcpu[cpu],
	    ("[amd,%d] null per-cpu, cpu %d", __LINE__, cpu));

	pd = &amd_pmcdesc[ri];
	mode = PMC_TO_MODE(pm);

	PMCDBG2(MDP, REA, 1, "amd-read id=%d class=%d", ri,
	    pd->pm_descr.pd_class);

	tmp = rdmsr(pd->pm_perfctr); /* RDMSR serializes */
	PMCDBG2(MDP, REA, 2, "amd-read (pre-munge) id=%d -> %jd", ri, tmp);
	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_UMC) {
		/*
		 * UMC counters saturate at 2^48 instead of wrapping.  Clear
		 * bit 47 once it is set and keep the carries in software.
		 */
		pps = &pm->pm_pcpu_state[cpu];
		if ((tmp & (1ULL << 47)) != 0) {
			tmp &= ~(1ULL << 47);
			wrmsr(pd->pm_perfctr, tmp);
			pps->pps_overflowcnt++;
		}
		tmp += (pmc_value_t)pps->pps_overflowcnt << 47;
	} else if (PMC_IS_SAMPLING_MODE(mode)) {
		/*
		 * Clamp value to 0 if the counter just overflowed,
		 * otherwise the returned reload count would wrap to a
		 * huge value.
		 */
		if ((tmp & (1ULL << 47)) == 0)
			tmp = 0;
		else {
			/* Sign extend 48 bit value to 64 bits. */
			tmp = (pmc_value_t) ((int64_t)(tmp << 16) >> 16);
			tmp = AMD_PERFCTR_VALUE_TO_RELOAD_COUNT(tmp);
		}
	}
	*v = tmp;

	PMCDBG2(MDP, REA, 2, "amd-read (post-munge) id=%d -> %jd", ri, *v);

	return (0);
}

/*
 * Write a PMC MSR.
 */
static int
amd_write_pmc(int cpu, int ri, struct pmc *pm, pmc_value_t v)
{
	const struct amd_descr *pd, *pd_merge;
	enum pmc_mode mode;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row-index %d", __LINE__, ri));

	pd = &amd_pmcdesc[ri];
	pd_merge = &amd_pmcdesc[ri + 1];

	mode = PMC_TO_MODE(pm);

	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_UMC) {
		/* Bits 47 and up are kept in software, see amd_read_pmc(). */
		pm->pm_pcpu_state[cpu].pps_overflowcnt = v >> 47;
		v &= (1ULL << 47) - 1;
	} else if (PMC_IS_SAMPLING_MODE(mode)) {
		if (amd_merge_installed(cpu, ri, pm)) {
			wrmsr(pd_merge->pm_perfctr,
			    AMD_PMC_MERGE_EVENT_PRELOAD_SAMPLING);
		}

		/* use 2's complement of the count for sampling mode PMCs */
		v = AMD_RELOAD_COUNT_TO_PERFCTR_VALUE(v);
	} else {
		if (amd_merge_installed(cpu, ri, pm)) {
			wrmsr(pd_merge->pm_perfctr, 0);
		}
	}

	PMCDBG3(MDP, WRI, 1, "amd-write cpu=%d ri=%d v=%jx", cpu, ri, v);

	/* write the PMC value */
	wrmsr(pd->pm_perfctr, v);
	return (0);
}

/*
 * Configure hardware PMC according to the configuration recorded in 'pm'.
 */
static int
amd_config_pmc(int cpu, int ri, struct pmc *pm)
{
	struct pmc_hw *phw, *phw_merge;

	PMCDBG3(MDP, CFG, 1, "cpu=%d ri=%d pm=%p", cpu, ri, pm);

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row-index %d", __LINE__, ri));

	phw = &amd_pcpu[cpu]->pc_amdpmcs[ri];
	phw_merge = &amd_pcpu[cpu]->pc_amdpmcs[ri + 1];

	KASSERT(pm == NULL || phw->phw_pmc == NULL,
	    ("[amd,%d] pm=%p phw->pm=%p hwpmc not unconfigured",
		__LINE__, pm, phw->phw_pmc));

	if (amd_perfmon_v2 && pm == NULL && phw->phw_pmc != NULL &&
	    amd_pmcdesc[ri].pm_subclass == PMC_AMD_SUB_CLASS_CORE)
		amd_v2_forget_core(cpu, ri, phw->phw_pmc);

	if (pm != NULL) {
		if (amd_pmc_is_merge(pm)) {
			KASSERT(phw_merge->phw_pmc == NULL,
			    ("[amd,%d] merge pair ri %d odd counter busy: %p",
			    __LINE__, ri, phw_merge->phw_pmc));
			if (phw_merge->phw_pmc == NULL) {
				phw_merge->phw_pmc =
				    pm->pm_md.pm_amd.pmc_merge_event;
				/*
				 * Hold the PMC until this CPU removes the
				 * placeholder: switch-out drops the core's
				 * runcount before it deconfigures, and
				 * release only waits for zero.
				 */
				counter_u64_add(pm->pm_runcount, 1);
			}
		}
	} else {
		if (phw->phw_pmc != NULL &&
		    amd_pmc_is_merge(phw->phw_pmc) &&
		    phw_merge->phw_pmc ==
		    phw->phw_pmc->pm_md.pm_amd.pmc_merge_event) {
			/*
			 * Clear the odd counter on every deconfigure, not only
			 * in stop: a stalled PMC is deconfigured without being
			 * stopped.  A leftover MergeEvent would make the next
			 * user of the even counter count in merged mode.
			 */
			if (amd_perfmon_v2) {
				amd_v2_forget_core(cpu, ri + 1, phw->phw_pmc);
			}
			wrmsr(amd_pmcdesc[ri + 1].pm_evsel, 0);
			wrmsr(amd_pmcdesc[ri + 1].pm_perfctr, 0);
			phw_merge->phw_pmc = pm;
			/*
			 * Last use of the old PMC: release may free it
			 * after this.
			 */
			counter_u64_add(phw->phw_pmc->pm_runcount, -1);
		}
	}

	phw->phw_pmc = pm;
	return (0);
}

/*
 * Retrieve a configured PMC pointer from hardware state.
 */
static int
amd_get_config(int cpu, int ri, struct pmc **ppm)
{
	*ppm = amd_pcpu[cpu]->pc_amdpmcs[ri].phw_pmc;

	/*
	 * Hide the merge placeholder: it is not a real PMC and has no run
	 * count or per-CPU state for the MI code to use.
	 */
	if (*ppm != NULL && ((*ppm)->pm_flags & PMC_F_MERGE_EVENT) != 0)
		*ppm = NULL;
	return (0);
}

/*
 * Machine-dependent actions taken during the context switch in of a
 * thread.
 */
static int
amd_switch_in(struct pmc_cpu *pc __pmcdbg_used, struct pmc_process *pp)
{
	PMCDBG3(MDP, SWI, 1, "pc=%p pp=%p enable-msr=%d", pc, pp,
	    (pp->pp_flags & PMC_PP_ENABLE_MSR_ACCESS) != 0);

	/* enable the RDPMC instruction if needed */
	if (pp->pp_flags & PMC_PP_ENABLE_MSR_ACCESS)
		load_cr4(rcr4() | CR4_PCE);

	return (0);
}

/*
 * Machine-dependent actions taken during the context switch out of a
 * thread.
 */
static int
amd_switch_out(struct pmc_cpu *pc __pmcdbg_used,
    struct pmc_process *pp __pmcdbg_used)
{
	PMCDBG3(MDP, SWO, 1, "pc=%p pp=%p enable-msr=%d", pc, pp, pp ?
	    (pp->pp_flags & PMC_PP_ENABLE_MSR_ACCESS) == 1 : 0);

	/* always turn off the RDPMC instruction */
	load_cr4(rcr4() & ~CR4_PCE);

	return (0);
}

/*
 * Check if an event can use row index 'ri'.
 */
static int
amd_can_assign_pmc(int ri, int cpu, struct pmc *pm,
    const struct pmc_op_pmcallocate *a)
{
	const struct pmc_descr *pd;
	uint64_t allowed_unitmask, caps, config, unitmask;
	enum pmc_event pe;
	int i;

	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row index %d", __LINE__, ri));

	pd = &amd_pmcdesc[ri].pm_descr;

	if (pd->pd_class != a->pm_class)
		return (EINVAL);

	caps = pm->pm_caps;

	/* Validate sub-class. */
	if (amd_pmcdesc[ri].pm_subclass != a->pm_md.pm_amd.pm_amd_sub_class)
		return (EINVAL);

	/*
	 * The L3, DF and UMC counters are shared by several CPUs, so a
	 * process-mode PMC would be loaded on more than one of them, and
	 * amd_intr() does not handle their overflow.
	 */
	if (amd_pmcdesc[ri].pm_subclass != PMC_AMD_SUB_CLASS_CORE &&
	    a->pm_mode != PMC_MODE_SC)
		return (EXTERROR(EINVAL,
		    "AMD L3, DF and UMC counters support only system counting"));

	/*
	 * pmc_allocate() checks the capabilities against the class only,
	 * and the class has those of the core counters.
	 */
	if ((caps & ~pd->pd_caps) != 0)
		return (EXTERROR(EINVAL,
		    "AMD PMC row %ju does not support capabilities %#jx",
		    (uintmax_t)ri, (uintmax_t)(caps & ~pd->pd_caps)));

	/*
	 * Only the driver may program the MergeEvent.  Selected directly,
	 * it would merge this counter with its even neighbor and corrupt
	 * another PMC's count.
	 */
	if ((amd_pmcdesc[ri].pm_subclass == PMC_AMD_SUB_CLASS_CORE) &&
	    (a->pm_md.pm_amd.pm_amd_config & AMD_PMC_EVENTMASK) ==
	    AMD_PMC_TO_EVENTMASK(AMD_PMC_MERGE_EVENT))
		return (EINVAL);

	/*
	 * An odd core row reserved by a process-mode merge is busy on
	 * every CPU, because the merge PMC can run on any of them.
	 */
	if ((ri & 1) != 0 && ri < amd_core_npmcs &&
	    amd_process_mode_merge_table[ri] != 0)
		return (EINVAL);

	/* PMC_F_EV_PMU: config comes from pmu-events tables. */
	if ((a->pm_flags & PMC_F_EV_PMU) != 0) {
		config = a->pm_md.pm_amd.pm_amd_config;
		if ((config & ~amd_config_mask(amd_pmcdesc[ri].pm_subclass,
		    caps)) != 0)
			return (EXTERROR(EINVAL,
			    "AMD PMU config has unsupported bits %#jx",
			    (uintmax_t)(config & ~amd_config_mask(
			    amd_pmcdesc[ri].pm_subclass, caps))));

		/*
		 * Large Increment per Cycle events need two counters: the
		 * even counter counts the event, and the next odd counter
		 * runs the MergeEvent as its upper 16 bits.  hwpmc assigns
		 * one row per PMC, so the driver reserves the odd row itself;
		 * see amd_merge_can_reserve().
		 */
		if (amd_is_merge_event(ri, config)) {
			if (!amd_merge_can_reserve(cpu, ri, pm))
				return (EINVAL);
		}

		return (0);
	}

	/*
	 * From here: validation for 'legacy' events via amd_event_codes[].
	 */

	/* The legacy event table has only core events. */
	if (amd_pmcdesc[ri].pm_subclass != PMC_AMD_SUB_CLASS_CORE)
		return (EXTERROR(EINVAL,
		    "AMD L3, DF and UMC counters need a pmu-events event"));

	pe = a->pm_ev;
	config = allowed_unitmask = 0;
	for (i = 0; i < amd_event_codes_size; i++) {
		if (amd_event_codes[i].pe_ev == pe) {
			config =
			    AMD_PMC_TO_EVENTMASK(amd_event_codes[i].pe_code);
			allowed_unitmask =
			    AMD_PMC_TO_UNITMASK(amd_event_codes[i].pe_mask);
			break;
		}
	}
	if (i == amd_event_codes_size)
		return (EXTERROR(EINVAL,
		    "AMD legacy event %ju is not supported",
		    (uintmax_t)pe));

	unitmask = a->pm_md.pm_amd.pm_amd_config & AMD_PMC_UNITMASK;
	if ((unitmask & ~allowed_unitmask) != 0) /* disallow reserved bits */
		return (EXTERROR(EINVAL,
		    "AMD unitmask %#jx exceeds allowed mask %#jx",
		    (uintmax_t)unitmask, (uintmax_t)allowed_unitmask));

	return (0);
}

/*
 * Check if a given PMC allocation is feasible.
 */
static int
amd_allocate_pmc(int cpu, int ri, struct pmc *pm,
    const struct pmc_op_pmcallocate *a)
{
	struct pmc *pmc_merge;
	uint64_t allowed_unitmask, caps, config, unitmask;
	enum pmc_event pe;
	int error, i;

	error = amd_can_assign_pmc(ri, cpu, pm, a);
	if (error != 0)
		return (error);

	caps = pm->pm_caps;
	PMCDBG2(MDP, ALL, 1,"amd-allocate ri=%d caps=0x%x", ri, caps);

	/* PMC_F_EV_PMU: config comes from pmu-events tables. */
	if ((a->pm_flags & PMC_F_EV_PMU) != 0) {
		config = a->pm_md.pm_amd.pm_amd_config;
		pm->pm_md.pm_amd.pm_amd_evsel = config;

		/*
		 * Allocate a placeholder PMC for the odd counter.  It fills
		 * the odd slot while the merge PMC is configured on a CPU,
		 * and is marked with PMC_F_MERGE_EVENT so the interrupt
		 * handlers and amd_get_config() skip it.
		 * amd_can_assign_pmc() has already checked the reservation.
		 */
		if (amd_is_merge_event(ri, config)) {
			pmc_merge = malloc(sizeof(struct pmc), M_PMC,
			    M_WAITOK | M_ZERO);
			pmc_merge->pm_id = PMC_ID_MAKE_ID(a->pm_cpu, a->pm_mode,
			    a->pm_class, amd_core_pmc_baseri + ri + 1);
			pmc_merge->pm_event = pm->pm_event;
			pmc_merge->pm_state = PMC_STATE_ALLOCATED;
			pmc_merge->pm_caps  = pm->pm_caps;
			pmc_merge->pm_flags = pm->pm_flags | PMC_F_MERGE_EVENT;
			pmc_merge->pm_md.pm_amd.pm_amd_evsel =
			    AMD_PMC_TO_EVENTMASK(AMD_PMC_MERGE_EVENT);
			pmc_merge->pm_md.pm_amd.pmc_merge_parent = pm;
			pm->pm_md.pm_amd.pmc_merge_event = pmc_merge;
			amd_merge_reserve(ri, pm);
		}

		PMCDBG2(MDP, ALL, 2, "amd-allocate ri=%d -> config=0x%jx",
		    ri, (uintmax_t)config);
		return (0);
	}

	/*
	 * From here: 'legacy' event configuration via amd_event_codes[].
	 */

	pe = a->pm_ev;
	config = allowed_unitmask = 0;
	for (i = 0; i < amd_event_codes_size; i++) {
		if (amd_event_codes[i].pe_ev == pe) {
			config =
			    AMD_PMC_TO_EVENTMASK(amd_event_codes[i].pe_code);
			allowed_unitmask =
			    AMD_PMC_TO_UNITMASK(amd_event_codes[i].pe_mask);
			break;
		}
	}

	unitmask = a->pm_md.pm_amd.pm_amd_config & AMD_PMC_UNITMASK;
	if (unitmask && (caps & PMC_CAP_QUALIFIER) != 0)
		config |= unitmask;

	if ((caps & PMC_CAP_THRESHOLD) != 0)
		config |= a->pm_md.pm_amd.pm_amd_config & AMD_PMC_COUNTERMASK;

	if ((caps & PMC_CAP_USER) != 0)
		config |= AMD_PMC_USR;
	if ((caps & PMC_CAP_SYSTEM) != 0)
		config |= AMD_PMC_OS;
	if ((caps & (PMC_CAP_USER | PMC_CAP_SYSTEM)) == 0)
		config |= (AMD_PMC_USR|AMD_PMC_OS);

	if ((caps & PMC_CAP_EDGE) != 0)
		config |= AMD_PMC_EDGE;
	if ((caps & PMC_CAP_INVERT) != 0)
		config |= AMD_PMC_INVERT;
	if ((caps & PMC_CAP_INTERRUPT) != 0)
		config |= AMD_PMC_INT;

	pm->pm_md.pm_amd.pm_amd_evsel = config;

	PMCDBG2(MDP, ALL, 2, "amd-allocate ri=%d -> config=0x%x", ri, config);

	return (0);
}

/*
 * Release machine dependent state associated with a PMC.  For a merge
 * PMC, drop the odd counter's reservation and free its placeholder.
 */
static int
amd_release_pmc(int cpu, int ri, struct pmc *pmc)
{
	struct pmc_hw *phw __diagused;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row-index %d", __LINE__, ri));

	phw = &amd_pcpu[cpu]->pc_amdpmcs[ri];

	KASSERT(phw->phw_pmc == NULL,
	    ("[amd,%d] PHW pmc %p non-NULL", __LINE__, phw->phw_pmc));

	/*
	 * The PMC has already been deconfigured on every CPU, so the
	 * placeholder is no longer in any slot and can be freed.
	 */
	if (amd_pmc_is_merge(pmc)) {
		amd_merge_unreserve(ri, pmc);
		free(pmc->pm_md.pm_amd.pmc_merge_event, M_PMC);
		pmc->pm_md.pm_amd.pmc_merge_event = NULL;
	}

	return (0);
}

/*
 * Start a PMC.
 */
static int
amd_start_pmc(int cpu, int ri, struct pmc *pm)
{
	const struct amd_descr *pd, *pd_merge;
	const struct pmc *pmc_merge;
	uint64_t config, config_merge;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row-index %d", __LINE__, ri));

	pd = &amd_pmcdesc[ri];
	pd_merge = &amd_pmcdesc[ri + 1];

	PMCDBG2(MDP, STA, 1, "amd-start cpu=%d ri=%d", cpu, ri);

	/*
	 * Asserts triggered by DF/UMC counters because all DF/UMC MSRs are
	 * shared.  While userspace now honors the per-node flags, we should
	 * enforce this in the kernel.
	 */
	/* turn on the PMC ENABLE bit */
	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_UMC) {
		KASSERT(AMD_PMC_UMC_IS_STOPPED(pd->pm_evsel),
		    ("[amd,%d] pmc%d,cpu%d: Starting active PMC \"%s\"",
		    __LINE__, ri, cpu, pd->pm_descr.pd_name));

		config = pm->pm_md.pm_amd.pm_amd_evsel | AMD_PMC_UMC_ENABLE;
	} else {
		KASSERT(AMD_PMC_IS_STOPPED(pd->pm_evsel),
		    ("[amd,%d] pmc%d,cpu%d: Starting active PMC \"%s\"",
		    __LINE__, ri, cpu, pd->pm_descr.pd_name));

		config = pm->pm_md.pm_amd.pm_amd_evsel | AMD_PMC_ENABLE;
	}

	PMCDBG1(MDP, STA, 2, "amd-start config=0x%x", config);

	/* Enable the MergeEvent on the odd counter before the even one. */
	if (amd_merge_installed(cpu, ri, pm)) {
		pmc_merge = pm->pm_md.pm_amd.pmc_merge_event;
		config_merge =
		    pmc_merge->pm_md.pm_amd.pm_amd_evsel | AMD_PMC_ENABLE;
		wrmsr(pd_merge->pm_evsel, config_merge);
	}

	wrmsr(pd->pm_evsel, config);
	return (0);
}

/* Start one PMC.  pcd_start_all commits the virtual GLOBAL_CTL bits. */
static int
amd_start_pmc_v2(int cpu, int ri, struct pmc *pm)
{
	const struct amd_descr *pd, *pd_merge;
	const struct pmc *pmc_merge;
	enum pmc_mode mode;
	uint64_t config, config_merge;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row-index %d", __LINE__, ri));

	pd = &amd_pmcdesc[ri];
	pd_merge = &amd_pmcdesc[ri + 1];
	mode = PMC_TO_MODE(pm);

	PMCDBG2(MDP, STA, 1, "amd-start-v2 cpu=%d ri=%d", cpu, ri);

	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_CORE &&
	    PMC_IS_VIRTUAL_MODE(mode))
		amd_v2_stage_virtual(cpu, ri);

	/*
	 * Drop a stale overflow status bit before the row goes live.
	 * amd_stop_pmc_v2() waits only OVERFLOW_WAIT_COUNT microseconds
	 * for the old occupant's in-flight NMI.  Group rotation reuses
	 * rows often, so a surviving GLOBAL_STATUS bit would reach the
	 * late handler after the row restarts.  The handler would then
	 * blame this PMC: a false sample, plus a mid-window reload for
	 * the wrong event.  With the bit clear, the late handler finds
	 * no work and treats the NMI as spurious.  Legacy AMD has no
	 * status plane to check, so it only relies on the bounded wait.
	 */
	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_CORE &&
	    PMC_IS_SAMPLING_MODE(mode) &&
	    (rdmsr(AMD_PMC_GLOBAL_STATUS) & (1ULL << ri)) != 0) {
		wrmsr(AMD_PMC_GLOBAL_STATUS_CLR, 1ULL << ri);

		/*
		 * That NMI may still be in flight.  No status bit is left
		 * to claim it, so amd_intr_v2() would return 0 and the NMI
		 * would go unhandled (machdep.panic_on_nmi).  Give the stray
		 * absorber one credit on this CPU.
		 */
		if (DPCPU_GET(nmi_counter) == 0)
			DPCPU_SET(nmi_counter, 1);
	}

	/*
	 * Enable the MergeEvent on the odd counter before the even one.
	 * Its global bit follows the even counter's: staged for process
	 * mode, set directly for system mode.
	 */
	if (amd_merge_installed(cpu, ri, pm)) {
		pmc_merge = pm->pm_md.pm_amd.pmc_merge_event;
		config_merge =
		    pmc_merge->pm_md.pm_amd.pm_amd_evsel | AMD_PMC_ENABLE;
		wrmsr(pd_merge->pm_evsel, config_merge);
		if (PMC_IS_VIRTUAL_MODE(mode))
			amd_v2_stage_virtual(cpu, ri + 1);
		else
			atomic_set_int(&amd_pcpu[cpu]->pc_global_mask,
			    amd_v2_counter_mask(ri + 1));
	}

	/* Enable EVSEL while the virtual slot's global bit is off. */
	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_UMC)
		config = pm->pm_md.pm_amd.pm_amd_evsel | AMD_PMC_UMC_ENABLE;
	else
		config = pm->pm_md.pm_amd.pm_amd_evsel | AMD_PMC_ENABLE;
	wrmsr(pd->pm_evsel, config);

	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_CORE &&
	    PMC_IS_SYSTEM_MODE(mode)) {
		atomic_set_int(&amd_pcpu[cpu]->pc_global_mask,
		    amd_v2_counter_mask(ri));
		amd_v2_publish_mask(cpu);
	}

	return (0);
}

/*
 * Stop a PMC.
 */
static int
amd_stop_pmc(int cpu, int ri, struct pmc *pm)
{
	const struct amd_descr *pd, *pd_merge;
	uint64_t config;
	int i;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row-index %d", __LINE__, ri));

	pd = &amd_pmcdesc[ri];
	pd_merge = &amd_pmcdesc[ri + 1];

	PMCDBG1(MDP, STO, 1, "amd-stop ri=%d", ri);

	/* turn off the PMC ENABLE bit */
	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_UMC) {
		KASSERT(!AMD_PMC_UMC_IS_STOPPED(pd->pm_evsel),
		    ("[amd,%d] PMC%d, CPU%d \"%s\" already stopped",
		    __LINE__, ri, cpu, pd->pm_descr.pd_name));

		config = pm->pm_md.pm_amd.pm_amd_evsel & ~AMD_PMC_UMC_ENABLE;
	} else {
		KASSERT(!AMD_PMC_IS_STOPPED(pd->pm_evsel),
		    ("[amd,%d] PMC%d, CPU%d \"%s\" already stopped",
		    __LINE__, ri, cpu, pd->pm_descr.pd_name));

		config = pm->pm_md.pm_amd.pm_amd_evsel & ~AMD_PMC_ENABLE;
	}

	wrmsr(pd->pm_evsel, config);

	if (amd_merge_installed(cpu, ri, pm)) {
		/*
		 * Clear the odd counter after the even one is disabled, so
		 * no carry is lost. A leftover MergeEvent would make the
		 * next user of the even counter count in merged mode, and
		 * a leftover count would appear as the upper 16 bits of its
		 * value.
		 */
		wrmsr(pd_merge->pm_evsel, 0);
		wrmsr(pd_merge->pm_perfctr, 0);
	}

	/*
	 * Due to NMI latency on newer AMD processors
	 * NMI interrupts are ignored, which leads to
	 * panic or messages based on kernel configuration
	 */

	/* Wait for the count to be reset */
	for (i = 0; i < OVERFLOW_WAIT_COUNT; i++) {
		if (rdmsr(pd->pm_perfctr) & (1 << (pd->pm_descr.pd_width - 1)))
			break;

		DELAY(1);
	}

	return (0);
}

/* Stop one PMC.  pcd_stop_all already zeroed the virtual GLOBAL_CTL bits. */
static int
amd_stop_pmc_v2(int cpu, int ri, struct pmc *pm)
{
	const struct amd_descr *pd, *pd_merge;
	enum pmc_mode mode;
	uint64_t config;
	int i;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU value %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] illegal row-index %d", __LINE__, ri));

	pd = &amd_pmcdesc[ri];
	mode = PMC_TO_MODE(pm);

	PMCDBG1(MDP, STO, 1, "amd-stop-v2 ri=%d", ri);

	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_CORE &&
	    PMC_IS_SYSTEM_MODE(mode)) {
		atomic_clear_int(&amd_pcpu[cpu]->pc_global_mask,
		    amd_v2_counter_mask(ri));
		amd_v2_publish_mask(cpu);
	}

	if (amd_merge_installed(cpu, ri, pm)) {
		pd_merge = &amd_pmcdesc[ri + 1];

		atomic_clear_int(&amd_pcpu[cpu]->pc_global_mask,
		    amd_v2_counter_mask(ri + 1));
		amd_v2_publish_mask(cpu);

		/*
		 * Clear the odd counter's global bit, MergeEvent and count.
		 * The even counter's global bit is already off, so no carry
		 * is lost. See amd_stop_pmc() for why this is needed.
		 */
		wrmsr(pd_merge->pm_evsel, 0);
		wrmsr(pd_merge->pm_perfctr, 0);
	}

	/* Disable EVSEL after the counter's global bit is off. */
	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_UMC)
		config = pm->pm_md.pm_amd.pm_amd_evsel & ~AMD_PMC_UMC_ENABLE;
	else
		config = pm->pm_md.pm_amd.pm_amd_evsel & ~AMD_PMC_ENABLE;
	wrmsr(pd->pm_evsel, config);

	/* Wait out an in-flight overflow NMI.  The handler clears the status bit. */
	if (pd->pm_subclass == PMC_AMD_SUB_CLASS_CORE &&
	    PMC_IS_SAMPLING_MODE(mode)) {
		for (i = 0; i < OVERFLOW_WAIT_COUNT; i++) {
			if ((rdmsr(AMD_PMC_GLOBAL_STATUS) & (1ULL << ri)) == 0)
				break;

			DELAY(1);
		}
	}

	return (0);
}

/*
 * Interrupt handler.  This function needs to return '1' if the
 * interrupt was this CPU's PMCs or '0' otherwise.  It is not allowed
 * to sleep or do anything a 'fast' interrupt handler is not allowed
 * to do.
 */
static int
amd_intr(struct trapframe *tf)
{
	struct amd_cpu *pac;
	struct pmc *pm;
	pmc_value_t v;
	uint64_t config, evsel, perfctr;
	uint32_t active = 0, count = 0;
	int i, error, ibs, retval, cpu;

	cpu = curcpu;
	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] out of range CPU %d", __LINE__, cpu));

	PMCDBG3(MDP, INT, 1, "cpu=%d tf=%p um=%d", cpu, tf, TRAPF_USERMODE(tf));

	retval = 0;

	pac = amd_pcpu[cpu];

	/*
	 * IBS and the core counters share the NMI, and one NMI can stand for
	 * both.  Service the core counters even when IBS claims the NMI: an
	 * overflow that is not serviced is never reloaded, and its counter
	 * stops sampling.
	 */
	ibs = pmc_ibs_intr(tf);

	/*
	 * look for all PMCs that have interrupted:
	 * - look for a running, sampling PMC which has overflowed
	 *   and which has a valid 'struct pmc' association
	 *
	 * If found, we call a helper to process the interrupt.
	 *
	 * PMCs interrupting at the same time are collapsed into
	 * a single interrupt. Check all the valid pmcs for
	 * overflow.
	 */
	for (i = 0; i < amd_npmcs; i++) {
		if (amd_pmcdesc[i].pm_subclass != PMC_AMD_SUB_CLASS_CORE)
		    break;

		if ((pm = pac->pc_amdpmcs[i].phw_pmc) == NULL ||
		    !PMC_IS_SAMPLING_MODE(PMC_TO_MODE(pm)) ||
		    (pm->pm_flags & PMC_F_MERGE_EVENT)) {
			continue;
		}

		/* Consider pmc with valid handle as active */
		active++;

		if (!AMD_PMC_HAS_OVERFLOWED(i))
			continue;

		retval = 1;	/* Found an interrupting PMC. */

		if (pm->pm_state != PMC_STATE_RUNNING)
			continue;

		/* Stop the PMC, reload count. */
		evsel   = amd_pmcdesc[i].pm_evsel;
		perfctr = amd_pmcdesc[i].pm_perfctr;
		v       = pm->pm_sc.pm_reloadcount;
		config  = rdmsr(evsel);

		if (amd_pmcdesc[i].pm_subclass == PMC_AMD_SUB_CLASS_UMC) {
			KASSERT((config & ~AMD_PMC_UMC_ENABLE) ==
			    (pm->pm_md.pm_amd.pm_amd_evsel & ~AMD_PMC_UMC_ENABLE),
			    ("[amd,%d] config mismatch reg=0x%jx pm=0x%jx", __LINE__,
			    (uintmax_t)config, (uintmax_t)pm->pm_md.pm_amd.pm_amd_evsel));

			wrmsr(evsel, config & ~AMD_PMC_UMC_ENABLE);
		} else {
			KASSERT((config & ~AMD_PMC_ENABLE) ==
			    (pm->pm_md.pm_amd.pm_amd_evsel & ~AMD_PMC_ENABLE),
			    ("[amd,%d] config mismatch reg=0x%jx pm=0x%jx", __LINE__,
			    (uintmax_t)config, (uintmax_t)pm->pm_md.pm_amd.pm_amd_evsel));

			wrmsr(evsel, config & ~AMD_PMC_ENABLE);
		}
		wrmsr(perfctr, AMD_RELOAD_COUNT_TO_PERFCTR_VALUE(v));

		/*
		 * Preload the odd counter again so the merged counter
		 * overflows at the next even-counter wrap.  Do it before
		 * logging: after a stall, the restart does not reload it.
		 */
		if (amd_merge_installed(cpu, i, pm)) {
			wrmsr(amd_pmcdesc[i + 1].pm_perfctr,
			    AMD_PMC_MERGE_EVENT_PRELOAD_SAMPLING);
		}

		/* Restart the counter if logging succeeded. */
		error = pmc_process_interrupt(PMC_HR, pm, tf);
		if (error == 0)
			wrmsr(evsel, config);
	}

	/*
	 * Due to NMI latency, there can be a scenario in which
	 * multiple pmcs gets serviced in an earlier NMI and we
	 * do not find an overflow in the subsequent NMI.
	 *
	 * For such cases we keep a per-cpu count of active NMIs
	 * and compare it with min(active pmcs, 2) to determine
	 * if this NMI was for a pmc overflow which was serviced
	 * in an earlier request or should be ignored.
	 */
	if (retval) {
		DPCPU_SET(nmi_counter, min(2, active));
	} else if (ibs == 0) {
		/* An NMI claimed by IBS does not use up a core credit. */
		if ((count = DPCPU_GET(nmi_counter))) {
			retval = 1;
			DPCPU_SET(nmi_counter, --count);
		}
	}
	if (ibs != 0)
		retval = 1;

	if (retval)
		counter_u64_add(pmc_stats.pm_intr_processed, 1);
	else
		counter_u64_add(pmc_stats.pm_intr_ignored, 1);

	PMCDBG1(MDP, INT, 2, "retval=%d", retval);
	return (retval);
}

/*
 * This is the v2 interrupt handler: freeze counters; read GLOBAL_STATUS once;
 * reload; thaw.
 */
static int
amd_intr_v2(struct trapframe *tf)
{
	struct amd_cpu *pac;
	struct pmc *pm;
	pmc_value_t v;
	uint64_t status, pending;
	uint32_t active = 0, count = 0;
	int i, error, ibs, retval, cpu;

	cpu = curcpu;
	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] out of range CPU %d", __LINE__, cpu));

	PMCDBG3(MDP, INT, 1, "cpu=%d tf=%p um=%d", cpu, tf, TRAPF_USERMODE(tf));

	retval = 0;
	pac = amd_pcpu[cpu];

	/* Service the core counters even when IBS claims the NMI. */
	ibs = pmc_ibs_intr(tf);

	/*
	 * Count all active sampling PMCs, not just the ones that
	 * overflowed.  Count the in-flight NMI too, its counter has
	 * not overflowed yet.
	 */
	for (i = 0; i < amd_core_npmcs; i++) {
		pm = pac->pc_amdpmcs[i].phw_pmc;
		/* The merge placeholder is not a sampling PMC of its own. */
		if (pm != NULL && PMC_IS_SAMPLING_MODE(PMC_TO_MODE(pm)) &&
		    (pm->pm_flags & PMC_F_MERGE_EVENT) == 0)
			active++;
	}

	/* An IBS NMI with no core counter sampling has nothing more to do. */
	if (ibs != 0 && active == 0) {
		retval = 1;
		goto done;
	}

	amd_v2_freeze_core(cpu);

	/* Read the overflow bitmap once. */
	status = rdmsr(AMD_PMC_GLOBAL_STATUS);
	status &= amd_global_cntr_mask;

	/* ffsll() returns a 1-based bit index, or 0 when no bits are set. */
	pending = status;
	while ((i = ffsll(pending) - 1) != -1) {
		pending &= ~(1ULL << i);

		if ((pm = pac->pc_amdpmcs[i].phw_pmc) == NULL ||
		    !PMC_IS_SAMPLING_MODE(PMC_TO_MODE(pm)) ||
		    (pm->pm_flags & PMC_F_MERGE_EVENT) != 0) {
			continue;
		}

		retval = 1;

		if (pm->pm_state != PMC_STATE_RUNNING)
			continue;

		/*
		 * Preload the odd counter again so the merged counter
		 * overflows at the next even-counter wrap.  Without it, the
		 * pair would not interrupt again.  A merged overflow sets
		 * only the even counter's GLOBAL_STATUS bit.
		 */
		if (amd_merge_installed(cpu, i, pm)) {
			wrmsr(amd_pmcdesc[i + 1].pm_perfctr,
			    AMD_PMC_MERGE_EVENT_PRELOAD_SAMPLING);
		}

		/* Reload the counter. */
		v = pm->pm_sc.pm_reloadcount;
		wrmsr(amd_pmcdesc[i].pm_perfctr,
		    AMD_RELOAD_COUNT_TO_PERFCTR_VALUE(v));

		/*
		 * On a log failure, leave the PMC disabled. MI code restarts
		 * it via pcd_start_pmc.
		  */
		error = pmc_process_interrupt(PMC_HR, pm, tf);
		if (error != 0)
			wrmsr(amd_pmcdesc[i].pm_evsel,
			    pm->pm_md.pm_amd.pm_amd_evsel & ~AMD_PMC_ENABLE);
	}

	/* Acknowledge the overflow bits through GLOBAL_STATUS_CLR. */
	wrmsr(AMD_PMC_GLOBAL_STATUS_CLR, status);

	/* Thaw the core counters. */
	amd_v2_thaw_core(cpu);

	/*
	 * An earlier NMI may have serviced this overflow. Absorb the stray
	 * NMI.
	 */
	if (retval) {
		DPCPU_SET(nmi_counter, min(2, active));
	} else if (ibs == 0) {
		/* An NMI claimed by IBS does not use up a core credit. */
		if ((count = DPCPU_GET(nmi_counter))) {
			retval = 1;
			DPCPU_SET(nmi_counter, --count);
		}
	}
	if (ibs != 0)
		retval = 1;

done:
	if (retval)
		counter_u64_add(pmc_stats.pm_intr_processed, 1);
	else
		counter_u64_add(pmc_stats.pm_intr_ignored, 1);

	PMCDBG1(MDP, INT, 2, "retval=%d", retval);
	return (retval);
}

/*
 * Describe a PMC.
 */
static int
amd_describe(int cpu, int ri, struct pmc_info *pi, struct pmc **ppmc)
{
	const struct amd_descr *pd;
	struct pmc_hw *phw;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] illegal CPU %d", __LINE__, cpu));
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] row-index %d out of range", __LINE__, ri));

	phw = &amd_pcpu[cpu]->pc_amdpmcs[ri];
	pd  = &amd_pmcdesc[ri];

	strlcpy(pi->pm_name, pd->pm_descr.pd_name, sizeof(pi->pm_name));
	pi->pm_class = pd->pm_descr.pd_class;

	if ((phw->phw_state & PMC_PHW_FLAG_IS_ENABLED) != 0) {
		pi->pm_enabled = true;
		*ppmc          = phw->phw_pmc;
		/* Report the merge PMC that owns this odd counter. */
		if (*ppmc != NULL &&
		    ((*ppmc)->pm_flags & PMC_F_MERGE_EVENT) != 0)
			*ppmc = phw->phw_pmc->pm_md.pm_amd.pmc_merge_parent;
	} else {
		pi->pm_enabled = false;
		*ppmc          = NULL;
	}

	return (0);
}

/*
 * Return the MSR address of the given PMC.
 */
static int
amd_get_msr(int ri, uint32_t *msr)
{
	int df_idx;

	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] ri %d out of range", __LINE__, ri));

	/*
	 * Map counter row index to RDPMC ECX value.
	 *
	 * AMD BKDG 24594 rev 3.37, page 440,
	 * "RDPMC Read Performance-Monitoring Counter":
	 *   ECX 0-5:   Core counters 0-5
	 *   ECX 6-9:   DF/Northbridge counters 0-3
	 *   ECX 10-15: L3 Cache counters 0-5
	 *   ECX 16-27: DF/Northbridge counters 4-15
	 *
	 * AMD PPR 57930-A0 section 2.1.9,
	 * "Register Sharing" for DF counter details.
	 */
	if (ri < amd_core_npmcs) {
		/* ECX 0-5: Core counters */
		*msr = ri;
	} else if (ri < amd_core_npmcs + amd_l3_npmcs) {
		/* ECX 10-15: L3 Cache counters */
		*msr = 10 + (ri - amd_core_npmcs);
	} else {
		/* ECX 6-9: DF counters 0-3
		 * ECX 16-27: DF counters 4-15 */
		df_idx = ri - amd_core_npmcs - amd_l3_npmcs;
		if (df_idx < 4)
			*msr = 6 + df_idx;
		else if (df_idx < 16)
			*msr = 16 + (df_idx - 4);
		else
			return (EINVAL);
	}
	return (0);
}

/*
 * Return the capabilities of the given PMC.
 */
static int
amd_get_caps(int ri, uint32_t *caps)
{
	KASSERT(ri >= 0 && ri < amd_npmcs,
	    ("[amd,%d] ri %d out of range", __LINE__, ri));

	*caps = amd_pmcdesc[ri].pm_descr.pd_caps;

	return (0);
}

static u_int
amd_umc_pkg_of(int cpu)
{
	/* Single-socket or undetected topology: all CPUs map to package 0. */
	if (amd_umc_pkg_shift == 0)
		return (0);
	return ((u_int)cpu_apic_ids[cpu] >> amd_umc_pkg_shift);
}

/*
 * Processor-dependent initialization.
 */
static int
amd_pcpu_init(struct pmc_mdep *md, int cpu)
{
	struct amd_cpu *pac;
	struct pmc_cpu *pc;
	struct pmc_hw  *phw;
	int first_ri, n;
	u_int ch, pkg;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] insane cpu number %d", __LINE__, cpu));

	PMCDBG1(MDP, INI, 1, "amd-init cpu=%d", cpu);

	amd_pcpu[cpu] = pac = malloc(sizeof(struct amd_cpu), M_PMC,
	    M_WAITOK | M_ZERO);
	pac->pc_amdpmcs = mallocarray(amd_npmcs, sizeof(*pac->pc_amdpmcs),
	    M_PMC, M_WAITOK | M_ZERO);

	if (amd_perfmon_v2) {
		KASSERT(atomic_load_acq_int(&pac->pc_gate_depth) == 0,
		    ("[amd,%d] nonzero initial gate depth on CPU %d",
		    __LINE__, cpu));
		KASSERT(atomic_load_acq_int(&pac->pc_global_mask) == 0,
		    ("[amd,%d] nonzero initial desired mask on CPU %d",
		    __LINE__, cpu));
		KASSERT(atomic_load_acq_int(&pac->pc_virtual_mask) == 0,
		    ("[amd,%d] nonzero initial virtual mask on CPU %d",
		    __LINE__, cpu));
		amd_v2_disable_all();
	}
	if (amd_umc_gate_evsel != NULL) {
		pkg = amd_umc_pkg_of(cpu);
		if (atomic_fetchadd_int(&amd_umc_gate_refcnt[pkg], 1) == 0) {
			for (ch = 0; ch < amd_umc_nchannels; ch++)
				wrmsr(amd_umc_gate_evsel[ch],
				    AMD_PMC_UMC_ENABLE);
		}
	}

	/*
	 * Set the content of the hardware descriptors to a known
	 * state and initialize pointers in the MI per-cpu descriptor.
	 */
	pc = pmc_pcpu[cpu];
	first_ri = md->pmd_classdep[PMC_MDEP_CLASS_INDEX_AMD].pcd_ri;

	KASSERT(pc != NULL, ("[amd,%d] NULL per-cpu pointer", __LINE__));

	for (n = 0, phw = pac->pc_amdpmcs; n < amd_npmcs; n++, phw++) {
		phw->phw_state = PMC_PHW_FLAG_IS_ENABLED |
		    PMC_PHW_CPU_TO_STATE(cpu) | PMC_PHW_INDEX_TO_STATE(n);
		phw->phw_pmc = NULL;
		pc->pc_hwpmcs[n + first_ri] = phw;
	}

	return (0);
}

/*
 * Processor-dependent cleanup prior to the KLD being unloaded.
 */
static int
amd_pcpu_fini(struct pmc_mdep *md, int cpu)
{
	struct amd_cpu *pac;
	struct pmc_cpu *pc;
	int first_ri, i;
	u_int ch, pkg;

	KASSERT(cpu >= 0 && cpu < pmc_cpu_max(),
	    ("[amd,%d] insane cpu number (%d)", __LINE__, cpu));

	PMCDBG1(MDP, INI, 1, "amd-cleanup cpu=%d", cpu);

	/*
	 * Next, free up allocated space.
	 */
	if ((pac = amd_pcpu[cpu]) == NULL)
		return (0);

	if (amd_perfmon_v2) {
		KASSERT(atomic_load_acq_int(&pac->pc_gate_depth) == 0,
		    ("[amd,%d] nonzero gate depth on CPU %d", __LINE__, cpu));
		KASSERT(atomic_load_acq_int(&pac->pc_global_mask) == 0,
		    ("[amd,%d] nonzero desired mask on CPU %d", __LINE__, cpu));
		KASSERT(atomic_load_acq_int(&pac->pc_virtual_mask) == 0,
		    ("[amd,%d] nonzero virtual mask on CPU %d", __LINE__, cpu));
		amd_v2_disable_all();
	}
	amd_pcpu[cpu] = NULL;

#ifdef	HWPMC_DEBUG
	for (i = 0; i < AMD_NPMCS_K8; i++) {
		KASSERT(pac->pc_amdpmcs[i].phw_pmc == NULL,
		    ("[amd,%d] CPU%d/PMC%d in use", __LINE__, cpu, i));
		KASSERT(AMD_PMC_IS_STOPPED(AMD_PMC_EVSEL_0 + i),
		    ("[amd,%d] CPU%d/PMC%d not stopped", __LINE__, cpu, i));
	}
#endif

	pc = pmc_pcpu[cpu];
	KASSERT(pc != NULL, ("[amd,%d] NULL per-cpu state", __LINE__));

	first_ri = md->pmd_classdep[PMC_MDEP_CLASS_INDEX_AMD].pcd_ri;

	/*
	 * Reset pointers in the MI 'per-cpu' state.
	 */
	for (i = 0; i < amd_npmcs; i++)
		pc->pc_hwpmcs[i + first_ri] = NULL;

	if (amd_umc_gate_evsel != NULL) {
		pkg = amd_umc_pkg_of(cpu);
		KASSERT(atomic_load_acq_int(
		    &amd_umc_gate_refcnt[pkg]) >= 1,
		    ("[amd,%d] UMC gate refcnt underflow pkg %u",
		    __LINE__, pkg));
		if (atomic_fetchadd_int(&amd_umc_gate_refcnt[pkg], -1) == 1) {
			for (ch = 0; ch < amd_umc_nchannels; ch++)
				wrmsr(amd_umc_gate_evsel[ch], 0);
		}
	}
	free(pac->pc_amdpmcs, M_PMC);
	free(pac, M_PMC);
	return (0);
}

struct amd_v2_hwcheck_state {
	volatile u_int avh_read_error;
	volatile u_int avh_enabled;
};

static void
amd_v2_hwcheck_cpu(void *arg)
{
	struct amd_v2_hwcheck_state *state;
	uint64_t reg;
	int error, i;

	state = arg;

	/*
	 * A buggy hypervisor can advertise the PerfMonV2 CPUID bit without
	 * implementing GLOBAL_CTL.
	 */
	if (rdmsr_safe(AMD_PMC_GLOBAL_CTL, &reg) != 0) {
		atomic_set_int(&state->avh_read_error, 1);
		return;
	}

	for (i = 0; i < amd_core_npmcs; i++) {
		error = rdmsr_safe(amd_pmcdesc[i].pm_evsel, &reg);
		if (error != 0) {
			atomic_set_int(&state->avh_read_error, 1);
			continue;
		}
		if ((reg & AMD_PMC_ENABLE) != 0)
			atomic_set_int(&state->avh_enabled, 1);
	}
}

/*
 * Check that the PMC hardware is safe to use.  First, we check that the PMCs
 * are not in use by firmware or another module.  Second, if none of the PMC
 * feature flags are set, we check that the event selector is working, because
 * virtual machines have no way to communicate the absence of PMCs.
 */
static int
amd_hwcheck(void)
{
	struct amd_v2_hwcheck_state state;
	uint64_t reg;
	int error, i;

	if (amd_perfmon_v2) {
		state.avh_read_error = 0;
		state.avh_enabled = 0;
		smp_rendezvous_cpus(all_cpus, smp_no_rendezvous_barrier,
		    amd_v2_hwcheck_cpu, smp_no_rendezvous_barrier, &state);
		if (state.avh_read_error != 0) {
			printf("hwpmc: AMD PerfMonV2 MSR read failed on one "
			    "or more CPUs!\n");
			return (-1);
		}
		if (state.avh_enabled != 0) {
			printf("hwpmc: PMCs maybe in use by firmware!\n");
			printf("hwpmc: Disable the PMC use in the BIOS before "
			    "loading\n");
			return (-1);
		}
		return (0);
	}

	/*
	 * Some PC vendors enable the core counters in firmware to track
	 * performance.  The best guess is that this is being used to control
	 * power management from within the SMM mode.  We shouldn't just take
	 * over the PMCs in this case.  The user should try disabling any
	 * performance monitoring or power management functions in the BIOS to
	 * safely make use of the counters.
	 */
	for (i = 0; i < amd_core_npmcs; i++) {
		error = rdmsr_safe(amd_pmcdesc[i].pm_evsel, &reg);
		if (error != 0) {
			printf("hwpmc: AMD evsel %d rdmsr failed!\n", i);
			return (-1);
		}

		if ((reg & AMD_PMC_ENABLE) != 0) {
			printf("hwpmc: PMCs maybe in use by firmware!\n");
			printf("hwpmc: Disable the PMC use in the BIOS before loading\n");
			return (-1);
		}
	}

	/*
	 * Unfortunately, there is no way to communicate that the original four
	 * core counters are disabled through CPUIDs alone.  We attempt to
	 * write and read back the MSR to validate that it is working.
	 *
	 * Referenced the BIOS and Kernel Developer Guide for AMD Athlon 64 and
	 * AMD Opteron Processors 26094 Rev. 3.24 January, 2005 to ensure these
	 * fields are valid.
	 */
	if ((amd_feature2 & AMDID2_PCXC) == 0) {
		error = wrmsr_safe(AMD_PMC_EVSEL_0, AMD_PMC_OS | AMD_PMC_USR);
		if (error != 0) {
			printf("hwpmc: AMD evsel 0 wrmsr failed!\n");
			return (-1);
		}

		error = rdmsr_safe(AMD_PMC_EVSEL_0, &reg);
		if (error != 0) {
			printf("hwpmc: AMD evsel 0 rdmsr failed!\n");
			return (-1);
		}

		if (reg == 0) {
			printf("hwpmc: AMD evsel returned invalid value! "
			    "You may be in a VM without PMC support.\n");
			return (-1);
		}

		wrmsr(AMD_PMC_EVSEL_0, 0);
	}

	return (0);
}

/*
 * UMC perfmon registers are clock-gated when no counter in the channel is
 * enabled.  Reserve the last slot of each channel and keep it enabled with
 * EventSelect=0 so writes to the other slots take effect.  Assumes all
 * sockets have the same UMC layout as the boot CPU.
 */
static void
pmc_amd_initialize_umc(int pmcs_per_umc)
{
	u_int c, max_pkg, pkg;

	if (amd_umc_npmcs == 0 || pmcs_per_umc < 2)
		return;

	amd_umc_nchannels = amd_umc_npmcs / pmcs_per_umc;
	amd_umc_pkg_shift = (cpu_procinfo2 & AMDID_COREID_SIZE) >>
	    AMDID_COREID_SIZE_SHIFT;

	max_pkg = 0;
	CPU_FOREACH(c) {
		pkg = amd_umc_pkg_of(c);
		if (pkg > max_pkg)
			max_pkg = pkg;
	}
	amd_umc_npkgs = max_pkg + 1;

	amd_umc_gate_evsel = mallocarray(amd_umc_nchannels,
	    sizeof(*amd_umc_gate_evsel), M_PMC, M_WAITOK | M_ZERO);
	amd_umc_gate_refcnt = mallocarray(amd_umc_npkgs,
	    sizeof(*amd_umc_gate_refcnt), M_PMC, M_WAITOK | M_ZERO);
	for (c = 0; c < amd_umc_nchannels; c++)
		amd_umc_gate_evsel[c] = AMD_PMC_UMC_BASE +
		    2 * (c * pmcs_per_umc + (pmcs_per_umc - 1));

	amd_umc_npmcs -= amd_umc_nchannels;
}

/*
 * Initialize ourselves.
 */
struct pmc_mdep *
pmc_amd_initialize(void)
{
	u_int regs[4];
	struct amd_descr *d;
	struct pmc_classdep *pcd;
	struct pmc_mdep *pmc_mdep;
	enum pmc_cputype cputype;
	int ncpus, nclasses, i;
	int ch, hw, j, per;
	int family, model, stepping;
	int npmcs_total;
	int error;
	int pmcs_per_umc;

	/*
	 * The presence of hardware performance counters on the AMD
	 * Athlon, Duron or later processors, is _not_ indicated by
	 * any of the processor feature flags set by the 'CPUID'
	 * instruction, so we only check the 'instruction family'
	 * field returned by CPUID for instruction family >= 6.
	 */

	family = CPUID_TO_FAMILY(cpu_id);
	model = CPUID_TO_MODEL(cpu_id);
	stepping = CPUID_TO_STEPPING(cpu_id);

	/*
	 * Counter merging for Large Increment per Cycle events is
	 * available from family 17h on.
	 */
	if (family >= 0x17) {
		amd_merge_event_supported = true;
	}

	if (family == 0x18)
		snprintf(pmc_cpuid, sizeof(pmc_cpuid), "HygonGenuine-%d-%02X-%X",
		    family, model, stepping);
	else
		snprintf(pmc_cpuid, sizeof(pmc_cpuid), "AuthenticAMD-%d-%02X-%X",
		    family, model, stepping);

	switch (cpu_id & 0xF00) {
	case 0xF00:		/* Athlon64/Opteron processor */
		cputype = PMC_CPU_AMD_K8;
		break;
	default:
		printf("pmc: Unknown AMD CPU %x %d-%d.\n", cpu_id, family,
		    model);
		return (NULL);
	}

	/*
	 * From PPR for AMD Family 1Ah, a new cpuid leaf specifies the maximum
	 * number of PMCs of each type.  If we do not have that leaf, we use
	 * the prior default values that are only valid if we have the feature
	 * bit enabled in CPU.
	 */
	if ((amd_feature2 & AMDID2_PCXC) != 0) {
		amd_core_npmcs = AMD_PMC_CORE_DEFAULT;
	} else {
		amd_core_npmcs = AMD_NPMCS_K8;
	}
	amd_l3_npmcs = AMD_PMC_L3_DEFAULT;
	amd_df_npmcs = AMD_PMC_DF_DEFAULT;
	amd_umc_npmcs = 0;
	pmcs_per_umc = 0;

	if (cpu_exthigh >= CPUID_EXTPERFMON) {
		do_cpuid(CPUID_EXTPERFMON, regs);
		if (regs[1] != 0) {
			amd_core_npmcs = EXTPERFMON_CORE_PMCS(regs[1]);
			amd_df_npmcs = EXTPERFMON_DF_PMCS(regs[1]);
			amd_umc_npmcs = EXTPERFMON_UMC_PMCS(regs[1]);
			if (regs[2] != 0)
				pmcs_per_umc = amd_umc_npmcs / popcntq(regs[2]);
		}

		/*
		 * EAX bit 0 holds the PerfMonV2 flag.  PerfMonV2 requires
		 * PerfCtrExtCore; reject inconsistent CPUID (e.g. bhyve).
		 */
		if (EXTPERFMON_PERFMONV2(regs[0]) && family >= 0x19 &&
		    (amd_feature2 & AMDID2_PCXC) != 0)
			amd_perfmon_v2 = true;
	}

	/*
	 * Normalize per-class counts against feature bits so that allocation,
	 * registration, and amd_get_msr() row offsets all use the same values.
	 * UMC counters have no CPUID feature flag; amd_umc_npmcs is 0 when
	 * the CPUID leaf is absent.
	 */
	if ((amd_feature2 & AMDID2_PTSCEL2I) == 0)
		amd_l3_npmcs = 0;
	if ((amd_feature2 & AMDID2_PNXC) == 0)
		amd_df_npmcs = 0;
	if (pmcs_per_umc == 0)
		amd_umc_npmcs = 0;

	pmc_amd_initialize_umc(pmcs_per_umc);

	npmcs_total = amd_core_npmcs + amd_l3_npmcs + amd_df_npmcs +
	    amd_umc_npmcs;
	KASSERT(npmcs_total <= AMD_NPMCS_MAX,
	    ("%s: npmcs_total %d exceeds AMD_NPMCS_MAX %d",
	    __func__, npmcs_total, AMD_NPMCS_MAX));
	amd_pmcdesc = mallocarray(npmcs_total, sizeof(*amd_pmcdesc),
	    M_PMC, M_WAITOK | M_ZERO);

	/* Enable the newer core counters */
	for (i = 0; i < amd_core_npmcs; i++) {
		d = &amd_pmcdesc[i];
		snprintf(d->pm_descr.pd_name, PMC_NAME_MAX,
		    "AMD-%d", i);
		d->pm_descr.pd_class = PMC_CLASS_AMD;
		d->pm_descr.pd_caps = AMD_PMC_CAPS;
		/*
		 * Zen 5 can precisely count retire events.
		 *
		 * Refer to PPR Vol 1 for AMD Family 1Ah Model 02h C1 57238
		 * Rev. 0.24 September 29, 2024.
		 */
		if ((family >= 0x1a) && (i == 2))
			d->pm_descr.pd_caps |= PMC_CAP_PRECISE;
		d->pm_descr.pd_width = 48;
		if ((amd_feature2 & AMDID2_PCXC) != 0) {
			d->pm_evsel = AMD_PMC_CORE_BASE + 2 * i;
			d->pm_perfctr = AMD_PMC_CORE_BASE + 2 * i + 1;
		} else {
			d->pm_evsel = AMD_PMC_EVSEL_0 + i;
			d->pm_perfctr = AMD_PMC_PERFCTR_0 + i;
		}
		d->pm_subclass = PMC_AMD_SUB_CLASS_CORE;
	}
	amd_npmcs = amd_core_npmcs;

	if (amd_perfmon_v2)
		amd_global_cntr_mask = (1ULL << amd_core_npmcs) - 1;

	if ((amd_feature2 & AMDID2_PTSCEL2I) != 0) {
		/* Enable the LLC/L3 counters */
		for (i = 0; i < amd_l3_npmcs; i++) {
			d = &amd_pmcdesc[amd_npmcs + i];
			snprintf(d->pm_descr.pd_name, PMC_NAME_MAX,
			    "AMD-L3-%d", i);
			d->pm_descr.pd_class = PMC_CLASS_AMD;
			d->pm_descr.pd_caps = AMD_PMC_L3_CAPS;
			d->pm_descr.pd_width = 48;
			d->pm_evsel = AMD_PMC_L3_BASE + 2 * i;
			d->pm_perfctr = AMD_PMC_L3_BASE + 2 * i + 1;
			d->pm_subclass = PMC_AMD_SUB_CLASS_L3_CACHE;
		}
		amd_npmcs += amd_l3_npmcs;
	}

	if ((amd_feature2 & AMDID2_PNXC) != 0) {
		/* Enable the data fabric counters */
		for (i = 0; i < amd_df_npmcs; i++) {
			d = &amd_pmcdesc[amd_npmcs + i];
			snprintf(d->pm_descr.pd_name, PMC_NAME_MAX,
			    "AMD-DF-%d", i);
			d->pm_descr.pd_class = PMC_CLASS_AMD;
			d->pm_descr.pd_caps = AMD_PMC_DF_CAPS;
			d->pm_descr.pd_width = 48;
			d->pm_evsel = AMD_PMC_DF_BASE + 2 * i;
			d->pm_perfctr = AMD_PMC_DF_BASE + 2 * i + 1;
			d->pm_subclass = PMC_AMD_SUB_CLASS_DATA_FABRIC;
		}
		amd_npmcs += amd_df_npmcs;
	}

	KASSERT(amd_npmcs == npmcs_total - amd_umc_npmcs,
	    ("%s: UMC cursor wrong: got %d expected %d",
	    __func__, amd_npmcs, npmcs_total - amd_umc_npmcs));
	/*
	 * Expose 'per' counters for each UMC channel.  When the clock gate
	 * is armed, the last hardware slot of every channel is reserved.
	 */
	per = amd_umc_gate_evsel != NULL ? pmcs_per_umc - 1 : pmcs_per_umc;
	for (ch = 0, i = 0; i < amd_umc_npmcs; ch++) {
		for (j = 0; j < per && i < amd_umc_npmcs; j++, i++) {
			hw = ch * pmcs_per_umc + j;
			d = &amd_pmcdesc[amd_npmcs + i];
			snprintf(d->pm_descr.pd_name, PMC_NAME_MAX,
			    "AMD-UMC%d-%d", ch, i);
			d->pm_descr.pd_class = PMC_CLASS_AMD;
			d->pm_descr.pd_caps = AMD_PMC_UMC_CAPS;
			d->pm_descr.pd_width = 48;
			d->pm_evsel = AMD_PMC_UMC_BASE + 2 * hw;
			d->pm_perfctr = AMD_PMC_UMC_BASE + 2 * hw + 1;
			d->pm_subclass = PMC_AMD_SUB_CLASS_UMC;
		}
	}
	amd_npmcs += amd_umc_npmcs;

	KASSERT(amd_npmcs == npmcs_total,
	    ("%s: descriptor cursor %d != npmcs_total %d",
	    __func__, amd_npmcs, npmcs_total));

	/*
	 * Sanity check that the hardware is safe to use.  Do not read or write
	 * any of the PMC MSRs until after this check passes.
	 */
	if (amd_hwcheck() < 0) {
		free(amd_pmcdesc, M_PMC);
		amd_pmcdesc = NULL;
		return (NULL);
	}

	/*
	 * Allocate space for pointers to PMC HW descriptors and for
	 * the MDEP structure used by MI code.
	 */
	amd_pcpu = malloc(sizeof(struct amd_cpu *) * pmc_cpu_max(), M_PMC,
	    M_WAITOK | M_ZERO);

	/*
	 * These processors have two or three classes of PMCs: the TSC,
	 * programmable PMCs, and AMD IBS.  One extra class slot is reserved
	 * for the optional RAPL energy counters.
	 */
	if ((amd_feature2 & AMDID2_IBS) != 0) {
		nclasses = 4;
	} else {
		nclasses = 3;
	}

	/*
	 * Detect support for MPERF and APERF MSRs. tsc_perf_stat is set by the
	 * kernel's generic TSC initialization (start_TSC(), called at boot via
	 * cpu_startup() -> startrtclock()), not by hwpmc's TSC PMC class. It is
	 * set only after confirming both MSRs actually increment (some emulators
	 * expose the CPUID bit without real MSR support).
	 *
	 * Separately, detect support for the IRPERF MSR (AMD-only). If the
	 * feature is present, HWCR_IRPERFEN should already be set in MSR_HWCR
	 * by initializecpu() at boot, which also accounts for erratum #1054
	 * (IRPERF is left disabled on affected Zen 1 parts) and verifies IRPERF
	 * is actually incrementing on a dead/emulated MSR. This code only reads
	 * back that already-decided state.
	 *
	 * Either condition above causes the PERF class to be registered, so at
	 * least one of MPERF/APERF or IRPERF is expected to be usable when this
	 * branch is taken.
	 */
	if (((cpu_power_ecx & CPUID_PERF_STAT) && (tsc_perf_stat == 1)) ||
	    ((amd_extended_feature_extensions & AMDFEID_IRPERF) &&
	    (rdmsr(MSR_HWCR) & HWCR_IRPERFEN))) {
		nclasses++;
	}

	pmc_mdep = pmc_mdep_alloc(nclasses);

	ncpus = pmc_cpu_max();

	/* Initialize the TSC. */
	error = pmc_tsc_initialize(pmc_mdep, ncpus);
	if (error != 0)
		goto error;

	/* Initialize AMD PMC handling. */
	pcd = &pmc_mdep->pmd_classdep[PMC_MDEP_CLASS_INDEX_AMD];

	pcd->pcd_caps		= AMD_PMC_CAPS;
	pcd->pcd_class		= PMC_CLASS_AMD;
	pcd->pcd_num		= amd_npmcs;
	pcd->pcd_ri		= pmc_mdep->pmd_npmc;
	pcd->pcd_width		= 48;

	pcd->pcd_allocate_pmc	= amd_allocate_pmc;
	pcd->pcd_config_pmc	= amd_config_pmc;
	pcd->pcd_describe	= amd_describe;
	pcd->pcd_get_config	= amd_get_config;
	pcd->pcd_get_msr	= amd_get_msr;
	pcd->pcd_pcpu_fini	= amd_pcpu_fini;
	pcd->pcd_pcpu_init	= amd_pcpu_init;
	pcd->pcd_read_pmc	= amd_read_pmc;
	pcd->pcd_release_pmc	= amd_release_pmc;
	pcd->pcd_start_pmc	= amd_start_pmc;
	pcd->pcd_stop_pmc	= amd_stop_pmc;
	pcd->pcd_write_pmc	= amd_write_pmc;
	pcd->pcd_get_caps	= amd_get_caps;

	pmc_mdep->pmd_cputype	= cputype;
	pmc_mdep->pmd_intr	= amd_intr;
	pmc_mdep->pmd_switch_in	= amd_switch_in;
	pmc_mdep->pmd_switch_out = amd_switch_out;

	/* For v2, override core control.  L3 and DF keep the classic path. */
	if (amd_perfmon_v2) {
		pcd->pcd_start_pmc = amd_start_pmc_v2;
		pcd->pcd_stop_pmc  = amd_stop_pmc_v2;
		pcd->pcd_start_all = amd_start_pmc_all_v2;
		pcd->pcd_stop_all  = amd_stop_pmc_all_v2;
		pmc_mdep->pmd_intr = amd_intr_v2;
	}

	pmc_mdep->pmd_npmc	+= amd_npmcs;

	amd_core_pmc_baseri	= pcd->pcd_ri;

	amd_init_policy();

	PMCDBG0(MDP, INI, 0, "amd-initialize");

	if ((amd_feature2 & AMDID2_IBS) != 0) {
		error = pmc_ibs_initialize(pmc_mdep, ncpus);
		if (error != 0)
			goto error;
	}

	/* Initialize PERF class. */
	pmc_perf_initialize(pmc_mdep, ncpus, nclasses - 1);

	/* RAPL takes the reserved last slot; drop it if the probe fails. */
	error = pmc_rapl_initialize(pmc_mdep, ncpus, pmc_mdep->pmd_nclass - 1);
	if (error != 0)
		pmc_mdep->pmd_nclass--;

	return (pmc_mdep);

error:
	free(pmc_mdep, M_PMC);
	free(amd_pcpu, M_PMC);
	amd_pcpu = NULL;
	free(amd_umc_gate_refcnt, M_PMC);
	amd_umc_gate_refcnt = NULL;
	free(amd_umc_gate_evsel, M_PMC);
	amd_umc_gate_evsel = NULL;
	amd_umc_nchannels = 0;
	amd_umc_npkgs = 0;
	amd_umc_pkg_shift = 0;
	free(amd_pmcdesc, M_PMC);
	amd_pmcdesc = NULL;
	amd_npmcs = 0;
	return (NULL);
}

/*
 * Finalization code for AMD CPUs.
 */
void
pmc_amd_finalize(struct pmc_mdep *md)
{
	PMCDBG0(MDP, INI, 1, "amd-finalize");

	/* Safe even if the RAPL class was skipped at initialize time. */
	pmc_rapl_finalize(md);

	pmc_tsc_finalize(md);

	pmc_perf_finalize(md);

	pmc_ibs_finalize(md);

	for (int i = 0; i < pmc_cpu_max(); i++)
		KASSERT(amd_pcpu[i] == NULL,
		    ("[amd,%d] non-null pcpu cpu %d", __LINE__, i));

	free(amd_pcpu, M_PMC);
	amd_pcpu = NULL;

	free(amd_umc_gate_refcnt, M_PMC);
	amd_umc_gate_refcnt = NULL;
	free(amd_umc_gate_evsel, M_PMC);
	amd_umc_gate_evsel = NULL;
	amd_umc_nchannels = 0;
	amd_umc_npkgs = 0;
	amd_umc_pkg_shift = 0;

	free(amd_pmcdesc, M_PMC);
	amd_pmcdesc = NULL;
}
