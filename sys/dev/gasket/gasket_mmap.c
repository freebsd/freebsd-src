/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/systm.h>
#include <sys/limits.h>
#include <sys/proc.h>
#include <sys/resourcevar.h>
#include <sys/rwlock.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>
#include <vm/vm_extern.h>
#include <vm/vm_map.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>

#include "gasket_priv.h"

static const struct cdev_pager_ops gasket_pager_ops;
static void	gasket_map_release(struct gasket_maphandle *mh);

struct gasket_coherent_snap {
	vm_paddr_t	gcs_paddr;
	bus_size_t	gcs_size;
	uint64_t	gcs_gen;
};

static int	gasket_classify_and_hold(const struct gasket_coherent_snap *snap,
		    vm_offset_t addr, vm_size_t size,
		    enum gasket_map_kind *kindp, vm_ooffset_t *coh_offp,
		    vm_page_t *pages, u_int npages);

static bool
gasket_region_contains(const struct gasket_desc *desc, vm_ooffset_t offset,
    vm_size_t size)
{
	const struct gasket_region *gr;
	u_int i;

	for (i = 0; i < desc->gd_nregions; i++) {
		gr = &desc->gd_regions[i];
		if (offset >= gr->gr_offset &&
		    size <= gr->gr_size &&
		    offset - gr->gr_offset <= gr->gr_size - size)
			return (true);
	}
	return (false);
}

static bool
gasket_coherent_contains(struct gasket_softc *sc, vm_ooffset_t offset,
    vm_size_t size)
{
	const bus_size_t base = sc->gs_desc->gd_coherent_base;

	if (sc->gs_coherent_vaddr == NULL)
		return (false);
	return (offset >= base && size <= sc->gs_coherent_size &&
	    (bus_size_t)offset - base <= sc->gs_coherent_size - size);
}

int
gasket_cdev_mmap_single(struct cdev *cdev, vm_ooffset_t *offset,
    vm_size_t size, struct vm_object **objp, int nprot)
{
	struct gasket_softc *sc = cdev->si_drv1;
	struct gasket_maphandle *mh;
	vm_object_t obj;
	bool coherent;
	int error;

	if (size == 0 || (*offset & PAGE_MASK) != 0)
		return (EINVAL);

	mh = malloc(sizeof(*mh), M_GASKET, M_WAITOK | M_ZERO);

	sx_xlock(&sc->gs_lock);
	error = gasket_session_check(sc);
	if (error != 0) {
		sx_xunlock(&sc->gs_lock);
		free(mh, M_GASKET);
		return (error);
	}
	mh->gm_sc = sc;
	if (gasket_region_contains(sc->gs_desc, *offset, size)) {
		coherent = false;
		mh->gm_coherent = false;
		mh->gm_bar_pa = (vm_paddr_t)rman_get_start(sc->gs_desc->gd_csr);
		sc->gs_bar_maps++;
	} else if (gasket_coherent_contains(sc, *offset, size)) {
		coherent = true;
		mh->gm_coherent = true;
		mh->gm_base = sc->gs_desc->gd_coherent_base;
		mh->gm_pages = sc->gs_coherent_pages;
		mh->gm_npages = sc->gs_coherent_npages;
		mh->gm_gen = sc->gs_coherent_gen;
		sc->gs_coherent_maps++;
	} else {
		sx_xunlock(&sc->gs_lock);
		free(mh, M_GASKET);
		return (EINVAL);
	}
	sx_xunlock(&sc->gs_lock);

	obj = cdev_pager_allocate(mh, OBJT_DEVICE, &gasket_pager_ops, size,
	    nprot, *offset, curthread->td_ucred);
	if (obj == NULL) {
		gasket_map_release(mh);
		return (ENXIO);
	}

	/* Control registers must not be cached; coherent memory stays WB. */
	if (!coherent) {
		VM_OBJECT_WLOCK(obj);
		vm_object_set_memattr(obj, VM_MEMATTR_UNCACHEABLE);
		VM_OBJECT_WUNLOCK(obj);
	}

	*objp = obj;

	return (0);
}

static bool
gasket_paddr_for_offset(const struct gasket_maphandle *mh, vm_ooffset_t offset,
    vm_paddr_t *paddr)
{
	u_int idx;

	if (!mh->gm_coherent) {
		if (!gasket_region_contains(mh->gm_sc->gs_desc, offset,
		    PAGE_SIZE))
			return (false);
		*paddr = mh->gm_bar_pa + offset;
		return (true);
	}

	if (mh->gm_pages == NULL || offset < mh->gm_base)
		return (false);
	idx = (u_int)((offset - mh->gm_base) / PAGE_SIZE);
	if (idx >= mh->gm_npages)
		return (false);
	*paddr = mh->gm_pages[idx];

	return (true);
}

static void
gasket_map_release(struct gasket_maphandle *mh)
{
	struct gasket_softc *sc = mh->gm_sc;
	bool finish_free;

	sx_xlock(&sc->gs_lock);
	if (mh->gm_coherent) {
		KASSERT(sc->gs_coherent_maps != 0,
		    ("gasket: coherent mapping count underflow"));
		sc->gs_coherent_maps--;
		finish_free = sc->gs_coherent_maps == 0 &&
		    sc->gs_coherent_defer;
	} else {
		KASSERT(sc->gs_bar_maps != 0,
		    ("gasket: register mapping count underflow"));
		sc->gs_bar_maps--;
		finish_free = false;
	}
	if (finish_free) {
		sc->gs_coherent_defer = false;
		(void)gasket_coherent_free(sc);
	}
	gasket_session_end(sc);
	sx_xunlock(&sc->gs_lock);

	free(mh, M_GASKET);
}

static int
gasket_pager_ctor(void *handle __unused, vm_ooffset_t size __unused,
    vm_prot_t prot __unused, vm_ooffset_t foff __unused,
    struct ucred *cred __unused, u_short *color)
{

	*color = 0;

	return (0);
}

static void
gasket_pager_dtor(void *handle)
{

	gasket_map_release(handle);
}

static int
gasket_pager_fault(vm_object_t obj, vm_ooffset_t offset, int prot __unused,
    vm_page_t *mres)
{
	const struct gasket_maphandle *mh = obj->handle;
	vm_paddr_t paddr;
	vm_page_t page;

	if (!gasket_paddr_for_offset(mh, offset, &paddr))
		return (VM_PAGER_FAIL);

	if (((*mres)->flags & PG_FICTITIOUS) != 0) {
		vm_page_updatefake(*mres, paddr, obj->memattr);
		vm_page_valid(*mres);
		return (VM_PAGER_OK);
	}

	VM_OBJECT_WUNLOCK(obj);
	page = vm_page_getfake(paddr, obj->memattr);
	VM_OBJECT_WLOCK(obj);
	vm_page_replace(page, obj, (*mres)->pindex, *mres);
	*mres = page;
	vm_page_valid(page);

	return (VM_PAGER_OK);
}

static const struct cdev_pager_ops gasket_pager_ops = {
	.cdev_pg_ctor =	gasket_pager_ctor,
	.cdev_pg_dtor =	gasket_pager_dtor,
	.cdev_pg_fault = gasket_pager_fault,
};

/* Charge pins and the caller's wired pages against RLIMIT_MEMLOCK. */
static int
gasket_pin_reserve(struct gasket_softc *sc, u_int npages)
{
	uint64_t pinned;

	sx_assert(&sc->gs_lock, SA_XLOCKED);

	pinned = (uint64_t)npages + sc->gs_pin_reserved +
	    pmap_wired_count(vmspace_pmap(curproc->p_vmspace));
	for (u_int i = 0; i < sc->gs_desc->gd_npage_tables; i++)
		pinned += gasket_page_table_num_host_pages(
		    sc->gs_page_tables[i]);
	if (ptoa(pinned) > (uint64_t)lim_cur(curthread, RLIMIT_MEMLOCK))
		return (ENOMEM);
	sc->gs_pin_reserved += npages;
	return (0);
}

int
gasket_map_buffer(struct gasket_softc *sc, struct gasket_page_table *pt,
    vm_offset_t host_addr, uint64_t dev_addr, size_t size, vm_prot_t prot)
{
	struct gasket_coherent_snap snap;
	enum gasket_map_kind kind;
	vm_ooffset_t coh_off;
	vm_page_t *pages;
	u_int i, npages;
	int error;

	if (size == 0 || (size & PAGE_MASK) != 0 ||
	    (host_addr & PAGE_MASK) != 0 || host_addr + size < host_addr)
		return (EINVAL);
	npages = (u_int)(size >> PAGE_SHIFT);
	if ((size >> PAGE_SHIFT) != npages)
		return (EINVAL);

	if (npages > INT_MAX || npages > gasket_page_table_max_pages(pt))
		return (EINVAL);
	error = gasket_pin_reserve(sc, npages);
	if (error != 0)
		return (error);

	pages = mallocarray(npages, sizeof(*pages), M_GASKET,
	    M_WAITOK | M_ZERO);

	snap.gcs_paddr = sc->gs_coherent_vaddr != NULL ?
	    (vm_paddr_t)sc->gs_coherent_paddr : 0;
	snap.gcs_size = sc->gs_coherent_vaddr != NULL ?
	    sc->gs_coherent_size : 0;
	snap.gcs_gen = sc->gs_coherent_gen;

	sx_xunlock(&sc->gs_lock);
	error = gasket_classify_and_hold(&snap, host_addr, size, &kind,
	    &coh_off, pages, npages);
	sx_xlock(&sc->gs_lock);
	sc->gs_pin_reserved -= npages;

	if (error == 0) {
		if (sc->gs_dying || sc->gs_stuck)
			error = ENXIO;
		else if (kind == GASKET_MAP_COHERENT &&
		    (sc->gs_coherent_vaddr == NULL ||
		    snap.gcs_gen != sc->gs_coherent_gen)) {
			error = ENXIO;
		} else
			error = gasket_page_table_map(pt, host_addr, dev_addr,
			    size, prot, kind, coh_off, pages);

		for (i = 0; i < npages; i++) {
			if (pages[i] != NULL)
				vm_page_unhold_pages(&pages[i], 1);
		}
	}

	free(pages, M_GASKET);

	return (error);
}

/*
 * Faults for write: device PTEs have no protection bits.  HOST returns with
 * pages[] held; COHERENT and errors hold nothing.
 */
static int
gasket_classify_and_hold(const struct gasket_coherent_snap *snap,
    vm_offset_t addr, vm_size_t size, enum gasket_map_kind *kindp,
    vm_ooffset_t *coh_offp, vm_page_t *pages, u_int npages)
{
	vm_map_t map = &curproc->p_vmspace->vm_map;
	vm_paddr_t first, pa;
	u_int i;
	int held;

	*kindp = GASKET_MAP_NONE;
	*coh_offp = 0;

	held = vm_fault_quick_hold_pages(map, addr, size,
	    VM_PROT_READ | VM_PROT_WRITE, pages, (int)npages);
	if (held < 0)
		return (EFAULT);
	KASSERT(held == (int)npages,
	    ("gasket: held %d of %u pages", held, npages));

	first = VM_PAGE_TO_PHYS(pages[0]);
	if (snap->gcs_size != 0 && first >= snap->gcs_paddr &&
	    first - snap->gcs_paddr < snap->gcs_size) {
		for (i = 0; i < npages; i++) {
			pa = VM_PAGE_TO_PHYS(pages[i]);
			if (pa != first + (vm_paddr_t)i * PAGE_SIZE ||
			    pa - snap->gcs_paddr >= snap->gcs_size)
				goto reject;
		}
		*kindp = GASKET_MAP_COHERENT;
		*coh_offp = first - snap->gcs_paddr;

		vm_page_unhold_pages(pages, npages);
		memset(pages, 0, npages * sizeof(*pages));

		return (0);
	}

	for (i = 0; i < npages; i++) {
		if ((pages[i]->oflags & VPO_UNMANAGED) != 0 ||
		    (pages[i]->flags & PG_FICTITIOUS) != 0)
			goto reject;
	}
	*kindp = GASKET_MAP_HOST;

	return (0);

reject:
	vm_page_unhold_pages(pages, npages);
	memset(pages, 0, npages * sizeof(*pages));

	return (EINVAL);
}
