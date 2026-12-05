/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _DEV_GASKET_GASKET_PT_PRIV_H_
#define _DEV_GASKET_GASKET_PT_PRIV_H_

#include <sys/malloc.h>
#include <sys/sx.h>

#include <dev/gasket/gasket_page_table.h>

#define	GASKET_PAGE_SHIFT		12
#define	GASKET_EXTENDED_LVL0_SHIFT	21
#define	GASKET_EXTENDED_LVL0_WIDTH	13
#define	GASKET_SUBTABLE_ENTRIES		512
#define	GASKET_PTE_VALID		0x1

MALLOC_DECLARE(M_GASKET_PT);

struct gasket_mapping {
	vm_page_t		gm_page;
	bus_dmamap_t		gm_dma_map;
	bus_addr_t		gm_dma_addr;
	int			gm_prot;
	enum gasket_map_kind	gm_kind;
	bool			gm_mapped;
};

struct gasket_subtable {
	uint64_t		*gst_slots;
	bus_dmamap_t		 gst_dma_map;
	bus_addr_t		 gst_dma_addr;
	struct gasket_mapping	 gst_entries[GASKET_SUBTABLE_ENTRIES];
};

struct gasket_l0_entry {
	struct gasket_mapping	 gle_simple;
	struct gasket_subtable	*gle_subtable;
};

struct gasket_page_table {
	device_t			 gpt_dev;
	struct resource			*gpt_csr;
	struct gasket_page_table_config	 gpt_cfg;
	struct gasket_l0_entry		*gpt_entries;
	bus_dma_tag_t			 gpt_dma_tag;
	struct sx			 gpt_lock;
	uint64_t			 gpt_extended_flag;
	u_int				 gpt_num_simple;
	u_int				 gpt_num_extended;
	u_int				 gpt_num_active;
	u_int				 gpt_num_host;

	const vm_paddr_t		*gpt_coherent_pages;
	u_int				 gpt_coherent_npages;
	bus_addr_t			 gpt_coherent_bus;
};

struct gasket_dma_load {
	bus_addr_t	gdl_addr;
	int		gdl_error;
};

/* gasket_dma.c, shared with gasket_ptbl_alloc.c and gasket_page_table.c. */
void	gasket_dma_load_cb(void *arg, bus_dma_segment_t *segs, int nsegs,
	    int error);
int	gasket_dma_load_page(struct gasket_page_table *pt, bus_dmamap_t map,
	    vm_page_t page, bus_addr_t *addrp);
int	gasket_mapping_load_locked(struct gasket_page_table *pt,
	    struct gasket_mapping *mapping, vm_page_t page, bus_addr_t bus,
	    int prot, enum gasket_map_kind kind);
void	gasket_mapping_discard_locked(struct gasket_page_table *pt,
	    struct gasket_mapping *mapping);
void	gasket_mapping_unload_locked(struct gasket_page_table *pt,
	    struct gasket_mapping *mapping);

/* gasket_ptbl_alloc.c, shared with gasket_page_table.c. */
bus_size_t gasket_l0_slot_offset(struct gasket_page_table *pt, u_int slot);
bool	gasket_mapping_range_free_locked(struct gasket_page_table *pt,
	    struct gasket_mapping *entries, u_int nentries);
bool	gasket_simple_range_free_locked(struct gasket_page_table *pt,
	    u_int first, u_int nentries);
int	gasket_alloc_subtable_locked(struct gasket_page_table *pt, u_int lvl0);
void	gasket_free_subtable_locked(struct gasket_page_table *pt, u_int lvl0);
int	gasket_validate_dev_range_locked(struct gasket_page_table *pt,
	    uint64_t dev_addr, u_int npages, bool *extendedp, u_int *indexp);
int	gasket_prepare_extended_locked(struct gasket_page_table *pt,
	    u_int first, u_int npages);
int	gasket_map_simple_locked(struct gasket_page_table *pt, u_int first,
	    vm_page_t *pages, bus_addr_t *bus, u_int npages, int prot,
	    enum gasket_map_kind kind, u_int *nmappedp);
void	gasket_discard_extended_locked(struct gasket_page_table *pt,
	    u_int first, u_int nloaded);
int	gasket_map_extended_locked(struct gasket_page_table *pt, u_int first,
	    vm_page_t *pages, bus_addr_t *bus, u_int npages, int prot,
	    enum gasket_map_kind kind, u_int *nmappedp);
void	gasket_unmap_simple_locked(struct gasket_page_table *pt, u_int first,
	    u_int npages);
void	gasket_unmap_extended_locked(struct gasket_page_table *pt, u_int first,
	    u_int npages);
void	gasket_unmap_all_locked(struct gasket_page_table *pt);

#endif /* _DEV_GASKET_GASKET_PT_PRIV_H_ */
