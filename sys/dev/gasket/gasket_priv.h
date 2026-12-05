/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _DEV_GASKET_GASKET_PRIV_H_
#define _DEV_GASKET_GASKET_PRIV_H_

#include <sys/param.h>
#include <sys/conf.h>
#include <sys/eventhandler.h>
#include <sys/malloc.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/event.h>

#include <dev/gasket/gasket.h>
#include <dev/gasket/gasket_ioctl.h>
#include <dev/gasket/gasket_page_table.h>

MALLOC_DECLARE(M_GASKET);

#define	GASKET_EVENT_RING	256

/* Lock order: gs_lock -> gpt_lock, vm_map -> VM object; never together. */

struct gasket_maphandle {
	struct gasket_softc	*gm_sc;
	bool			 gm_coherent;
	vm_paddr_t		 gm_bar_pa;
	bus_size_t		 gm_base;
	const vm_paddr_t	*gm_pages;
	u_int			 gm_npages;
	uint64_t		 gm_gen;
};

struct gasket_softc {
	device_t			 gs_dev;
	const struct gasket_desc	*gs_desc;
	struct cdev			*gs_cdev;
	struct sx			 gs_lock;
	int				 gs_opens;
	struct proc			*gs_owner;
	eventhandler_tag		 gs_exit_tag;
	bool				 gs_dying;

	struct gasket_page_table	**gs_page_tables;

	bus_dma_tag_t			 gs_coherent_tag;
	bus_dmamap_t			 gs_coherent_map;
	void				*gs_coherent_vaddr;
	vm_paddr_t			*gs_coherent_pages;	/* CPU side */
	bus_addr_t			 gs_coherent_paddr;	/* device */
	bus_size_t			 gs_coherent_size;
	u_int				 gs_coherent_npages;
	uint64_t			 gs_coherent_gen;

	u_int				 gs_coherent_maps;
	u_int				 gs_bar_maps;
	u_int				 gs_coherent_pt;
	u_int				 gs_pin_reserved;
	bool				 gs_coherent_defer;
	bool				 gs_suspended;

	/* Set when a quiesce failed and the mappings had to be retained. */
	bool				 gs_stuck;

	struct mtx			 gs_evlock;
	struct knlist			 gs_note;
	struct gasket_interrupt_event	*gs_ring;
	uint64_t			*gs_counts;
	u_int				 gs_ev_head;
	u_int				 gs_ev_tail;
	uint32_t			 gs_ev_dropped;
	bool				 gs_ev_waiting;
};

struct gasket_file {
	struct gasket_softc	*gf_sc;
	bool			 gf_counted;
};

/* cdevsw entry points, defined in gasket_chardev.c / gasket_mmap.c. */
d_open_t		gasket_cdev_open;
d_read_t		gasket_cdev_read;
d_kqfilter_t		gasket_cdev_kqfilter;
d_ioctl_t		gasket_cdev_ioctl;
d_mmap_single_t		gasket_cdev_mmap_single;

/* gasket_chardev.c, shared with gasket_core.c and gasket_mmap.c. */
int	gasket_session_check(struct gasket_softc *sc);
void	gasket_session_end(struct gasket_softc *sc);

/* gasket_coherent.c, shared with gasket_chardev.c and gasket_mmap.c. */
int	gasket_coherent_alloc(struct gasket_softc *sc, u_int index,
	    bus_size_t size);
int	gasket_coherent_free(struct gasket_softc *sc);

/* gasket_mmap.c, shared with gasket_chardev.c's ioctl handler. */
int	gasket_map_buffer(struct gasket_softc *sc, struct gasket_page_table *pt,
	    vm_offset_t host_addr, uint64_t dev_addr, size_t size,
	    vm_prot_t prot);

#endif /* _DEV_GASKET_GASKET_PRIV_H_ */
