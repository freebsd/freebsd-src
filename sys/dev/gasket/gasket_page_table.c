/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * The two level page table layout, the interface to it, and the order of
 * operations on its entries are derived from Google's Linux gasket driver,
 * github.com/google/gasket-driver.
 */

#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/sx.h>
#include <sys/sysctl.h>

#include <dev/gasket/gasket.h>
#include <dev/gasket/gasket_page_table.h>

#include "gasket_pt_priv.h"

CTASSERT(PAGE_SIZE == (1 << GASKET_PAGE_SHIFT));
CTASSERT(GASKET_SUBTABLE_ENTRIES * sizeof(uint64_t) == PAGE_SIZE);

static void	gasket_garbage_collect_locked(struct gasket_page_table *pt);

MALLOC_DEFINE(M_GASKET_PT, "gasket_pt", "Gasket device page tables");

static SYSCTL_NODE(_hw, OID_AUTO, gasket, CTLFLAG_RD | CTLFLAG_MPSAFE, 0,
    "Gasket accelerator framework");

static u_int gasket_max_wired_pages = 131072;
SYSCTL_UINT(_hw_gasket, OID_AUTO, max_wired_pages, CTLFLAG_RWTUN,
    &gasket_max_wired_pages, 0,
    "Maximum pages one device page table may have mapped");

int
gasket_page_table_init(device_t dev, struct resource *csr,
    const struct gasket_page_table_config *cfg,
    struct gasket_page_table **ptp)
{
	struct gasket_page_table *pt;
	bus_size_t csr_size, table_size;
	u_int i;
	int error;

	if (ptp == NULL)
		return (EINVAL);
	*ptp = NULL;
	if (dev == NULL || csr == NULL || cfg == NULL ||
	    cfg->gpt_total_entries == 0 ||
	    !powerof2(cfg->gpt_total_entries) ||
	    cfg->gpt_total_entries > (1U << GASKET_EXTENDED_LVL0_WIDTH) ||
	    cfg->gpt_extended_bit < GASKET_EXTENDED_LVL0_WIDTH +
	    GASKET_EXTENDED_LVL0_SHIFT ||
	    cfg->gpt_extended_bit >= 64)
		return (EINVAL);

	csr_size = rman_get_size(csr);
	table_size = (bus_size_t)cfg->gpt_total_entries * sizeof(uint64_t);
	if (cfg->gpt_base_reg > csr_size ||
	    table_size > csr_size - cfg->gpt_base_reg ||
	    cfg->gpt_extended_reg > csr_size ||
	    sizeof(uint64_t) > csr_size - cfg->gpt_extended_reg)
		return (EINVAL);

	pt = malloc(sizeof(*pt), M_GASKET_PT, M_WAITOK | M_ZERO);
	pt->gpt_entries = mallocarray(cfg->gpt_total_entries,
	    sizeof(*pt->gpt_entries), M_GASKET_PT, M_WAITOK | M_ZERO);
	pt->gpt_dev = dev;
	pt->gpt_csr = csr;
	pt->gpt_cfg = *cfg;
	pt->gpt_extended_flag = 1ULL << cfg->gpt_extended_bit;
	pt->gpt_num_simple = cfg->gpt_total_entries;
	sx_init(&pt->gpt_lock, "gasket page table");

	error = bus_dma_tag_create(bus_get_dma_tag(dev), PAGE_SIZE, 0,
	    BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL, NULL, PAGE_SIZE, 1,
	    PAGE_SIZE, BUS_DMA_ALLOCNOW, NULL, NULL, &pt->gpt_dma_tag);
	if (error != 0) {
		sx_destroy(&pt->gpt_lock);
		free(pt->gpt_entries, M_GASKET_PT);
		free(pt, M_GASKET_PT);
		return (ENOMEM);
	}

	sx_xlock(&pt->gpt_lock);
	for (i = 0; i < cfg->gpt_total_entries; i++)
		gasket_wr8(csr, gasket_l0_slot_offset(pt, i), 0);
	gasket_wr8(csr, cfg->gpt_extended_reg, cfg->gpt_total_entries);
	sx_xunlock(&pt->gpt_lock);

	*ptp = pt;
	return (0);
}

void
gasket_page_table_free(struct gasket_page_table *pt)
{
	u_int i;

	if (pt == NULL)
		return;

	sx_xlock(&pt->gpt_lock);
	gasket_unmap_all_locked(pt);
	for (i = 0; i < pt->gpt_num_extended; i++)
		gasket_free_subtable_locked(pt, i);
	gasket_wr8(pt->gpt_csr, pt->gpt_cfg.gpt_extended_reg,
	    pt->gpt_cfg.gpt_total_entries);
	sx_xunlock(&pt->gpt_lock);

	bus_dma_tag_destroy(pt->gpt_dma_tag);
	sx_destroy(&pt->gpt_lock);
	free(pt->gpt_entries, M_GASKET_PT);
	free(pt, M_GASKET_PT);
}

int
gasket_page_table_map(struct gasket_page_table *pt, vm_offset_t host_addr,
    uint64_t dev_addr, size_t size, int prot, enum gasket_map_kind kind,
    vm_ooffset_t coh_off, vm_page_t *pages)
{
	bus_addr_t *bus;
	vm_ooffset_t limit;
	bool coherent, extended;
	u_int first, i, nmapped, npages;
	int error;

	if (kind != GASKET_MAP_HOST && kind != GASKET_MAP_COHERENT)
		return (EINVAL);
	if (kind == GASKET_MAP_HOST && pages == NULL)
		return (EINVAL);
#ifdef KMSAN
	/* kmsan_bus_dmamap_sync() panics on all but VA and mbuf descriptors. */
	if (kind == GASKET_MAP_HOST)
		return (EOPNOTSUPP);
#endif

	if (pt != NULL && size / PAGE_SIZE > gasket_page_table_max_pages(pt))
		return (EINVAL);

	if (pt == NULL || size == 0 || (size & PAGE_MASK) != 0 ||
	    (host_addr & PAGE_MASK) != 0 || host_addr + size < host_addr ||
	    (prot & ~(VM_PROT_READ | VM_PROT_WRITE)) != 0 ||
	    (prot & (VM_PROT_READ | VM_PROT_WRITE)) == 0)
		return (EINVAL);
	npages = (u_int)(size >> GASKET_PAGE_SHIFT);
	if ((size >> GASKET_PAGE_SHIFT) != npages)
		return (EINVAL);

	sx_xlock(&pt->gpt_lock);

	if (pt->gpt_num_active + npages > gasket_max_wired_pages ||
	    pt->gpt_num_active + npages < pt->gpt_num_active) {
		error = ENOMEM;
		goto out;
	}

	error = gasket_validate_dev_range_locked(pt, dev_addr, npages,
	    &extended, &first);
	if (error != 0)
		goto out;

	if (extended) {
		error = gasket_prepare_extended_locked(pt, first, npages);
		if (error != 0) {
			gasket_garbage_collect_locked(pt);
			goto out;
		}
	} else if (!gasket_simple_range_free_locked(pt, first, npages)) {
		error = EBUSY;
		goto out;
	}

	bus = mallocarray(npages, sizeof(*bus), M_GASKET_PT,
	    M_WAITOK | M_ZERO);

	coherent = kind == GASKET_MAP_COHERENT;
	if (coherent) {
		limit = (vm_ooffset_t)pt->gpt_coherent_npages * PAGE_SIZE;
		if (pt->gpt_coherent_pages == NULL || coh_off > limit ||
		    (vm_ooffset_t)size > limit - coh_off) {
			error = EINVAL;
			goto out_free;
		}
		for (i = 0; i < npages; i++)
			bus[i] = pt->gpt_coherent_bus + (bus_addr_t)coh_off +
			    (bus_addr_t)i * PAGE_SIZE;
	}

	nmapped = 0;
	if (extended)
		error = gasket_map_extended_locked(pt, first, pages, bus,
		    npages, prot, kind, &nmapped);
	else
		error = gasket_map_simple_locked(pt, first, pages, bus,
		    npages, prot, kind, &nmapped);
	if (error != 0) {
		if (extended)
			gasket_unmap_extended_locked(pt, first, nmapped);
		else
			gasket_unmap_simple_locked(pt, first, nmapped);
	}
out_free:
	if (error != 0 && extended)
		gasket_garbage_collect_locked(pt);
	free(bus, M_GASKET_PT);

out:
	sx_xunlock(&pt->gpt_lock);
	return (error);
}

int
gasket_page_table_unmap(struct gasket_page_table *pt, uint64_t dev_addr,
    size_t size)
{
	bool extended;
	u_int first, npages;
	int error;

	if (pt == NULL || size == 0 || (size & PAGE_MASK) != 0)
		return (EINVAL);
	npages = (u_int)(size >> GASKET_PAGE_SHIFT);
	if ((size >> GASKET_PAGE_SHIFT) != npages)
		return (EINVAL);

	sx_xlock(&pt->gpt_lock);
	error = gasket_validate_dev_range_locked(pt, dev_addr, npages,
	    &extended, &first);
	if (error == 0) {
		if (extended)
			gasket_unmap_extended_locked(pt, first, npages);
		else
			gasket_unmap_simple_locked(pt, first, npages);
	}
	sx_xunlock(&pt->gpt_lock);
	return (error);
}

void
gasket_page_table_unmap_all(struct gasket_page_table *pt)
{

	if (pt == NULL)
		return;

	sx_xlock(&pt->gpt_lock);
	gasket_unmap_all_locked(pt);
	sx_xunlock(&pt->gpt_lock);
}

void
gasket_page_table_set_coherent(struct gasket_page_table *pt,
    const vm_paddr_t *pages, u_int npages, bus_addr_t bus)
{

	if (pt == NULL)
		return;

	sx_xlock(&pt->gpt_lock);
	pt->gpt_coherent_pages = pages;
	pt->gpt_coherent_npages = npages;
	pt->gpt_coherent_bus = bus;
	sx_xunlock(&pt->gpt_lock);
}

void
gasket_page_table_unmap_coherent(struct gasket_page_table *pt)
{
	struct gasket_subtable *subtable;
	u_int i, j;

	if (pt == NULL)
		return;

	sx_xlock(&pt->gpt_lock);
	for (i = 0; i < pt->gpt_num_simple; i++) {
		if (pt->gpt_entries[i].gle_simple.gm_mapped &&
		    pt->gpt_entries[i].gle_simple.gm_kind ==
		    GASKET_MAP_COHERENT)
			gasket_unmap_simple_locked(pt, i, 1);
	}
	for (i = 0; i < pt->gpt_num_extended; i++) {
		subtable = pt->gpt_entries[pt->gpt_num_simple + i].gle_subtable;
		if (subtable == NULL)
			continue;
		for (j = 0; j < GASKET_SUBTABLE_ENTRIES; j++) {
			if (subtable->gst_entries[j].gm_mapped &&
			    subtable->gst_entries[j].gm_kind ==
			    GASKET_MAP_COHERENT)
				gasket_unmap_extended_locked(pt,
				    i * GASKET_SUBTABLE_ENTRIES + j, 1);
		}
	}
	sx_xunlock(&pt->gpt_lock);
}

static void
gasket_garbage_collect_locked(struct gasket_page_table *pt)
{
	struct gasket_subtable *subtable;
	u_int lvl0;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	for (lvl0 = 0; lvl0 < pt->gpt_num_extended; lvl0++) {
		subtable = pt->gpt_entries[pt->gpt_num_simple +
		    lvl0].gle_subtable;
		if (subtable == NULL)
			continue;
		if (gasket_mapping_range_free_locked(pt, subtable->gst_entries,
		    GASKET_SUBTABLE_ENTRIES))
			gasket_free_subtable_locked(pt, lvl0);
	}
}

int
gasket_page_table_partition(struct gasket_page_table *pt, u_int num_simple)
{
	u_int i, start;

	if (pt == NULL)
		return (EINVAL);

	sx_xlock(&pt->gpt_lock);
	if (num_simple > pt->gpt_cfg.gpt_total_entries) {
		sx_xunlock(&pt->gpt_lock);
		return (EINVAL);
	}

	gasket_garbage_collect_locked(pt);

	start = MIN(pt->gpt_num_simple, num_simple);
	for (i = start; i < pt->gpt_cfg.gpt_total_entries; i++) {
		if (pt->gpt_entries[i].gle_simple.gm_mapped ||
		    pt->gpt_entries[i].gle_subtable != NULL) {
			device_printf(pt->gpt_dev,
			    "page table entry %u is still in use\n", i);
			sx_xunlock(&pt->gpt_lock);
			return (EBUSY);
		}
	}

	pt->gpt_num_simple = num_simple;
	pt->gpt_num_extended = pt->gpt_cfg.gpt_total_entries - num_simple;
	gasket_wr8(pt->gpt_csr, pt->gpt_cfg.gpt_extended_reg, num_simple);
	sx_xunlock(&pt->gpt_lock);

	return (0);
}

u_int
gasket_page_table_num_entries(struct gasket_page_table *pt)
{

	if (pt == NULL)
		return (0);
	return (pt->gpt_num_simple + pt->gpt_num_extended);
}

u_int
gasket_page_table_num_simple_entries(struct gasket_page_table *pt)
{
	u_int n;

	if (pt == NULL)
		return (0);
	sx_slock(&pt->gpt_lock);
	n = pt->gpt_num_simple;
	sx_sunlock(&pt->gpt_lock);

	return (n);
}

u_int
gasket_page_table_max_pages(struct gasket_page_table *pt)
{
	u_int n;

	if (pt == NULL)
		return (0);
	sx_slock(&pt->gpt_lock);
	n = pt->gpt_num_simple +
	    pt->gpt_num_extended * GASKET_SUBTABLE_ENTRIES;
	sx_sunlock(&pt->gpt_lock);

	return (n);
}

u_int
gasket_page_table_num_host_pages(struct gasket_page_table *pt)
{
	u_int nhost;

	sx_slock(&pt->gpt_lock);
	nhost = pt->gpt_num_host;
	sx_sunlock(&pt->gpt_lock);
	return (nhost);
}

u_int
gasket_page_table_num_active_pages(struct gasket_page_table *pt)
{
	u_int nactive;

	if (pt == NULL)
		return (0);

	sx_slock(&pt->gpt_lock);
	nactive = pt->gpt_num_active;
	sx_sunlock(&pt->gpt_lock);
	return (nactive);
}
