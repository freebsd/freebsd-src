/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _DEV_GASKET_GASKET_H_
#define _DEV_GASKET_GASKET_H_

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/rman.h>

#include <machine/bus.h>

struct gasket_region {
	bus_size_t	gr_offset;
	bus_size_t	gr_size;
};

struct gasket_page_table_config {
	u_int		gpt_id;
	u_int		gpt_total_entries;
	bus_size_t	gpt_base_reg;
	bus_size_t	gpt_extended_reg;
	u_int		gpt_extended_bit;
};

/* Apex packs up to four vector control fields per register. */
enum gasket_interrupt_packing {
	GASKET_INTR_UNPACKED = 0,
	GASKET_INTR_PACK_0,
	GASKET_INTR_PACK_1,
	GASKET_INTR_PACK_2,
	GASKET_INTR_PACK_3,
};

struct gasket_interrupt_desc {
	u_int				gid_index;
	bus_size_t			gid_reg;
	enum gasket_interrupt_packing	gid_packing;
};

struct gasket_desc {
	const char			*gd_name;
	struct resource			*gd_csr;

	const struct gasket_region	*gd_regions;
	u_int				 gd_nregions;

	const struct gasket_page_table_config *gd_page_tables;
	u_int				 gd_npage_tables;

	const struct gasket_interrupt_desc *gd_interrupts;
	u_int				 gd_ninterrupts;
	u_int				 gd_interrupt_pack_width;

	bus_size_t			 gd_coherent_base;
	bus_size_t			 gd_coherent_size;
};

struct gasket_softc;

int	gasket_attach(device_t dev, const struct gasket_desc *desc,
	    struct gasket_softc **scp);

int	gasket_suspend_begin(struct gasket_softc *sc);
void	gasket_resume(struct gasket_softc *sc);

/* Two phase: do not call finish() until no handler can reach the softc. */
int	gasket_detach_begin(struct gasket_softc *sc);
void	gasket_detach_abort(struct gasket_softc *sc);
void	gasket_detach_finish(struct gasket_softc *sc);

bool	gasket_is_open(struct gasket_softc *sc);

/* Safe to call from an interrupt handler. */
void	gasket_interrupt_notify(struct gasket_softc *sc, u_int index);

/* False when no buffer is allocated; zero is a legal bus address. */
bool	gasket_coherent_bus_addr(struct gasket_softc *sc, bus_addr_t *addrp);

struct gasket_page_table *gasket_page_table_get(struct gasket_softc *sc,
	    u_int index);

/*
 * A page table entry carries its valid bit in bit 0, so a split 64 bit write
 * publishes a valid entry whose upper address bits are still zero.
 */
static inline uint32_t
gasket_rd4(struct resource *csr, bus_size_t off)
{
	return (bus_read_4(csr, off));
}

static inline void
gasket_wr4(struct resource *csr, bus_size_t off, uint32_t val)
{
	bus_write_4(csr, off, val);
}

static inline uint64_t
gasket_rd8(struct resource *csr, bus_size_t off)
{
	return (bus_read_8(csr, off));
}

static inline void
gasket_wr8(struct resource *csr, bus_size_t off, uint64_t val)
{
	bus_write_8(csr, off, val);
}

static inline void
gasket_rmw4(struct resource *csr, bus_size_t off, uint32_t val, u_int width,
    u_int shift)
{
	uint32_t mask, tmp;

	mask = (uint32_t)(((1ULL << width) - 1) << shift);
	tmp = bus_read_4(csr, off);
	tmp = (tmp & ~mask) | ((val << shift) & mask);
	bus_write_4(csr, off, tmp);
}

static inline void
gasket_rmw8(struct resource *csr, bus_size_t off, uint64_t val, u_int width,
    u_int shift)
{
	uint64_t mask, tmp;

	mask = ((1ULL << width) - 1) << shift;
	tmp = gasket_rd8(csr, off);
	tmp = (tmp & ~mask) | ((val << shift) & mask);
	gasket_wr8(csr, off, tmp);
}

int	gasket_wait8(struct resource *csr, bus_size_t off, uint64_t mask,
	    uint64_t val, int retries, int delay_ms);

#endif /* _DEV_GASKET_GASKET_H_ */
