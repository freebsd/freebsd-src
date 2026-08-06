#-
# SPDX-License-Identifier: BSD-2-Clause
#
# Copyright 2026 Justin Hibbits
#

#include <sys/bus.h>
#include <sys/types.h>

#include <vm/vm.h>

HEADER {
struct xive_cpu;
struct xive_irq;
};

# Backend contract for the shared XIVE core (xive.c).  Two backends
# implement this interface: xive_native (OPAL, powernv) and xive_phyp
# (PAPR H_INT_*, pseries).  Every call but esb_op runs on a cold path
# (attach, IRQ setup, IRQ bind), and esb_op is only reached by sources
# that already pay for a hypercall, so KOBJ dispatch is never the cost
# that matters.
#
# Backends translate the FreeBSD cpuid to whatever target encoding
# their transport requires.  Return 0 on success, EBUSY when a retry
# is warranted, or another errno-like value on failure.
INTERFACE xive;

# Bind a queue page to (cpu, prio) so the controller can post events.
METHOD int queue_config {
	device_t	 dev;
	struct xive_cpu	*cpud;
	int		 cpu;
	vm_paddr_t	 qpage;
	int		 qshift;
	uint8_t		 prio;
};

# Allocate a LISN suitable for use as this CPU's IPI.
METHOD int ipi_alloc {
	device_t	 dev;
	struct xive_cpu	*cpud;
	int		 cpu;
	u_int		*lisn_out;
};

# Fill irqd from the controller: flags, EOI/trigger page phys addrs,
# esb_shift, chip, current target/prio/sw_irq.
METHOD int irq_populate {
	device_t	 dev;
	struct xive_irq	*irqd;
	u_int		 lisn;
};

# Route lisn to (cpu, prio) with the given sw_irq (logical) tag.
METHOD int irq_configure {
	device_t	 dev;
	u_int		 lisn;
	int		 cpu;
	uint8_t		 prio;
	uint32_t	 sw_irq;
};

# Wait for pending events on lisn to drain.
METHOD int sync {
	device_t	 dev;
	u_int		 lisn;
};

# Load from or store to a source's ESB, for sources that expose no ESB
# MMIO and must be driven by the transport instead.  Only called for irqs
# flagged XIVE_IRQ_FLAG_H_INT_ESB, so a backend that never sets that flag
# need not implement this.
#
# Returns ~0 on failure and 0 otherwise.  A backend may return the loaded
# PQ bits but is not required to, so the core must not depend on them for
# such a source; in practice only LSIs get here and every LSI path throws
# the PQ bits away.
METHOD uint64_t esb_op {
	device_t	 dev;
	struct xive_irq	*irqd;
	uint32_t	 offset;
	uint64_t	 data;
	bool		 store;
};
