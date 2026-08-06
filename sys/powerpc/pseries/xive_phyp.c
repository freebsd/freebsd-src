/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2026 Justin Hibbits
 */

/*
 * XIVE PAPR (phyp) backend for pSeries.
 *
 * Attaches to "ibm,power-ivpe" and uses PAPR H_INT_* hypercalls to drive
 * the XIVE from a KVM/PowerVM guest.  Runs in XIVE-native mode: TIMA and
 * ESB pages are mapped directly into the guest, only source/queue setup
 * goes through hypercalls.
 *
 * IPI LISNs are drawn from the pool published in "ibm,xive-lisn-ranges".
 */

#include <sys/cdefs.h>
#include "opt_platform.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/smp.h>

#include <vm/vm.h>
#include <vm/pmap.h>

#include <machine/bus.h>
#include <machine/intr_machdep.h>
#include <machine/md_var.h>

#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include <powerpc/powernv/xive.h>
#include <powerpc/pseries/phyp-hvcall.h>

#include "xive_if.h"

/*
 * PAPR numbers hypercall flag bits MSB-first, so bit 0 is the sign bit.
 * The hypervisor rejects any flag word with a bit set outside the small
 * set it knows about, so these must be exact.
 */
#define	XIVE_PAPR_BIT(b)	(1ULL << (63 - (b)))

/* PAPR XIVE source flags (returned by H_INT_GET_SOURCE_INFO). */
#define	XIVE_SRC_H_INT_ESB	XIVE_PAPR_BIT(60)
#define	XIVE_SRC_LSI		XIVE_PAPR_BIT(61)
#define	XIVE_SRC_TRIGGER	XIVE_PAPR_BIT(62)
#define	XIVE_SRC_STORE_EOI	XIVE_PAPR_BIT(63)

/*
 * H_INT_SET_QUEUE_CONFIG flags.  There is no "enable" bit: a non-zero
 * queue shift enables the queue, a zero shift resets it.
 */
#define	XIVE_EQ_ALWAYS_NOTIFY	XIVE_PAPR_BIT(63)

/* H_INT_SET_SOURCE_CONFIG flags. */
#define	XIVE_SRC_SET_EISN	XIVE_PAPR_BIT(62)
#define	XIVE_SRC_MASK		XIVE_PAPR_BIT(63)

/* H_INT_ESB flags. */
#define	XIVE_ESB_STORE		XIVE_PAPR_BIT(63)

struct xive_phyp_softc {
	struct xive_softc	sc_base;	/* Must be first for softc alias. */
	uint32_t		sc_ipi_base;
	uint32_t		sc_ipi_count;
	uint32_t		sc_ipi_next;	/* bump allocator */
};

static int	xive_phyp_probe(device_t);
static int	xive_phyp_attach(device_t);

static int	xive_phyp_queue_config(device_t dev, struct xive_cpu *cpud,
		    int cpu, vm_paddr_t qpage, int qshift, uint8_t prio);
static int	xive_phyp_ipi_alloc(device_t dev, struct xive_cpu *cpud,
		    int cpu, u_int *lisn_out);
static int	xive_phyp_irq_populate(device_t dev, struct xive_irq *irqd,
		    u_int lisn);
static int	xive_phyp_irq_configure(device_t dev, u_int lisn, int cpu,
		    uint8_t prio, uint32_t sw_irq);
static int	xive_phyp_sync(device_t dev, u_int lisn);
static uint64_t	xive_phyp_esb_op(device_t dev, struct xive_irq *irqd,
		    uint32_t offset, uint64_t data, bool store);

static device_method_t xive_phyp_methods[] = {
	DEVMETHOD(device_probe,		xive_phyp_probe),
	DEVMETHOD(device_attach,	xive_phyp_attach),

	DEVMETHOD(xive_queue_config,	xive_phyp_queue_config),
	DEVMETHOD(xive_ipi_alloc,	xive_phyp_ipi_alloc),
	DEVMETHOD(xive_irq_populate,	xive_phyp_irq_populate),
	DEVMETHOD(xive_irq_configure,	xive_phyp_irq_configure),
	DEVMETHOD(xive_sync,		xive_phyp_sync),
	DEVMETHOD(xive_esb_op,		xive_phyp_esb_op),

	DEVMETHOD_END
};

DEFINE_CLASS_1(xive, xive_phyp_driver, xive_phyp_methods,
    sizeof(struct xive_phyp_softc), xive_driver);

EARLY_DRIVER_MODULE(xive_phyp, ofwbus, xive_phyp_driver, 0, 0,
    BUS_PASS_INTERRUPT - 1);

static int
xive_phyp_probe(device_t dev)
{

	if (!ofw_bus_is_compatible(dev, "ibm,power-ivpe"))
		return (ENXIO);

	device_set_desc(dev, "PAPR External Interrupt Virtualization Engine");

	/* Win against xicp when both bindings are present in the DT. */
	return (BUS_PROBE_DEFAULT);
}

/*
 * Pick the least urgent priority the hypervisor has not reserved for itself.
 * The root node's "ibm,plat-res-int-priorities" lists the reserved ranges as
 * <start, count> pairs; QEMU reserves 7 and up, so a guest using
 * XIVE_PRIORITY gets H_P4 back from every H_INT_SET_*_CONFIG.
 */
static int
xive_phyp_pick_priority(device_t dev, uint8_t *priop)
{
	pcell_t *ranges;
	ssize_t nelems;
	int found, i, prio;

	nelems = OF_getencprop_alloc_multi(OF_finddevice("/"),
	    "ibm,plat-res-int-priorities", sizeof(pcell_t), (void **)&ranges);
	if (nelems <= 0 || (nelems % 2) != 0) {
		device_printf(dev,
		    "Missing or malformed ibm,plat-res-int-priorities\n");
		if (nelems > 0)
			OF_prop_free(ranges);
		return (ENXIO);
	}

	found = -1;
	for (prio = 0; prio < XIVE_NPRIORITIES; prio++) {
		for (i = 0; i < nelems; i += 2) {
			if ((uint32_t)prio >= ranges[i] &&
			    (uint32_t)prio - ranges[i] < ranges[i + 1])
				break;
		}
		if (i == nelems)
			found = prio;
	}
	OF_prop_free(ranges);

	if (found < 0) {
		device_printf(dev, "All interrupt priorities are reserved\n");
		return (ENXIO);
	}

	*priop = found;
	return (0);
}

/*
 * Choose an event queue size from "ibm,xive-eq-sizes", a list of the page
 * shifts the hypervisor accepts.  PAGE_SIZE is not a safe assumption: KVM
 * only takes 64K queues, and rejects anything else with H_HARDWARE.
 */
static int
xive_phyp_pick_eq_shift(device_t dev, phandle_t node, uint32_t *shiftp)
{
	pcell_t *sizes;
	ssize_t nelems;
	uint32_t best;
	int i;

	nelems = OF_getencprop_alloc_multi(node, "ibm,xive-eq-sizes",
	    sizeof(pcell_t), (void **)&sizes);
	if (nelems <= 0) {
		device_printf(dev, "Missing ibm,xive-eq-sizes property\n");
		return (ENXIO);
	}

	/* Smallest advertised queue that still holds a full page. */
	best = 0;
	for (i = 0; i < nelems; i++) {
		if (sizes[i] < PAGE_SHIFT)
			continue;
		if (best == 0 || sizes[i] < best)
			best = sizes[i];
	}
	OF_prop_free(sizes);

	if (best == 0) {
		device_printf(dev, "No usable ibm,xive-eq-sizes entry\n");
		return (ENXIO);
	}

	*shiftp = best;
	return (0);
}

static int
xive_phyp_attach(device_t dev)
{
	struct xive_phyp_softc *psc = device_get_softc(dev);
	struct xive_softc *sc = &psc->sc_base;
	phandle_t phandle = ofw_bus_get_node(dev);
	pcell_t lisn_range[2];
	int rid, error;
	int64_t rc;

	rc = phyp_hcall(H_INT_RESET, 0ULL);
	if (rc != H_SUCCESS) {
		device_printf(dev, "H_INT_RESET failed: %ld\n", (long)rc);
		return (ENXIO);
	}

	rid = 1;	/* TIMA per-thread page. */
	sc->sc_mem = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid,
	    RF_ACTIVE);
	if (sc->sc_mem == NULL) {
		device_printf(dev, "Unable to allocate TIMA MMIO resource\n");
		return (ENXIO);
	}
	sc->sc_offset = XIVE_TM_QW1_OS;

	error = xive_phyp_pick_priority(dev, &sc->sc_prio);
	if (error != 0) {
		bus_release_resource(dev, SYS_RES_MEMORY, rid, sc->sc_mem);
		return (error);
	}

	error = xive_phyp_pick_eq_shift(dev, phandle, &sc->sc_eq_shift);
	if (error != 0) {
		bus_release_resource(dev, SYS_RES_MEMORY, rid, sc->sc_mem);
		return (error);
	}

	error = OF_getencprop(phandle, "ibm,xive-lisn-ranges",
	    lisn_range, sizeof(lisn_range));
	if (error < (int)sizeof(lisn_range)) {
		device_printf(dev, "Missing ibm,xive-lisn-ranges property\n");
		bus_release_resource(dev, SYS_RES_MEMORY, rid, sc->sc_mem);
		return (ENXIO);
	}
	psc->sc_ipi_base = lisn_range[0];
	psc->sc_ipi_count = lisn_range[1];
	psc->sc_ipi_next = 0;

	if (psc->sc_ipi_count < (uint32_t)mp_ncpus) {
		device_printf(dev,
		    "LISN pool (%u) smaller than mp_ncpus (%d)\n",
		    psc->sc_ipi_count, mp_ncpus);
		bus_release_resource(dev, SYS_RES_MEMORY, rid, sc->sc_mem);
		return (ENXIO);
	}

	return (xive_core_attach(dev));
}

/*
 * XIVE KOBJ methods.
 */
static int
xive_phyp_queue_config(device_t dev, struct xive_cpu *cpud __unused,
    int cpu, vm_paddr_t qpage, int qshift, uint8_t prio)
{
	uint64_t hwref = pcpu_find(cpu)->pc_hwref;
	int64_t rc;

	rc = phyp_hcall(H_INT_SET_QUEUE_CONFIG, XIVE_EQ_ALWAYS_NOTIFY,
	    hwref, (uint64_t)prio, (uint64_t)qpage, (uint64_t)qshift);
	if (rc == H_BUSY)
		return (EBUSY);
	if (rc != H_SUCCESS) {
		device_printf(dev, "H_INT_SET_QUEUE_CONFIG(target %#lx, prio "
		    "%u, qpage %#lx, qshift %d) failed: %ld\n", (u_long)hwref,
		    prio, (u_long)qpage, qshift, (long)rc);
		return (EIO);
	}
	return (0);
}

static int
xive_phyp_ipi_alloc(device_t dev, struct xive_cpu *cpud __unused,
    int cpu __unused, u_int *lisn_out)
{
	struct xive_phyp_softc *sc = device_get_softc(dev);

	if (sc->sc_ipi_next >= sc->sc_ipi_count)
		return (ENOSPC);
	*lisn_out = sc->sc_ipi_base + sc->sc_ipi_next++;
	return (0);
}

static int
xive_phyp_irq_populate(device_t dev, struct xive_irq *irqd, u_int lisn)
{
	uint64_t out[4];
	int64_t rc;

	/*
	 * PAPR H_INT_GET_SOURCE_INFO returns in R4-R7:
	 *   out[0]: flags (XIVE_SRC_*)
	 *   out[1]: EOI ESB page phys
	 *   out[2]: trigger page phys
	 *   out[3]: esb shift
	 */
	rc = phyp_hcall4(H_INT_GET_SOURCE_INFO, 0ULL, (uint64_t)lisn,
	    0, 0, 0, 0, out);
	if (rc != H_SUCCESS)
		return (EIO);

	irqd->flags = 0;
	if (out[0] & XIVE_SRC_STORE_EOI)
		irqd->flags |= XIVE_IRQ_FLAG_STORE_EOI;
	if (out[0] & XIVE_SRC_LSI)
		irqd->flags |= XIVE_IRQ_FLAG_LSI;
	if (out[0] & XIVE_SRC_TRIGGER)
		irqd->flags |= XIVE_IRQ_FLAG_TRIGGER_PAGE;
	/*
	 * Such a source has no ESB MMIO at all, and reports -1 for both
	 * pages; the core reaches it through XIVE_ESB_OP instead.  QEMU sets
	 * this for every LSI so that it can re-trigger a still-asserted
	 * level under KVM.
	 */
	if (out[0] & XIVE_SRC_H_INT_ESB)
		irqd->flags |= XIVE_IRQ_FLAG_H_INT_ESB;

	/* The hypervisor returns -1 for a page that isn't present. */
	irqd->eoi_page = (out[1] == (uint64_t)-1) ? 0 : (vm_offset_t)out[1];
	irqd->trig_page = (out[2] == (uint64_t)-1) ? 0 : (vm_offset_t)out[2];
	irqd->esb_size = 1U << out[3];
	irqd->chip = 0;	/* Guest has no chip affinity to speak of. */

	/*
	 * H_INT_GET_SOURCE_CONFIG returns in R4-R7:
	 *   out[0]: flags
	 *   out[1]: target (hwref)
	 *   out[2]: priority
	 *   out[3]: sw_irq (logical IRQ)
	 */
	rc = phyp_hcall4(H_INT_GET_SOURCE_CONFIG, 0ULL, (uint64_t)lisn,
	    0, 0, 0, 0, out);
	if (rc == H_SUCCESS) {
		irqd->vp = out[1];
		irqd->prio = (uint8_t)out[2];
		irqd->lirq = (uint32_t)out[3];
	}
	return (0);
}

static int
xive_phyp_irq_configure(device_t dev, u_int lisn, int cpu,
    uint8_t prio, uint32_t sw_irq)
{
	uint64_t hwref = pcpu_find(cpu)->pc_hwref;
	int64_t rc;

	rc = phyp_hcall(H_INT_SET_SOURCE_CONFIG, XIVE_SRC_SET_EISN,
	    (uint64_t)lisn, hwref, (uint64_t)prio, (uint64_t)sw_irq);
	if (rc == H_BUSY)
		return (EBUSY);
	if (rc != H_SUCCESS) {
		device_printf(dev, "H_INT_SET_SOURCE_CONFIG(lisn %u, target "
		    "%#lx, prio %u) failed: %ld\n", lisn, (u_long)hwref, prio,
		    (long)rc);
		return (EIO);
	}
	return (0);
}

/*
 * Drive the ESB of a source that has no MMIO mapping.
 *
 * H_INT_ESB returns the loaded value in R4, which we ignore.
 */
static uint64_t
xive_phyp_esb_op(device_t dev __unused, struct xive_irq *irqd,
    uint32_t offset, uint64_t data, bool store)
{
	int64_t rc;

	rc = phyp_hcall(H_INT_ESB, store ? XIVE_ESB_STORE : 0ULL,
	    (uint64_t)irqd->girq, (uint64_t)offset, data);

	return (rc == H_SUCCESS ? 0 : ~0ULL);
}

static int
xive_phyp_sync(device_t dev __unused, u_int lisn)
{
	int64_t rc;

	rc = phyp_hcall(H_INT_SYNC, 0ULL, (uint64_t)lisn);
	return (rc == H_SUCCESS ? 0 : EIO);
}
