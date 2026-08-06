/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2019 Justin Hibbits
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 * LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * XIVE Exploitation-mode driver core.
 *
 * The XIVE, present in the POWER9 CPU, can run in two modes: XICS emulation
 * mode, and "Exploitation mode".  XICS emulation mode is compatible with the
 * POWER8 and earlier XICS interrupt controller.  Exploitation mode gives us
 * raw access to the XIVE MMIO for interrupt delivery, improving performance
 * significantly.
 *
 * The XIVE controller is a very bizarre interrupt controller.  It uses queues
 * in memory to pass interrupts around, and maps itself into 512GB of physical
 * device address space, giving each interrupt in the system one or more pages
 * of address space.  An IRQ is tied to a virtual processor, which could be a
 * physical CPU thread, or a guest CPU thread (LPAR running on a physical
 * thread).  Thus, the controller can route interrupts directly to guest OSes
 * bypassing processing by the hypervisor, thereby improving performance of the
 * guest OS.
 *
 * An IRQ, in addition to being tied to a virtual processor, has one or two
 * page mappings: an EOI page, and an optional trigger page.  The trigger page
 * could be the same as the EOI page.  Level-sensitive interrupts (LSIs) don't
 * have a trigger page, as they're external interrupts controlled by physical
 * lines.  MSIs and IPIs have trigger pages.  An IPI is really just another IRQ
 * in the XIVE, which is triggered by software.
 *
 * An interesting behavior of the XIVE controller is that oftentimes the
 * contents of an address location don't actually matter, but the direction of
 * the action is the signifier (read vs write), and the address is significant.
 * Hence, masking and unmasking an interrupt is done by reading different
 * addresses in the EOI page, and triggering an interrupt consists of writing to
 * the trigger page.
 *
 * Additionally, the MMIO region mapped is CPU-sensitive, just like the
 * per-processor register space (private access) in OpenPIC.  In order for a CPU
 * to receive interrupts it must itself configure its CPPR (Current Processor
 * Priority Register), it cannot be set by any other processor.  This
 * necessitates the xive_ap_init_common() function.
 *
 * Queues are pages of memory, sized powers-of-two, that are shared with the
 * XIVE.  The XIVE writes into the queue with an alternating polarity bit, which
 * flips when the queue wraps.
 *
 * This file holds the backend-neutral core: PIC KOBJ methods, in-memory
 * event queue handling, ESB-page MMIO for EOI/mask/unmask, and the shared
 * attach helper.  Two backends supply the source/queue setup differences:
 *
 *   xive_native.c (powernv) - OPAL calls, hypervisor-privileged.
 *   xive_phyp.c   (pseries) - PAPR H_INT_* hypercalls, guest OS.
 *
 * Each backend registers XIVE_* methods (see xive_if.m) on its driver
 * and sets sc->sc_offset to the TIMA ring it operates on (QW3_HV on
 * powernv, QW1_OS on pseries) before calling xive_core_attach().
 *
 * See xive.h for register definitions and struct layouts.
 */

#include <sys/cdefs.h>
#include "opt_platform.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/endian.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/smp.h>

#include <vm/vm.h>
#include <vm/pmap.h>

#include <machine/bus.h>
#include <machine/intr_machdep.h>
#include <machine/md_var.h>

#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include "xive.h"
#include "pic_if.h"
#include "xive_if.h"

MALLOC_DEFINE(M_XIVE, "xive", "XIVE Memory");

DPCPU_DEFINE(struct xive_cpu, xive_cpu_data);

static int xive_ipi_vector = -1;

static struct xive_irq *xive_configure_irq(device_t dev, u_int lisn);

/* Base class holding backend-neutral PIC methods. */
static device_method_t xive_methods[] = {
	DEVMETHOD(pic_bind,		xive_bind),
	DEVMETHOD(pic_dispatch,		xive_dispatch),
	DEVMETHOD(pic_enable,		xive_enable),
	DEVMETHOD(pic_eoi,		xive_eoi),
	DEVMETHOD(pic_ipi,		xive_ipi),
	DEVMETHOD(pic_mask,		xive_mask),
	DEVMETHOD(pic_unmask,		xive_unmask),
	DEVMETHOD(pic_translate_code,	xive_translate_code),
	DEVMETHOD(pic_ap_init,		xive_ap_init_common),
	DEVMETHOD_END
};

DEFINE_CLASS_0(xive, xive_driver, xive_methods, sizeof(struct xive_softc));

/*
 * Offset-based read/write into the current TIMA ring.
 */
uint16_t
xive_read_2(struct xive_softc *sc, bus_size_t offset)
{

	return (bus_read_2(sc->sc_mem, sc->sc_offset + offset));
}

void
xive_write_1(struct xive_softc *sc, bus_size_t offset, uint8_t val)
{

	bus_write_1(sc->sc_mem, sc->sc_offset + offset, val);
}

/* EOI and trigger page access. */
uint64_t
xive_read_mmap8(vm_offset_t addr)
{
	return (*(volatile uint64_t *)addr);
}

void
xive_write_mmap8(vm_offset_t addr, uint64_t val)
{
	*(uint64_t *)(addr) = val;
}

/*
 * ESB accessors.  A source normally exposes its ESB as MMIO pages that we
 * map at setup time, but PAPR may hand back a source with no MMIO at all
 * (QEMU does this for every LSI), whose state bits are only reachable
 * through the backend.
 */
static uint64_t
xive_esb_read(device_t dev, struct xive_irq *irqd, uint32_t offset)
{

	if (irqd->flags & XIVE_IRQ_FLAG_H_INT_ESB)
		return (XIVE_ESB_OP(dev, irqd, offset, 0, false));

	return (xive_read_mmap8(irqd->eoi_page + offset));
}

static void
xive_esb_write(device_t dev, struct xive_irq *irqd, uint32_t offset,
    uint64_t val)
{

	if (irqd->flags & XIVE_IRQ_FLAG_H_INT_ESB)
		XIVE_ESB_OP(dev, irqd, offset, val, true);
	else
		xive_write_mmap8(irqd->eoi_page + offset, val);
}

/*
 * PIC I/F methods.
 */

void
xive_bind(device_t dev, u_int irq, cpuset_t cpumask, void **priv)
{
	struct xive_softc *sc = device_get_softc(dev);
	struct xive_irq *irqd;
	int cpu, ncpus, i, error;

	if (*priv == NULL)
		*priv = xive_configure_irq(dev, irq);
	if (*priv == NULL)
		return;

	irqd = *priv;

	/*
	 * This doesn't appear to actually support affinity groups, so pick a
	 * random CPU.
	 */
	ncpus = 0;
	CPU_FOREACH(cpu)
		if (CPU_ISSET(cpu, &cpumask)) ncpus++;

	i = mftb() % ncpus;
	ncpus = 0;
	CPU_FOREACH(cpu) {
		if (!CPU_ISSET(cpu, &cpumask))
			continue;
		if (ncpus == i)
			break;
		ncpus++;
	}

	XIVE_SYNC(dev, irq);

	irqd->vp = pcpu_find(cpu)->pc_hwref;
	error = XIVE_IRQ_CONFIGURE(dev, irq, cpu, sc->sc_prio, irqd->lirq);
	if (error != 0)
		panic("Cannot bind interrupt %d to CPU %d", irq, cpu);

	xive_eoi(dev, irq, irqd);
}

/* Read the next entry in the queue page and update the index. */
static int
xive_read_eq(struct xive_queue *q)
{
	uint32_t i = be32toh(q->q_page[q->q_index]);

	/* Check validity, using current queue polarity. */
	if ((i >> 31) == q->q_toggle)
		return (0);

	q->q_index = (q->q_index + 1) & q->q_mask;

	if (q->q_index == 0)
		q->q_toggle ^= 1;

	return (i & 0x7fffffff);
}

void
xive_dispatch(device_t dev, struct trapframe *tf)
{
	struct xive_softc *sc;
	struct xive_cpu *xive_cpud;
	uint32_t vector;
	uint16_t ack;
	uint8_t cppr, he;

	sc = device_get_softc(dev);

	xive_cpud = DPCPU_PTR(xive_cpu_data);
	for (;;) {
		ack = xive_read_2(sc, XIVE_TM_SPC_ACK);
		cppr = (ack & 0xff);

		he = ack >> TM_QW3NSR_HE_SHIFT;

		if (he == TM_QW3_NSR_HE_NONE)
			break;

		else if (__predict_false(he != TM_QW3_NSR_HE_PHYS)) {
			/*
			 * We don't support TM_QW3_NSR_HE_POOL or
			 * TM_QW3_NSR_HE_LSI interrupts.
			 */
			device_printf(dev,
			    "Unexpected interrupt he type: %d\n", he);
			goto end;
		}

		xive_write_1(sc, XIVE_TM_CPPR, cppr);

		for (;;) {
			vector = xive_read_eq(&xive_cpud->queue);

			if (vector == 0)
				break;

			if (vector == MAX_XIVE_IRQS)
				vector = xive_ipi_vector;

			powerpc_dispatch_intr(vector, tf);
		}
	}
end:
	xive_write_1(sc, XIVE_TM_CPPR, 0xff);
}

void
xive_enable(device_t dev, u_int irq, u_int vector, void **priv)
{
	struct xive_softc *sc = device_get_softc(dev);
	struct xive_irq *irqd;
	int cpu, error;

	if (irq == MAX_XIVE_IRQS) {
		if (xive_ipi_vector == -1)
			xive_ipi_vector = vector;
		return;
	}
	if (*priv == NULL)
		*priv = xive_configure_irq(dev, irq);
	if (*priv == NULL)
		return;

	irqd = *priv;

	/* Bind to this CPU to start */
	cpu = PCPU_GET(cpuid);
	irqd->lirq = vector;

	for (;;) {
		error = XIVE_IRQ_CONFIGURE(dev, irq, cpu, sc->sc_prio,
		    vector);
		if (error != EBUSY)
			break;
		DELAY(10);
	}

	if (error != 0)
		panic("XIVE irq_configure %d -> cpu %d failed: %d", irq,
		    cpu, error);

	xive_unmask(dev, irq, *priv);
}

void
xive_eoi(device_t dev, u_int irq, void *priv)
{
	struct xive_irq *rirq;
	struct xive_cpu *cpud;
	uint8_t eoi_val;

	if (irq == MAX_XIVE_IRQS) {
		cpud = DPCPU_PTR(xive_cpu_data);
		rirq = &cpud->ipi_data;
	} else
		rirq = priv;

	if (rirq->masked)
		return;

	if (rirq->flags & XIVE_IRQ_FLAG_STORE_EOI)
		xive_esb_write(dev, rirq, XIVE_IRQ_STORE_EOI, 0);
	else if (rirq->flags & XIVE_IRQ_FLAG_LSI) {
		xive_esb_read(dev, rirq, XIVE_IRQ_LOAD_EOI);
	} else {
		eoi_val = xive_esb_read(dev, rirq, XIVE_IRQ_PQ_00);
		if ((eoi_val & XIVE_IRQ_VAL_Q) && rirq->trig_page != 0)
			xive_write_mmap8(rirq->trig_page, 0);
	}
}

void
xive_ipi(device_t dev, u_int cpu)
{
	struct xive_cpu *xive_cpud;

	xive_cpud = DPCPU_ID_PTR(cpu, xive_cpu_data);

	if (xive_cpud->ipi_data.trig_page == 0)
		return;
	xive_write_mmap8(xive_cpud->ipi_data.trig_page, 0);
}

void
xive_mask(device_t dev, u_int irq, void *priv)
{
	struct xive_irq *rirq;

	/* Never mask IPIs */
	if (irq == MAX_XIVE_IRQS)
		return;

	rirq = priv;

	if (!(rirq->flags & XIVE_IRQ_FLAG_LSI))
		return;

	/*
	 * Hold the source off with P rather than Q.  A trigger arriving
	 * while P is set is recorded in Q, where the EOI in xive_unmask()
	 * can still find it; one arriving while Q is set is dropped without
	 * a trace, which loses the interrupt for good.
	 */
	xive_esb_read(dev, rirq, XIVE_IRQ_PQ_10);
	rirq->masked = true;
}

void
xive_unmask(device_t dev, u_int irq, void *priv)
{
	struct xive_irq *rirq;

	rirq = priv;

	/*
	 * Run the EOI we owe from xive_eoi(), now that the handler has had
	 * its turn.  It re-notifies if a trigger landed in Q while we were
	 * masked, and quietly clears P if none did.
	 */
	if (rirq->masked) {
		rirq->masked = false;
		xive_esb_read(dev, rirq, XIVE_IRQ_LOAD_EOI);
		return;
	}

	xive_esb_read(dev, rirq, XIVE_IRQ_PQ_00);
}

void
xive_translate_code(device_t dev, u_int irq, int code,
    enum intr_trigger *trig, enum intr_polarity *pol)
{
	switch (code) {
	case 0:
		/* L to H edge */
		*trig = INTR_TRIGGER_EDGE;
		*pol = INTR_POLARITY_HIGH;
		break;
	case 1:
		/* Active L level */
		*trig = INTR_TRIGGER_LEVEL;
		*pol = INTR_POLARITY_LOW;
		break;
	default:
		*trig = INTR_TRIGGER_CONFORM;
		*pol = INTR_POLARITY_CONFORM;
	}
}

/* Per-CPU init shared by both backends. */
void
xive_ap_init_common(device_t dev)
{
	struct xive_softc *sc = device_get_softc(dev);
	struct xive_cpu *cpup = DPCPU_PTR(xive_cpu_data);

	xive_unmask(dev, cpup->ipi_data.girq, &cpup->ipi_data);
	xive_write_1(sc, XIVE_TM_CPPR, 0xff);
}

/*
 * Populate an IRQ structure and map its ESB pages into KVA.
 * The backend's irq_populate leaves eoi_page/trig_page as physical
 * addresses; we pmap_mapdev them into KVA before storing back.
 */
int
xive_init_irq(device_t dev, struct xive_irq *irqd, u_int lisn)
{
	vm_paddr_t eoi_phys, trig_phys;
	int error;

	bzero(irqd, sizeof(*irqd));

	error = XIVE_IRQ_POPULATE(dev, irqd, lisn);
	if (error != 0)
		return (error);
	irqd->girq = lisn;

	/* Nothing to map: the backend reaches this source's ESB for us. */
	if (irqd->flags & XIVE_IRQ_FLAG_H_INT_ESB) {
		irqd->eoi_page = 0;
		irqd->trig_page = 0;
		return (0);
	}

	eoi_phys = (vm_paddr_t)irqd->eoi_page;
	trig_phys = (vm_paddr_t)irqd->trig_page;

	irqd->eoi_page = (vm_offset_t)pmap_mapdev(eoi_phys, irqd->esb_size);
	if (trig_phys == eoi_phys)
		irqd->trig_page = irqd->eoi_page;
	else if (trig_phys != 0)
		irqd->trig_page = (vm_offset_t)pmap_mapdev(trig_phys,
		    irqd->esb_size);
	else
		irqd->trig_page = 0;

	return (0);
}

/* Allocate an IRQ struct and populate it.  NULL if the source is unusable. */
static struct xive_irq *
xive_configure_irq(device_t dev, u_int lisn)
{
	struct xive_irq *irqd;

	irqd = malloc(sizeof(*irqd), M_XIVE, M_WAITOK);
	if (xive_init_irq(dev, irqd, lisn) != 0) {
		free(irqd, M_XIVE);
		return (NULL);
	}

	return (irqd);
}

/*
 * Shared attach tail.  The backend has already claimed its MMIO resource,
 * reset the controller, and set sc_offset.
 */
int
xive_core_attach(device_t dev)
{
	struct xive_softc *sc = device_get_softc(dev);
	struct xive_cpu *xive_cpud;
	phandle_t phandle = ofw_bus_get_node(dev);
	vm_size_t qsize;
	u_int ipi_lisn;
	int error, i;

	mtx_init(&sc->sc_mtx, "XIVE", NULL, MTX_DEF);

	CPU_FOREACH(i) {
		xive_cpud = DPCPU_ID_PTR(i, xive_cpu_data);

		qsize = 1UL << sc->sc_eq_shift;
		xive_cpud->queue.q_page = contigmalloc(qsize, M_XIVE,
		    M_ZERO | M_WAITOK, 0, BUS_SPACE_MAXADDR, qsize, 0);
		xive_cpud->queue.q_size = qsize;
		xive_cpud->queue.q_mask =
		    ((xive_cpud->queue.q_size / sizeof(int)) - 1);
		xive_cpud->queue.q_toggle = 0;
		xive_cpud->queue.q_index = 0;

		error = XIVE_QUEUE_CONFIG(dev, xive_cpud, i,
		    vtophys(xive_cpud->queue.q_page), sc->sc_eq_shift,
		    sc->sc_prio);
		if (error != 0)
			device_printf(dev,
			    "queue_config CPU %d failed: %d\n", i, error);

		error = XIVE_IPI_ALLOC(dev, xive_cpud, i, &ipi_lisn);
		if (error != 0) {
			device_printf(dev,
			    "IPI alloc for CPU %d failed: %d\n", i, error);
			continue;
		}

		error = xive_init_irq(dev, &xive_cpud->ipi_data, ipi_lisn);
		if (error != 0) {
			device_printf(dev,
			    "IPI init for CPU %d failed: %d\n", i, error);
			continue;
		}
		xive_cpud->ipi_data.lirq = MAX_XIVE_IRQS;
		error = XIVE_IRQ_CONFIGURE(dev, ipi_lisn, i, sc->sc_prio,
		    MAX_XIVE_IRQS);
		if (error != 0)
			device_printf(dev,
			    "IPI configure for CPU %d failed: %d\n", i, error);
	}

	powerpc_register_pic(dev, OF_xref_from_node(phandle), MAX_XIVE_IRQS,
	    1 /* Number of IPIs */, FALSE);
	root_pic = dev;

	PIC_AP_INIT(dev);

	return (0);
}
