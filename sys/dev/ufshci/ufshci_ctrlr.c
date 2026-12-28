/*-
 * Copyright (c) 2025, Samsung Electronics Co., Ltd.
 * Written by Jaeyoon Choi
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/conf.h>

#include "ufshci_private.h"
#include "ufshci_reg.h"

void
ufshci_ctrlr_fail(struct ufshci_controller *ctrlr)
{
	/*
	 * The attach thread and the reset task can both fail the
	 * controller. A second queue walk would complete the same
	 * trackers again.
	 */
	if (atomic_swap_32(&ctrlr->is_failed, 1) != 0)
		return;

	ufshci_printf(ctrlr, "controller failed, rejecting new requests\n");

	ufshci_req_queue_fail(ctrlr, &ctrlr->task_mgmt_req_queue);
	ufshci_req_queue_fail(ctrlr, &ctrlr->transfer_req_queue);

	ufshci_sim_controller_failed(ctrlr);
}

/* Some controllers require a reinit after switching to the max gear. */
static int
ufshci_ctrlr_reinit_after_max_gear_switch(struct ufshci_controller *ctrlr)
{
	int error;

	/* Reset device */
	ufshci_utmr_req_queue_disable(ctrlr);
	ufshci_utr_req_queue_disable(ctrlr);

	error = ufshci_ctrlr_disable(ctrlr);
	if (error != 0)
		return (error);

	error = ufshci_ctrlr_enable(ctrlr);
	if (error != 0)
		return (error);

	error = ufshci_utmr_req_queue_enable(ctrlr);
	if (error != 0)
		return (error);

	error = ufshci_utr_req_queue_enable(ctrlr);
	if (error != 0)
		return (error);

	error = ufshci_ctrlr_send_nop(ctrlr);
	if (error != 0)
		return (error);

	/* Reinit the target device. */
	error = ufshci_dev_init(ctrlr);
	if (error != 0)
		return (error);

	/* Initialize Reference Clock */
	error = ufshci_dev_init_reference_clock(ctrlr);
	if (error != 0)
		return (error);

	/* Initialize unipro */
	return (ufshci_dev_init_unipro(ctrlr));
}

static void
ufshci_ctrlr_start(struct ufshci_controller *ctrlr, bool resetting)
{
	TSENTER();

	/*
	 * If `resetting` is true, we are on the reset path.
	 * Re-enable request queues here because ufshci_ctrlr_reset_task()
	 * disables them during reset.
	 */
	if (resetting) {
		if (ufshci_utmr_req_queue_enable(ctrlr) != 0) {
			ufshci_ctrlr_fail(ctrlr);
			return;
		}
		if (ufshci_utr_req_queue_enable(ctrlr) != 0) {
			ufshci_ctrlr_fail(ctrlr);
			return;
		}
	}

	if (ufshci_ctrlr_send_nop(ctrlr) != 0) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	/* Initialize UFS target drvice */
	if (ufshci_dev_init(ctrlr) != 0) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	/* Initialize Reference Clock */
	if (ufshci_dev_init_reference_clock(ctrlr) != 0) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	/* Initialize unipro */
	if (ufshci_dev_init_unipro(ctrlr) != 0) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	/*
	 * Initialize UIC Power Mode
	 * QEMU UFS devices do not support unipro and power mode.
	 */
	if (!(ctrlr->quirks & UFSHCI_QUIRK_IGNORE_UIC_POWER_MODE) &&
	    ufshci_dev_init_uic_power_mode(ctrlr) != 0) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	ufshci_dev_init_uic_link_state(ctrlr);

	if (ctrlr->quirks & UFSHCI_QUIRK_REINIT_AFTER_MAX_GEAR_SWITCH) {
		uint32_t probe;

		/*
		 * The reinit is only needed when the link did not survive
		 * the gear switch. A local readback still shows HS when the
		 * peer is dead. Only peer traffic proves the link works.
		 */
		if (ufshci_uic_send_dme_peer_get(ctrlr, PA_Granularity,
		    &probe) != 0) {
			ufshci_printf(ctrlr,
			    "link probe failed after the gear switch, "
			    "reinitializing\n");
			if (ufshci_ctrlr_reinit_after_max_gear_switch(
			    ctrlr) != 0) {
				ufshci_ctrlr_fail(ctrlr);
				return;
			}
		}
	}

	/* Read Controller Descriptor (Device, Geometry) */
	if (ufshci_dev_get_descriptor(ctrlr) != 0) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	if (ufshci_dev_config_write_booster(ctrlr)) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	ufshci_dev_init_auto_hibernate(ctrlr);

	/* TODO: Configure Write Protect */

	/* TODO: Configure Background Operations */

	/*
	 * The device is ready for I/O now, so let the held I/O go out. The
	 * steps below need I/O to flow: a bus scan and the lookup of the
	 * well-known LUN that it creates.
	 */
	ctrlr->io_ready = true;
	ufshci_req_queue_resume(&ctrlr->task_mgmt_req_queue);
	ufshci_req_queue_resume(&ctrlr->transfer_req_queue);

	/*
	 * A reset normally arrives after the SIM is attached. But if the
	 * first start attempt failed early, the reset path runs without a
	 * SIM. Attach it whenever it does not exist yet.
	 */
	if (ctrlr->ufshci_sim == NULL && ufshci_sim_attach(ctrlr) != 0) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	/* Initialize UFS Power Mode */
	if (ufshci_dev_init_ufs_power_mode(ctrlr) != 0) {
		ufshci_ctrlr_fail(ctrlr);
		return;
	}

	TSEXIT();
}

static int
ufshci_ctrlr_disable_host_ctrlr(struct ufshci_controller *ctrlr)
{
	int timeout = ticks + MSEC_2_TICKS(ctrlr->device_init_timeout_in_ms);
	sbintime_t delta_t = SBT_1US;
	uint32_t hce;

	hce = ufshci_mmio_read_4(ctrlr, hce);

	/* If UFS host controller is already enabled, disable it. */
	if (UFSHCIV(UFSHCI_HCE_REG_HCE, hce)) {
		hce &= ~UFSHCIM(UFSHCI_HCE_REG_HCE);
		ufshci_mmio_write_4(ctrlr, hce, hce);
	}

	/* Wait for the HCE flag to change */
	while (1) {
		hce = ufshci_mmio_read_4(ctrlr, hce);
		if (!UFSHCIV(UFSHCI_HCE_REG_HCE, hce))
			break;
		if (timeout - ticks < 0) {
			ufshci_printf(ctrlr,
			    "host controller failed to disable "
			    "within %d ms\n",
			    ctrlr->device_init_timeout_in_ms);
			return (ENXIO);
		}

		pause_sbt("ufshci_disable_hce", delta_t, 0, C_PREL(1));
		delta_t = min(SBT_1MS, delta_t * 3 / 2);
	}

	return (0);
}

static int
ufshci_ctrlr_enable_host_ctrlr(struct ufshci_controller *ctrlr)
{
	int timeout = ticks + MSEC_2_TICKS(ctrlr->device_init_timeout_in_ms);
	sbintime_t delta_t = SBT_1US;
	uint32_t hce;

	hce = ufshci_mmio_read_4(ctrlr, hce);

	/* Enable UFS host controller */
	hce |= UFSHCIM(UFSHCI_HCE_REG_HCE);
	ufshci_mmio_write_4(ctrlr, hce, hce);

	/*
	 * During the controller initialization, the value of the HCE bit is
	 * unstable, so we need to read the HCE value after some time after
	 * initialization is complete.
	 */
	pause_sbt("ufshci_enable_hce", ustosbt(100), 0, C_PREL(1));

	/* Wait for the HCE flag to change */
	while (1) {
		hce = ufshci_mmio_read_4(ctrlr, hce);
		if (UFSHCIV(UFSHCI_HCE_REG_HCE, hce))
			break;
		if (timeout - ticks < 0) {
			ufshci_printf(ctrlr,
			    "host controller failed to enable "
			    "within %d ms\n",
			    ctrlr->device_init_timeout_in_ms);
			return (ENXIO);
		}

		pause_sbt("ufshci_enable_hce", delta_t, 0, C_PREL(1));
		delta_t = min(SBT_1MS, delta_t * 3 / 2);
	}

	return (0);
}

int
ufshci_ctrlr_disable(struct ufshci_controller *ctrlr)
{
	int error;

	/* Disable all interrupts */
	ufshci_mmio_write_4(ctrlr, ie, 0);

	error = ufshci_ctrlr_disable_host_ctrlr(ctrlr);
	return (error);
}

int
ufshci_ctrlr_enable(struct ufshci_controller *ctrlr)
{
	uint32_t ie, hcs, attempt;
	int error;

	error = ufshci_ctrlr_enable_host_ctrlr(ctrlr);
	if (error)
		return (error);

	/* Send DME_LINKSTARTUP command to start the link startup procedure */
	for (attempt = 0; attempt < UFSHCI_MAX_LINK_STARTUP_ATTEMPTS;
	    attempt++) {
		error = ufshci_uic_send_dme_link_startup(ctrlr);
		if (error) {
			ufshci_printf(ctrlr,
			    "DME_LINKSTARTUP attempt %u failed: %d\n",
			    attempt + 1, error);
			continue;
		}

		/*
		 * The device_present(UFSHCI_HCS_REG_DP) bit becomes true if
		 * the host controller has successfully received a Link
		 * Startup UIC command response and the UFS device has found
		 * a physical link to the controller.
		 */
		hcs = ufshci_mmio_read_4(ctrlr, hcs);
		if (UFSHCIV(UFSHCI_HCS_REG_DP, hcs))
			break;
	}
	if (attempt == UFSHCI_MAX_LINK_STARTUP_ATTEMPTS) {
		ufshci_printf(ctrlr, "UFS device not found\n");
		return (ENXIO);
	}

	/* Enable additional interrupts by programming the IE register. */
	ie = ufshci_mmio_read_4(ctrlr, ie);
	ie |= UFSHCIM(UFSHCI_IE_REG_UTRCE);  /* UTR Completion */
	ie |= UFSHCIM(UFSHCI_IE_REG_UEE);    /* UIC Error */
	ie |= UFSHCIM(UFSHCI_IE_REG_UTMRCE); /* UTMR Completion */
	ie |= UFSHCIM(UFSHCI_IE_REG_DFEE);   /* Device Fatal Error */
	ie |= UFSHCIM(UFSHCI_IE_REG_UTPEE);  /* UTP Error */
	ie |= UFSHCIM(UFSHCI_IE_REG_HCFEE);  /* Host Ctrlr Fatal Error */
	ie |= UFSHCIM(UFSHCI_IE_REG_SBFEE);  /* System Bus Fatal Error */
	ie |= UFSHCIM(UFSHCI_IE_REG_CEFEE);  /* Crypto Engine Fatal Error */
	ufshci_mmio_write_4(ctrlr, ie, ie);

	/* TODO: Initialize interrupt Aggregation Control Register (UTRIACR) */

	return (0);
}

static int
ufshci_ctrlr_hw_reset(struct ufshci_controller *ctrlr)
{
	int error;

	error = ufshci_ctrlr_disable(ctrlr);
	if (error)
		return (error);

	error = ufshci_ctrlr_enable(ctrlr);
	return (error);
}

static void
ufshci_ctrlr_reset_task(void *arg, int pending)
{
	struct ufshci_controller *ctrlr = arg;
	int error;

	/* A failed controller must not be re-enabled. */
	if (ctrlr->is_failed)
		return;

	/* Release resources */
	ufshci_utmr_req_queue_disable(ctrlr);
	ufshci_utr_req_queue_disable(ctrlr);

	error = ufshci_ctrlr_hw_reset(ctrlr);
	if (error)
		return (ufshci_ctrlr_fail(ctrlr));

	ufshci_ctrlr_start(ctrlr, true);
}

int
ufshci_ctrlr_construct(struct ufshci_controller *ctrlr, device_t dev)
{
	uint32_t ver, cap, ahit;
	uint32_t timeout_period, retry_count;
	uint32_t mcq_maxq = 0;
	int use_mcq;
	int error;

	ctrlr->device_init_timeout_in_ms = UFSHCI_DEVICE_INIT_TIMEOUT_MS;
	ctrlr->io_ready = false;
	ctrlr->uic_cmd_timeout_in_ms = UFSHCI_UIC_CMD_TIMEOUT_MS;
	ctrlr->dev = dev;
	ctrlr->sc_unit = device_get_unit(dev);

	snprintf(ctrlr->sc_name, sizeof(ctrlr->sc_name), "%s",
	    device_get_nameunit(dev));

	mtx_init(&ctrlr->sc_mtx, device_get_nameunit(dev), NULL,
	    MTX_DEF | MTX_RECURSE);

	mtx_init(&ctrlr->uic_cmd_lock, "ufshci ctrlr uic cmd lock", NULL,
	    MTX_DEF);

	ver = ufshci_mmio_read_4(ctrlr, ver);
	ctrlr->major_version = UFSHCIV(UFSHCI_VER_REG_MJR, ver);
	ctrlr->minor_version = UFSHCIV(UFSHCI_VER_REG_MNR, ver);
	ufshci_printf(ctrlr, "UFSHCI Version: %d.%d\n", ctrlr->major_version,
	    ctrlr->minor_version);

	/* Read Device Capabilities */
	ctrlr->cap = cap = ufshci_mmio_read_4(ctrlr, cap);
	if (ctrlr->major_version < 4) {
		/* UFSHCI 4.0 added MCQ, so ignore LSDBS and MCQS before it. */
		ctrlr->is_single_db_supported = true;
		ctrlr->is_mcq_supported = false;
	} else {
		if (ctrlr->quirks & UFSHCI_QUIRK_BROKEN_LSDBS_CAP)
			ctrlr->is_single_db_supported = true;
		else
			ctrlr->is_single_db_supported =
			    (UFSHCIV(UFSHCI_CAP_REG_LSDBS, cap) == 0);
		ctrlr->is_mcq_supported =
		    (UFSHCIV(UFSHCI_CAP_REG_MCQS, cap) == 1);
	}
	if (!(ctrlr->is_single_db_supported || ctrlr->is_mcq_supported)) {
		ufshci_printf(ctrlr,
		    "UFSHCI %d.%d supports neither the single doorbell "
		    "nor MCQ, CAP 0x%08x\n",
		    ctrlr->major_version, ctrlr->minor_version, cap);
		return (ENXIO);
	}

	/* Every device table entry must name the HS series. */
	if (ctrlr->hs_series == 0) {
		ufshci_printf(ctrlr,
		    "hs_series is missing from the device table\n");
		return (ENXIO);
	}

	/*
	 * MCQ is opt-in, since QEMU has the only MCQ controller tested so
	 * far. Without the single doorbell, MCQ is the only mode left.
	 */
	use_mcq = 0;
	TUNABLE_INT_FETCH("hw.ufshci.use_mcq", &use_mcq);
	ctrlr->enable_mcq = (ctrlr->is_mcq_supported && use_mcq != 0) ||
	    !ctrlr->is_single_db_supported;

	/* MCQCAP is defined only on a controller that reports MCQ. */
	if (ctrlr->is_mcq_supported)
		ctrlr->mcqcap = ufshci_mmio_read_4(ctrlr, mcqcap);

	if (ctrlr->enable_mcq) {
		uint32_t mcqcap = ctrlr->mcqcap;

		/* MAXQ is a 0's based value. */
		mcq_maxq = UFSHCIV(UFSHCI_MCQCAP_REG_MAXQ, mcqcap) + 1;

		/* MCQ needs the admin queue and at least one I/O queue. */
		if (mcq_maxq < 2) {
			if (!ctrlr->is_single_db_supported) {
				ufshci_printf(ctrlr,
				    "MCQ supports only one queue\n");
				return (ENXIO);
			}
			ufshci_printf(ctrlr,
			    "MCQ supports only one queue, "
			    "using the single doorbell\n");
			ctrlr->enable_mcq = false;
		}
	}

	/*
	 * The maximum transfer size supported by UFSHCI spec is 65535 * 256 KiB
	 * However, we limit the maximum transfer size to 1MiB(256 * 4KiB) for
	 * performance reason.
	 */
	ctrlr->page_size = PAGE_SIZE;
	ctrlr->max_xfer_size = ctrlr->page_size * UFSHCI_MAX_PRDT_ENTRY_COUNT;

	timeout_period = UFSHCI_DEFAULT_TIMEOUT_PERIOD;
	TUNABLE_INT_FETCH("hw.ufshci.timeout_period", &timeout_period);
	timeout_period = min(timeout_period, UFSHCI_MAX_TIMEOUT_PERIOD);
	timeout_period = max(timeout_period, UFSHCI_MIN_TIMEOUT_PERIOD);
	ctrlr->timeout_period = timeout_period;

	retry_count = UFSHCI_DEFAULT_RETRY_COUNT;
	TUNABLE_INT_FETCH("hw.ufshci.retry_count", &retry_count);
	ctrlr->retry_count = retry_count;

	ctrlr->enable_aborts = 1;
	if (ctrlr->quirks & UFSHCI_QUIRK_NOT_SUPPORT_ABORT_TASK)
		ctrlr->enable_aborts = 0;
	else
		TUNABLE_INT_FETCH("hw.ufshci.enable_aborts",
		    &ctrlr->enable_aborts);

	/* Reset the UFSHCI controller */
	error = ufshci_ctrlr_hw_reset(ctrlr);
	if (error)
		return (error);

	/* Read the UECPA register to clear */
	ufshci_mmio_read_4(ctrlr, uecpa);

	/* Disable Auto-hibernate */
	ahit = 0;
	ufshci_mmio_write_4(ctrlr, ahit, ahit);

	/* Allocate and initialize UTP Task Management Request List. */
	error = ufshci_utmr_req_queue_construct(ctrlr);
	if (error)
		return (error);

	/* Allocate and initialize UTP Transfer Request List or SQ/CQ. */
	error = ufshci_utr_req_queue_construct(ctrlr);
	if (error)
		return (error);

	/*
	 * The reserve step keeps the last slot for admin requests, so a
	 * reset's bring-up command always has somewhere to land. CAM
	 * gets the rest.
	 */
	ctrlr->max_hw_pend_io = ctrlr->transfer_req_queue.num_entries - 1;

	/* Create a thread for the taskqueue. */
	ctrlr->taskqueue = taskqueue_create("ufshci_taskq", M_WAITOK,
	    taskqueue_thread_enqueue, &ctrlr->taskqueue);
	taskqueue_start_threads(&ctrlr->taskqueue, 1, PI_DISK, "ufshci taskq");

	TASK_INIT(&ctrlr->reset_task, 0, ufshci_ctrlr_reset_task, ctrlr);

	error = ufshci_ioctl_construct(ctrlr, dev);
	if (error)
		return (error);

	return (0);
}

void
ufshci_ctrlr_destruct(struct ufshci_controller *ctrlr, device_t dev)
{
	ufshci_ioctl_destruct(ctrlr);

	if (ctrlr->resource == NULL)
		goto nores;

	/* TODO: Flush In-flight IOs */

	/*
	 * Tear the interrupt down first, so the handler cannot touch a
	 * queue while it is being freed.
	 */
	if (ctrlr->tag)
		bus_teardown_intr(ctrlr->dev, ctrlr->res, ctrlr->tag);

	if (ctrlr->res)
		bus_release_resource(ctrlr->dev, SYS_RES_IRQ,
		    rman_get_rid(ctrlr->res), ctrlr->res);

	/*
	 * A watchdog escalates a timeout to a reset on the taskqueue, so
	 * stop the watchdogs before the taskqueue goes away.
	 */
	ufshci_req_queue_stop_watchdog(&ctrlr->task_mgmt_req_queue);
	ufshci_req_queue_stop_watchdog(&ctrlr->transfer_req_queue);

	/*
	 * Free the taskqueue next, which waits for a reset already
	 * running. Only then destroy the queues, because that running
	 * reset walks them.
	 */
	if (ctrlr->taskqueue != NULL) {
		taskqueue_free(ctrlr->taskqueue);
		ctrlr->taskqueue = NULL;
	}

	/* Quiet the hardware, so no DMA or interrupt outlives the queues. */
	ufshci_ctrlr_disable(ctrlr);

	/* Release resources */
	ufshci_utmr_req_queue_destroy(ctrlr);
	ufshci_utr_req_queue_destroy(ctrlr);

	ufshci_sim_release_wlun_periph(ctrlr);

	mtx_lock(&ctrlr->sc_mtx);

	ufshci_sim_detach(ctrlr);

	mtx_unlock(&ctrlr->sc_mtx);

	bus_release_resource(dev, SYS_RES_MEMORY, ctrlr->resource_id,
	    ctrlr->resource);
nores:
	KASSERT(!mtx_owned(&ctrlr->uic_cmd_lock),
	    ("destroying uic_cmd_lock while still owned"));
	mtx_destroy(&ctrlr->uic_cmd_lock);

	KASSERT(!mtx_owned(&ctrlr->sc_mtx),
	    ("destroying sc_mtx while still owned"));
	mtx_destroy(&ctrlr->sc_mtx);

	return;
}

void
ufshci_ctrlr_reset(struct ufshci_controller *ctrlr)
{
	/*
	 * Detach frees the taskqueue before it tears the rest down, so a
	 * request that arrives after that has nowhere to go.
	 */
	if (ctrlr->taskqueue == NULL)
		return;

	/* I/O waits from here until the reset has brought the device up. */
	ctrlr->io_ready = false;
	taskqueue_enqueue(ctrlr->taskqueue, &ctrlr->reset_task);
}

int
ufshci_ctrlr_submit_task_mgmt_request(struct ufshci_controller *ctrlr,
    struct ufshci_request *req)
{
	return (
	    ufshci_req_queue_submit_request(&ctrlr->task_mgmt_req_queue, req));
}

int
ufshci_ctrlr_submit_transfer_request(struct ufshci_controller *ctrlr,
    struct ufshci_request *req)
{
	return (
	    ufshci_req_queue_submit_request(&ctrlr->transfer_req_queue, req));
}

int
ufshci_ctrlr_send_nop(struct ufshci_controller *ctrlr)
{
	struct ufshci_completion_poll_status status;
	int error;

	status.done = 0;
	error = ufshci_ctrlr_cmd_send_nop(ctrlr, ufshci_completion_poll_cb,
	    &status);
	if (error)
		return (error);

	ufshci_completion_poll(ctrlr, &status);
	if (status.error) {
		ufshci_printf(ctrlr, "ufshci_ctrlr_send_nop failed!\n");
		return (ENXIO);
	}

	return (0);
}

void
ufshci_ctrlr_start_config_hook(void *arg)
{
	struct ufshci_controller *ctrlr = arg;

	TSENTER();

	if (ufshci_utmr_req_queue_enable(ctrlr) == 0 &&
	    ufshci_utr_req_queue_enable(ctrlr) == 0)
		ufshci_ctrlr_start(ctrlr, false);
	else
		ufshci_ctrlr_fail(ctrlr);

	ufshci_sysctl_initialize_ctrlr(ctrlr);
	config_intrhook_disestablish(&ctrlr->config_hook);

	TSEXIT();
}

/*
 * Poll all the queues enabled on the device for completion.
 */
void
ufshci_ctrlr_poll(struct ufshci_controller *ctrlr)
{
	uint32_t is;

	is = ufshci_mmio_read_4(ctrlr, is);

	/* UIC error */
	if (is & UFSHCIM(UFSHCI_IS_REG_UE)) {
		uint32_t uecpa, uecdl, uecn, uect, uecdme;

		/* UECPA for Host UIC Error Code within PHY Adapter Layer */
		uecpa = ufshci_mmio_read_4(ctrlr, uecpa);
		if (uecpa & UFSHCIM(UFSHCI_UECPA_REG_ERR)) {
			ufshci_printf(ctrlr, "UECPA error code: 0x%x\n",
			    UFSHCIV(UFSHCI_UECPA_REG_EC, uecpa));
		}
		/* UECDL for Host UIC Error Code within Data Link Layer */
		uecdl = ufshci_mmio_read_4(ctrlr, uecdl);
		if (uecdl & UFSHCIM(UFSHCI_UECDL_REG_ERR)) {
			ufshci_printf(ctrlr, "UECDL error code: 0x%x\n",
			    UFSHCIV(UFSHCI_UECDL_REG_EC, uecdl));
		}
		/* UECN for Host UIC Error Code within Network Layer */
		uecn = ufshci_mmio_read_4(ctrlr, uecn);
		if (uecn & UFSHCIM(UFSHCI_UECN_REG_ERR)) {
			ufshci_printf(ctrlr, "UECN error code: 0x%x\n",
			    UFSHCIV(UFSHCI_UECN_REG_EC, uecn));
		}
		/* UECT for Host UIC Error Code within Transport Layer */
		uect = ufshci_mmio_read_4(ctrlr, uect);
		if (uect & UFSHCIM(UFSHCI_UECT_REG_ERR)) {
			ufshci_printf(ctrlr, "UECT error code: 0x%x\n",
			    UFSHCIV(UFSHCI_UECT_REG_EC, uect));
		}
		/* UECDME for Host UIC Error Code within DME subcomponent */
		uecdme = ufshci_mmio_read_4(ctrlr, uecdme);
		if (uecdme & UFSHCIM(UFSHCI_UECDME_REG_ERR)) {
			ufshci_printf(ctrlr, "UECDME error code: 0x%x\n",
			    UFSHCIV(UFSHCI_UECDME_REG_EC, uecdme));
		}
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_UE));
	}
	/* Device Fatal Error Status */
	if (is & UFSHCIM(UFSHCI_IS_REG_DFES)) {
		ufshci_printf(ctrlr, "Device fatal error on ISR\n");
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_DFES));
	}
	/* UTP Error Status */
	if (is & UFSHCIM(UFSHCI_IS_REG_UTPES)) {
		ufshci_printf(ctrlr, "UTP error on ISR\n");
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_UTPES));
	}
	/* Host Controller Fatal Error Status */
	if (is & UFSHCIM(UFSHCI_IS_REG_HCFES)) {
		ufshci_printf(ctrlr, "Host controller fatal error on ISR\n");
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_HCFES));
	}
	/* System Bus Fatal Error Status */
	if (is & UFSHCIM(UFSHCI_IS_REG_SBFES)) {
		ufshci_printf(ctrlr, "System bus fatal error on ISR\n");
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_SBFES));
	}
	/* Crypto Engine Fatal Error Status */
	if (is & UFSHCIM(UFSHCI_IS_REG_CEFES)) {
		ufshci_printf(ctrlr, "Crypto engine fatal error on ISR\n");
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_CEFES));
	}
	/* UTP Task Management Request Completion Status */
	if (is & UFSHCIM(UFSHCI_IS_REG_UTMRCS)) {
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_UTMRCS));
		ufshci_req_queue_process_completions(
		    &ctrlr->task_mgmt_req_queue);
	}
	/* UTP Transfer Request Completion Status */
	if (is & UFSHCIM(UFSHCI_IS_REG_UTRCS)) {
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_UTRCS));
		ufshci_req_queue_process_completions(
		    &ctrlr->transfer_req_queue);
	}
	/* MCQ CQ Event Status */
	if (is & UFSHCIM(UFSHCI_IS_REG_CQES)) {
		/* TODO: We need to process completion Queue Pairs */
		ufshci_printf(ctrlr, "MCQ completion not yet implemented\n");
		ufshci_mmio_write_4(ctrlr, is, UFSHCIM(UFSHCI_IS_REG_CQES));
	}
}

/*
 * Poll the single-vector interrupt case: num_io_queues will be 1 and
 * there's only a single vector. While we're polling, we mask further
 * interrupts in the controller.
 */
void
ufshci_ctrlr_shared_handler(void *arg)
{
	struct ufshci_controller *ctrlr = arg;

	ufshci_ctrlr_poll(ctrlr);
}

void
ufshci_reg_dump(struct ufshci_controller *ctrlr)
{
	ufshci_printf(ctrlr, "========= UFSHCI Register Dump =========\n");

	UFSHCI_DUMP_REG(ctrlr, cap);
	UFSHCI_DUMP_REG(ctrlr, mcqcap);
	UFSHCI_DUMP_REG(ctrlr, ver);
	UFSHCI_DUMP_REG(ctrlr, ext_cap);
	UFSHCI_DUMP_REG(ctrlr, hcpid);
	UFSHCI_DUMP_REG(ctrlr, hcmid);
	UFSHCI_DUMP_REG(ctrlr, ahit);
	UFSHCI_DUMP_REG(ctrlr, is);
	UFSHCI_DUMP_REG(ctrlr, ie);
	UFSHCI_DUMP_REG(ctrlr, hcsext);
	UFSHCI_DUMP_REG(ctrlr, hcs);
	UFSHCI_DUMP_REG(ctrlr, hce);
	UFSHCI_DUMP_REG(ctrlr, uecpa);
	UFSHCI_DUMP_REG(ctrlr, uecdl);
	UFSHCI_DUMP_REG(ctrlr, uecn);
	UFSHCI_DUMP_REG(ctrlr, uect);
	UFSHCI_DUMP_REG(ctrlr, uecdme);
	/* UFSHCI 4.0 added these registers with MCQ. */
	if (ctrlr->major_version >= 4) {
		UFSHCI_DUMP_REG(ctrlr, config);
		UFSHCI_DUMP_REG(ctrlr, mcqconfig);
	}

	ufshci_printf(ctrlr, "========================================\n");
}

int
ufshci_ctrlr_suspend(struct ufshci_controller *ctrlr, enum power_stype stype)
{
	int error;

	if (!ctrlr->ufs_dev.power_mode_supported)
		return (0);

	/* TODO: Need to flush the request queue */

	if (ctrlr->ufs_device_wlun_periph) {
		ctrlr->ufs_dev.power_mode = power_map[stype].dev_pwr;
		error = ufshci_sim_send_ssu(ctrlr, /*start*/ false,
		    power_map[stype].ssu_pc, /*immed*/ false);
		if (error) {
			ufshci_printf(ctrlr,
			    "Failed to send SSU in suspend handler\n");
			return (error);
		}
	}

	/* Change the link state */
	error = ufshci_dev_link_state_transition(ctrlr,
	    power_map[stype].link_state);
	if (error) {
		ufshci_printf(ctrlr,
		    "Failed to transition link state in suspend handler\n");
		return (error);
	}

	return (0);
}

int
ufshci_ctrlr_resume(struct ufshci_controller *ctrlr, enum power_stype stype)
{
	int error;

	if (!ctrlr->ufs_dev.power_mode_supported)
		return (0);

	/* Change the link state */
	error = ufshci_dev_link_state_transition(ctrlr,
	    power_map[stype].link_state);
	if (error) {
		ufshci_printf(ctrlr,
		    "Failed to transition link state in resume handler\n");
		return (error);
	}

	if (ctrlr->ufs_device_wlun_periph) {
		ctrlr->ufs_dev.power_mode = power_map[stype].dev_pwr;
		error = ufshci_sim_send_ssu(ctrlr, /*start*/ false,
		    power_map[stype].ssu_pc, /*immed*/ false);
		if (error) {
			ufshci_printf(ctrlr,
			    "Failed to send SSU in resume handler\n");
			return (error);
		}
	}

	ufshci_dev_enable_auto_hibernate(ctrlr);

	return (0);
}
