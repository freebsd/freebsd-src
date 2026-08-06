/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright 2026 Justin Hibbits
 */

#ifndef _POWERPC_POWERNV_XIVE_H_
#define _POWERPC_POWERNV_XIVE_H_

#include <sys/malloc.h>
#include <sys/pcpu.h>
#include <sys/_cpuset.h>
#include <sys/_mutex.h>

#include <vm/vm.h>

struct resource;
struct trapframe;

#define	XIVE_PRIORITY	7	/* Random non-zero number */
#define	XIVE_NPRIORITIES 8	/* Hardware supports priorities 0-7 */
#define	MAX_XIVE_IRQS	(1<<24)	/* 24-bit XIRR field */

/* TIMA rings */
#define	XIVE_TM_QW1_OS		0x010	/* Guest OS registers */
#define	XIVE_TM_QW2_HV_POOL	0x020	/* Hypervisor pool registers */
#define	XIVE_TM_QW3_HV		0x030	/* Hypervisor registers */

/* Per-ring registers */
#define	XIVE_TM_NSR	0x00
#define	XIVE_TM_CPPR	0x01
#define	XIVE_TM_IPB	0x02
#define	XIVE_TM_LSMFB	0x03
#define	XIVE_TM_ACK_CNT	0x04
#define	XIVE_TM_INC	0x05
#define	XIVE_TM_AGE	0x06
#define	XIVE_TM_PIPR	0x07

#define	TM_WORD0	0x0
#define	TM_WORD2	0x8
#define	  TM_QW2W2_VP	  0x80000000

/* Special-command offsets from the TIMA base. */
#define	XIVE_TM_SPC_ACK			0x800
#define	  TM_QW3NSR_HE_SHIFT		  14
#define	  TM_QW3_NSR_HE_NONE		  0
#define	  TM_QW3_NSR_HE_POOL		  1
#define	  TM_QW3_NSR_HE_PHYS		  2
#define	  TM_QW3_NSR_HE_LSI		  3
#define	XIVE_TM_SPC_PULL_POOL_CTX	0x828

/* Offsets within an ESB page. */
#define	XIVE_IRQ_LOAD_EOI	0x000
#define	XIVE_IRQ_STORE_EOI	0x400
#define	XIVE_IRQ_PQ_00		0xc00
#define	XIVE_IRQ_PQ_01		0xd00
#define	XIVE_IRQ_PQ_10		0xe00

#define	XIVE_IRQ_VAL_P		0x02
#define	XIVE_IRQ_VAL_Q		0x01

/* Backend-neutral xive_irq::flags. */
#define	XIVE_IRQ_FLAG_H_INT_ESB		0x00000010
#define	XIVE_IRQ_FLAG_SHIFT_BUG		0x00000008
#define	XIVE_IRQ_FLAG_LSI		0x00000004
#define	XIVE_IRQ_FLAG_STORE_EOI		0x00000002
#define	XIVE_IRQ_FLAG_TRIGGER_PAGE	0x00000001

struct xive_softc {
	struct mtx		 sc_mtx;
	struct resource		*sc_mem;
	vm_size_t		 sc_prov_page_size;
	uint32_t		 sc_offset;
	uint32_t		 sc_eq_shift;
	uint8_t			 sc_prio;
};

struct xive_queue {
	uint32_t	*q_page;
	uint32_t	*q_eoi_page;
	uint32_t	 q_toggle;
	uint32_t	 q_size;
	uint32_t	 q_index;
	uint32_t	 q_mask;
};

struct xive_irq {
	uint32_t	girq;
	uint32_t	lirq;
	uint64_t	vp;
	uint64_t	flags;
	uint8_t		prio;
	bool		masked;
	vm_offset_t	eoi_page;
	vm_offset_t	trig_page;
	vm_size_t	esb_size;
	int		chip;
};

struct xive_cpu {
	uint64_t		vp;
	uint64_t		flags;
	struct xive_irq		ipi_data;
	struct xive_queue	queue;
	uint64_t		cam;
	uint32_t		chip;
};

MALLOC_DECLARE(M_XIVE);
DPCPU_DECLARE(struct xive_cpu, xive_cpu_data);

int xive_core_attach(device_t);
int xive_init_irq(device_t, struct xive_irq *, u_int);

uint16_t xive_read_2(struct xive_softc *, bus_size_t);
void xive_write_1(struct xive_softc *, bus_size_t, uint8_t);
uint64_t xive_read_mmap8(vm_offset_t);
void xive_write_mmap8(vm_offset_t, uint64_t);

/* PIC method implementations. */
void xive_bind(device_t, u_int, cpuset_t, void **);
void xive_dispatch(device_t, struct trapframe *);
void xive_enable(device_t, u_int, u_int, void **);
void xive_eoi(device_t, u_int, void *);
void xive_ipi(device_t, u_int);
void xive_mask(device_t, u_int, void *);
void xive_unmask(device_t, u_int, void *);
void xive_translate_code(device_t, u_int, int, enum intr_trigger *,
    enum intr_polarity *);

/* Shared per-CPU init: unmask this CPU's IPI and enable interrupts (CPPR). */
void xive_ap_init_common(device_t);

/* Base class; backends subclass this via DEFINE_CLASS_1. */
DECLARE_CLASS(xive_driver);

#endif /* _POWERPC_POWERNV_XIVE_H_ */
