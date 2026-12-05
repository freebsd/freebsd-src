/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/module.h>
#include <sys/proc.h>

#include "gasket_priv.h"

MALLOC_DEFINE(M_GASKET, "gasket", "Gasket accelerator framework");

static struct cdevsw gasket_cdevsw = {
	.d_version =	D_VERSION,
	.d_flags =	D_NONPASSABLE,
	.d_open =	gasket_cdev_open,
	.d_read =	gasket_cdev_read,
	.d_kqfilter =	gasket_cdev_kqfilter,
	.d_ioctl =	gasket_cdev_ioctl,
	.d_mmap_single = gasket_cdev_mmap_single,
	.d_name =	"gasket",
};

static void
gasket_proc_exit(void *arg, struct proc *p)
{
	struct gasket_softc *sc = arg;

	if (atomic_load_ptr(&sc->gs_owner) != p)
		return;

	sx_xlock(&sc->gs_lock);
	if (sc->gs_owner == p)
		sc->gs_owner = NULL;
	sx_xunlock(&sc->gs_lock);
}

int
gasket_wait8(struct resource *csr, bus_size_t off, uint64_t mask, uint64_t val,
    int retries, int delay_ms)
{
	int i;

	for (i = 0; i < retries; i++) {
		if ((gasket_rd8(csr, off) & mask) == val)
			return (0);
		pause_sbt("gskwait", mstosbt(delay_ms), 0, C_HARDCLOCK);
	}
	return (ETIMEDOUT);
}

bool
gasket_is_open(struct gasket_softc *sc)
{
	bool open;

	sx_slock(&sc->gs_lock);
	open = sc->gs_opens > 0;
	sx_sunlock(&sc->gs_lock);

	return (open);
}

int
gasket_suspend_begin(struct gasket_softc *sc)
{

	if (sc == NULL)
		return (0);

	sx_xlock(&sc->gs_lock);
	if (sc->gs_opens > 0 || sc->gs_coherent_maps != 0 ||
	    sc->gs_bar_maps != 0) {
		sx_xunlock(&sc->gs_lock);
		return (EBUSY);
	}
	sc->gs_suspended = true;
	sx_xunlock(&sc->gs_lock);

	return (0);
}

void
gasket_resume(struct gasket_softc *sc)
{

	if (sc == NULL)
		return;

	sx_xlock(&sc->gs_lock);
	sc->gs_suspended = false;
	sx_xunlock(&sc->gs_lock);
}

int
gasket_attach(device_t dev, const struct gasket_desc *desc,
    struct gasket_softc **scp)
{
	struct make_dev_args mda;
	struct gasket_softc *sc;
	u_int i;
	int error;

	KASSERT(desc->gd_csr != NULL, ("gasket: no control register window"));
	KASSERT(desc->gd_name != NULL, ("gasket: no device name"));

	sc = malloc(sizeof(*sc), M_GASKET, M_WAITOK | M_ZERO);
	sc->gs_dev = dev;
	sc->gs_desc = desc;
	sx_init(&sc->gs_lock, "gasket");
	mtx_init(&sc->gs_evlock, "gasket ev", NULL, MTX_DEF);

	knlist_init_mtx(&sc->gs_note, &sc->gs_evlock);
	sc->gs_ring = mallocarray(GASKET_EVENT_RING, sizeof(*sc->gs_ring),
	    M_GASKET, M_WAITOK | M_ZERO);
	sc->gs_counts = mallocarray(MAX(desc->gd_ninterrupts, 1),
	    sizeof(*sc->gs_counts), M_GASKET, M_WAITOK | M_ZERO);

	if (desc->gd_npage_tables != 0) {
		sc->gs_page_tables = mallocarray(desc->gd_npage_tables,
		    sizeof(*sc->gs_page_tables), M_GASKET, M_WAITOK | M_ZERO);
		for (i = 0; i < desc->gd_npage_tables; i++) {
			error = gasket_page_table_init(dev, desc->gd_csr,
			    &desc->gd_page_tables[i], &sc->gs_page_tables[i]);
			if (error != 0) {
				device_printf(dev,
				    "cannot init page table %u: %d\n", i,
				    error);
				goto fail;
			}
		}
	}

	make_dev_args_init(&mda);
	mda.mda_devsw = &gasket_cdevsw;
	mda.mda_unit = device_get_unit(dev);
	mda.mda_uid = UID_ROOT;
	mda.mda_gid = GID_WHEEL;
	mda.mda_mode = 0600;
	mda.mda_si_drv1 = sc;
	error = make_dev_s(&mda, &sc->gs_cdev, "%s%d", desc->gd_name,
	    device_get_unit(dev));
	if (error != 0) {
		device_printf(dev, "cannot create device node: %d\n", error);
		goto fail;
	}

	sc->gs_exit_tag = EVENTHANDLER_REGISTER(process_exit, gasket_proc_exit,
	    sc, EVENTHANDLER_PRI_ANY);

	*scp = sc;
	return (0);

fail:
	for (i = 0; i < desc->gd_npage_tables; i++) {
		if (sc->gs_page_tables != NULL &&
		    sc->gs_page_tables[i] != NULL)
			gasket_page_table_free(sc->gs_page_tables[i]);
	}
	free(sc->gs_page_tables, M_GASKET);
	free(sc->gs_counts, M_GASKET);
	free(sc->gs_ring, M_GASKET);
	knlist_destroy(&sc->gs_note);
	mtx_destroy(&sc->gs_evlock);
	sx_destroy(&sc->gs_lock);
	free(sc, M_GASKET);
	return (error);
}

int
gasket_detach_begin(struct gasket_softc *sc)
{

	if (sc == NULL)
		return (0);

	sx_xlock(&sc->gs_lock);
	if (sc->gs_opens > 0 || sc->gs_coherent_maps != 0 ||
	    sc->gs_bar_maps != 0) {
		sx_xunlock(&sc->gs_lock);
		return (EBUSY);
	}
	if (sc->gs_stuck) {
		sx_xunlock(&sc->gs_lock);
		return (EBUSY);
	}
	sc->gs_dying = true;
	sx_xunlock(&sc->gs_lock);

	return (0);
}

void
gasket_detach_abort(struct gasket_softc *sc)
{

	if (sc == NULL)
		return;

	sx_xlock(&sc->gs_lock);
	sc->gs_dying = false;
	sx_xunlock(&sc->gs_lock);
}

void
gasket_detach_finish(struct gasket_softc *sc)
{
	u_int i;

	if (sc == NULL)
		return;

	EVENTHANDLER_DEREGISTER(process_exit, sc->gs_exit_tag);

	mtx_lock(&sc->gs_evlock);
	sc->gs_ev_waiting = false;
	wakeup(&sc->gs_ring);
	KNOTE_LOCKED(&sc->gs_note, 0);
	mtx_unlock(&sc->gs_evlock);

	destroy_dev(sc->gs_cdev);

	/* Not knlist_detach(): it frees a knlist embedded in the softc. */
	knlist_clear(&sc->gs_note, 0);
	knlist_destroy(&sc->gs_note);

	sx_xlock(&sc->gs_lock);
	gasket_coherent_free(sc);
	sx_xunlock(&sc->gs_lock);

	for (i = 0; i < sc->gs_desc->gd_npage_tables; i++)
		gasket_page_table_free(sc->gs_page_tables[i]);
	free(sc->gs_page_tables, M_GASKET);
	free(sc->gs_counts, M_GASKET);
	free(sc->gs_ring, M_GASKET);
	mtx_destroy(&sc->gs_evlock);
	sx_destroy(&sc->gs_lock);
	free(sc, M_GASKET);
}

static int
gasket_modevent(module_t mod __unused, int type, void *data __unused)
{
	switch (type) {
	case MOD_LOAD:
	case MOD_UNLOAD:
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t gasket_mod = {
	"gasket",
	gasket_modevent,
	NULL
};

DECLARE_MODULE(gasket, gasket_mod, SI_SUB_DRIVERS, SI_ORDER_FIRST);
MODULE_VERSION(gasket, 1);
