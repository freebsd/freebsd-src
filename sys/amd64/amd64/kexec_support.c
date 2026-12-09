/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2025 Juniper Networks, Inc.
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
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/interrupt.h>
#include <sys/kernel.h>
#include <sys/kexec.h>
#include <vm/vm.h>
#include <vm/vm_extern.h>
#include <vm/vm_object.h>
#include <vm/vm_phys.h>
#include <vm/pmap.h>
#include <vm/vm_page.h>
#include <vm/vm_radix.h>

#include <machine/intr_machdep.h>
#include <machine/kexec.h>
#include <machine/md_var.h>
#include <machine/pmap.h>
#include <x86/apicvar.h>

/*
 * Idea behind this:
 *
 * kexec_load_md():
 * - Update boot page tables (identity map) to include all pages needed before
 *   disabling MMU.
 *
 * kexec_reboot_md():
 * - Copy pages into target(s)
 * - Do "other stuff"
 * - Does not return
 */

/*
 * do_pte: Create PTE entries (4k pages). If false, create 2MB superpages.
 * identity: This is for an identity map, treat `start` as a physical address.
 * Only valid here if do_pte is false.
 */
static int
kexec_generate_page_tables(pml4_entry_t *root, vm_offset_t start,
    vm_size_t size, bool do_pte, bool identity, struct pctrie_iter *pages)
{
	vm_paddr_t mpa;
	vm_offset_t pg;
	vm_size_t stride = do_pte ? PAGE_SIZE : NBPDR;
	vm_page_t m;
	vm_pindex_t i, j, k, l;

	pg = start & ~(stride - 1);
	i = pmap_pml4e_index(pg);
	j = pmap_pdpe_index(pg);
	k = pmap_pde_index(pg);
	l = pmap_pte_index(pg);
	for (; pg < start + size; i++, j = 0, k = 0, l = 0) {
		/*
		 * Walk linearly, as above, but one fell swoop, one page at a
		 * time.
		 */
		if (root[i] == 0) {
			m = vm_radix_iter_next(pages);
			if (m == NULL)
				return (ENOMEM);
			mpa = VM_PAGE_TO_PHYS(m);
			root[i] = mpa | PG_RW | PG_V;
		}
		pdp_entry_t *pdp = PHYS_TO_DMAP(root[i] & PG_FRAME);
		for (; j < NPDPEPG && pg < start + size; j++, k = 0, l = 0) {
			if (pdp[j] == 0) {
				m = vm_radix_iter_next(pages);
				if (m == NULL)
					return (ENOMEM);
				mpa = VM_PAGE_TO_PHYS(m);
				pdp[j] = mpa | PG_RW | PG_V;
			}
			pd_entry_t *pde = PHYS_TO_DMAP(pdp[j] & PG_FRAME);
			for (; k < NPDEPG && pg < start + size; k++, l = 0) {
				if (pde[k] == 0) {
					if (!do_pte) {
						pde[k] =
						    (identity ? pg : pmap_kextract(pg)) |
						    PG_RW | PG_PS | PG_V;
						pg += NBPDR;
						continue;
					}
					m = vm_radix_iter_next(pages);
					if (m == NULL)
						return (ENOMEM);
					mpa = VM_PAGE_TO_PHYS(m);
					pde[k] = mpa | PG_V | PG_RW;
				} else if ((pde[k] & PG_PS) != 0) {
					pg += NBPDR;
					continue;
				}
				/* Populate the PTEs. */
				for (; l < NPTEPG && pg < start + size;
				    l++, pg += PAGE_SIZE) {
					pt_entry_t *pte =
					    PHYS_TO_DMAP(pde[pmap_pde_index(pg)] & PG_FRAME);
					pte[pmap_pte_index(pg)] =
					    pmap_kextract(pg) | PG_RW | PG_V;
				}
			}
		}
	}
	return (0);
}

void
kexec_reboot_md(struct kexec_image *image)
{
	void (*kexec_do_tramp)(void) = image->md_image;

	intr_disable_all();
	lapic_disable();
	kexec_do_reboot_trampoline(VM_PAGE_TO_PHYS(image->first_md_page),
	    kexec_do_tramp);

	for (;;)
		;
}

int
kexec_load_md(struct kexec_image *image)
{
	struct pctrie_iter pct_iter;
	pml4_entry_t *PT4;
	pdp_entry_t *PDP_l;
	pd_entry_t *PD_l0;
	vm_offset_t va;
	int error, i;

	/*
	 * Start building the page table.
	 * First part of the page table is standard for all.
	 */
	vm_offset_t pa_pdp_l, pa_pd_l0, pa_pd_l1, pa_pd_l2, pa_pd_l3;
	vm_page_t m;

	if (la57)
		return (EINVAL);

	vm_radix_iter_init(&pct_iter, &image->map_obj->rtree);
	/* Working in linear space in the mapped space, `va` is our tracker. */
	m = vm_radix_iter_lookup(&pct_iter, image->first_md_page->pindex);
	va = (vm_offset_t)image->map_addr + ptoa(m->pindex);
	/* We'll find a place for these later */
	PT4 = (void *)va;
	va += PAGE_SIZE;
	m = vm_radix_iter_next(&pct_iter);
	pa_pdp_l = VM_PAGE_TO_PHYS(m);
	PDP_l = (void *)va;
	va += PAGE_SIZE;
	m = vm_radix_iter_next(&pct_iter);
	pa_pd_l0 = VM_PAGE_TO_PHYS(m);
	PD_l0 = (void *)va;
	va += PAGE_SIZE;
	m = vm_radix_iter_next(&pct_iter);
	pa_pd_l1 = VM_PAGE_TO_PHYS(m);
	m = vm_radix_iter_next(&pct_iter);
	pa_pd_l2 = VM_PAGE_TO_PHYS(m);
	m = vm_radix_iter_next(&pct_iter);
	pa_pd_l3 = VM_PAGE_TO_PHYS(m);
	m = vm_radix_iter_next(&pct_iter);

	/* 1:1 mapping of lower 4G */
	PT4[0] = (pml4_entry_t)pa_pdp_l | PG_V | PG_RW;
	PDP_l[0] = (pdp_entry_t)pa_pd_l0 | PG_V | PG_RW;
	PDP_l[1] = (pdp_entry_t)pa_pd_l1 | PG_V | PG_RW;
	PDP_l[2] = (pdp_entry_t)pa_pd_l2 | PG_V | PG_RW;
	PDP_l[3] = (pdp_entry_t)pa_pd_l3 | PG_V | PG_RW;
	for (i = 0; i < 4 * NPDEPG; i++) {	/* we overflow PD_l0 into _l1, etc */
		PD_l0[i] = ((pd_entry_t)i << PDRSHIFT) | PG_V |
		    PG_RW | PG_PS;
	}

	/*
	 * Map the target(s) in 2MB chunks.  The pages come from the count in
	 * kexec_md_pages(), so running out means that count is wrong.
	 */
	for (i = 0; i < KEXEC_SEGMENT_MAX; i++) {
		struct kexec_segment_stage *s = &image->segments[i];

		if (s->size == 0)
			break;
		error = kexec_generate_page_tables(PT4, s->target, s->size,
		    false, true, &pct_iter);
		if (error != 0)
			return (error);
	}
	/* Now create the source page tables */
	error = kexec_generate_page_tables(PT4, image->map_addr,
	    image->map_size, true, false, &pct_iter);
	if (error != 0)
		return (error);
	error = kexec_generate_page_tables(PT4,
	    trunc_page((vm_offset_t)kexec_do_reboot_trampoline),
	    PAGE_SIZE, true, false, &pct_iter);
	if (error != 0)
		return (error);
	KASSERT(m != NULL, ("kexec_load_md: Missing trampoline page!\n"));

	/* MD control pages start at this next page. */
	image->md_image = (void *)(image->map_addr + ptoa(m->pindex));
	bcopy(kexec_do_reboot, image->md_image, kexec_do_reboot_size);

	/* Save the image into the MD page(s) right after the trampoline */
	bcopy(image, (void *)((vm_offset_t)image->md_image +
	    (vm_offset_t)&kexec_saved_image - (vm_offset_t)&kexec_do_reboot),
	    sizeof(*image));

	return (0);
}

/*
 * Upper bound on the page table pages below the L4 needed to map [start, end):
 * one L3 page per 512GB region, one L2 page per 1GB region and, if do_pte is
 * set, one L1 page per 2MB region.
 */
static vm_size_t
kexec_pt_pages(vm_offset_t start, vm_offset_t end, bool do_pte)
{
	vm_size_t n;

	n = (end - 1) / NBPML4 - start / NBPML4 + 1;
	n += (end - 1) / NBPDP - start / NBPDP + 1;
	if (do_pte)
		n += (end - 1) / NBPDR - start / NBPDR + 1;
	return (n);
}

/*
 * Pages used by kexec_load_md():
 * - The L4, one L3 and four L2 pages that identity map the bottom 4GB.
 * - The copy of kexec_do_reboot(), with the saved image and its stack.
 * - L3 and L2 pages to identity map the targets above 4GB with 2MB pages.
 * - L3, L2 and L1 pages to map the staging area with 4KB pages.  The area
 *   holds the image and these pages, and it can start anywhere in the kernel
 *   map, so allow one more page per level.
 * - L3, L2 and L1 pages for the page holding kexec_do_reboot_trampoline().
 */
int
kexec_md_pages(struct kexec_segment *segs)
{
	vm_paddr_t end, start;
	vm_size_t image, pages, prev, src;

	pages = 6 + howmany(kexec_do_reboot_size, PAGE_SIZE) + 3;
	image = 0;
	for (int i = 0; i < KEXEC_SEGMENT_MAX; i++) {
		if (segs[i].memsz == 0)
			break;
		image += atop(segs[i].memsz);

		end = round_2mpage(segs[i].mem + segs[i].memsz);
		if (end <= (1UL << 32))
			continue;
		start = MAX(trunc_2mpage(segs[i].mem), 1UL << 32);
		pages += kexec_pt_pages(start, end, false);
	}

	/* The staging area includes its own page tables, so iterate. */
	src = 0;
	do {
		prev = src;
		src = kexec_pt_pages(0, ptoa(image + pages + prev), true) + 3;
	} while (src != prev);

	return (pages + src);
}
