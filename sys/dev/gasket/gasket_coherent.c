/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/systm.h>

#include "gasket_priv.h"

struct gasket_coherent_load {
	vm_paddr_t	*pages;
	u_int		 npages;
	bus_addr_t	 paddr;
	int		 error;
};

/*
 * The tag permits one segment; page addresses follow from the first.
 */
static void
gasket_coherent_cb(void *arg, bus_dma_segment_t *segs, int nsegs, int error)
{
	struct gasket_coherent_load *load = arg;
	u_int i;

	if (error != 0) {
		load->error = error;
		return;
	}
	KASSERT(nsegs == 1, ("gasket: coherent alloc not contiguous"));
	load->paddr = segs[0].ds_addr;
	for (i = 0; i < load->npages; i++)
		load->pages[i] = segs[0].ds_addr +
		    (vm_paddr_t)i * PAGE_SIZE;
}

int
gasket_coherent_free(struct gasket_softc *sc)
{
	struct gasket_page_table *pt;

	if (sc->gs_coherent_vaddr == NULL)
		return (0);

	if (sc->gs_coherent_maps != 0) {
		sc->gs_coherent_defer = true;
		return (EBUSY);
	}

	pt = sc->gs_page_tables[sc->gs_coherent_pt];
	gasket_page_table_unmap_coherent(pt);
	gasket_page_table_set_coherent(pt, NULL, 0, 0);

	bus_dmamap_unload(sc->gs_coherent_tag, sc->gs_coherent_map);
	bus_dmamem_free(sc->gs_coherent_tag, sc->gs_coherent_vaddr,
	    sc->gs_coherent_map);
	bus_dma_tag_destroy(sc->gs_coherent_tag);

	free(sc->gs_coherent_pages, M_GASKET);

	sc->gs_coherent_tag = NULL;
	sc->gs_coherent_map = NULL;
	sc->gs_coherent_vaddr = NULL;
	sc->gs_coherent_pages = NULL;
	sc->gs_coherent_paddr = 0;
	sc->gs_coherent_size = 0;
	sc->gs_coherent_npages = 0;
	sc->gs_coherent_gen++;

	return (0);
}

int
gasket_coherent_alloc(struct gasket_softc *sc, u_int index, bus_size_t size)
{
	struct gasket_coherent_load load;
	int error;

	if (size == 0 || (size & PAGE_MASK) != 0)
		return (EINVAL);

	if (sc->gs_coherent_vaddr != NULL) {
		error = gasket_coherent_free(sc);
		if (error != 0)
			return (error);
	}

	sc->gs_coherent_npages = (u_int)(size >> PAGE_SHIFT);
	sc->gs_coherent_pages = mallocarray(sc->gs_coherent_npages,
	    sizeof(*sc->gs_coherent_pages), M_GASKET, M_WAITOK | M_ZERO);

	error = bus_dma_tag_create(bus_get_dma_tag(sc->gs_dev), PAGE_SIZE, 0,
	    BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL, NULL, size, 1, size,
	    0, NULL, NULL, &sc->gs_coherent_tag);
	if (error != 0)
		goto fail;

	error = bus_dmamem_alloc(sc->gs_coherent_tag, &sc->gs_coherent_vaddr,
	    BUS_DMA_WAITOK | BUS_DMA_COHERENT | BUS_DMA_ZERO,
	    &sc->gs_coherent_map);
	if (error != 0)
		goto fail;

	load.pages = sc->gs_coherent_pages;
	load.npages = sc->gs_coherent_npages;
	load.error = 0;
	error = bus_dmamap_load(sc->gs_coherent_tag, sc->gs_coherent_map,
	    sc->gs_coherent_vaddr, size, gasket_coherent_cb, &load,
	    BUS_DMA_NOWAIT);
	if (error == 0)
		error = load.error;
	if (error != 0)
		goto fail;

	sc->gs_coherent_paddr = load.paddr;
	sc->gs_coherent_size = size;
	sc->gs_coherent_pt = index;
	sc->gs_coherent_gen++;

	gasket_page_table_set_coherent(sc->gs_page_tables[index],
	    sc->gs_coherent_pages, sc->gs_coherent_npages, load.paddr);

	return (0);

fail:
	if (sc->gs_coherent_vaddr != NULL) {
		bus_dmamem_free(sc->gs_coherent_tag, sc->gs_coherent_vaddr,
		    sc->gs_coherent_map);
		sc->gs_coherent_vaddr = NULL;
	}
	if (sc->gs_coherent_tag != NULL) {
		bus_dma_tag_destroy(sc->gs_coherent_tag);
		sc->gs_coherent_tag = NULL;
	}
	free(sc->gs_coherent_pages, M_GASKET);
	sc->gs_coherent_pages = NULL;
	sc->gs_coherent_npages = 0;

	return (error);
}
