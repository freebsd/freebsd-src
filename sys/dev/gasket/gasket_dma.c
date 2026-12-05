/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/systm.h>
#include <sys/memdesc.h>
#include <sys/sx.h>

#include <vm/vm.h>
#include <vm/vm_page.h>

#include "gasket_pt_priv.h"

void
gasket_dma_load_cb(void *arg, bus_dma_segment_t *segs, int nsegs, int error)
{
	struct gasket_dma_load *load;

	load = arg;
	if (error != 0) {
		load->gdl_error = error;
		return;
	}
	if (nsegs != 1) {
		load->gdl_error = EFBIG;
		return;
	}
	load->gdl_addr = segs[0].ds_addr;
	load->gdl_error = 0;
}

int
gasket_dma_load_page(struct gasket_page_table *pt, bus_dmamap_t map,
    vm_page_t page, bus_addr_t *addrp)
{
	struct gasket_dma_load load;
	struct memdesc mem;
	int error;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	load.gdl_addr = 0;
	load.gdl_error = ENOMEM;

	/* memdesc_vmpages() would keep a pointer into this stack frame. */
	mem = memdesc_paddr(VM_PAGE_TO_PHYS(page), PAGE_SIZE);
	error = bus_dmamap_load_mem(pt->gpt_dma_tag, map, &mem,
	    gasket_dma_load_cb, &load, BUS_DMA_NOWAIT);
	if (error != 0)
		return (ENOMEM);
	if (load.gdl_error != 0) {
		bus_dmamap_unload(pt->gpt_dma_tag, map);
		return (ENOMEM);
	}
	if ((load.gdl_addr & PAGE_MASK) != 0) {
		bus_dmamap_unload(pt->gpt_dma_tag, map);
		return (EFAULT);
	}

	*addrp = load.gdl_addr;
	return (0);
}

/* A page the host writes is one the device reads, and the other way round. */
static bus_dmasync_op_t
gasket_dma_sync_op(int prot, bus_dmasync_op_t write, bus_dmasync_op_t read)
{
	bus_dmasync_op_t op;

	op = 0;
	if ((prot & VM_PROT_READ) != 0)
		op |= write;
	if ((prot & VM_PROT_WRITE) != 0)
		op |= read;
	return (op);
}

#define	gasket_dma_pre_sync(prot)					\
	gasket_dma_sync_op((prot), BUS_DMASYNC_PREWRITE, BUS_DMASYNC_PREREAD)
#define	gasket_dma_post_sync(prot)					\
	gasket_dma_sync_op((prot), BUS_DMASYNC_POSTWRITE, BUS_DMASYNC_POSTREAD)

int
gasket_mapping_load_locked(struct gasket_page_table *pt,
    struct gasket_mapping *mapping, vm_page_t page, bus_addr_t bus, int prot,
    enum gasket_map_kind kind)
{
	bus_dmasync_op_t op;
	int error;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);
	KASSERT(!mapping->gm_mapped, ("gasket: mapping already in use"));
	KASSERT(kind != GASKET_MAP_NONE, ("gasket: mapping with no kind"));

	if (kind == GASKET_MAP_COHERENT) {
		mapping->gm_page = NULL;
		mapping->gm_dma_addr = bus;
		mapping->gm_prot = prot;
		mapping->gm_kind = kind;
		return (0);
	}

	error = bus_dmamap_create(pt->gpt_dma_tag, 0,
	    &mapping->gm_dma_map);
	if (error != 0)
		return (ENOMEM);
	error = gasket_dma_load_page(pt, mapping->gm_dma_map, page,
	    &mapping->gm_dma_addr);
	if (error != 0) {
		bus_dmamap_destroy(pt->gpt_dma_tag, mapping->gm_dma_map);
		memset(mapping, 0, sizeof(*mapping));
		return (error);
	}

	op = gasket_dma_pre_sync(prot);
	if (op != 0)
		bus_dmamap_sync(pt->gpt_dma_tag, mapping->gm_dma_map, op);
	mapping->gm_page = page;
	mapping->gm_prot = prot;
	mapping->gm_kind = kind;
	return (0);
}

void
gasket_mapping_discard_locked(struct gasket_page_table *pt,
    struct gasket_mapping *mapping)
{

	sx_assert(&pt->gpt_lock, SA_XLOCKED);
	KASSERT(!mapping->gm_mapped,
	    ("gasket: discarding a published mapping"));

	if (mapping->gm_kind == GASKET_MAP_HOST) {
		bus_dmamap_unload(pt->gpt_dma_tag, mapping->gm_dma_map);
		bus_dmamap_destroy(pt->gpt_dma_tag, mapping->gm_dma_map);
	}
	memset(mapping, 0, sizeof(*mapping));
}

void
gasket_mapping_unload_locked(struct gasket_page_table *pt,
    struct gasket_mapping *mapping)
{
	vm_page_t page;
	bus_dmasync_op_t op;

	sx_assert(&pt->gpt_lock, SA_XLOCKED);

	if (!mapping->gm_mapped)
		return;

	if (mapping->gm_kind == GASKET_MAP_COHERENT) {
		KASSERT(pt->gpt_num_active != 0,
		    ("gasket: active page count underflow"));
		pt->gpt_num_active--;
		memset(mapping, 0, sizeof(*mapping));
		return;
	}

	op = gasket_dma_post_sync(mapping->gm_prot);
	if (op != 0)
		bus_dmamap_sync(pt->gpt_dma_tag, mapping->gm_dma_map, op);
	bus_dmamap_unload(pt->gpt_dma_tag, mapping->gm_dma_map);
	bus_dmamap_destroy(pt->gpt_dma_tag, mapping->gm_dma_map);

	page = mapping->gm_page;
	vm_page_unhold_pages(&page, 1);

	KASSERT(pt->gpt_num_active != 0 && pt->gpt_num_host != 0,
	    ("gasket: active page count underflow"));
	pt->gpt_num_active--;
	pt->gpt_num_host--;
	memset(mapping, 0, sizeof(*mapping));
}
