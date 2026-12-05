/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/sx.h>

#include "gasket_pt_priv.h"

bus_size_t
gasket_l0_slot_offset(struct gasket_page_table *pt, u_int slot)
{

	sx_assert(&pt->gpt_lock, SA_XLOCKED);
	return (pt->gpt_cfg.gpt_base_reg + (bus_size_t)slot * sizeof(uint64_t));
}

bool
gasket_mapping_range_free_locked(struct gasket_page_table *pt,
    struct gasket_mapping *entries, u_int nentries)
{
	u_int i;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	for (i = 0; i < nentries; i++) {
		if (entries[i].gm_mapped)
			return (false);
	}
	return (true);
}

bool
gasket_simple_range_free_locked(struct gasket_page_table *pt, u_int first,
    u_int nentries)
{
	u_int i;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	for (i = 0; i < nentries; i++) {
		if (pt->gpt_entries[first + i].gle_simple.gm_mapped)
			return (false);
	}
	return (true);
}

int
gasket_alloc_subtable_locked(struct gasket_page_table *pt, u_int lvl0)
{
	struct gasket_dma_load load;
	struct gasket_l0_entry *l0e;
	struct gasket_subtable *subtable;
	bus_size_t slot;
	int error;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);
	KASSERT(lvl0 < pt->gpt_num_extended,
	    ("gasket: extended level 0 index out of range"));

	l0e = &pt->gpt_entries[pt->gpt_num_simple + lvl0];
	if (l0e->gle_subtable != NULL)
		return (0);

	subtable = malloc(sizeof(*subtable), M_GASKET_PT, M_WAITOK | M_ZERO);
	error = bus_dmamem_alloc(pt->gpt_dma_tag,
	    (void **)&subtable->gst_slots,
	    BUS_DMA_COHERENT | BUS_DMA_WAITOK | BUS_DMA_ZERO,
	    &subtable->gst_dma_map);
	if (error != 0) {
		free(subtable, M_GASKET_PT);
		return (ENOMEM);
	}

	load.gdl_addr = 0;
	load.gdl_error = ENOMEM;
	error = bus_dmamap_load(pt->gpt_dma_tag, subtable->gst_dma_map,
	    subtable->gst_slots, PAGE_SIZE, gasket_dma_load_cb, &load,
	    BUS_DMA_NOWAIT);
	if (error != 0 || load.gdl_error != 0 ||
	    (load.gdl_addr & PAGE_MASK) != 0) {
		if (error == 0)
			bus_dmamap_unload(pt->gpt_dma_tag,
			    subtable->gst_dma_map);
		bus_dmamem_free(pt->gpt_dma_tag, subtable->gst_slots,
		    subtable->gst_dma_map);
		free(subtable, M_GASKET_PT);
		return (ENOMEM);
	}
	subtable->gst_dma_addr = load.gdl_addr;

	bus_dmamap_sync(pt->gpt_dma_tag, subtable->gst_dma_map,
	    BUS_DMASYNC_PREWRITE);
	slot = gasket_l0_slot_offset(pt, pt->gpt_num_simple + lvl0);
	gasket_wr8(pt->gpt_csr, slot,
	    subtable->gst_dma_addr | GASKET_PTE_VALID);
	l0e->gle_subtable = subtable;
	return (0);
}

void
gasket_free_subtable_locked(struct gasket_page_table *pt, u_int lvl0)
{
	struct gasket_l0_entry *l0e;
	struct gasket_subtable *subtable;
	bus_size_t slot;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);
	KASSERT(lvl0 < pt->gpt_num_extended,
	    ("gasket: extended level 0 index out of range"));

	l0e = &pt->gpt_entries[pt->gpt_num_simple + lvl0];
	subtable = l0e->gle_subtable;
	if (subtable == NULL)
		return;
	KASSERT(gasket_mapping_range_free_locked(pt, subtable->gst_entries,
	    GASKET_SUBTABLE_ENTRIES),
	    ("gasket: freeing active subtable"));

	/* Posted write: read back before the subtable page is freed. */
	slot = gasket_l0_slot_offset(pt, pt->gpt_num_simple + lvl0);
	gasket_wr8(pt->gpt_csr, slot, 0);
	(void)gasket_rd8(pt->gpt_csr, slot);
	bus_dmamap_sync(pt->gpt_dma_tag, subtable->gst_dma_map,
	    BUS_DMASYNC_POSTWRITE);
	bus_dmamap_unload(pt->gpt_dma_tag, subtable->gst_dma_map);
	bus_dmamem_free(pt->gpt_dma_tag, subtable->gst_slots,
	    subtable->gst_dma_map);
	free(subtable, M_GASKET_PT);
	l0e->gle_subtable = NULL;
}

int
gasket_validate_dev_range_locked(struct gasket_page_table *pt,
    uint64_t dev_addr, u_int npages, bool *extendedp, u_int *indexp)
{
	uint64_t global, limit, raw;
	u_int lvl0;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	if ((dev_addr & PAGE_MASK) != 0)
		return (EINVAL);

	if ((dev_addr & pt->gpt_extended_flag) == 0) {
		global = dev_addr >> GASKET_PAGE_SHIFT;
		if (global >= pt->gpt_num_simple ||
		    npages > pt->gpt_num_simple - global)
			return (EINVAL);
		*extendedp = false;
		*indexp = (u_int)global;
		return (0);
	}

	raw = dev_addr & ~pt->gpt_extended_flag;
	global = raw >> GASKET_PAGE_SHIFT;
	limit = (uint64_t)pt->gpt_num_extended *
	    GASKET_SUBTABLE_ENTRIES;
	lvl0 = (u_int)(global / GASKET_SUBTABLE_ENTRIES);
	if ((raw & PAGE_MASK) != 0 ||
	    raw >> (GASKET_EXTENDED_LVL0_WIDTH +
	    GASKET_EXTENDED_LVL0_SHIFT) != 0 ||
	    lvl0 >= pt->gpt_num_extended || global >= limit ||
	    npages > limit - global)
		return (EINVAL);

	*extendedp = true;
	*indexp = (u_int)global;
	return (0);
}

int
gasket_prepare_extended_locked(struct gasket_page_table *pt, u_int first,
    u_int npages)
{
	struct gasket_subtable *subtable;
	u_int len, lvl0, lvl1, remain;
	int error;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	remain = npages;
	lvl0 = first / GASKET_SUBTABLE_ENTRIES;
	lvl1 = first % GASKET_SUBTABLE_ENTRIES;
	while (remain != 0) {
		len = MIN(remain, GASKET_SUBTABLE_ENTRIES - lvl1);
		subtable = pt->gpt_entries[pt->gpt_num_simple +
		    lvl0].gle_subtable;
		if (subtable != NULL &&
		    !gasket_mapping_range_free_locked(pt,
		    &subtable->gst_entries[lvl1], len))
			return (EBUSY);
		remain -= len;
		lvl0++;
		lvl1 = 0;
	}

	remain = npages;
	lvl0 = first / GASKET_SUBTABLE_ENTRIES;
	lvl1 = first % GASKET_SUBTABLE_ENTRIES;
	while (remain != 0) {
		len = MIN(remain, GASKET_SUBTABLE_ENTRIES - lvl1);
		error = gasket_alloc_subtable_locked(pt, lvl0);
		if (error != 0)
			return (error);
		remain -= len;
		lvl0++;
		lvl1 = 0;
	}
	return (0);
}

int
gasket_map_simple_locked(struct gasket_page_table *pt, u_int first,
    vm_page_t *pages, bus_addr_t *bus, u_int npages, int prot,
    enum gasket_map_kind kind, u_int *nmappedp)
{
	struct gasket_mapping *mapping;
	uint64_t pte;
	u_int i;
	int error;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	for (i = 0; i < npages; i++) {
		mapping = &pt->gpt_entries[first + i].gle_simple;
		error = gasket_mapping_load_locked(pt, mapping,
		    pages != NULL ? pages[i] : NULL, bus[i], prot, kind);
		if (error != 0) {
			while (i-- != 0)
				gasket_mapping_discard_locked(pt,
				    &pt->gpt_entries[first + i].gle_simple);
			*nmappedp = 0;
			return (error);
		}
	}

	for (i = 0; i < npages; i++) {
		mapping = &pt->gpt_entries[first + i].gle_simple;
		pte = mapping->gm_dma_addr | GASKET_PTE_VALID;
		gasket_wr8(pt->gpt_csr,
		    gasket_l0_slot_offset(pt, first + i), pte);
		mapping->gm_mapped = true;
		pt->gpt_num_active++;
		if (kind == GASKET_MAP_HOST)
			pt->gpt_num_host++;
		if (pages != NULL)
			pages[i] = NULL;
	}
	*nmappedp = npages;
	return (0);
}

void
gasket_discard_extended_locked(struct gasket_page_table *pt, u_int first,
    u_int nloaded)
{
	struct gasket_subtable *subtable;
	u_int i, len, lvl0, lvl1, remain;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	remain = nloaded;
	lvl0 = first / GASKET_SUBTABLE_ENTRIES;
	lvl1 = first % GASKET_SUBTABLE_ENTRIES;
	while (remain != 0) {
		len = MIN(remain, GASKET_SUBTABLE_ENTRIES - lvl1);
		subtable = pt->gpt_entries[pt->gpt_num_simple +
		    lvl0].gle_subtable;
		KASSERT(subtable != NULL, ("gasket: missing subtable"));

		for (i = 0; i < len; i++)
			gasket_mapping_discard_locked(pt,
			    &subtable->gst_entries[lvl1 + i]);
		remain -= len;
		lvl0++;
		lvl1 = 0;
	}
}

int
gasket_map_extended_locked(struct gasket_page_table *pt, u_int first,
    vm_page_t *pages, bus_addr_t *bus, u_int npages, int prot,
    enum gasket_map_kind kind, u_int *nmappedp)
{
	struct gasket_mapping *mapping;
	struct gasket_subtable *subtable;
	uint64_t pte;
	u_int done, i, len, lvl0, lvl1, remain;
	int error;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	done = 0;
	remain = npages;
	lvl0 = first / GASKET_SUBTABLE_ENTRIES;
	lvl1 = first % GASKET_SUBTABLE_ENTRIES;
	while (remain != 0) {
		len = MIN(remain, GASKET_SUBTABLE_ENTRIES - lvl1);
		subtable = pt->gpt_entries[pt->gpt_num_simple +
		    lvl0].gle_subtable;
		KASSERT(subtable != NULL, ("gasket: missing subtable"));

		for (i = 0; i < len; i++) {
			mapping = &subtable->gst_entries[lvl1 + i];
			error = gasket_mapping_load_locked(pt, mapping,
			    pages != NULL ? pages[done] : NULL, bus[done], prot,
			    kind);
			if (error != 0) {
				gasket_discard_extended_locked(pt, first, done);
				*nmappedp = 0;
				return (error);
			}
			done++;
		}
		remain -= len;
		lvl0++;
		lvl1 = 0;
	}

	done = 0;
	remain = npages;
	lvl0 = first / GASKET_SUBTABLE_ENTRIES;
	lvl1 = first % GASKET_SUBTABLE_ENTRIES;
	while (remain != 0) {
		len = MIN(remain, GASKET_SUBTABLE_ENTRIES - lvl1);
		subtable = pt->gpt_entries[pt->gpt_num_simple +
		    lvl0].gle_subtable;

		for (i = 0; i < len; i++) {
			mapping = &subtable->gst_entries[lvl1 + i];
			pte = mapping->gm_dma_addr | GASKET_PTE_VALID;
			subtable->gst_slots[lvl1 + i] = pte;
			mapping->gm_mapped = true;
			pt->gpt_num_active++;
			if (kind == GASKET_MAP_HOST)
				pt->gpt_num_host++;
			if (pages != NULL)
				pages[done] = NULL;
			done++;
		}
		bus_dmamap_sync(pt->gpt_dma_tag, subtable->gst_dma_map,
		    BUS_DMASYNC_PREWRITE);

		remain -= len;
		lvl0++;
		lvl1 = 0;
	}
	*nmappedp = npages;
	return (0);
}

void
gasket_unmap_simple_locked(struct gasket_page_table *pt, u_int first,
    u_int npages)
{
	struct gasket_mapping *mapping;
	u_int i;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	/* MMIO writes are posted: flush before releasing the pages. */
	for (i = 0; i < npages; i++) {
		gasket_wr8(pt->gpt_csr,
		    gasket_l0_slot_offset(pt, first + i), 0);
	}
	if (npages != 0)
		(void)gasket_rd8(pt->gpt_csr, gasket_l0_slot_offset(pt, first));

	for (i = 0; i < npages; i++) {
		mapping = &pt->gpt_entries[first + i].gle_simple;
		gasket_mapping_unload_locked(pt, mapping);
	}
}

void
gasket_unmap_extended_locked(struct gasket_page_table *pt, u_int first,
    u_int npages)
{
	struct gasket_subtable *subtable;
	u_int i, len, lvl0, lvl1, remain;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	remain = npages;
	lvl0 = first / GASKET_SUBTABLE_ENTRIES;
	lvl1 = first % GASKET_SUBTABLE_ENTRIES;
	while (remain != 0) {
		len = MIN(remain, GASKET_SUBTABLE_ENTRIES - lvl1);
		subtable = pt->gpt_entries[pt->gpt_num_simple +
		    lvl0].gle_subtable;
		if (subtable != NULL) {
			for (i = 0; i < len; i++)
				subtable->gst_slots[lvl1 + i] = 0;
			bus_dmamap_sync(pt->gpt_dma_tag,
			    subtable->gst_dma_map, BUS_DMASYNC_PREWRITE);
			(void)gasket_rd8(pt->gpt_csr, gasket_l0_slot_offset(pt,
			    pt->gpt_num_simple + lvl0));

			for (i = 0; i < len; i++)
				gasket_mapping_unload_locked(pt,
				    &subtable->gst_entries[lvl1 + i]);
		}
		remain -= len;
		lvl0++;
		lvl1 = 0;
	}
}

void
gasket_unmap_all_locked(struct gasket_page_table *pt)
{
	u_int i;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	gasket_unmap_simple_locked(pt, 0, pt->gpt_num_simple);
	for (i = 0; i < pt->gpt_num_extended; i++) {
		if (pt->gpt_entries[pt->gpt_num_simple +
		    i].gle_subtable != NULL)
			gasket_unmap_extended_locked(pt,
			    i * GASKET_SUBTABLE_ENTRIES,
			    GASKET_SUBTABLE_ENTRIES);
	}
}
