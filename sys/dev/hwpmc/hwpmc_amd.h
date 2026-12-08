/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2005, Joseph Koshy
 * All rights reserved.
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

/* Machine dependent interfaces */

#ifndef _DEV_HWPMC_AMD_H_
#define	_DEV_HWPMC_AMD_H_ 1

/* CPUIDs */
#define	CPUID_EXTPERFMON	0x80000022
#define	EXTPERFMON_CORE_PMCS(x)	((x) & 0x0F)
#define	EXTPERFMON_DF_PMCS(x)	(((x) >> 10) & 0x3F)
#define	EXTPERFMON_UMC_PMCS(x)	(((x) >> 16) & 0xFF)
#define	EXTPERFMON_PERFMONV2(x)	((x) & 0x1)

/* AMD K8 PMCs */
#define	AMD_PMC_EVSEL_0		0xC0010000
#define	AMD_PMC_EVSEL_1		0xC0010001
#define	AMD_PMC_EVSEL_2		0xC0010002
#define	AMD_PMC_EVSEL_3		0xC0010003

#define	AMD_PMC_PERFCTR_0	0xC0010004
#define	AMD_PMC_PERFCTR_1	0xC0010005
#define	AMD_PMC_PERFCTR_2	0xC0010006
#define	AMD_PMC_PERFCTR_3	0xC0010007

/*
 * For older AMD processors we have hard coded the original four core counters.
 * For newer processors we use the cpuid bits to setup the counter table.  The
 * counts below are the default number of registers assuming that you do not
 * have CPUID leaf 0x80000022.  The maximum number of counters is computed
 * based on the available bits in the CPUID leaf and reserved MSR space.
 *
 * Refer to the PPRs for AMD Family 1Ah.
 */

/* CORE */
#define	AMD_PMC_CORE_BASE			0xC0010200
#define	AMD_PMC_CORE_DEFAULT			6
#define	AMD_PMC_CORE_MAX			16

/* MergeEvent Support */
#define	AMD_PMC_FPRETSSSEAVXOPS			3	/* needs a merge pair */
#define	AMD_PMC_MERGE_EVENT			0xfff	/* MergeEvent */
#define	AMD_PMC_MERGE_EVENT_PRELOAD_SAMPLING	0xffff	/* odd ctr preload */

/*
 * These are the PerfMonV2 global-control MSRs (Fam 19h Zen3+ / 1Ah).
 * They control core counters only.  L3 and DF counters keep the
 * classic per-counter path.
 */
#define	AMD_PMC_GLOBAL_STATUS		0xC0000300	/* RO  */
#define	AMD_PMC_GLOBAL_CTL		0xC0000301	/* RW  */
#define	AMD_PMC_GLOBAL_STATUS_CLR	0xC0000302	/* WO  */
/* A future LBR v2 change adds GLOBAL_STATUS.LBRS_FROZEN (bit 58) here. */

#define	AMD_PMC_COUNTERMASK	0xFF000000
#define AMD_PMC_PRECISERETIRE	(1ULL << 43) /* Only valid for PERF_CTL2 */
#define	AMD_PMC_HOST		(1ULL << 41)
#define	AMD_PMC_GUEST		(1ULL << 40)
#define	AMD_PMC_TO_COUNTER(x)	(((x) << 24) & AMD_PMC_COUNTERMASK)
#define	AMD_PMC_INVERT		(1 << 23)
#define	AMD_PMC_ENABLE		(1 << 22)
#define	AMD_PMC_INT		(1 << 20)
#define	AMD_PMC_PC		(1 << 19)
#define	AMD_PMC_EDGE		(1 << 18)
#define	AMD_PMC_OS		(1 << 17)
#define	AMD_PMC_USR		(1 << 16)

#define	AMD_PMC_UNITMASK	0xFF00
#define	AMD_PMC_EVENTMASK 	0xF000000FF

#define	AMD_PMC_TO_UNITMASK(x)	(((x) << 8) & AMD_PMC_UNITMASK)
#define	AMD_PMC_TO_EVENTMASK(x)	(((x) & 0xFF) | (((uint64_t)(x) & 0xF00) << 24))

#define	AMD_VALID_BITS		(AMD_PMC_COUNTERMASK | AMD_PMC_INVERT |	\
	AMD_PMC_ENABLE | AMD_PMC_INT | AMD_PMC_PC | AMD_PMC_EDGE | 	\
	AMD_PMC_OS | AMD_PMC_USR | AMD_PMC_UNITMASK | AMD_PMC_EVENTMASK)

#define AMD_PMC_CAPS		(PMC_CAP_INTERRUPT | PMC_CAP_USER | 	\
	PMC_CAP_SYSTEM | PMC_CAP_EDGE | PMC_CAP_THRESHOLD | 		\
	PMC_CAP_READ | PMC_CAP_WRITE | PMC_CAP_INVERT | PMC_CAP_QUALIFIER)

/* L3 */
#define	AMD_PMC_L3_BASE		0xC0010230
#define	AMD_PMC_L3_DEFAULT	6
#define	AMD_PMC_L3_MAX		6

/*
 * L3 counters change their encoding slightly between Family 17h and Family 19h
 * processors.
 *
 * Refer to the following documents for the L3 fields:
 * PPR for AMD Family 17h Model 20h A1 55772-A1 Rev. 3.08 April 14, 2021
 * PPR for AMD Family 19h Model 51h A1 56569-A1 Rev. 3.03 September 21, 2021
 * PPR for AMD Family 1Ah Model 02h C1 57238 Rev. 0.24 September 29, 2024
 */
#define	AMD_PMC_L31_SLICEMASK	(0x000F000000000000ULL)
#define	AMD_PMC_L31_COREMASK	(0xFF00000000000000ULL)

#define	AMD_PMC_L31_TO_SLICE(x)	(((uint64_t)(x) << 48) & AMD_PMC_L31_SLICEMASK)
#define	AMD_PMC_L31_TO_CORE(x)	(((uint64_t)(x) << 56) & AMD_PMC_L31_COREMASK)

#define	AMD_PMC_L32_THREADMASK	(0x0F00000000000000ULL)
#define	AMD_PMC_L32_SOURCEMASK	(0x0007000000000000ULL)
#define	AMD_PMC_L32_ALLCORES	(1ULL << 47)
#define	AMD_PMC_L32_ALLSOURCES	(1ULL << 46)
#define	AMD_PMC_L32_COREMASK	(0x00001C0000000000ULL)

#define	AMD_PMC_L32_TO_THREAD(x) (((uint64_t)(x) << 56) & AMD_PMC_L32_THREADMASK)
#define	AMD_PMC_L32_TO_SOURCEID(x) (((uint64_t)(x) << 48) & AMD_PMC_L32_SOURCEMASK)
#define	AMD_PMC_L32_TO_COREID(x) (((uint64_t)(x) << 42) & AMD_PMC_L32_COREMASK)

#define	AMD_PMC_L3_TO_UNITMASK(x)	(((x) << 8) & AMD_PMC_UNITMASK)
#define	AMD_PMC_L3_TO_EVENTMASK(x)	((x) & 0xFF)

#define	AMD_PMC_L3_FAMILY17_MASK					\
	(AMD_PMC_ENABLE | AMD_PMC_L3_TO_EVENTMASK(0xff) |		\
	 AMD_PMC_L3_TO_UNITMASK(0xff) |					\
	 AMD_PMC_L31_SLICEMASK | AMD_PMC_L31_COREMASK)

#define	AMD_PMC_L3_FAMILY19_MASK					\
	(AMD_PMC_ENABLE | AMD_PMC_L3_TO_EVENTMASK(0xff) |		\
	 AMD_PMC_L3_TO_UNITMASK(0xff) |					\
	 AMD_PMC_L32_THREADMASK | AMD_PMC_L32_SOURCEMASK |		\
	 AMD_PMC_L32_ALLCORES | AMD_PMC_L32_ALLSOURCES |		\
	 AMD_PMC_L32_COREMASK)

#define AMD_PMC_L3_CAPS		(PMC_CAP_READ | PMC_CAP_WRITE | \
	PMC_CAP_QUALIFIER | PMC_CAP_DOMWIDE)

/* DF */
#define	AMD_PMC_DF_BASE		0xC0010240
#define	AMD_PMC_DF_DEFAULT	4
#define	AMD_PMC_DF_MAX		64

#define AMD_PMC_DF_CAPS		(PMC_CAP_READ | PMC_CAP_WRITE | \
	PMC_CAP_QUALIFIER | PMC_CAP_DOMWIDE)

/*
 * DF counters change their encoding between Family 19h processors without
 * PerfMonV2 and later processors.
 *
 * Refer to the same documents as the L3 counters.
 */
#define	AMD_PMC_DF1_TO_EVENTMASK(x)	(((x) & 0xFF) | \
	(((uint64_t)(x) & 0x0F00) << 24) | (((uint64_t)(x) & 0x3000) << 47))
#define AMD_PMC_DF1_TO_UNITMASK(x)	(((x) & 0xFF) << 8)

#define	AMD_PMC_DF2_TO_EVENTMASK(x)	(((x) & 0xFF) | \
	(((uint64_t)(x) & 0x7F00) << 24))
#define AMD_PMC_DF2_TO_UNITMASK(x)	((((x) & 0xFF) << 8) | \
	(((uint64_t)(x) & 0x0F00) << 16))

#define	AMD_PMC_DF_FAMILY17_MASK					\
	(AMD_PMC_ENABLE |						\
	 AMD_PMC_DF1_TO_EVENTMASK(0x3fff) |				\
	 AMD_PMC_DF1_TO_UNITMASK(0xff))

#define	AMD_PMC_DF_FAMILY1A_MASK					\
	(AMD_PMC_ENABLE |						\
	 AMD_PMC_DF2_TO_EVENTMASK(0x7fff) |				\
	 AMD_PMC_DF2_TO_UNITMASK(0xfff))

/*
 * UMC counters
 *
 * Refer to the following documents:
 * PPR for AMD Family 1Ah Model 02h C1 57238 Rev. 0.49 March 6, 2026
 */

#define	AMD_PMC_UMC_BASE	0xC0010800
#define	AMD_PMC_UMC_MAX		256

#define	AMD_PMC_UMC_CAPS	(PMC_CAP_READ | PMC_CAP_WRITE | \
	PMC_CAP_QUALIFIER | PMC_CAP_DOMWIDE)

#define	AMD_PMC_UMC_ENABLE	0x80000000
#define	AMD_PMC_UMC_RDWRMASK	0x00000300
#define	AMD_PMC_UMC_EVENTMASK	0x000000FF

#define	AMD_PMC_UMC_MASK	(AMD_PMC_UMC_ENABLE | AMD_PMC_UMC_RDWRMASK | \
				 AMD_PMC_UMC_EVENTMASK)

#define	AMD_PMC_UMC_IS_STOPPED(evsel) ((rdmsr((evsel)) & AMD_PMC_UMC_ENABLE) == 0)

#define	AMD_PMC_UMC_TO_EVENTMASK(x)	((x) & AMD_PMC_UMC_EVENTMASK)
#define	AMD_PMC_UMC_TO_RDWRMASK(x)	(((x) << 8) & AMD_PMC_UMC_RDWRMASK)

#define	AMD_NPMCS_K8		4
/* Compile-time upper bound; npmcs_total must not exceed this. */
#define	AMD_NPMCS_MAX		(AMD_PMC_CORE_MAX + AMD_PMC_L3_MAX + \
				 AMD_PMC_DF_MAX + AMD_PMC_UMC_MAX)

#define AMD_PMC_IS_STOPPED(evsel) ((rdmsr((evsel)) & AMD_PMC_ENABLE) == 0)
#define AMD_PMC_HAS_OVERFLOWED(pmc) ((rdpmc(pmc) & (1ULL << 47)) == 0)

#define	AMD_RELOAD_COUNT_TO_PERFCTR_VALUE(V)	(-(V))
#define	AMD_PERFCTR_VALUE_TO_RELOAD_COUNT(P)	(-(P))

enum sub_class {
	PMC_AMD_SUB_CLASS_CORE,
	PMC_AMD_SUB_CLASS_L3_CACHE,
	PMC_AMD_SUB_CLASS_DATA_FABRIC,
	PMC_AMD_SUB_CLASS_UMC
};

struct pmc_md_amd_op_pmcallocate {
	uint64_t	pm_amd_config;
	uint32_t	pm_amd_sub_class;
};

#ifdef _KERNEL

/* MD extension for 'struct pmc' */
struct pmc_md_amd_pmc {
	uint64_t	pm_amd_evsel;
	struct		pmc *pmc_merge_event;	/* its placeholder */
	struct		pmc *pmc_merge_parent;	/* its merge PMC */
};

#endif /* _KERNEL */
#endif /* _DEV_HWPMC_AMD_H_ */
