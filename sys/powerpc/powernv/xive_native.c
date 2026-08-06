/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2026 Justin Hibbits
 */

/*
 * XIVE native (OPAL) backend for POWERNV.
 *
 * Attaches to "ibm,opal-xive-pe" (presenter) and "ibm,opal-xive-vc"
 * (virtualization controller root).
 */

#include <sys/cdefs.h>
#include "opt_platform.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/endian.h>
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

#include <powerpc/powernv/opal.h>

#include "xive.h"
#include "pic_if.h"
#include "xive_if.h"

static int	xive_native_probe(device_t);
static int	xive_native_attach(device_t);
static int	xive_native_vc_probe(device_t);
static int	xive_native_vc_attach(device_t);
static void	xive_native_ap_init(device_t);
static int	xive_native_provision_page(struct xive_softc *sc);

static int	xive_native_queue_config(device_t dev, struct xive_cpu *cpud,
		    int cpu, vm_paddr_t qpage, int qshift, uint8_t prio);
static int	xive_native_ipi_alloc(device_t dev, struct xive_cpu *cpud,
		    int cpu, u_int *lisn_out);
static int	xive_native_irq_populate(device_t dev, struct xive_irq *irqd,
		    u_int lisn);
static int	xive_native_irq_configure(device_t dev, u_int lisn, int cpu,
		    uint8_t prio, uint32_t sw_irq);
static int	xive_native_sync(device_t dev, u_int lisn);

static device_method_t xive_native_methods[] = {
	DEVMETHOD(device_probe,		xive_native_probe),
	DEVMETHOD(device_attach,	xive_native_attach),

	DEVMETHOD(pic_ap_init,		xive_native_ap_init),

	DEVMETHOD(xive_queue_config,	xive_native_queue_config),
	DEVMETHOD(xive_ipi_alloc,	xive_native_ipi_alloc),
	DEVMETHOD(xive_irq_populate,	xive_native_irq_populate),
	DEVMETHOD(xive_irq_configure,	xive_native_irq_configure),
	DEVMETHOD(xive_sync,		xive_native_sync),

	DEVMETHOD_END
};

DEFINE_CLASS_1(xive, xive_native_driver, xive_native_methods,
    sizeof(struct xive_softc), xive_driver);

static device_method_t xive_native_vc_methods[] = {
	DEVMETHOD(device_probe,		xive_native_vc_probe),
	DEVMETHOD(device_attach,	xive_native_vc_attach),

	DEVMETHOD_END
};

static driver_t xive_native_vc_driver = {
	"xivevc",
	xive_native_vc_methods,
	0
};

EARLY_DRIVER_MODULE(xive, ofwbus, xive_native_driver, 0, 0,
    BUS_PASS_INTERRUPT - 1);
EARLY_DRIVER_MODULE(xivevc, ofwbus, xive_native_vc_driver, 0, 0,
    BUS_PASS_INTERRUPT);

/* irq_populate passes OPAL flags through unmodified. */
CTASSERT(XIVE_IRQ_FLAG_TRIGGER_PAGE == OPAL_XIVE_IRQ_TRIGGER_PAGE);
CTASSERT(XIVE_IRQ_FLAG_STORE_EOI == OPAL_XIVE_IRQ_STORE_EOI);
CTASSERT(XIVE_IRQ_FLAG_LSI == OPAL_XIVE_IRQ_LSI);
CTASSERT(XIVE_IRQ_FLAG_SHIFT_BUG == OPAL_XIVE_IRQ_SHIFT_BUG);

static int
xive_native_probe(device_t dev)
{

	if (!ofw_bus_is_compatible(dev, "ibm,opal-xive-pe"))
		return (ENXIO);

	device_set_desc(dev, "External Interrupt Virtualization Engine");

	/* Make sure we always win against the xicp driver. */
	return (BUS_PROBE_DEFAULT);
}

static int
xive_native_vc_probe(device_t dev)
{

	if (!ofw_bus_is_compatible(dev, "ibm,opal-xive-vc"))
		return (ENXIO);

	device_set_desc(dev, "External Interrupt Virtualization Engine Root");
	return (BUS_PROBE_DEFAULT);
}

static int
xive_native_attach(device_t dev)
{
	struct xive_softc *sc = device_get_softc(dev);
	struct xive_cpu *xive_cpud;
	phandle_t phandle = ofw_bus_get_node(dev);
	int64_t vp_block;
	int error, rid, i, order;
	uint64_t vp_id;

	opal_call(OPAL_XIVE_RESET, OPAL_XIVE_XICS_MODE_EXP);

	error = OF_getencprop(phandle, "ibm,xive-provision-page-size",
	    (pcell_t *)&sc->sc_prov_page_size, sizeof(sc->sc_prov_page_size));
	if (error < 0)
		sc->sc_prov_page_size = 0;

	rid = 1;	/* Get the Hypervisor-level register set. */
	sc->sc_mem = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid,
	    RF_ACTIVE);
	if (sc->sc_mem == NULL) {
		device_printf(dev, "Unable to allocate HV MMIO resource\n");
		return (ENXIO);
	}
	sc->sc_offset = XIVE_TM_QW3_HV;
	sc->sc_prio = XIVE_PRIORITY;
	sc->sc_eq_shift = PAGE_SHIFT;

	/* Workaround for qemu single-thread powernv */
	if (mp_maxid == 0)
		order = 1;
	else
		order = fls(mp_maxid + (mp_maxid - 1)) - 1;

	for (;;) {
		vp_block = opal_call(OPAL_XIVE_ALLOCATE_VP_BLOCK, order);
		if (vp_block == OPAL_BUSY)
			DELAY(10);
		else if (vp_block == OPAL_XIVE_PROVISIONING) {
			/* On failure fall into the vp_block < 0 path below. */
			if (xive_native_provision_page(sc) != 0)
				break;
		} else
			break;
	}

	if (vp_block < 0) {
		device_printf(dev,
		    "Unable to allocate VP block.  Opal error %d\n",
		    (int)vp_block);
		bus_release_resource(dev, SYS_RES_MEMORY, rid, sc->sc_mem);
		return (ENXIO);
	}

	/* Per-CPU VP setup.  Queue setup happens in the shared core. */
	CPU_FOREACH(i) {
		vp_id = pcpu_find(i)->pc_hwref;
		xive_cpud = DPCPU_ID_PTR(i, xive_cpu_data);
		xive_cpud->vp = vp_id + vp_block;

		opal_call(OPAL_XIVE_GET_VP_INFO, xive_cpud->vp, NULL,
		    vtophys(&xive_cpud->cam), NULL, vtophys(&xive_cpud->chip));
		xive_cpud->cam = be64toh(xive_cpud->cam);
		xive_cpud->chip = be64toh(xive_cpud->chip);

		do {
			error = opal_call(OPAL_XIVE_SET_VP_INFO, xive_cpud->vp,
			    OPAL_XIVE_VP_ENABLED, 0);
		} while (error == OPAL_BUSY);
	}

	return (xive_core_attach(dev));
}

static int
xive_native_vc_attach(device_t dev)
{
	phandle_t phandle = ofw_bus_get_node(dev);

	/* The XIVE (root PIC) will handle all our interrupts. */
	powerpc_register_pic(root_pic, OF_xref_from_node(phandle),
	    MAX_XIVE_IRQS, 1 /* Number of IPIs */, FALSE);

	return (0);
}

/*
 * HV-privileged pic_ap_init: load our own pool VP context before enabling
 * the CPPR.
 */
static void
xive_native_ap_init(device_t dev)
{
	struct xive_softc *sc = device_get_softc(dev);
	struct xive_cpu *cpup = DPCPU_PTR(xive_cpu_data);
	uint32_t val;

	val = bus_read_4(sc->sc_mem, XIVE_TM_QW2_HV_POOL + TM_WORD2);
	if (val & TM_QW2W2_VP)
		bus_read_8(sc->sc_mem, XIVE_TM_SPC_PULL_POOL_CTX);

	bus_write_4(sc->sc_mem, XIVE_TM_QW2_HV_POOL + TM_WORD0, 0xff);
	bus_write_4(sc->sc_mem, XIVE_TM_QW2_HV_POOL + TM_WORD2,
	    TM_QW2W2_VP | cpup->cam);

	xive_ap_init_common(dev);
}

/*
 * XIVE KOBJ methods.
 */
static int
xive_native_queue_config(device_t dev __unused, struct xive_cpu *cpud __unused,
    int cpu, vm_paddr_t qpage, int qshift, uint8_t prio)
{
	uint64_t hwref = pcpu_find(cpu)->pc_hwref;
	int64_t rc;

	rc = opal_call(OPAL_XIVE_SET_QUEUE_INFO, hwref, prio, qpage, qshift,
	    OPAL_XIVE_EQ_ALWAYS_NOTIFY | OPAL_XIVE_EQ_ENABLED);
	return (rc == 0 ? 0 : EIO);
}

static int
xive_native_ipi_alloc(device_t dev __unused, struct xive_cpu *cpud,
    int cpu __unused, u_int *lisn_out)
{
	int64_t ipi;

	do {
		ipi = opal_call(OPAL_XIVE_ALLOCATE_IRQ, cpud->chip);
	} while (ipi == OPAL_BUSY);

	if (ipi < 0)
		return (EIO);
	*lisn_out = (u_int)ipi;
	return (0);
}

static int
xive_native_irq_populate(device_t dev __unused, struct xive_irq *irqd,
    u_int lisn)
{
	uint64_t flags, eoi_phys, trig_phys, vp;
	uint32_t esb_shift, chip, lirq;
	uint8_t prio;

	opal_call(OPAL_XIVE_GET_IRQ_INFO, lisn,
	    vtophys(&flags), vtophys(&eoi_phys), vtophys(&trig_phys),
	    vtophys(&esb_shift), vtophys(&chip));

	irqd->flags = be64toh(flags);
	irqd->eoi_page = (vm_offset_t)be64toh(eoi_phys);
	irqd->trig_page = (vm_offset_t)be64toh(trig_phys);
	irqd->esb_size = 1U << be32toh(esb_shift);
	irqd->chip = be32toh(chip);

	opal_call(OPAL_XIVE_GET_IRQ_CONFIG, lisn, vtophys(&vp),
	    vtophys(&prio), vtophys(&lirq));
	irqd->vp = be64toh(vp);
	irqd->prio = prio;
	irqd->lirq = be32toh(lirq);

	return (0);
}

static int
xive_native_irq_configure(device_t dev __unused, u_int lisn, int cpu,
    uint8_t prio, uint32_t sw_irq)
{
	uint64_t hwref = pcpu_find(cpu)->pc_hwref;
	int64_t rc;

	rc = opal_call(OPAL_XIVE_SET_IRQ_CONFIG, lisn, hwref, prio, sw_irq);
	if (rc == OPAL_BUSY)
		return (EBUSY);
	return (rc == 0 ? 0 : EIO);
}

static int
xive_native_sync(device_t dev __unused, u_int lisn)
{

	opal_call(OPAL_XIVE_SYNC, OPAL_XIVE_SYNC_QUEUE, lisn);
	return (0);
}

/*
 * OPAL_XIVE_ALLOCATE_VP_BLOCK may need pages of memory donated to satisfy
 * larger block orders.  Called from the attach loop on OPAL_XIVE_PROVISIONING.
 */
static int
xive_native_provision_page(struct xive_softc *sc)
{
	void *prov_page;
	int error;

	if (sc->sc_prov_page_size == 0)
		return (ENXIO);

	do {
		prov_page = contigmalloc(sc->sc_prov_page_size, M_XIVE, 0,
		    0, BUS_SPACE_MAXADDR,
		    sc->sc_prov_page_size, sc->sc_prov_page_size);

		error = opal_call(OPAL_XIVE_DONATE_PAGE, -1,
		    vtophys(prov_page));
	} while (error == OPAL_XIVE_PROVISIONING);

	return (0);
}
