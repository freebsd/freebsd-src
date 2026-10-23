/*
 * Copyright (c) 2026 The FreeBSD Foundation
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * This software was developed by Olivier Certner <olce@FreeBSD.org> at Kumacom
 * SARL under sponsorship from the FreeBSD Foundation.
 */

#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/ctype.h>
#include <sys/kernel.h>
#include <sys/libkern.h>
#include <sys/module.h>
#include <sys/stdint.h>
#include <sys/sysctl.h>

#include <x86/clock.h>
#include <machine/cpufunc.h>
#include <x86/cputypes.h>
#include <machine/specialreg.h>
#include <x86/x86_var.h>


static void	intel_cpu_cstate_identify(driver_t *driver, device_t parent);
static int	intel_cpu_cstate_probe(device_t dev);
static int	intel_cpu_cstate_attach(device_t dev);
static int	intel_cpu_cstate_detach(device_t dev);

static SYSCTL_NODE(_debug, OID_AUTO, intel_cpu_cstate, CTLFLAG_MPSAFE, NULL,
    "intel_cpu_cstate(4) debug controls");

static bool raw_counters;
/* Read-only because we put the unit in sysctl descriptions. */
SYSCTL_BOOL(_debug_intel_cpu_cstate, OID_AUTO, raw_counters, CTLFLAG_RDTUN,
    &raw_counters, 0,
    "If true, reported residency values are always raw MSR values.");

/*
 * All hardware information below comes from the Intel Software Developer Manual
 * Volume 4 as of September 2026 unless otherwise noted.
 */

enum intel_cpu_cstate_residency_type {
	CORE_C1,
	CORE_C3,
	CORE_C6,
	CORE_C7,
	MOD_C0,
	MOD_C6,
	PKG_C2,
	PKG_C3,
	PKG_C4,
	PKG_C6,
	PKG_C7,
	PKG_C8,
	PKG_C9,
	PKG_C10,
	RESIDENCY_TYPE_NB,
};

struct intel_cpu_cstate_residency_type_info {
	const char *scope;
	const char *level;
};

static const struct intel_cpu_cstate_residency_type_info
cst_residency_type_info[RESIDENCY_TYPE_NB] = {
	[CORE_C1] = { "core", "c1" },
	[CORE_C3] = { "core", "c3" },
	[CORE_C6] = { "core", "c6" },
	[CORE_C7] = { "core", "c7" },
	[MOD_C0] = { "module", "c0" },
	[MOD_C6] = { "module", "c6" },
	[PKG_C2] = { "package", "c2" },
	[PKG_C3] = { "package", "c3" },
	[PKG_C4] = { "package", "c4" },
	[PKG_C6] = { "package", "c6" },
	[PKG_C7] = { "package", "c7" },
	[PKG_C8] = { "package", "c8" },
	[PKG_C9] = { "package", "c9" },
	[PKG_C10] = { "package", "c10" },
};

enum intel_cpu_cstate_residency_frequency {
	CST_TSC = 0,
	CST_1MHZ,
};

struct intel_cpu_cstate_residency_info {
	/* 0 when the info is not available. */
	uint32_t msr_index;
	/* Reserved bits to discard when reading the MSR. */
	uint64_t reserved_bits;
	enum intel_cpu_cstate_residency_frequency frequency;
};

static const struct intel_cpu_cstate_residency_info
common_cst_residency_info[RESIDENCY_TYPE_NB] = {
	[CORE_C1] = { .msr_index = MSR_CORE_C1_RESIDENCY },
	[CORE_C3] = { .msr_index = MSR_CORE_C3_RESIDENCY },
	[CORE_C6] = { .msr_index = MSR_CORE_C6_RESIDENCY },
	[CORE_C7] = { .msr_index = MSR_CORE_C7_RESIDENCY },
	/* Does not exist except on Phi. */
	[MOD_C0] = { .msr_index = 0 },
	[MOD_C6] = { .msr_index = MSR_MC6_RESIDENCY },
	[PKG_C2] = { .msr_index = MSR_PKG_C2_RESIDENCY },
	[PKG_C3] = { .msr_index = MSR_PKG_C3_RESIDENCY },
	/* Does not exist except on Atom 06_27h. */
	[PKG_C4] = { .msr_index = 0 },
	[PKG_C6] = { .msr_index = MSR_PKG_C6_RESIDENCY },
	[PKG_C7] = { .msr_index = MSR_PKG_C7_RESIDENCY },
	/*
	 * According to the SDM, MSR_PKG_C8_RESIDENCY and MSR_PKG_C9_RESIDENCY
	 * are defined as 60-bit only counters (bits 63:60 are reserved), and
	 * only for models 45h (Haswell ULT) and bdh (Lunar Lake).
	 * MSR_PKG_C10_RESIDENCY is defined similarly for the same models, and
	 * also for Goldmont but there as 64-bit wide.  For simplicity, remove
	 * the reserved bits in all models; 60 bits already gives more than
	 * a decade of residency.
	 */
	[PKG_C8] = {
		.msr_index = MSR_PKG_C8_RESIDENCY,
		.reserved_bits = 0xf000000000000000,
	},
	[PKG_C9] = {
		.msr_index = MSR_PKG_C9_RESIDENCY,
		.reserved_bits = 0xf000000000000000,
	},
	[PKG_C10] = {
		.msr_index = MSR_PKG_C10_RESIDENCY,
		.reserved_bits = 0xf000000000000000,
	},
};

struct intel_cpu_cstate_softc {
	struct intel_cpu_cstate_residency_info info[RESIDENCY_TYPE_NB];
};

static int
sysctl_residency_counter(SYSCTL_HANDLER_ARGS)
{
	/*
	 * Frequency of reported residency counters.
	 *
	 * Currently, counters we report increment once per us.  If changing
	 * that, do not forget to also change the sysctl knob descriptions (they
	 * mention the unit).
	 */
	const uint64_t F = 1000000;
	const device_t dev = arg1;
	const size_t type = arg2;
	struct intel_cpu_cstate_softc *const sc = device_get_softc(dev);
	const uint32_t msr = sc->info[type].msr_index;
	uint64_t tsc_F, val;

	KASSERT(msr != 0,
	    ("%s: Knob registered for non-existent MSR for type %zu",
	    __func__, type));

	x86_msr_op(msr, MSR_OP_READ | MSR_OP_RENDEZVOUS_ONE |
	    MSR_OP_CPUID(device_get_unit(dev)), 0, &val);
	val &= ~sc->info[type].reserved_bits;

	/* Convert to us. */
	switch (sc->info[type].frequency) {
	case CST_TSC:
		if (raw_counters)
			break;

		tsc_F = atomic_load_64(&tsc_freq);
		/*
		 * TSC frequency read as 0 should not happen here, as normally,
		 * if it is set to non-zero once, it shouldn't be set to
		 * 0 afterwards.  But let's be safe.  The second test avoids
		 * overflows in the second term below before the division by
		 * tsc_F.
		 */
		if (tsc_F == 0 || tsc_F > UINT64_MAX / F)
			return (EOVERFLOW);
		/* Cleanly wraps around given the test above. */
		val = val / tsc_F * F + val % tsc_F * F / tsc_F;
		break;

	case CST_1MHZ:
		/* No conversion needed. */
		break;

	default:
		__assert_unreachable();
	}

	return (sysctl_handle_64(oidp, &val, 0, req));
}

static void
intel_cpu_cstate_identify(driver_t *driver, device_t parent)
{
	const int unit = device_get_unit(parent);

	if (cpu_vendor_id != CPU_VENDOR_INTEL)
		return;
	if (vm_guest != VM_GUEST_NO)
		return;
	if (resource_disabled("intel_cpu_cstate", 0))
		return;
	if (device_find_child(parent, "intel_cpu_cstate", unit) != NULL)
		return;

	if (BUS_ADD_CHILD(parent, 0, "intel_cpu_cstate", unit) == NULL)
		device_printf(parent, "Cannot add driver!\n");
}

static int
intel_cpu_cstate_probe(device_t dev)
{
	device_set_desc(dev, "Intel CPU internal C-states residency");

	if (!bootverbose && device_get_unit(dev) != 0)
		device_quiet(dev);

	return (BUS_PROBE_NOWILDCARD);
}

/*
 * Quirks for specific models.
 *
 * The attach() routine will probe declared MSRs and stop referencing
 * those that do not exist.  Also, specific MSRs installed here will be
 * removed from other info types.
 */
static bool
intel_cpu_cstate_set_infos_quirk(struct intel_cpu_cstate_softc *const sc)
{
	if (CPUID_TO_FAMILY(cpu_id) != 0x6)
		/*
		 * Using the most frequent values is the most future-proof
		 * strategy.
		 */
		return (false);

	switch (CPUID_TO_MODEL(cpu_id)) {
	case 0x57:
	case 0x85:
		/* Xeon Phi */
		sc->info[CORE_C6].msr_index = MSR_CORE_C6_RESIDENCY_PHI;
		sc->info[MOD_C0].msr_index = MSR_MC0_RESIDENCY_PHI;
		sc->info[MOD_C6].msr_index = MSR_MC6_RESIDENCY_PHI;
		return (true);

	case 0x27:
		/* Atom 45nm and 32nm */
		sc->info[PKG_C2].msr_index = MSR_PKG_C2_RESIDENCY_ATOM;
		sc->info[PKG_C2].frequency = CST_1MHZ;
		sc->info[PKG_C4].msr_index = MSR_PKG_C4_RESIDENCY_ATOM;
		sc->info[PKG_C4].frequency = CST_1MHZ;
		sc->info[PKG_C6].msr_index = MSR_PKG_C6_RESIDENCY_ATOM;
		sc->info[PKG_C6].frequency = CST_1MHZ;
		return (true);

	case 0x37:
	case 0x4a:
	case 0x4c:
	case 0x4d:
	case 0x5a:
	case 0x5d:
	case 0x75: /* Included by Linux but not present in the SDM. */
		/* Atom Silvermont, Airmont */
		sc->info[MOD_C6].frequency = CST_1MHZ;
		sc->info[PKG_C6].msr_index = MSR_PKG_C6_RESIDENCY_ATOM;
		return (true);

	case 0x97:	/* Gen 12 */
	case 0x9a:	/* Gen 12 */
	case 0xba:	/* Gen 13 */
	case 0xb7:	/* Gen 13 */
	case 0xbe:	/* Inferred, no MSR table in the SDM. */
	case 0xbf:	/* Gen 13 */
		sc->info[MOD_C6].frequency = CST_1MHZ;
		return (true);
	}

	return (false);
}

/*
 * Remove MSRs introduced by quirks from the set of default/inherited MSRs
 * (because a single MSR cannot convey different residency information at once;
 * we might want to alias several C-states to the same counter though).
 */
static void
intel_cpu_cstate_remove_duplicate_msrs(struct intel_cpu_cstate_softc *const sc)
{
	for (size_t i = 0; i < RESIDENCY_TYPE_NB; i++) {
		const uint32_t msr_idx = sc->info[i].msr_index;

		/* Was the index changed by quirks? */
		if (msr_idx == common_cst_residency_info[i].msr_index)
			continue;

		for (size_t j = 0; j < RESIDENCY_TYPE_NB; j++)
			/*
			 * If the new index was present in the defaults and was
			 * not changed, remove it.
			 */
			if (common_cst_residency_info[j].msr_index == msr_idx &&
			    sc->info[j].msr_index == msr_idx)
				sc->info[j].msr_index = 0;
	}
}

static int
intel_cpu_cstate_attach(device_t dev)
{
	struct intel_cpu_cstate_softc *const sc = device_get_softc(dev);
	const size_t all_infos_size = sizeof(common_cst_residency_info);
	struct sysctl_ctx_list *const sysctl_ctx = device_get_sysctl_ctx(dev);
	struct sysctl_oid *sysctl_top = NULL;

	/* Copy the common configuration. */
	memcpy(sc->info, common_cst_residency_info, all_infos_size);

	/* Apply quirks as necessary. */
	if (intel_cpu_cstate_set_infos_quirk(sc))
		intel_cpu_cstate_remove_duplicate_msrs(sc);

	if (atomic_load_64(&tsc_freq) == 0 || !tsc_is_invariant)
		/*
		 * If the TSC is not set up, give up on conversions.  If it is
		 * not invariant, no conversion is possible at all.
		 */
		raw_counters = true;

	/*
	 * Check that MSRs actually exist, and for these create sysctl knobs.
	 */
	for (size_t i = 0; i < RESIDENCY_TYPE_NB; i++) {
		uint32_t *const msr_idx = &sc->info[i].msr_index;
		const struct intel_cpu_cstate_residency_type_info *const
		    type_info = &cst_residency_type_info[i];
		char buf[128];
		char buf2[8];
		struct sysctl_oid *node;
		uint64_t val;
		int error;

		if (*msr_idx == 0)
			continue;

		error = x86_msr_op(*msr_idx, MSR_OP_SAFE | MSR_OP_READ |
		    MSR_OP_RENDEZVOUS_ONE | MSR_OP_CPUID(device_get_unit(dev)),
		    0, &val);
		if (error != 0) {
			*msr_idx = 0;
			continue;
		}

		if (sysctl_top == NULL) {
			sysctl_top = SYSCTL_ADD_NODE(sysctl_ctx,
			    SYSCTL_CHILDREN(device_get_sysctl_tree(
			    device_get_parent(dev))), OID_AUTO, "cstate",
			    CTLFLAG_RD | CTLFLAG_MPSAFE, NULL,
			    "CPU-specific C-states");
			KASSERT(sysctl_top != NULL,
			    ("%s: Error creating top sysctl node",
			    device_get_nameunit(dev)));
		}

		snprintf(buf, sizeof(buf), "C-state knobs with %s scope",
		    type_info->scope);
		node = SYSCTL_ADD_NODE(sysctl_ctx, SYSCTL_CHILDREN(sysctl_top),
		    OID_AUTO, type_info->scope, CTLFLAG_RD | CTLFLAG_MPSAFE,
		    NULL, buf);
		KASSERT(node != NULL,
		    ("%s: Error creating scope '%s' sysctl node",
		    device_get_nameunit(dev), type_info->scope));

		/* Capitalize the level in the description. */
		strlcpy(buf2, type_info->level, sizeof(buf2));
		buf2[0] = toupper(buf2[0]);
		snprintf(buf, sizeof(buf), "Per-%s %s residency counter (%s)",
		    type_info->scope, buf2, !raw_counters ||
		    sc->info[i].frequency == CST_1MHZ ? "us" : "TSC ticks");
		node = SYSCTL_ADD_PROC(sysctl_ctx, SYSCTL_CHILDREN(node),
		    OID_AUTO, type_info->level, CTLTYPE_U64 | CTLFLAG_RD |
		    CTLFLAG_MPSAFE, dev, i, sysctl_residency_counter, "QU",
		    buf);
		KASSERT(node != NULL,
		    ("%s: Error creating '%s' sysctl node for scope '%s'",
		    device_get_nameunit(dev), type_info->level,
		    type_info->scope));
	}

	return (0);
}

static int
intel_cpu_cstate_detach(device_t dev)
{
	return (0);
}

static device_method_t intel_cpu_cstate_methods[] = {
	DEVMETHOD(device_identify,	intel_cpu_cstate_identify),
	DEVMETHOD(device_probe,		intel_cpu_cstate_probe),
	DEVMETHOD(device_attach,	intel_cpu_cstate_attach),
	DEVMETHOD(device_detach,	intel_cpu_cstate_detach),
	DEVMETHOD_END
};

static driver_t intel_cpu_cstate_driver = {
	"intel_cpu_cstate",
	intel_cpu_cstate_methods,
	sizeof(struct intel_cpu_cstate_softc),
};

DRIVER_MODULE(intel_cpu_cstate, cpu, intel_cpu_cstate_driver, NULL, NULL);
MODULE_VERSION(intel_cpu_cstate, 1);
