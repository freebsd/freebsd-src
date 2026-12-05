/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/systm.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <sys/vnode.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>

#include <dev/gasket/gasket_ioctl.h>
#include "gasket_priv.h"
#include "gasket_if.h"

static void	gasket_file_dtor(void *arg);

int
gasket_session_check(struct gasket_softc *sc)
{

	sx_assert(&sc->gs_lock, SA_LOCKED);
	if (sc->gs_dying)
		return (ENXIO);
	if (sc->gs_owner != curproc)
		return (EPERM);
	return (0);
}

void
gasket_session_end(struct gasket_softc *sc)
{
	struct gasket_page_table *pt;
	int error;

	sx_assert(&sc->gs_lock, SA_XLOCKED);
	if (sc->gs_opens != 0 || sc->gs_bar_maps != 0 ||
	    sc->gs_coherent_maps != 0)
		return;

	sc->gs_owner = NULL;
	if (!sc->gs_dying) {
		GASKET_CLOSE(sc->gs_dev);
		error = GASKET_QUIESCE(sc->gs_dev);
		if (error != 0) {
			device_printf(sc->gs_dev,
			    "device did not quiesce (%d), resetting\n", error);
			if (GASKET_RESET(sc->gs_dev) != 0)
				device_printf(sc->gs_dev,
				    "reset also failed, asking the engine "
				    "anyway\n");
			error = GASKET_QUIESCE(sc->gs_dev);
		}
		if (error != 0) {
			device_printf(sc->gs_dev,
			    "device will not stop (%d), retaining its mappings "
			    "and refusing to detach\n", error);
			sc->gs_stuck = true;
			return;
		}
		(void)GASKET_ENTER_RESET(sc->gs_dev);
	}

	for (u_int i = 0; i < sc->gs_desc->gd_npage_tables; i++) {
		pt = sc->gs_page_tables[i];
		gasket_page_table_unmap_all(pt);
		(void)gasket_page_table_partition(pt,
		    gasket_page_table_num_entries(pt));
	}
	(void)gasket_coherent_free(sc);
}

int
gasket_cdev_open(struct cdev *cdev, int oflags __unused, int devtype __unused,
    struct thread *td)
{
	struct gasket_softc *sc = cdev->si_drv1;
	struct gasket_file *gf;
	int error = 0;

	gf = malloc(sizeof(*gf), M_GASKET, M_WAITOK | M_ZERO);
	gf->gf_sc = sc;

	error = devfs_set_cdevpriv(gf, gasket_file_dtor);
	if (error != 0) {
		free(gf, M_GASKET);
		return (error);
	}

	sx_xlock(&sc->gs_lock);
	if (sc->gs_dying) {
		sx_xunlock(&sc->gs_lock);
		return (ENXIO);
	}
	if (sc->gs_suspended) {
		sx_xunlock(&sc->gs_lock);
		return (EBUSY);
	}
	if (sc->gs_stuck) {
		sx_xunlock(&sc->gs_lock);
		return (ENXIO);
	}
	if (sc->gs_opens != 0 || sc->gs_bar_maps != 0 ||
	    sc->gs_coherent_maps != 0) {
		if (sc->gs_owner != td->td_proc)
			error = EBUSY;
	} else {
		error = GASKET_RESET(sc->gs_dev);
		if (error == 0)
			error = GASKET_OPEN(sc->gs_dev);
		if (error != 0) {
			(void)GASKET_ENTER_RESET(sc->gs_dev);
		} else {
			mtx_lock(&sc->gs_evlock);
			sc->gs_ev_head = sc->gs_ev_tail = 0;
			sc->gs_ev_dropped = 0;
			mtx_unlock(&sc->gs_evlock);
			sc->gs_owner = td->td_proc;
		}
	}
	if (error == 0) {
		sc->gs_opens++;
		gf->gf_counted = true;
	}
	sx_xunlock(&sc->gs_lock);

	return (error);
}

static void
gasket_file_dtor(void *arg)
{
	struct gasket_file *gf = arg;
	struct gasket_softc *sc = gf->gf_sc;

	if (!gf->gf_counted) {
		free(gf, M_GASKET);
		return;
	}

	sx_xlock(&sc->gs_lock);
	KASSERT(sc->gs_opens > 0, ("gasket: open count underflow"));
	sc->gs_opens--;
	gasket_session_end(sc);
	sx_xunlock(&sc->gs_lock);

	free(gf, M_GASKET);
}

int
gasket_cdev_ioctl(struct cdev *cdev, u_long cmd, caddr_t data, int fflag,
    struct thread *td __unused)
{
	struct gasket_softc *sc = cdev->si_drv1;
	u_int i;
	int error;

	switch (cmd) {
	case GASKET_IOCTL_NUMBER_PAGE_TABLES:
	case GASKET_IOCTL_PAGE_TABLE_SIZE:
	case GASKET_IOCTL_SIMPLE_PAGE_TABLE_SIZE:
		break;
	default:
		if ((fflag & FWRITE) == 0)
			return (EPERM);
		break;
	}

	sx_xlock(&sc->gs_lock);
	error = gasket_session_check(sc);
	if (error != 0) {
		sx_xunlock(&sc->gs_lock);
		return (error);
	}

	switch (cmd) {
	case GASKET_IOCTL_PAGE_TABLE_SIZE:
	case GASKET_IOCTL_SIMPLE_PAGE_TABLE_SIZE: {
		const struct gasket_page_table_ioctl *pti = (const void *)data;

		if (pti->page_table_index > UINT_MAX) {
			sx_xunlock(&sc->gs_lock);
			return (EINVAL);
		}
		break;
	}
	case GASKET_IOCTL_PARTITION_PAGE_TABLE:
	case GASKET_IOCTL_UNMAP_BUFFER: {
		const struct gasket_page_table_ioctl *pti = (const void *)data;

		if (pti->page_table_index > UINT_MAX ||
		    pti->size > UINT_MAX) {
			sx_xunlock(&sc->gs_lock);
			return (EINVAL);
		}
		break;
	}
	case GASKET_IOCTL_MAP_BUFFER: {
		const struct gasket_page_table_ioctl *pti = (const void *)data;

		if (pti->page_table_index > UINT_MAX ||
		    pti->size > UINT_MAX ||
		    pti->host_address > (uint64_t)VM_MAX_ADDRESS) {
			sx_xunlock(&sc->gs_lock);
			return (EINVAL);
		}
		break;
	}
	case GASKET_IOCTL_MAP_BUFFER_FLAGS: {
		const struct gasket_page_table_ioctl_flags *ptf =
		    (const void *)data;

		if (ptf->base.page_table_index > UINT_MAX ||
		    ptf->base.size > UINT_MAX ||
		    ptf->base.host_address > (uint64_t)VM_MAX_ADDRESS) {
			sx_xunlock(&sc->gs_lock);
			return (EINVAL);
		}
		break;
	}
	case GASKET_IOCTL_CONFIG_COHERENT_ALLOCATOR: {
		const struct gasket_coherent_alloc_config_ioctl *cfg =
		    (const void *)data;

		if (cfg->page_table_index >= sc->gs_desc->gd_npage_tables) {
			sx_xunlock(&sc->gs_lock);
			return (EINVAL);
		}
		break;
	}
	}

	switch (cmd) {
	case GASKET_IOCTL_RESET:
		error = GASKET_QUIESCE(sc->gs_dev);
		if (error != 0)
			break;
		for (i = 0; i < sc->gs_desc->gd_npage_tables; i++)
			gasket_page_table_unmap_all(sc->gs_page_tables[i]);
		error = GASKET_RESET(sc->gs_dev);
		break;
	case GASKET_IOCTL_NUMBER_PAGE_TABLES:
		*(uint64_t *)data = sc->gs_desc->gd_npage_tables;
		error = 0;
		break;
	case GASKET_IOCTL_PAGE_TABLE_SIZE:
	case GASKET_IOCTL_SIMPLE_PAGE_TABLE_SIZE: {
		struct gasket_page_table_ioctl *pti = (void *)data;
		struct gasket_page_table *pt;

		pt = gasket_page_table_get(sc, pti->page_table_index);
		if (pt == NULL) {
			error = EINVAL;
			break;
		}
		if (cmd == GASKET_IOCTL_SIMPLE_PAGE_TABLE_SIZE)
			pti->size = gasket_page_table_num_simple_entries(pt);
		else
			pti->size = gasket_page_table_num_entries(pt);
		error = 0;
		break;
	}
	case GASKET_IOCTL_CLEAR_INTERRUPT_COUNTS:
		mtx_lock(&sc->gs_evlock);
		memset(sc->gs_counts, 0, sc->gs_desc->gd_ninterrupts *
		    sizeof(*sc->gs_counts));
		sc->gs_ev_head = sc->gs_ev_tail = 0;
		sc->gs_ev_dropped = 0;
		mtx_unlock(&sc->gs_evlock);
		error = 0;
		break;
	case GASKET_IOCTL_PARTITION_PAGE_TABLE: {
		struct gasket_page_table_ioctl *pti = (void *)data;
		struct gasket_page_table *pt;

		pt = gasket_page_table_get(sc, pti->page_table_index);
		if (pt == NULL) {
			error = EINVAL;
			break;
		}
		error = gasket_page_table_partition(pt, pti->size);
		break;
	}
	case GASKET_IOCTL_CONFIG_COHERENT_ALLOCATOR: {
		struct gasket_coherent_alloc_config_ioctl *cfg = (void *)data;

		if (cfg->enable != 0) {
			error = gasket_coherent_alloc(sc,
			    (u_int)cfg->page_table_index, cfg->size);
			if (error == 0) {
				cfg->dma_address =
				    sc->gs_desc->gd_coherent_base;
			}
		} else {
			error = gasket_coherent_free(sc);
			if (error == 0)
				cfg->dma_address = 0;
		}
		break;
	}
	case GASKET_IOCTL_MAP_BUFFER: {
		struct gasket_page_table_ioctl *pti = (void *)data;
		struct gasket_page_table *pt;

		pt = gasket_page_table_get(sc, pti->page_table_index);
		if (pt == NULL) {
			error = EINVAL;
			break;
		}
		error = gasket_map_buffer(sc, pt,
		    (vm_offset_t)pti->host_address, pti->device_address,
		    pti->size, VM_PROT_READ | VM_PROT_WRITE);
		break;
	}
	case GASKET_IOCTL_MAP_BUFFER_FLAGS: {
		struct gasket_page_table_ioctl_flags *ptf = (void *)data;
		struct gasket_page_table *pt;
		int prot;

		pt = gasket_page_table_get(sc, ptf->base.page_table_index);
		if (pt == NULL) {
			error = EINVAL;
			break;
		}

		switch (ptf->flags & GASKET_DMA_NONE) {
		case GASKET_DMA_BIDIRECTIONAL:
			prot = VM_PROT_READ | VM_PROT_WRITE;
			break;
		case GASKET_DMA_TO_DEVICE:
			prot = VM_PROT_READ;
			break;
		case GASKET_DMA_FROM_DEVICE:
			prot = VM_PROT_WRITE;
			break;
		default:
			error = EINVAL;
			goto done;
		}

		error = gasket_map_buffer(sc, pt,
		    (vm_offset_t)ptf->base.host_address,
		    ptf->base.device_address, ptf->base.size, prot);
		break;
	}
	case GASKET_IOCTL_UNMAP_BUFFER: {
		struct gasket_page_table_ioctl *pti = (void *)data;
		struct gasket_page_table *pt;

		pt = gasket_page_table_get(sc, pti->page_table_index);
		if (pt == NULL) {
			error = EINVAL;
			break;
		}
		error = gasket_page_table_unmap(pt, pti->device_address,
		    pti->size);
		break;
	}
	default:
		error = GASKET_IOCTL(sc->gs_dev, cmd, data, fflag);
		break;
	}
done:
	sx_xunlock(&sc->gs_lock);

	return (error);
}

void
gasket_interrupt_notify(struct gasket_softc *sc, u_int index)
{
	struct gasket_interrupt_event *ev;
	u_int next;

	if (sc == NULL || index >= sc->gs_desc->gd_ninterrupts)
		return;

	mtx_lock(&sc->gs_evlock);
	sc->gs_counts[index]++;

	next = (sc->gs_ev_head + 1) % GASKET_EVENT_RING;
	if (next == sc->gs_ev_tail) {
		sc->gs_ev_dropped++;
	} else {
		ev = &sc->gs_ring[sc->gs_ev_head];
		ev->gie_interrupt = index;
		ev->gie_dropped = sc->gs_ev_dropped;
		ev->gie_count = sc->gs_counts[index];
		sc->gs_ev_head = next;
		sc->gs_ev_dropped = 0;
	}

	if (sc->gs_ev_waiting) {
		sc->gs_ev_waiting = false;
		wakeup(&sc->gs_ring);
	}
	KNOTE_LOCKED(&sc->gs_note, 0);
	mtx_unlock(&sc->gs_evlock);
}

bool
gasket_coherent_bus_addr(struct gasket_softc *sc, bus_addr_t *addrp)
{
	bool present;

	if (sc == NULL)
		return (false);

	sx_slock(&sc->gs_lock);
	present = sc->gs_coherent_vaddr != NULL;
	if (present)
		*addrp = sc->gs_coherent_paddr;
	sx_sunlock(&sc->gs_lock);

	return (present);
}

struct gasket_page_table *
gasket_page_table_get(struct gasket_softc *sc, u_int index)
{

	if (sc == NULL || index >= sc->gs_desc->gd_npage_tables)
		return (NULL);
	return (sc->gs_page_tables[index]);
}

int
gasket_cdev_read(struct cdev *cdev, struct uio *uio, int ioflag)
{
	struct gasket_softc *sc = cdev->si_drv1;
	struct gasket_interrupt_event ev;
	int error;

	if (uio->uio_resid < (ssize_t)sizeof(ev))
		return (EINVAL);

	sx_slock(&sc->gs_lock);
	error = gasket_session_check(sc);
	sx_sunlock(&sc->gs_lock);
	if (error != 0)
		return (error);

	mtx_lock(&sc->gs_evlock);
	while (sc->gs_ev_head == sc->gs_ev_tail) {
		if (sc->gs_dying) {
			mtx_unlock(&sc->gs_evlock);
			return (ENXIO);
		}
		if ((ioflag & IO_NDELAY) != 0) {
			mtx_unlock(&sc->gs_evlock);
			return (EWOULDBLOCK);
		}
		sc->gs_ev_waiting = true;
		error = msleep(&sc->gs_ring, &sc->gs_evlock, PCATCH, "gskev",
		    0);
		if (error != 0 && error != EWOULDBLOCK) {
			mtx_unlock(&sc->gs_evlock);
			return (error);
		}
		error = 0;
	}

	while (sc->gs_ev_head != sc->gs_ev_tail &&
	    uio->uio_resid >= (ssize_t)sizeof(ev)) {
		ev = sc->gs_ring[sc->gs_ev_tail];
		sc->gs_ev_tail = (sc->gs_ev_tail + 1) % GASKET_EVENT_RING;
		mtx_unlock(&sc->gs_evlock);

		error = uiomove(&ev, sizeof(ev), uio);

		mtx_lock(&sc->gs_evlock);
		if (error != 0)
			break;
	}
	mtx_unlock(&sc->gs_evlock);

	return (error);
}

static void
gasket_kq_detach(struct knote *kn)
{
	struct gasket_softc *sc = kn->kn_hook;

	knlist_remove(&sc->gs_note, kn, 0);
}

static int
gasket_kq_event(struct knote *kn, long hint __unused)
{
	struct gasket_softc *sc = kn->kn_hook;
	u_int pending;

	pending = (sc->gs_ev_head + GASKET_EVENT_RING - sc->gs_ev_tail) %
	    GASKET_EVENT_RING;
	kn->kn_data = (int64_t)pending * sizeof(struct gasket_interrupt_event);

	if (sc->gs_dying) {
		kn->kn_flags |= EV_EOF;
		return (1);
	}
	return (pending != 0);
}

static const struct filterops gasket_read_filterops = {
	.f_isfd =	1,
	.f_detach =	gasket_kq_detach,
	.f_event =	gasket_kq_event,
};

int
gasket_cdev_kqfilter(struct cdev *cdev, struct knote *kn)
{
	struct gasket_softc *sc = cdev->si_drv1;
	int error;

	if (kn->kn_filter != EVFILT_READ)
		return (EINVAL);

	sx_slock(&sc->gs_lock);
	error = gasket_session_check(sc);
	sx_sunlock(&sc->gs_lock);
	if (error != 0)
		return (error);

	kn->kn_fop = &gasket_read_filterops;
	kn->kn_hook = sc;
	knlist_add(&sc->gs_note, kn, 0);

	return (0);
}
