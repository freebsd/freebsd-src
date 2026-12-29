/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (C) 2012-2016 Intel Corporation
 * All rights reserved.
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

#include "opt_nvme.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/ioccom.h>
#include <sys/proc.h>
#include <sys/smp.h>
#include <sys/uio.h>
#include <sys/sbuf.h>
#include <sys/endian.h>
#include <sys/stdarg.h>
#include <vm/vm.h>
#include <vm/vm_page.h>
#include <vm/vm_extern.h>
#include <vm/vm_map.h>

#include <dev/pci/pcivar.h>

#include "nvme_private.h"
#include "nvme_linux.h"

#include "nvme_if.h"

#define B4_CHK_RDY_DELAY_MS	2300		/* work around controller bug */

static void nvme_ctrlr_construct_and_submit_aer(struct nvme_controller *ctrlr,
    struct nvme_async_event_request *aer);

static void
nvme_ctrlr_barrier(struct nvme_controller *ctrlr, int flags)
{
	bus_barrier(ctrlr->resource, 0, rman_get_size(ctrlr->resource), flags);
}

static void
nvme_ctrlr_devctl_va(struct nvme_controller *ctrlr, const char *type,
    const char *msg, va_list ap)
{
	struct sbuf sb;
	int error;

	if (sbuf_new(&sb, NULL, 0, SBUF_AUTOEXTEND | SBUF_NOWAIT) == NULL)
		return;
	sbuf_printf(&sb, "name=\"%s\" ", device_get_nameunit(ctrlr->dev));
	sbuf_vprintf(&sb, msg, ap);
	error = sbuf_finish(&sb);
	if (error == 0)
		devctl_notify("nvme", "controller", type, sbuf_data(&sb));
	sbuf_delete(&sb);
}

static void
nvme_ctrlr_devctl(struct nvme_controller *ctrlr, const char *type, const char *msg, ...)
{
	va_list ap;

	va_start(ap, msg);
	nvme_ctrlr_devctl_va(ctrlr, type, msg, ap);
	va_end(ap);
}

static void
nvme_ctrlr_devctl_log(struct nvme_controller *ctrlr, const char *type, const char *msg, ...)
{
	struct sbuf sb;
	va_list ap;
	int error;

	if (sbuf_new(&sb, NULL, 0, SBUF_AUTOEXTEND | SBUF_NOWAIT) == NULL)
		return;
	sbuf_printf(&sb, "%s: ", device_get_nameunit(ctrlr->dev));
	va_start(ap, msg);
	sbuf_vprintf(&sb, msg, ap);
	va_end(ap);
	error = sbuf_finish(&sb);
	if (error == 0)
		printf("%s\n", sbuf_data(&sb));
	sbuf_delete(&sb);
	va_start(ap, msg);
	nvme_ctrlr_devctl_va(ctrlr, type, msg, ap);
	va_end(ap);
}

static int
nvme_ctrlr_construct_admin_qpair(struct nvme_controller *ctrlr)
{
	struct nvme_qpair	*qpair;
	uint32_t		num_entries;
	int			error;

	qpair = &ctrlr->adminq;
	qpair->id = 0;
	qpair->cpu = CPU_FFS(&cpuset_domain[ctrlr->domain]) - 1;
	qpair->domain = ctrlr->domain;

	num_entries = NVME_ADMIN_ENTRIES;
	TUNABLE_INT_FETCH("hw.nvme.admin_entries", &num_entries);
	/*
	 * If admin_entries was overridden to an invalid value, revert it
	 *  back to our default value.
	 */
	if (num_entries < NVME_MIN_ADMIN_ENTRIES ||
	    num_entries > NVME_MAX_ADMIN_ENTRIES) {
		nvme_printf(ctrlr, "invalid hw.nvme.admin_entries=%d "
		    "specified\n", num_entries);
		num_entries = NVME_ADMIN_ENTRIES;
	}

	/*
	 * The admin queue's max xfer size is treated differently than the
	 *  max I/O xfer size.  16KB is sufficient here - maybe even less?
	 */
	error = nvme_qpair_construct(qpair, num_entries, NVME_ADMIN_TRACKERS,
	     ctrlr);
	return (error);
}

#define QP(ctrlr, c)	((c) * (ctrlr)->num_io_queues / mp_ncpus)

static int
nvme_ctrlr_construct_io_qpairs(struct nvme_controller *ctrlr)
{
	struct nvme_qpair	*qpair;
	uint32_t		cap_lo;
	uint16_t		mqes;
	int			c, error, i, n;
	int			num_entries, num_trackers, max_entries;

	/*
	 * NVMe spec sets a hard limit of 64K max entries, but devices may
	 * specify a smaller limit, so we need to check the MQES field in the
	 * capabilities register. We have to cap the number of entries to the
	 * current stride allows for in BAR 0/1, otherwise the remainder entries
	 * are inaccessible. MQES should reflect this, and this is just a
	 * fail-safe.
	 */
	max_entries =
	    (rman_get_size(ctrlr->resource) - nvme_mmio_offsetof(doorbell[0])) /
	    (1 << (ctrlr->dstrd + 1));
	num_entries = NVME_IO_ENTRIES;
	TUNABLE_INT_FETCH("hw.nvme.io_entries", &num_entries);
	cap_lo = nvme_mmio_read_4(ctrlr, cap_lo);
	mqes = NVME_CAP_LO_MQES(cap_lo);
	num_entries = min(num_entries, mqes + 1);
	num_entries = min(num_entries, max_entries);

	/* SHARED_CID_SPACE: IO CIDs must fit within the shared CID table. */
	if (ctrlr->quirks & QUIRK_APPLE_SHARED_CID_SPACE)
		num_entries = min(num_entries, NVME_ADMIN_ENTRIES);

	num_trackers = NVME_IO_TRACKERS;
	TUNABLE_INT_FETCH("hw.nvme.io_trackers", &num_trackers);

	num_trackers = max(num_trackers, NVME_MIN_IO_TRACKERS);
	num_trackers = min(num_trackers, NVME_MAX_IO_TRACKERS);
	/*
	 * No need to have more trackers than entries in the submit queue.  Note
	 * also that for a queue size of N, we can only have (N-1) commands
	 * outstanding, hence the "-1" here.
	 */
	num_trackers = min(num_trackers, (num_entries-1));

	if (ctrlr->cdata.maxcmd != 0 && num_trackers > ctrlr->cdata.maxcmd) {
		nvme_printf(ctrlr,
		    "limiting trackers per I/O queue to MAXCMD (%u -> %u)\n",
		    num_trackers, ctrlr->cdata.maxcmd);
		num_trackers = ctrlr->cdata.maxcmd;
	}

	if (ctrlr->quirks & QUIRK_APPLE_SHARED_CID_SPACE)
		num_trackers = min(num_trackers,
		    NVME_ADMIN_ENTRIES - ctrlr->adminq.num_trackers);

	/*
	 * Our best estimate for the maximum number of I/Os that we should
	 * normally have in flight at one time. This should be viewed as a hint,
	 * not a hard limit and will need to be revisited when the upper layers
	 * of the storage system grows multi-queue support.
	 */
	ctrlr->max_hw_pend_io = max(1,
	    num_trackers * ctrlr->num_io_queues * 3 / 4);

	ctrlr->ioq = malloc(ctrlr->num_io_queues * sizeof(struct nvme_qpair),
	    M_NVME, M_ZERO | M_WAITOK);

	for (i = c = n = 0; i < ctrlr->num_io_queues; i++, c += n) {
		qpair = &ctrlr->ioq[i];

		/*
		 * Admin queue has ID=0. IO queues start at ID=1 -
		 *  hence the 'i+1' here.
		 */
		qpair->id = i + 1;
		if (ctrlr->num_io_queues > 1) {
			/* Find number of CPUs served by this queue. */
			for (n = 1; QP(ctrlr, c + n) == i; n++)
				;
			/* Shuffle multiple NVMe devices between CPUs. */
			qpair->cpu = c + (device_get_unit(ctrlr->dev)+n/2) % n;
			qpair->domain = pcpu_find(qpair->cpu)->pc_domain;
		} else {
			qpair->cpu = CPU_FFS(&cpuset_domain[ctrlr->domain]) - 1;
			qpair->domain = ctrlr->domain;
		}

		/*
		 * For I/O queues, use the controller-wide max_xfer_size
		 *  calculated in nvme_attach().
		 */
		error = nvme_qpair_construct(qpair, num_entries, num_trackers,
		    ctrlr);
		if (error)
			return (error);

		/*
		 * Do not bother binding interrupts if we only have one I/O
		 *  interrupt thread for this controller.
		 */
		if (ctrlr->num_io_queues > 1)
			bus_bind_intr(ctrlr->dev, qpair->res, qpair->cpu);
	}

	return (0);
}

static void
nvme_ctrlr_fail(struct nvme_controller *ctrlr, bool admin_also)
{
	int i;

	/*
	 * No need to disable queues before failing them. Failing is a superet
	 * of disabling (though pedantically we'd abort the AERs silently with
	 * a different error, though when we fail, that hardly matters).
	 */
	ctrlr->is_failed = true;
	if (admin_also) {
		ctrlr->is_failed_admin = true;
		nvme_qpair_fail(&ctrlr->adminq);
	}
	if (ctrlr->ioq != NULL) {
		for (i = 0; i < ctrlr->num_io_queues; i++) {
			nvme_qpair_fail(&ctrlr->ioq[i]);
		}
	}
	nvme_notify_fail(ctrlr);
}

/*
 * Wait for RDY to change.
 *
 * Starts sleeping for 1us and geometrically increases it the longer we wait,
 * capped at 1ms.
 */
static int
nvme_ctrlr_wait_for_ready(struct nvme_controller *ctrlr, int desired_val)
{
	int timeout = ticks + MSEC_2_TICKS(ctrlr->ready_timeout_in_ms);
	sbintime_t delta_t = SBT_1US;
	uint32_t csts;

	while (1) {
		csts = nvme_mmio_read_4(ctrlr, csts);
		if (csts == NVME_GONE)		/* Hot unplug. */
			return (ENXIO);
		if (NVMEV(NVME_CSTS_REG_RDY, csts) == desired_val)
			break;
		if (timeout - ticks < 0) {
			nvme_printf(ctrlr, "controller ready did not become %d "
			    "within %d ms\n", desired_val, ctrlr->ready_timeout_in_ms);
			return (ENXIO);
		}

		pause_sbt("nvmerdy", delta_t, 0, C_PREL(1));
		delta_t = min(SBT_1MS, delta_t * 3 / 2);
	}

	return (0);
}

static int
nvme_ctrlr_disable(struct nvme_controller *ctrlr)
{
	uint32_t cc;
	uint32_t csts;
	uint8_t  en, rdy;
	int err;

	cc = nvme_mmio_read_4(ctrlr, cc);
	csts = nvme_mmio_read_4(ctrlr, csts);

	en = NVMEV(NVME_CC_REG_EN, cc);
	rdy = NVMEV(NVME_CSTS_REG_RDY, csts);

	/*
	 * Per 3.1.5 in NVME 1.3 spec, transitioning CC.EN from 0 to 1
	 * when CSTS.RDY is 1 or transitioning CC.EN from 1 to 0 when
	 * CSTS.RDY is 0 "has undefined results" So make sure that CSTS.RDY
	 * isn't the desired value. Short circuit if we're already disabled.
	 */
	if (en == 0) {
		/* Wait for RDY == 0 or timeout & fail */
		if (rdy == 0)
			return (0);
		return (nvme_ctrlr_wait_for_ready(ctrlr, 0));
	}
	if (rdy == 0) {
		/* EN == 1, wait for  RDY == 1 or timeout & fail */
		err = nvme_ctrlr_wait_for_ready(ctrlr, 1);
		if (err != 0)
			return (err);
	}

	cc &= ~NVMEM(NVME_CC_REG_EN);
	nvme_mmio_write_4(ctrlr, cc, cc);

	/*
	 * A few drives have firmware bugs that freeze the drive if we access
	 * the mmio too soon after we disable.
	 */
	if (ctrlr->quirks & QUIRK_DELAY_B4_CHK_RDY)
		pause("nvmeR", MSEC_2_TICKS(B4_CHK_RDY_DELAY_MS));
	return (nvme_ctrlr_wait_for_ready(ctrlr, 0));
}

static int
nvme_ctrlr_enable(struct nvme_controller *ctrlr)
{
	uint32_t	cc;
	uint32_t	csts;
	uint32_t	aqa;
	uint32_t	qsize;
	uint8_t		css, en, rdy;
	int		err;

	cc = nvme_mmio_read_4(ctrlr, cc);
	csts = nvme_mmio_read_4(ctrlr, csts);

	en = NVMEV(NVME_CC_REG_EN, cc);
	rdy = NVMEV(NVME_CSTS_REG_RDY, csts);

	/*
	 * See note in nvme_ctrlr_disable. Short circuit if we're already enabled.
	 */
	if (en == 1) {
		if (rdy == 1)
			return (0);
		return (nvme_ctrlr_wait_for_ready(ctrlr, 1));
	}

	/* EN == 0 already wait for RDY == 0 or timeout & fail */
	err = nvme_ctrlr_wait_for_ready(ctrlr, 0);
	if (err != 0)
		return (err);

	nvme_mmio_write_8(ctrlr, asq, ctrlr->adminq.cmd_bus_addr);
	nvme_mmio_write_8(ctrlr, acq, ctrlr->adminq.cpl_bus_addr);

	/* acqs and asqs are 0-based. */
	qsize = ctrlr->adminq.num_entries - 1;

	aqa = 0;
	aqa |= NVMEF(NVME_AQA_REG_ACQS, qsize);
	aqa |= NVMEF(NVME_AQA_REG_ASQS, qsize);
	nvme_mmio_write_4(ctrlr, aqa, aqa);

	/* Initialization values for CC */
	cc = 0;
	cc |= NVMEF(NVME_CC_REG_EN, 1);
	/* No CSI support; prefer the NVM command set when present. */
	css = NVME_CAP_HI_CSS(ctrlr->cap_hi);
	if ((css & NVME_CAP_CSS_NVM) != 0)
		cc |= NVMEF(NVME_CC_REG_CSS, NVME_CC_CSS_NVM);
	else if ((css & NVME_CAP_CSS_NOIOCSS) != 0)
		cc |= NVMEF(NVME_CC_REG_CSS, NVME_CC_CSS_ADMIN);
	else if ((css & NVME_CAP_CSS_IOCSS) != 0)
		cc |= NVMEF(NVME_CC_REG_CSS, NVME_CC_CSS_IOCSS);
	else
		cc |= NVMEF(NVME_CC_REG_CSS, NVME_CC_CSS_NVM);
	cc |= NVMEF(NVME_CC_REG_AMS, 0);
	cc |= NVMEF(NVME_CC_REG_SHN, 0);
	cc |= NVMEF(NVME_CC_REG_IOSQES, ctrlr->io_sqes);
	cc |= NVMEF(NVME_CC_REG_IOCQES, 4); /* CQ entry size == 16 == 2^4 */

	/*
	 * Use the Memory Page Size selected during device initialization.  Note
	 * that value stored in mps is suitable to use here without adjusting by
	 * NVME_MPS_SHIFT.
	 */
	cc |= NVMEF(NVME_CC_REG_MPS, ctrlr->mps);

	nvme_ctrlr_barrier(ctrlr, BUS_SPACE_BARRIER_WRITE);
	nvme_mmio_write_4(ctrlr, cc, cc);

	return (nvme_ctrlr_wait_for_ready(ctrlr, 1));
}

static void
nvme_ctrlr_disable_qpairs(struct nvme_controller *ctrlr)
{
	int i;

	nvme_admin_qpair_disable(&ctrlr->adminq);
	/*
	 * I/O queues are not allocated before the initial HW
	 *  reset, so do not try to disable them.  Use is_initialized
	 *  to determine if this is the initial HW reset.
	 */
	if (ctrlr->is_initialized) {
		for (i = 0; i < ctrlr->num_io_queues; i++)
			nvme_io_qpair_disable(&ctrlr->ioq[i]);
	}
}

static int
nvme_ctrlr_pcie_flr(struct nvme_controller *ctrlr, uint32_t csts)
{
	nvme_printf(ctrlr,
	    "fatal status; attempting PCIe function level reset\n");
	pci_save_state(ctrlr->dev);
	if (!pcie_flr(ctrlr->dev, 1000, true)) {
		pci_restore_state(ctrlr->dev);
		nvme_printf(ctrlr, "PCIe function level reset failed\n");
		nvme_ctrlr_devctl(ctrlr, "FLR_FAILED", "csts=0x%08x", csts);
		return (ENXIO);
	}
	pci_restore_state(ctrlr->dev);
	nvme_printf(ctrlr, "PCIe function level reset completed\n");
	nvme_ctrlr_devctl(ctrlr, "FLR_COMPLETED", "csts=0x%08x", csts);
	return (0);
}

static int
nvme_ctrlr_hw_reset(struct nvme_controller *ctrlr)
{
	uint32_t csts;
	int err;

	TSENTER();

	ctrlr->is_failed_admin = true;
	nvme_ctrlr_disable_qpairs(ctrlr);

	csts = nvme_mmio_read_4(ctrlr, csts);
	if ((ctrlr->quirks & QUIRK_PCIE_FLR_ON_FATAL) != 0 &&
	    csts != NVME_GONE && NVMEV(NVME_CSTS_REG_CFS, csts) != 0) {
		err = nvme_ctrlr_pcie_flr(ctrlr, csts);
		if (err != 0)
			goto out;
	}

	err = nvme_ctrlr_disable(ctrlr);
	if (err != 0)
		goto out;

	err = nvme_ctrlr_enable(ctrlr);
out:
	if (err == 0)
		ctrlr->is_failed_admin = false;

	TSEXIT();
	return (err);
}

void
nvme_ctrlr_reset(struct nvme_controller *ctrlr)
{
	int cmpset;

	cmpset = atomic_cmpset_32(&ctrlr->is_resetting, 0, 1);

	if (cmpset == 0)
		/*
		 * Controller is already resetting.  Return immediately since
		 * there is no need to kick off another reset.
		 */
		return;

	if (!ctrlr->is_dying)
		taskqueue_enqueue(ctrlr->taskqueue, &ctrlr->reset_task);
}

static int
nvme_ctrlr_identify(struct nvme_controller *ctrlr)
{
	struct nvme_completion_poll_status	status;

	status.done = 0;
	nvme_ctrlr_cmd_identify_controller(ctrlr, &ctrlr->cdata,
	    nvme_completion_poll_cb, &status);
	nvme_completion_poll(&status);
	if (nvme_completion_is_error(&status.cpl)) {
		nvme_printf(ctrlr, "nvme_identify_controller failed!\n");
		return (ENXIO);
	}

	/* Convert data to host endian */
	nvme_controller_data_swapbytes(&ctrlr->cdata);

	/*
	 * Use MDTS to ensure our default max_xfer_size doesn't exceed what the
	 *  controller supports.
	 */
	if (ctrlr->cdata.mdts > 0)
		ctrlr->max_xfer_size = min(ctrlr->max_xfer_size,
		    1 << (ctrlr->cdata.mdts + NVME_MPS_SHIFT +
			NVME_CAP_HI_MPSMIN(ctrlr->cap_hi)));

	return (0);
}

static int
nvme_ctrlr_set_num_qpairs(struct nvme_controller *ctrlr)
{
	struct nvme_completion_poll_status	status;
	int					cq_allocated, sq_allocated;

	status.done = 0;
	nvme_ctrlr_cmd_set_num_queues(ctrlr, ctrlr->num_io_queues,
	    nvme_completion_poll_cb, &status);
	nvme_completion_poll(&status);
	if (nvme_completion_is_error(&status.cpl)) {
		nvme_printf(ctrlr, "nvme_ctrlr_set_num_qpairs failed!\n");
		return (ENXIO);
	}

	/*
	 * Data in cdw0 is 0-based.
	 * Lower 16-bits indicate number of submission queues allocated.
	 * Upper 16-bits indicate number of completion queues allocated.
	 */
	sq_allocated = (status.cpl.cdw0 & 0xFFFF) + 1;
	cq_allocated = (status.cpl.cdw0 >> 16) + 1;

	/*
	 * Controller may allocate more queues than we requested,
	 *  so use the minimum of the number requested and what was
	 *  actually allocated.
	 */
	ctrlr->num_io_queues = min(ctrlr->num_io_queues, sq_allocated);
	ctrlr->num_io_queues = min(ctrlr->num_io_queues, cq_allocated);
	if (ctrlr->num_io_queues > vm_ndomains)
		ctrlr->num_io_queues -= ctrlr->num_io_queues % vm_ndomains;

	return (0);
}

static int
nvme_ctrlr_create_qpairs(struct nvme_controller *ctrlr)
{
	struct nvme_completion_poll_status	status;
	struct nvme_qpair			*qpair;
	int					i;

	for (i = 0; i < ctrlr->num_io_queues; i++) {
		qpair = &ctrlr->ioq[i];

		status.done = 0;
		nvme_ctrlr_cmd_create_io_cq(ctrlr, qpair,
		    nvme_completion_poll_cb, &status);
		nvme_completion_poll(&status);
		if (nvme_completion_is_error(&status.cpl)) {
			nvme_printf(ctrlr, "nvme_create_io_cq failed!\n");
			return (ENXIO);
		}

		status.done = 0;
		nvme_ctrlr_cmd_create_io_sq(ctrlr, qpair,
		    nvme_completion_poll_cb, &status);
		nvme_completion_poll(&status);
		if (nvme_completion_is_error(&status.cpl)) {
			nvme_printf(ctrlr, "nvme_create_io_sq failed!\n");
			return (ENXIO);
		}
	}

	return (0);
}

int
nvme_ctrlr_delete_qpairs(struct nvme_controller *ctrlr)
{
	struct nvme_completion_poll_status	status;
	struct nvme_qpair			*qpair;

	for (int i = 0; i < ctrlr->num_io_queues; i++) {
		qpair = &ctrlr->ioq[i];

		status.done = 0;
		nvme_ctrlr_cmd_delete_io_sq(ctrlr, qpair,
		    nvme_completion_poll_cb, &status);
		nvme_completion_poll(&status);
		if (nvme_completion_is_error(&status.cpl)) {
			nvme_printf(ctrlr, "nvme_destroy_io_sq failed!\n");
			return (ENXIO);
		}

		status.done = 0;
		nvme_ctrlr_cmd_delete_io_cq(ctrlr, qpair,
		    nvme_completion_poll_cb, &status);
		nvme_completion_poll(&status);
		if (nvme_completion_is_error(&status.cpl)) {
			nvme_printf(ctrlr, "nvme_destroy_io_cq failed!\n");
			return (ENXIO);
		}
	}

	return (0);
}

static int
nvme_ctrlr_construct_namespaces(struct nvme_controller *ctrlr)
{
	struct nvme_namespace	*ns;
	uint32_t 		i;

	for (i = 0; i < nvme_ctrlr_num_namespaces(ctrlr); i++) {
		ns = &ctrlr->ns[i];
		nvme_ns_construct(ns, i+1, ctrlr);
	}

	return (0);
}

static void
nvme_ctrlr_notify_ns_added(struct nvme_controller *ctrlr, device_t child)
{
	struct nvme_namespace *ns;

	/*
	 * Notify the consumer of all currently active namespaces.
	 */
	for (int i = 0; i < nvme_ctrlr_num_namespaces(ctrlr); i++) {
		ns = &ctrlr->ns[i];
		if (ns->data.nsze == 0)
			continue;
		NVME_NS_ADDED(child, ns);
	}
}

static void
nvme_ctrlr_notify_ns_recovered(struct nvme_controller *ctrlr)
{
	device_t *children;
	int n_children;

	if (ctrlr->is_detaching ||
	    device_get_children(ctrlr->dev, &children, &n_children) != 0)
		return;

	/*
	 * A controller failure was reported to every child, so notify every
	 * child when its namespaces become available again.
	 */
	for (int i = 0; i < n_children; i++)
		nvme_ctrlr_notify_ns_added(ctrlr, children[i]);
	free(children, M_TEMP);
}

static bool
is_log_page_id_valid(uint8_t page_id)
{
	switch (page_id) {
	case NVME_LOG_ERROR:
	case NVME_LOG_HEALTH_INFORMATION:
	case NVME_LOG_FIRMWARE_SLOT:
	case NVME_LOG_CHANGED_NAMESPACE:
	case NVME_LOG_COMMAND_EFFECT:
	case NVME_LOG_RES_NOTIFICATION:
	case NVME_LOG_SANITIZE_STATUS:
		return (true);
	}

	return (false);
}

static uint32_t
nvme_ctrlr_get_log_page_size(struct nvme_controller *ctrlr, uint8_t page_id)
{
	uint32_t	log_page_size;

	switch (page_id) {
	case NVME_LOG_ERROR:
		log_page_size = min(
		    sizeof(struct nvme_error_information_entry) *
		    (ctrlr->cdata.elpe + 1), NVME_MAX_AER_LOG_SIZE);
		break;
	case NVME_LOG_HEALTH_INFORMATION:
		log_page_size = sizeof(struct nvme_health_information_page);
		break;
	case NVME_LOG_FIRMWARE_SLOT:
		log_page_size = sizeof(struct nvme_firmware_page);
		break;
	case NVME_LOG_CHANGED_NAMESPACE:
		log_page_size = sizeof(struct nvme_ns_list);
		break;
	case NVME_LOG_COMMAND_EFFECT:
		log_page_size = sizeof(struct nvme_command_effects_page);
		break;
	case NVME_LOG_RES_NOTIFICATION:
		log_page_size = sizeof(struct nvme_res_notification_page);
		break;
	case NVME_LOG_SANITIZE_STATUS:
		log_page_size = sizeof(struct nvme_sanitize_status_page);
		break;
	default:
		log_page_size = 0;
		break;
	}

	return (log_page_size);
}

static void
nvme_ctrlr_log_critical_warnings(struct nvme_controller *ctrlr,
    uint8_t state)
{
	if (state & NVME_CRIT_WARN_ST_AVAILABLE_SPARE)
		nvme_printf(ctrlr, "SMART WARNING: available spare space below threshold\n");

	if (state & NVME_CRIT_WARN_ST_TEMPERATURE)
		nvme_printf(ctrlr, "SMART WARNING: temperature above threshold\n");

	if (state & NVME_CRIT_WARN_ST_DEVICE_RELIABILITY)
		nvme_printf(ctrlr, "SMART WARNING: device reliability degraded\n");

	if (state & NVME_CRIT_WARN_ST_READ_ONLY)
		nvme_printf(ctrlr, "SMART WARNING: media placed in read only mode\n");

	if (state & NVME_CRIT_WARN_ST_VOLATILE_MEMORY_BACKUP)
		nvme_printf(ctrlr, "SMART WARNING: volatile memory backup device failed\n");

	if (state & NVME_CRIT_WARN_ST_PERSISTENT_MEMORY_REGION)
		nvme_printf(ctrlr, "SMART WARNING: persistent memory read only or unreliable\n");

	if (state & NVME_CRIT_WARN_ST_RESERVED_MASK)
		nvme_printf(ctrlr, "SMART WARNING: unknown critical warning(s): state = 0x%02x\n",
		    state & NVME_CRIT_WARN_ST_RESERVED_MASK);

	nvme_ctrlr_devctl(ctrlr, "SMART_ERROR", "state=0x%02x", state);
}

static void
nvme_ctrlr_async_event_cb(void *arg, const struct nvme_completion *cpl)
{
	struct nvme_async_event_request	*aer = arg;

	if (nvme_completion_is_error(cpl)) {
		/*
		 *  Do not retry failed async event requests.  This avoids
		 *  infinite loops where a new async event request is submitted
		 *  to replace the one just failed, only to fail again and
		 *  perpetuate the loop.
		 */
		return;
	}

	/*
	 * Save the completion status and associated log page is in bits 23:16
	 * of completion entry dw0. Print a message and queue it for further
	 * processing.
	 */
	memcpy(&aer->cpl, cpl, sizeof(*cpl));
	aer->log_page_id = NVMEV(NVME_ASYNC_EVENT_LOG_PAGE_ID, cpl->cdw0);
	nvme_printf(aer->ctrlr, "async event occurred (type 0x%x, info 0x%02x,"
	    " page 0x%02x)\n", NVMEV(NVME_ASYNC_EVENT_TYPE, cpl->cdw0),
	    NVMEV(NVME_ASYNC_EVENT_INFO, cpl->cdw0),
	    aer->log_page_id);
	taskqueue_enqueue(aer->ctrlr->taskqueue, &aer->task);
}

static void
nvme_ctrlr_construct_and_submit_aer(struct nvme_controller *ctrlr,
    struct nvme_async_event_request *aer)
{
	struct nvme_request *req;

	/*
	 * An AER task can finish while a reset is in progress.  The reset
	 * submits all of the AERs again once it is done, so don't submit
	 * this one now.
	 */
	if (ctrlr->is_resetting)
		return;

	aer->ctrlr = ctrlr;
	req = nvme_allocate_request_null(M_WAITOK, nvme_ctrlr_async_event_cb,
	    aer);
	aer->req = req;
	aer->log_page_id = 0;		/* Not a valid page */

	/*
	 * Disable timeout here, since asynchronous event requests should by
	 *  nature never be timed out.
	 */
	req->timeout_ms = NVME_TIMEOUT_NONE;
	req->cmd.opc = NVME_OPC_ASYNC_EVENT_REQUEST;
	nvme_ctrlr_submit_admin_request(ctrlr, req);
}

static void
nvme_ctrlr_configure_aer(struct nvme_controller *ctrlr)
{
	struct nvme_completion_poll_status	status;

	if (ctrlr->quirks & QUIRK_APPLE_NO_ASYNC_EVENT) {
		ctrlr->num_aers = 0;
		return;
	}

	ctrlr->async_event_config = NVME_CRIT_WARN_ST_AVAILABLE_SPARE |
	    NVME_CRIT_WARN_ST_DEVICE_RELIABILITY |
	    NVME_CRIT_WARN_ST_READ_ONLY |
	    NVME_CRIT_WARN_ST_VOLATILE_MEMORY_BACKUP;
	if (ctrlr->cdata.ver >= NVME_REV(1, 2))
		ctrlr->async_event_config |=
		    ctrlr->cdata.oaes & (NVME_ASYNC_EVENT_NS_ATTRIBUTE |
			NVME_ASYNC_EVENT_FW_ACTIVATE);

	status.done = 0;
	nvme_ctrlr_cmd_get_feature(ctrlr, 0, NVME_FEAT_TEMPERATURE_THRESHOLD,
	    0, NULL, 0, nvme_completion_poll_cb, &status);
	nvme_completion_poll(&status);
	if (nvme_completion_is_error(&status.cpl) ||
	    (status.cpl.cdw0 & 0xFFFF) == 0xFFFF ||
	    (status.cpl.cdw0 & 0xFFFF) == 0x0000) {
		nvme_printf(ctrlr, "temperature threshold not supported\n");
	} else
		ctrlr->async_event_config |= NVME_CRIT_WARN_ST_TEMPERATURE;

	nvme_ctrlr_cmd_set_async_event_config(ctrlr,
	    ctrlr->async_event_config, NULL, NULL);

	/* aerl is a zero-based value, so we need to add 1 here. */
	ctrlr->num_aers = min(NVME_MAX_ASYNC_EVENTS, (ctrlr->cdata.aerl+1));
}

static void
nvme_ctrlr_submit_aers(struct nvme_controller *ctrlr)
{
	uint32_t i;

	for (i = 0; i < ctrlr->num_aers; i++)
		nvme_ctrlr_construct_and_submit_aer(ctrlr, &ctrlr->aer[i]);
}

static void
nvme_ctrlr_configure_apst(struct nvme_controller *ctrlr)
{
	struct nvme_completion_poll_status status;
	uint64_t *data;
	int data_size, i, read_size;
	bool enable, error = true;

	if (TUNABLE_BOOL_FETCH("hw.nvme.apst_enable", &enable) == 0 ||
	    ctrlr->cdata.apsta == 0)
		return;

	data_size = 32 * sizeof(*data);
	data = malloc(data_size, M_NVME, M_WAITOK | M_ZERO);

	if (getenv_array("hw.nvme.apst_data", data, data_size,
	    &read_size, sizeof(*data), GETENV_UNSIGNED) != 0) {
		for (i = 0; i < read_size / sizeof(*data); ++i)
			data[i] = htole64(data[i]);
	} else {
		status.done = 0;
		nvme_ctrlr_cmd_get_feature(ctrlr, 0,
		    NVME_FEAT_AUTONOMOUS_POWER_STATE_TRANSITION, 0,
		    data, data_size, nvme_completion_poll_cb, &status);
		nvme_completion_poll(&status);
		if (nvme_completion_is_error(&status.cpl))
			goto out;
	}

	status.done = 0;
	nvme_ctrlr_cmd_set_feature(ctrlr, 0, 0,
	    NVME_FEAT_AUTONOMOUS_POWER_STATE_TRANSITION, enable, 0, 0,
	    0, 0, data, data_size, nvme_completion_poll_cb, &status);
	nvme_completion_poll(&status);
	error = nvme_completion_is_error(&status.cpl);
out:
	if (error && bootverbose)
		nvme_printf(ctrlr, "failed to configure APST\n");
	free(data, M_NVME);
}

static bool
nvme_ctrlr_timestamp_enabled(struct nvme_controller *ctrlr)
{
	return (nvme_timestamp_enable &&
	    NVMEV(NVME_CTRLR_DATA_ONCS_TIMESTAMP, ctrlr->cdata.oncs) != 0);
}

/* XXX revisit the ordering if the clock ever comes up earlier. */
static void
nvme_ctrlr_set_timestamp(struct nvme_controller *ctrlr)
{
	struct nvme_completion_poll_status status;
	struct nvme_timestamp_data *ts;
	struct timespec now;
	uint64_t ms;
	int i;

	ts = malloc(sizeof(*ts), M_NVME, M_WAITOK | M_ZERO);
	getnanotime(&now);
	ms = (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
	for (i = 0; i < nitems(ts->tstmp); i++)
		ts->tstmp[i] = (ms >> (i * 8)) & 0xff;

	status.done = 0;
	nvme_ctrlr_cmd_set_feature(ctrlr, 0, 0, NVME_FEAT_TIMESTAMP, 0, 0, 0,
	    0, 0, ts, sizeof(*ts), nvme_completion_poll_cb, &status);
	nvme_completion_poll(&status);
	if (nvme_completion_is_error(&status.cpl) && bootverbose)
		nvme_printf(ctrlr, "failed to set the timestamp\n");
	free(ts, M_NVME);
}

static void
nvme_ctrlr_timestamp_mountroot(void *arg)
{
	struct nvme_controller *ctrlr = arg;

	if (ctrlr->is_failed || ctrlr->is_failed_admin || ctrlr->is_dying)
		return;
	nvme_ctrlr_set_timestamp(ctrlr);
}

static void
nvme_ctrlr_configure_timestamp(struct nvme_controller *ctrlr)
{
	if (!nvme_ctrlr_timestamp_enabled(ctrlr))
		return;

	/* The mountroot handler registered at attach does the initial set. */
	if (!root_mounted())
		return;

	nvme_ctrlr_set_timestamp(ctrlr);
}

static void
nvme_ctrlr_arbitration_done(void *arg, const struct nvme_completion *cpl)
{
	struct nvme_controller *ctrlr = arg;

	if (nvme_completion_is_error(cpl))
		nvme_printf(ctrlr, "setting arbitration burst failed\n");
}

static void
nvme_ctrlr_configure_arbitration(struct nvme_controller *ctrlr)
{
	int burst;

	burst = -1;
	TUNABLE_INT_FETCH("hw.nvme.arb_burst", &burst);
	if (burst < -1 || burst > NVME_ARB_AB_NO_LIMIT) {
		nvme_printf(ctrlr, "invalid hw.nvme.arb_burst=%d specified\n",
		    burst);
		burst = -1;
	}

	if (burst == -1) {
		if (ctrlr->cdata.rab == 0 ||
		    (ctrlr->quirks & QUIRK_IGNORE_RAB) != 0)
			return;
		burst = min(ctrlr->cdata.rab, NVME_ARB_AB_NO_LIMIT);
	} else if ((ctrlr->quirks & QUIRK_IGNORE_RAB) != 0) {
		nvme_printf(ctrlr,
		    "forcing arbitration burst %d despite controller quirk\n",
		    burst);
	}

	nvme_ctrlr_cmd_set_arbitration(ctrlr, NVMEF(NVME_ARB_AB, burst),
	    nvme_ctrlr_arbitration_done, ctrlr);
}

static void
nvme_ctrlr_configure_int_coalescing(struct nvme_controller *ctrlr)
{
	ctrlr->int_coal_time = 0;
	TUNABLE_INT_FETCH("hw.nvme.int_coal_time",
	    &ctrlr->int_coal_time);

	ctrlr->int_coal_threshold = 0;
	TUNABLE_INT_FETCH("hw.nvme.int_coal_threshold",
	    &ctrlr->int_coal_threshold);

	nvme_ctrlr_cmd_set_interrupt_coalescing(ctrlr, ctrlr->int_coal_time,
	    ctrlr->int_coal_threshold, NULL, NULL);
}

static void
nvme_ctrlr_hmb_free(struct nvme_controller *ctrlr)
{
	struct nvme_hmb_chunk *hmbc;
	int i;

	if (ctrlr->hmb_desc_paddr) {
		bus_dmamap_unload(ctrlr->hmb_desc_tag, ctrlr->hmb_desc_map);
		bus_dmamem_free(ctrlr->hmb_desc_tag, ctrlr->hmb_desc_vaddr,
		    ctrlr->hmb_desc_map);
		ctrlr->hmb_desc_paddr = 0;
	}
	if (ctrlr->hmb_desc_tag) {
		bus_dma_tag_destroy(ctrlr->hmb_desc_tag);
		ctrlr->hmb_desc_tag = NULL;
	}
	for (i = 0; i < ctrlr->hmb_nchunks; i++) {
		hmbc = &ctrlr->hmb_chunks[i];
		bus_dmamap_unload(ctrlr->hmb_tag, hmbc->hmbc_map);
		bus_dmamem_free(ctrlr->hmb_tag, hmbc->hmbc_vaddr,
		    hmbc->hmbc_map);
	}
	ctrlr->hmb_nchunks = 0;
	if (ctrlr->hmb_tag) {
		bus_dma_tag_destroy(ctrlr->hmb_tag);
		ctrlr->hmb_tag = NULL;
	}
	if (ctrlr->hmb_chunks) {
		free(ctrlr->hmb_chunks, M_NVME);
		ctrlr->hmb_chunks = NULL;
	}
}

static void
nvme_ctrlr_hmb_alloc(struct nvme_controller *ctrlr)
{
	struct nvme_hmb_chunk *hmbc;
	size_t pref, min, minc, size;
	int err, i;
	uint64_t max;

	/* Limit HMB to 5% of RAM size per device by default. */
	max = (uint64_t)physmem * PAGE_SIZE / 20;
	TUNABLE_UINT64_FETCH("hw.nvme.hmb_max", &max);

	/*
	 * Units of Host Memory Buffer in the Identify info are always in terms
	 * of 4k units.
	 */
	min = (long long unsigned)ctrlr->cdata.hmmin * NVME_HMB_UNITS;
	if (max == 0 || max < min)
		return;
	pref = MIN((long long unsigned)ctrlr->cdata.hmpre * NVME_HMB_UNITS, max);
	minc = MAX(ctrlr->cdata.hmminds * NVME_HMB_UNITS, ctrlr->page_size);
	if (min > 0 && ctrlr->cdata.hmmaxd > 0)
		minc = MAX(minc, min / ctrlr->cdata.hmmaxd);
	ctrlr->hmb_chunk = pref;

again:
	/*
	 * However, the chunk sizes, number of chunks, and alignment of chunks
	 * are all based on the current MPS (ctrlr->page_size).
	 */
	ctrlr->hmb_chunk = roundup2(ctrlr->hmb_chunk, ctrlr->page_size);
	ctrlr->hmb_nchunks = howmany(pref, ctrlr->hmb_chunk);
	if (ctrlr->cdata.hmmaxd > 0 && ctrlr->hmb_nchunks > ctrlr->cdata.hmmaxd)
		ctrlr->hmb_nchunks = ctrlr->cdata.hmmaxd;
	ctrlr->hmb_chunks = malloc(sizeof(struct nvme_hmb_chunk) *
	    ctrlr->hmb_nchunks, M_NVME, M_WAITOK);
	err = bus_dma_tag_create(bus_get_dma_tag(ctrlr->dev),
	    ctrlr->page_size, 0, BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL, NULL,
	    ctrlr->hmb_chunk, 1, ctrlr->hmb_chunk, 0, NULL, NULL, &ctrlr->hmb_tag);
	if (err != 0) {
		nvme_printf(ctrlr, "HMB tag create failed %d\n", err);
		nvme_ctrlr_hmb_free(ctrlr);
		return;
	}

	for (i = 0; i < ctrlr->hmb_nchunks; i++) {
		hmbc = &ctrlr->hmb_chunks[i];
		if (bus_dmamem_alloc(ctrlr->hmb_tag,
		    (void **)&hmbc->hmbc_vaddr, BUS_DMA_NOWAIT,
		    &hmbc->hmbc_map)) {
			nvme_printf(ctrlr, "failed to alloc HMB\n");
			break;
		}
		if (bus_dmamap_load(ctrlr->hmb_tag, hmbc->hmbc_map,
		    hmbc->hmbc_vaddr, ctrlr->hmb_chunk, nvme_single_map,
		    &hmbc->hmbc_paddr, BUS_DMA_NOWAIT) != 0) {
			bus_dmamem_free(ctrlr->hmb_tag, hmbc->hmbc_vaddr,
			    hmbc->hmbc_map);
			nvme_printf(ctrlr, "failed to load HMB\n");
			break;
		}
		bus_dmamap_sync(ctrlr->hmb_tag, hmbc->hmbc_map,
		    BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE);
	}

	if (i < ctrlr->hmb_nchunks && i * ctrlr->hmb_chunk < min &&
	    ctrlr->hmb_chunk / 2 >= minc) {
		ctrlr->hmb_nchunks = i;
		nvme_ctrlr_hmb_free(ctrlr);
		ctrlr->hmb_chunk /= 2;
		goto again;
	}
	ctrlr->hmb_nchunks = i;
	if (ctrlr->hmb_nchunks * ctrlr->hmb_chunk < min) {
		nvme_ctrlr_hmb_free(ctrlr);
		return;
	}

	size = sizeof(struct nvme_hmb_desc) * ctrlr->hmb_nchunks;
	err = bus_dma_tag_create(bus_get_dma_tag(ctrlr->dev),
	    PAGE_SIZE, 0, BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL, NULL,
	    size, 1, size, 0, NULL, NULL, &ctrlr->hmb_desc_tag);
	if (err != 0) {
		nvme_printf(ctrlr, "HMB desc tag create failed %d\n", err);
		nvme_ctrlr_hmb_free(ctrlr);
		return;
	}
	if (bus_dmamem_alloc(ctrlr->hmb_desc_tag,
	    (void **)&ctrlr->hmb_desc_vaddr, BUS_DMA_WAITOK,
	    &ctrlr->hmb_desc_map)) {
		nvme_printf(ctrlr, "failed to alloc HMB desc\n");
		nvme_ctrlr_hmb_free(ctrlr);
		return;
	}
	if (bus_dmamap_load(ctrlr->hmb_desc_tag, ctrlr->hmb_desc_map,
	    ctrlr->hmb_desc_vaddr, size, nvme_single_map,
	    &ctrlr->hmb_desc_paddr, BUS_DMA_NOWAIT) != 0) {
		bus_dmamem_free(ctrlr->hmb_desc_tag, ctrlr->hmb_desc_vaddr,
		    ctrlr->hmb_desc_map);
		nvme_printf(ctrlr, "failed to load HMB desc\n");
		nvme_ctrlr_hmb_free(ctrlr);
		return;
	}

	for (i = 0; i < ctrlr->hmb_nchunks; i++) {
		memset(&ctrlr->hmb_desc_vaddr[i], 0,
		    sizeof(struct nvme_hmb_desc));
		ctrlr->hmb_desc_vaddr[i].addr =
		    htole64(ctrlr->hmb_chunks[i].hmbc_paddr);
		ctrlr->hmb_desc_vaddr[i].size = htole32(ctrlr->hmb_chunk / ctrlr->page_size);
	}
	bus_dmamap_sync(ctrlr->hmb_desc_tag, ctrlr->hmb_desc_map,
	    BUS_DMASYNC_PREWRITE);

	nvme_printf(ctrlr, "Allocated %lluMB host memory buffer\n",
	    (long long unsigned)ctrlr->hmb_nchunks * ctrlr->hmb_chunk
	    / 1024 / 1024);
}

static void
nvme_ctrlr_hmb_enable(struct nvme_controller *ctrlr, bool enable, bool memret)
{
	struct nvme_completion_poll_status	status;
	uint32_t cdw11;

	cdw11 = 0;
	if (enable)
		cdw11 |= 1;
	if (memret)
		cdw11 |= 2;
	status.done = 0;
	nvme_ctrlr_cmd_set_feature(ctrlr, 0, 0, NVME_FEAT_HOST_MEMORY_BUFFER,
	    cdw11, ctrlr->hmb_nchunks * ctrlr->hmb_chunk / ctrlr->page_size,
	    ctrlr->hmb_desc_paddr, ctrlr->hmb_desc_paddr >> 32,
	    ctrlr->hmb_nchunks, NULL, 0, nvme_completion_poll_cb, &status);
	nvme_completion_poll(&status);
	if (nvme_completion_is_error(&status.cpl))
		nvme_printf(ctrlr, "nvme_ctrlr_hmb_enable failed!\n");
}

static void
nvme_ctrlr_start(void *ctrlr_arg, bool resetting)
{
	struct nvme_controller *ctrlr = ctrlr_arg;
	uint32_t old_num_io_queues;
	int i;

	TSENTER();

	/*
	 * Only reset adminq here when we are restarting the
	 *  controller after a reset.  During initialization,
	 *  we have already submitted admin commands to get
	 *  the number of I/O queues supported, so cannot reset
	 *  the adminq again here.
	 */
	if (resetting) {
		nvme_qpair_reset(&ctrlr->adminq);
		nvme_admin_qpair_enable(&ctrlr->adminq);
	}

	if (ctrlr->ioq != NULL) {
		for (i = 0; i < ctrlr->num_io_queues; i++)
			nvme_qpair_reset(&ctrlr->ioq[i]);
	}

	/*
	 * If it was a reset on initialization command timeout, just
	 * return here, letting initialization code fail gracefully.
	 */
	if (resetting && !ctrlr->is_initialized)
		return;

	if (resetting && nvme_ctrlr_identify(ctrlr) != 0) {
		nvme_ctrlr_fail(ctrlr, false);
		return;
	}

	/*
	 * The number of qpairs are determined during controller initialization,
	 *  including using NVMe SET_FEATURES/NUMBER_OF_QUEUES to determine the
	 *  HW limit.  We call SET_FEATURES again here so that it gets called
	 *  after any reset for controllers that depend on the driver to
	 *  explicit specify how many queues it will use.  This value should
	 *  never change between resets, so panic if somehow that does happen.
	 */
	if (resetting) {
		old_num_io_queues = ctrlr->num_io_queues;
		if (nvme_ctrlr_set_num_qpairs(ctrlr) != 0) {
			nvme_ctrlr_fail(ctrlr, false);
			return;
		}

		if (old_num_io_queues != ctrlr->num_io_queues) {
			panic("num_io_queues changed from %u to %u",
			      old_num_io_queues, ctrlr->num_io_queues);
		}
	}

	if (ctrlr->cdata.hmpre > 0 && ctrlr->hmb_nchunks == 0) {
		nvme_ctrlr_hmb_alloc(ctrlr);
		if (ctrlr->hmb_nchunks > 0)
			nvme_ctrlr_hmb_enable(ctrlr, true, false);
	} else if (ctrlr->hmb_nchunks > 0)
		nvme_ctrlr_hmb_enable(ctrlr, true, true);

	if (nvme_ctrlr_create_qpairs(ctrlr) != 0) {
		nvme_ctrlr_fail(ctrlr, false);
		return;
	}

	if (nvme_ctrlr_construct_namespaces(ctrlr) != 0) {
		nvme_ctrlr_fail(ctrlr, false);
		return;
	}

	nvme_ctrlr_configure_aer(ctrlr);
	/* After a reset, the AERs are submitted once it is complete. */
	if (!resetting)
		nvme_ctrlr_submit_aers(ctrlr);
	nvme_ctrlr_configure_apst(ctrlr);
	nvme_ctrlr_configure_arbitration(ctrlr);
	nvme_ctrlr_configure_int_coalescing(ctrlr);
	nvme_ctrlr_configure_timestamp(ctrlr);

	for (i = 0; i < ctrlr->num_io_queues; i++)
		nvme_io_qpair_enable(&ctrlr->ioq[i]);
	TSEXIT();
}

void
nvme_ctrlr_start_config_hook(void *arg)
{
	struct nvme_controller *ctrlr = arg;

	TSENTER();

	if (nvme_ctrlr_hw_reset(ctrlr) != 0 || ctrlr->fail_on_reset != 0) {
		nvme_ctrlr_fail(ctrlr, true);
		config_intrhook_disestablish(&ctrlr->config_hook);
		return;
	}

	nvme_qpair_reset(&ctrlr->adminq);
	nvme_admin_qpair_enable(&ctrlr->adminq);

	if (nvme_ctrlr_identify(ctrlr) == 0 &&
	    nvme_ctrlr_set_num_qpairs(ctrlr) == 0 &&
	    nvme_ctrlr_construct_io_qpairs(ctrlr) == 0)
		nvme_ctrlr_start(ctrlr, false);
	else
		nvme_ctrlr_fail(ctrlr, false);

	nvme_sysctl_initialize_ctrlr(ctrlr);
	config_intrhook_disestablish(&ctrlr->config_hook);

	if (!ctrlr->is_failed) {
		device_t child;

		if (bootverbose &&
		    (ctrlr->quirks & QUIRK_APPLE_S3X_NS1_ONLY) != 0 &&
		    ctrlr->cdata.nn > nvme_ctrlr_num_namespaces(ctrlr))
			nvme_printf(ctrlr,
			    "ignoring Apple-internal namespaces above NSID 1\n");

		if (!root_mounted() && nvme_ctrlr_timestamp_enabled(ctrlr))
			ctrlr->timestamp_tag = EVENTHANDLER_REGISTER(mountroot,
			    nvme_ctrlr_timestamp_mountroot, ctrlr,
			    EVENTHANDLER_PRI_ANY);

		ctrlr->is_initialized = true;
		child = device_add_child(ctrlr->dev, NULL, DEVICE_UNIT_ANY);
		device_set_ivars(child, ctrlr);
		bus_attach_children(ctrlr->dev);
		nvme_ctrlr_notify_ns_added(ctrlr, child);
	}
	TSEXIT();
}

static void
nvme_ctrlr_reset_task(void *arg, int pending)
{
	struct nvme_controller	*ctrlr = arg;
	bool			recovering;
	int			status;

	recovering = ctrlr->is_initialized && ctrlr->is_failed;
	nvme_ctrlr_devctl_log(ctrlr, "RESET", "event=\"start\"");
	status = nvme_ctrlr_hw_reset(ctrlr);
	if (status == 0) {
		nvme_ctrlr_devctl_log(ctrlr, "RESET", "event=\"success\"");
		if (recovering)
			ctrlr->is_failed = false;
		nvme_ctrlr_start(ctrlr, true);
		if (recovering && !ctrlr->is_failed)
			nvme_ctrlr_notify_ns_recovered(ctrlr);
	} else {
		nvme_ctrlr_devctl_log(ctrlr, "RESET", "event=\"timed_out\"");
		nvme_ctrlr_fail(ctrlr, true);
	}

	atomic_cmpset_32(&ctrlr->is_resetting, 1, 0);
	/*
	 * Submit AER requests now that reset is complete and they will work.
	 */
	if (status == 0 && ctrlr->is_initialized && !ctrlr->is_failed)
		nvme_ctrlr_submit_aers(ctrlr);
}

static void
nvme_ctrlr_aer_done(void *arg,  const struct nvme_completion *cpl)
{
	struct nvme_async_event_request	*aer = arg;

	mtx_lock(&aer->mtx);
	if (nvme_completion_is_error(cpl))
		aer->log_page_size = (uint32_t)-1;
	else
		aer->log_page_size = nvme_ctrlr_get_log_page_size(
		    aer->ctrlr, aer->log_page_id);
	wakeup(aer);
	mtx_unlock(&aer->mtx);
}

static void
nvme_ctrlr_aer_task(void *arg, int pending)
{
	struct nvme_async_event_request	*aer = arg;
	struct nvme_controller	*ctrlr = aer->ctrlr;
	uint32_t len;

	/*
	 * We're resetting, so just punt.
	 */
	if (ctrlr->is_resetting)
		return;

	if (!is_log_page_id_valid(aer->log_page_id)) {
		/*
		 * We don't fetch this log page, so pass the event on without
		 * it.  The AER is submitted again at out.
		 */
		nvme_notify_async(ctrlr, &aer->cpl, aer->log_page_id, NULL, 0);
		goto out;
	}

	nvme_ctrlr_devctl(ctrlr, "aen", "type=0x%x info=0x%x page=0x%x",
	    NVMEV(NVME_ASYNC_EVENT_TYPE, aer->cpl.cdw0),
	    NVMEV(NVME_ASYNC_EVENT_INFO, aer->cpl.cdw0), aer->log_page_id);

	aer->log_page_size = 0;
	len = nvme_ctrlr_get_log_page_size(aer->ctrlr, aer->log_page_id);
	if (nvme_ctrlr_cmd_get_log_page(aer->ctrlr, aer->log_page_id,
	    NVME_GLOBAL_NAMESPACE_TAG, aer->log_page_buffer, len,
	    nvme_ctrlr_aer_done, aer) == 0) {
		mtx_lock(&aer->mtx);
		while (aer->log_page_size == 0)
			mtx_sleep(aer, &aer->mtx, PRIBIO, "nvme_pt", 0);
		mtx_unlock(&aer->mtx);
	} else
		aer->log_page_size = (uint32_t)-1;

	if (aer->log_page_size == (uint32_t)-1) {
		/*
		 * If the log page fetch could not be sent or completed with
		 * an error, don't pass log page data to the consumers.
		 */
		nvme_notify_async(aer->ctrlr, &aer->cpl, aer->log_page_id,
		    NULL, 0);
		goto out;
	}

	/* Convert data to host endian */
	switch (aer->log_page_id) {
	case NVME_LOG_ERROR: {
		struct nvme_error_information_entry *err =
		    (struct nvme_error_information_entry *)aer->log_page_buffer;
		for (uint32_t i = 0; i < aer->log_page_size / sizeof(*err); i++)
			nvme_error_information_entry_swapbytes(err++);
		break;
	}
	case NVME_LOG_HEALTH_INFORMATION:
		nvme_health_information_page_swapbytes(
			(struct nvme_health_information_page *)aer->log_page_buffer);
		break;
	case NVME_LOG_CHANGED_NAMESPACE:
		nvme_ns_list_swapbytes(
			(struct nvme_ns_list *)aer->log_page_buffer);
		break;
	case NVME_LOG_COMMAND_EFFECT:
		nvme_command_effects_page_swapbytes(
			(struct nvme_command_effects_page *)aer->log_page_buffer);
		break;
	case NVME_LOG_RES_NOTIFICATION:
		nvme_res_notification_page_swapbytes(
			(struct nvme_res_notification_page *)aer->log_page_buffer);
		break;
	case NVME_LOG_SANITIZE_STATUS:
		nvme_sanitize_status_page_swapbytes(
			(struct nvme_sanitize_status_page *)aer->log_page_buffer);
		break;
	default:
		break;
	}

	if (aer->log_page_id == NVME_LOG_HEALTH_INFORMATION) {
		struct nvme_health_information_page *health_info =
		    (struct nvme_health_information_page *)aer->log_page_buffer;

		/*
		 * Critical warnings reported through the SMART/health log page
		 * are persistent, so clear the associated bits in the async
		 * event config so that we do not receive repeated notifications
		 * for the same event.
		 */
		nvme_ctrlr_log_critical_warnings(aer->ctrlr,
		    health_info->critical_warning);
		aer->ctrlr->async_event_config &=
		    ~health_info->critical_warning;
		nvme_ctrlr_cmd_set_async_event_config(aer->ctrlr,
		    aer->ctrlr->async_event_config, NULL, NULL);
	} else if (aer->log_page_id == NVME_LOG_CHANGED_NAMESPACE) {
		device_t *children;
		int n_children;
		struct nvme_ns_list *nsl;

		if (ctrlr->is_detaching || device_get_children(aer->ctrlr->dev,
		    &children, &n_children) != 0) {
			children = NULL;
			n_children = 0;
		}
		nsl = (struct nvme_ns_list *)aer->log_page_buffer;
		for (int i = 0; i < nitems(nsl->ns) && nsl->ns[i] != 0; i++) {
			if (!nvme_ctrlr_nsid_visible(ctrlr, nsl->ns[i]))
				continue;
			/*
			 * I think we need to query the name space here and see
			 * if it went away, arrived, or changed in size and call
			 * the nuanced routine (after constructing or before
			 * destructing the namespace). XXX needs more work XXX.
			 */
			for (int j = 0; j < n_children; j++)
				NVME_NS_CHANGED(children[j], nsl->ns[i]);
		}
		if (nsl->ns[0] == 0 && ctrlr->quirks & QUIRK_EMPTY_NAMESPACE_CHANGED_LOG) {
			for (int i = 0; i < nvme_ctrlr_num_namespaces(ctrlr); i++)
				for (int j = 0; j < n_children; j++)
					NVME_NS_CHANGED(children[j], i + 1);
		}
		free(children, M_TEMP);
	}

	/*
	 * Pass the cpl data from the original async event completion, not the
	 * log page fetch.
	 */
	nvme_notify_async(aer->ctrlr, &aer->cpl, aer->log_page_id,
	    aer->log_page_buffer, aer->log_page_size);

	/*
	 * Repost another asynchronous event request to replace the one
	 *  that just completed.
	 */
out:
	nvme_ctrlr_construct_and_submit_aer(ctrlr, aer);
}

/*
 * Poll all the queues enabled on the device for completion.
 */
void
nvme_ctrlr_poll(struct nvme_controller *ctrlr)
{
	int i;

	nvme_qpair_process_completions(&ctrlr->adminq);

	for (i = 0; i < ctrlr->num_io_queues; i++)
		if (ctrlr->ioq && ctrlr->ioq[i].cpl)
			nvme_qpair_process_completions(&ctrlr->ioq[i]);
}

/*
 * Poll the single-vector interrupt case: num_io_queues will be 1 and
 * there's only a single vector. While we're polling, we mask further
 * interrupts in the controller.
 */
void
nvme_ctrlr_shared_handler(void *arg)
{
	struct nvme_controller *ctrlr = arg;

	/* INTMS/INTMC are undefined when configured for MSI-X. */
	if (!ctrlr->is_msix)
		nvme_mmio_write_4(ctrlr, intms, 1);
	nvme_ctrlr_poll(ctrlr);
	if (!ctrlr->is_msix)
		nvme_mmio_write_4(ctrlr, intmc, 1);
}

#define NVME_MAX_PAGES  (int)(1024 / sizeof(vm_page_t))

static int
nvme_page_count(vm_offset_t start, size_t len)
{
	return atop(round_page(start + len) - trunc_page(start));
}

static int
nvme_user_ioctl_req(vm_offset_t addr, size_t len, bool is_read,
    vm_page_t **upages, int max_pages, int *npagesp, struct nvme_request **req,
    nvme_cb_fn_t cb_fn, void *cb_arg)
{
	vm_prot_t prot = VM_PROT_READ;
	int err, npages;
	vm_page_t *upages_us;

	upages_us = *upages;
	npages = nvme_page_count(addr, len);
	if (npages > atop(maxphys))
		return (EINVAL);
	if (npages > max_pages)
		upages_us = malloc(npages * sizeof(vm_page_t), M_NVME,
		    M_ZERO | M_WAITOK);

	if (is_read)
		prot |= VM_PROT_WRITE;	/* Device will write to host memory */
	err = vm_fault_hold_pages(&curproc->p_vmspace->vm_map,
	    addr, len, prot, upages_us, npages, npagesp);
	if (err != 0) {
		if (*upages != upages_us)
			free(upages_us, M_NVME);
		return (err);
	}
	*req = nvme_allocate_request_null(M_WAITOK, cb_fn, cb_arg);
	(*req)->payload = memdesc_vmpages(upages_us, len, addr & PAGE_MASK);
	(*req)->payload_valid = true;
	if (*upages != upages_us)
		*upages = upages_us;
	return (0);
}

static void
nvme_user_ioctl_free(vm_page_t *pages, int npage, bool freeit)
{
	vm_page_unhold_pages(pages, npage);
	if (freeit)
		free(pages, M_NVME);
}

static void
nvme_pt_done(void *arg, const struct nvme_completion *cpl)
{
	struct nvme_pt_command *pt = arg;
	struct mtx *mtx = pt->driver_lock;
	uint16_t status;

	bzero(&pt->cpl, sizeof(pt->cpl));
	pt->cpl.cdw0 = cpl->cdw0;

	status = cpl->status;
	status &= ~NVMEM(NVME_STATUS_P);
	pt->cpl.status = status;

	mtx_lock(mtx);
	pt->driver_lock = NULL;
	wakeup(pt);
	mtx_unlock(mtx);
}

int
nvme_ctrlr_passthrough_cmd(struct nvme_controller *ctrlr,
    struct nvme_pt_command *pt, uint32_t nsid, int is_user,
    int is_admin_cmd)
{
	struct nvme_request *req;
	struct mtx *mtx;
	int ret = 0;
	int npages = 0;
	vm_page_t upages_small[NVME_MAX_PAGES];
	vm_page_t *upages = upages_small;

	if (pt->len > 0) {
		if (pt->len > ctrlr->max_xfer_size) {
			nvme_printf(ctrlr,
			    "len (%d) exceeds max_xfer_size (%d)\n",
			    pt->len, ctrlr->max_xfer_size);
			return (EIO);
		}
		if (is_user) {
			ret = nvme_user_ioctl_req((vm_offset_t)pt->buf, pt->len,
			    pt->is_read, &upages, nitems(upages_small), &npages, &req,
			    nvme_pt_done, pt);
			if (ret != 0)
				return (ret);
		} else
			req = nvme_allocate_request_vaddr(pt->buf, pt->len,
			    M_WAITOK, nvme_pt_done, pt);
	} else
		req = nvme_allocate_request_null(M_WAITOK, nvme_pt_done, pt);

	/* Assume user space already converted to little-endian */
	req->cmd.opc = pt->cmd.opc;
	req->cmd.fuse = pt->cmd.fuse;
	req->cmd.rsvd2 = pt->cmd.rsvd2;
	req->cmd.rsvd3 = pt->cmd.rsvd3;
	req->cmd.cdw10 = pt->cmd.cdw10;
	req->cmd.cdw11 = pt->cmd.cdw11;
	req->cmd.cdw12 = pt->cmd.cdw12;
	req->cmd.cdw13 = pt->cmd.cdw13;
	req->cmd.cdw14 = pt->cmd.cdw14;
	req->cmd.cdw15 = pt->cmd.cdw15;

	req->cmd.nsid = htole32(nsid);

	mtx = mtx_pool_find(mtxpool_sleep, pt);
	pt->driver_lock = mtx;

	if (is_admin_cmd)
		nvme_ctrlr_submit_admin_request(ctrlr, req);
	else
		nvme_ctrlr_submit_io_request(ctrlr, req);

	mtx_lock(mtx);
	while (pt->driver_lock != NULL)
		mtx_sleep(pt, mtx, PRIBIO, "nvme_pt", 0);
	mtx_unlock(mtx);

	if (npages > 0)
		nvme_user_ioctl_free(upages, npages, upages != upages_small);

	return (ret);
}

static void
nvme_npc_done(void *arg, const struct nvme_completion *cpl)
{
	struct nvme_passthru_cmd *npc = arg;
	struct mtx *mtx = (void *)(uintptr_t)npc->metadata;

	npc->result = cpl->cdw0;	/* cpl in host order by now */
	mtx_lock(mtx);
	npc->metadata = 0;
	wakeup(npc);
	mtx_unlock(mtx);
}

/* XXX refactor? */

int
nvme_ctrlr_linux_passthru_cmd(struct nvme_controller *ctrlr,
    struct nvme_passthru_cmd *npc, uint32_t nsid, bool is_user, bool is_admin)
{
	struct nvme_request	*req;
	struct mtx		*mtx;
	int			ret = 0;
	int			npages = 0;
	vm_page_t		upages_small[NVME_MAX_PAGES];
	vm_page_t		*upages = upages_small;

	/*
	 * We don't support metadata.
	 */
	if (npc->metadata != 0 || npc->metadata_len != 0)
		return (EIO);

	if (npc->data_len > 0 && npc->addr != 0) {
		if (npc->data_len > ctrlr->max_xfer_size) {
			nvme_printf(ctrlr,
			    "data_len (%d) exceeds max_xfer_size (%d)\n",
			    npc->data_len, ctrlr->max_xfer_size);
			return (EIO);
		}
		if (is_user) {
			ret = nvme_user_ioctl_req(npc->addr, npc->data_len,
			    npc->opcode & 0x1, &upages, nitems(upages_small),
			    &npages, &req, nvme_npc_done, npc);
			if (ret != 0)
				return (ret);
		} else
			req = nvme_allocate_request_vaddr(
			    (void *)(uintptr_t)npc->addr, npc->data_len,
			    M_WAITOK, nvme_npc_done, npc);
	} else
		req = nvme_allocate_request_null(M_WAITOK, nvme_npc_done, npc);

	req->cmd.opc = npc->opcode;
	req->cmd.fuse = npc->flags;
	req->cmd.rsvd2 = htole32(npc->cdw2);
	req->cmd.rsvd3 = htole32(npc->cdw3);
	req->cmd.cdw10 = htole32(npc->cdw10);
	req->cmd.cdw11 = htole32(npc->cdw11);
	req->cmd.cdw12 = htole32(npc->cdw12);
	req->cmd.cdw13 = htole32(npc->cdw13);
	req->cmd.cdw14 = htole32(npc->cdw14);
	req->cmd.cdw15 = htole32(npc->cdw15);

	req->cmd.nsid = htole32(nsid);

	mtx = mtx_pool_find(mtxpool_sleep, npc);
	npc->metadata = (uintptr_t) mtx;

	req->timeout_ms = npc->timeout_ms;
	if (is_admin)
		nvme_ctrlr_submit_admin_request(ctrlr, req);
	else
		nvme_ctrlr_submit_io_request(ctrlr, req);

	mtx_lock(mtx);
	while (npc->metadata != 0)
		mtx_sleep(npc, mtx, PRIBIO, "nvme_npc", 0);
	mtx_unlock(mtx);

	if (npages > 0)
		nvme_user_ioctl_free(upages, npages, upages != upages_small);

	return (ret);
}

static int
nvme_ctrlr_ioctl(struct cdev *cdev, u_long cmd, caddr_t arg, int flag,
    struct thread *td)
{
	struct nvme_controller			*ctrlr;
	struct nvme_pt_command			*pt;

	ctrlr = cdev->si_drv1;

	switch (cmd) {
	case NVME_IOCTL_RESET: /* Linux compat */
	case NVME_RESET_CONTROLLER:
		nvme_ctrlr_reset(ctrlr);
		break;
	case NVME_PASSTHROUGH_CMD:
		pt = (struct nvme_pt_command *)arg;
		return (nvme_ctrlr_passthrough_cmd(ctrlr, pt, le32toh(pt->cmd.nsid),
		    1 /* is_user_buffer */, 1 /* is_admin_cmd */));
	case NVME_GET_NSID:
	{
		struct nvme_get_nsid *gnsid = (struct nvme_get_nsid *)arg;
		strlcpy(gnsid->cdev, device_get_nameunit(ctrlr->dev),
		    sizeof(gnsid->cdev));
		gnsid->nsid = 0;
		break;
	}
	case NVME_GET_MAX_XFER_SIZE:
		*(uint64_t *)arg = ctrlr->max_xfer_size;
		break;
	case NVME_GET_CONTROLLER_DATA:
		memcpy(arg, &ctrlr->cdata, sizeof(ctrlr->cdata));
		break;
	case DIOCGIDENT: {
		uint8_t *sn = arg;
		nvme_cdata_get_disk_ident(&ctrlr->cdata, sn);
		break;
	}
	/* Linux Compatible (see nvme_linux.h) */
	case NVME_IOCTL_ID:
		td->td_retval[0] = 0xfffffffful;
		return (0);

	case NVME_IOCTL_ADMIN_CMD:
	case NVME_IOCTL_IO_CMD: {
		struct nvme_passthru_cmd *npc = (struct nvme_passthru_cmd *)arg;

		return (nvme_ctrlr_linux_passthru_cmd(ctrlr, npc, npc->nsid, true,
		    cmd == NVME_IOCTL_ADMIN_CMD));
	}

	default:
		return (ENOTTY);
	}

	return (0);
}

static struct cdevsw nvme_ctrlr_cdevsw = {
	.d_version =	D_VERSION,
	.d_flags =	0,
	.d_ioctl =	nvme_ctrlr_ioctl
};

int
nvme_ctrlr_construct(struct nvme_controller *ctrlr, device_t dev)
{
	struct make_dev_args	md_args;
	uint32_t	cap_lo;
	uint32_t	cap_hi;
	uint32_t	crto, to, vs, pmrcap;
	int		status, timeout_period;

	ctrlr->dev = dev;
	ctrlr->io_sqes =
	    (ctrlr->quirks & QUIRK_APPLE_128_BYTE_SQES) != 0 ?
	    NVME_IOSQES_128 : NVME_IOSQES_64;

	mtx_init(&ctrlr->lock, "nvme ctrlr lock", NULL, MTX_DEF);
	if (bus_get_domain(dev, &ctrlr->domain) != 0)
		ctrlr->domain = 0;

	ctrlr->cap_lo = cap_lo = nvme_mmio_read_4(ctrlr, cap_lo);
	if (bootverbose) {
		device_printf(dev, "CapLo: 0x%08x: MQES %u%s%s%s%s, TO %u\n",
		    cap_lo, NVME_CAP_LO_MQES(cap_lo),
		    NVME_CAP_LO_CQR(cap_lo) ? ", CQR" : "",
		    NVME_CAP_LO_AMS(cap_lo) ? ", AMS" : "",
		    (NVME_CAP_LO_AMS(cap_lo) & 0x1) ? " WRRwUPC" : "",
		    (NVME_CAP_LO_AMS(cap_lo) & 0x2) ? " VS" : "",
		    NVME_CAP_LO_TO(cap_lo));
	}
	ctrlr->cap_hi = cap_hi = nvme_mmio_read_4(ctrlr, cap_hi);
	if (bootverbose) {
		device_printf(dev, "CapHi: 0x%08x: DSTRD %u%s, CSS %x%s, "
		    "CPS %x, MPSMIN %u, MPSMAX %u%s%s%s%s%s\n", cap_hi,
		    NVME_CAP_HI_DSTRD(cap_hi),
		    NVME_CAP_HI_NSSRS(cap_hi) ? ", NSSRS" : "",
		    NVME_CAP_HI_CSS(cap_hi),
		    NVME_CAP_HI_BPS(cap_hi) ? ", BPS" : "",
		    NVME_CAP_HI_CPS(cap_hi),
		    NVME_CAP_HI_MPSMIN(cap_hi),
		    NVME_CAP_HI_MPSMAX(cap_hi),
		    NVME_CAP_HI_PMRS(cap_hi) ? ", PMRS" : "",
		    NVME_CAP_HI_CMBS(cap_hi) ? ", CMBS" : "",
		    NVME_CAP_HI_NSSS(cap_hi) ? ", NSSS" : "",
		    NVME_CAP_HI_CRWMS(cap_hi) ? ", CRWMS" : "",
		    NVME_CAP_HI_CRIMS(cap_hi) ? ", CRIMS" : "");
	}
	if (bootverbose) {
		vs = nvme_mmio_read_4(ctrlr, vs);
		device_printf(dev, "Version: 0x%08x: %d.%d\n", vs,
		    NVME_MAJOR(vs), NVME_MINOR(vs));
	}
	if (bootverbose && NVME_CAP_HI_PMRS(cap_hi)) {
		pmrcap = nvme_mmio_read_4(ctrlr, pmrcap);
		device_printf(dev, "PMRCap: 0x%08x: BIR %u%s%s, PMRTU %u, "
		    "PMRWBM %x, PMRTO %u%s\n", pmrcap,
		    NVME_PMRCAP_BIR(pmrcap),
		    NVME_PMRCAP_RDS(pmrcap) ? ", RDS" : "",
		    NVME_PMRCAP_WDS(pmrcap) ? ", WDS" : "",
		    NVME_PMRCAP_PMRTU(pmrcap),
		    NVME_PMRCAP_PMRWBM(pmrcap),
		    NVME_PMRCAP_PMRTO(pmrcap),
		    NVME_PMRCAP_CMSS(pmrcap) ? ", CMSS" : "");
	}

	ctrlr->dstrd = NVME_CAP_HI_DSTRD(cap_hi) + 2;

	ctrlr->mps = NVME_CAP_HI_MPSMIN(cap_hi);
	ctrlr->page_size = 1 << (NVME_MPS_SHIFT + ctrlr->mps);

	/* Get ready timeout value from controller, in units of 500ms. */
	if (NVME_CAP_HI_CRWMS(cap_hi)) {
		crto = nvme_mmio_read_4(ctrlr, crto);
		to = max(NVME_CRTO_CRWMT(crto), NVME_CAP_LO_TO(cap_lo)) + 1;
	} else
		to = NVME_CAP_LO_TO(cap_lo) + 1;
	ctrlr->ready_timeout_in_ms = to * 500;

	timeout_period = NVME_ADMIN_TIMEOUT_PERIOD;
	TUNABLE_INT_FETCH("hw.nvme.admin_timeout_period", &timeout_period);
	timeout_period = min(timeout_period, NVME_MAX_TIMEOUT_PERIOD);
	timeout_period = max(timeout_period, NVME_MIN_TIMEOUT_PERIOD);
	ctrlr->admin_timeout_period = timeout_period;

	timeout_period = NVME_DEFAULT_TIMEOUT_PERIOD;
	TUNABLE_INT_FETCH("hw.nvme.timeout_period", &timeout_period);
	timeout_period = min(timeout_period, NVME_MAX_TIMEOUT_PERIOD);
	timeout_period = max(timeout_period, NVME_MIN_TIMEOUT_PERIOD);
	ctrlr->timeout_period = timeout_period;

	timeout_period = NVME_FORMAT_TIMEOUT_PERIOD;
	TUNABLE_INT_FETCH("hw.nvme.format_timeout_period", &timeout_period);
	timeout_period = min(timeout_period, NVME_MAX_FORMAT_TIMEOUT_PERIOD);
	timeout_period = max(timeout_period, NVME_MIN_TIMEOUT_PERIOD);
	ctrlr->format_timeout_period = timeout_period;

	nvme_retry_count = NVME_DEFAULT_RETRY_COUNT;
	TUNABLE_INT_FETCH("hw.nvme.retry_count", &nvme_retry_count);

	ctrlr->enable_aborts = 0;
	TUNABLE_INT_FETCH("hw.nvme.enable_aborts", &ctrlr->enable_aborts);

	ctrlr->alignment_splits = counter_u64_alloc(M_WAITOK);

	/* Cap transfers by the maximum addressable by page-sized PRP (4KB pages -> 2MB). */
	ctrlr->max_xfer_size = MIN(maxphys, (ctrlr->page_size / 8 * ctrlr->page_size));
	if (nvme_ctrlr_construct_admin_qpair(ctrlr) != 0)
		return (ENXIO);

	/*
	 * In single-vector mode the bus front end has allocated ctrlr->res.
	 * Install the shared handler only now that the admin queue it polls
	 * exists: an earlier interrupt finds a zeroed adminq that passes every
	 * check on the completion path and dereferences its NULL cpl.
	 */
	if (ctrlr->res != NULL) {
		status = bus_setup_intr(dev, ctrlr->res,
		    INTR_TYPE_MISC | INTR_MPSAFE, NULL,
		    nvme_ctrlr_shared_handler, ctrlr, &ctrlr->tag);
		if (status != 0) {
			nvme_printf(ctrlr,
			    "unable to setup shared interrupt\n");
			return (status);
		}
	}

	/*
	 * Create 2 threads for the taskqueue. The reset thread will block when
	 * it detects that the controller has failed until all I/O has been
	 * failed up the stack. The second thread is used for AER events, which
	 * can block, but only briefly for memory and log page fetching.
	 */
	ctrlr->taskqueue = taskqueue_create("nvme_taskq", M_WAITOK,
	    taskqueue_thread_enqueue, &ctrlr->taskqueue);
	taskqueue_start_threads(&ctrlr->taskqueue, 2, PI_DISK, "nvme taskq");

	ctrlr->is_resetting = 0;
	ctrlr->is_initialized = false;
	TASK_INIT(&ctrlr->reset_task, 0, nvme_ctrlr_reset_task, ctrlr);
	for (int i = 0; i < NVME_MAX_ASYNC_EVENTS; i++) {
		struct nvme_async_event_request *aer = &ctrlr->aer[i];

		TASK_INIT(&aer->task, 0, nvme_ctrlr_aer_task, aer);
		mtx_init(&aer->mtx, "AER mutex", NULL, MTX_DEF);
	}
	ctrlr->is_failed = false;

	make_dev_args_init(&md_args);
	md_args.mda_devsw = &nvme_ctrlr_cdevsw;
	md_args.mda_uid = UID_ROOT;
	md_args.mda_gid = GID_WHEEL;
	md_args.mda_mode = 0600;
	md_args.mda_unit = device_get_unit(dev);
	md_args.mda_si_drv1 = (void *)ctrlr;
	status = make_dev_s(&md_args, &ctrlr->cdev, "%s",
	    device_get_nameunit(dev));
	if (status != 0)
		return (ENXIO);

	return (0);
}

/*
 * Called on detach, or on error on attach. The nvme_controller won't be used
 * again once we return, so we have to tear everything down (so nothing
 * references this, no callbacks, etc), but don't need to reset all the state
 * since nvme_controller will be freed soon.
 */
void
nvme_ctrlr_destruct(struct nvme_controller *ctrlr, device_t dev)
{
	int	i;
	bool	gone;

	ctrlr->is_dying = true;

	if (ctrlr->timestamp_tag != NULL) {
		EVENTHANDLER_DEREGISTER(mountroot, ctrlr->timestamp_tag);
		ctrlr->timestamp_tag = NULL;
	}

	if (ctrlr->resource == NULL)
		goto nores;
	if (!mtx_initialized(&ctrlr->adminq.lock))
		goto noadminq;

	/*
	 * Check whether it is a hot unplug or a clean driver detach.  If device
	 * is not there any more, skip any shutdown commands.  Some hotplug
	 * bridges will return zeros instead of ff's when the device is
	 * departing, so ask the bridge if the device is gone. Some systems can
	 * remove the drive w/o the bridge knowing its gone (they don't really
	 * do hotplug), so failsafe with detecting all ff's (impossible with
	 * this hardware) as the device being gone.
	 */
	gone = bus_child_present(dev) == 0 ||
	    (nvme_mmio_read_4(ctrlr, csts) == NVME_GONE);
	if (gone)
		nvme_ctrlr_fail(ctrlr, true);
	else
		nvme_notify_fail(ctrlr);

	for (i = 0; i < NVME_MAX_NAMESPACES; i++)
		nvme_ns_destruct(&ctrlr->ns[i]);

	if (ctrlr->cdev)
		destroy_dev(ctrlr->cdev);

	if (ctrlr->is_initialized) {
		if (!gone) {
			if (ctrlr->hmb_nchunks > 0)
				nvme_ctrlr_hmb_enable(ctrlr, false, false);
			nvme_ctrlr_delete_qpairs(ctrlr);
		}
		nvme_ctrlr_hmb_free(ctrlr);
	}

	/*
	 * The commands above need the shared handler to complete, but it has
	 * to be gone before the queues it polls are freed.
	 */
	if (ctrlr->tag != NULL) {
		bus_teardown_intr(ctrlr->dev, ctrlr->res, ctrlr->tag);
		ctrlr->tag = NULL;
	}
	if (ctrlr->ioq != NULL) {
		for (i = 0; i < ctrlr->num_io_queues; i++)
			nvme_io_qpair_destroy(&ctrlr->ioq[i]);
		free(ctrlr->ioq, M_NVME);
	}
	nvme_admin_qpair_destroy(&ctrlr->adminq);

	/*
	 * Notify the controller of a shutdown, even though this is due to a
	 * driver unload, not a system shutdown (this path is not invoked uring
	 * shutdown).  This ensures the controller receives a shutdown
	 * notification in case the system is shutdown before reloading the
	 * driver. Some NVMe drives need this to flush their cache to stable
	 * media and consider it a safe shutdown in SMART stats.
	 */
	if (!gone) {
		nvme_ctrlr_shutdown(ctrlr);
		nvme_ctrlr_disable(ctrlr);
	}

noadminq:
	if (ctrlr->taskqueue) {
		taskqueue_free(ctrlr->taskqueue);
		for (int i = 0; i < NVME_MAX_ASYNC_EVENTS; i++) {
			struct nvme_async_event_request *aer = &ctrlr->aer[i];

			mtx_destroy(&aer->mtx);
		}
	}

	if (ctrlr->res)
		bus_release_resource(ctrlr->dev, SYS_RES_IRQ,
		    rman_get_rid(ctrlr->res), ctrlr->res);

	if (ctrlr->msix_table_resource != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY,
		    ctrlr->msix_table_resource_id, ctrlr->msix_table_resource);
	}

	if (ctrlr->msix_pba_resource != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY,
		    ctrlr->msix_pba_resource_id, ctrlr->msix_pba_resource);
	}

	bus_release_resource(dev, SYS_RES_MEMORY,
	    ctrlr->resource_id, ctrlr->resource);

nores:
	if (ctrlr->alignment_splits)
		counter_u64_free(ctrlr->alignment_splits);

	mtx_destroy(&ctrlr->lock);
}

void
nvme_ctrlr_shutdown(struct nvme_controller *ctrlr)
{
	sbintime_t	deadline;
	uint32_t	cc;
	uint32_t	csts;

	cc = nvme_mmio_read_4(ctrlr, cc);
	cc &= ~NVMEM(NVME_CC_REG_SHN);
	cc |= NVMEF(NVME_CC_REG_SHN, NVME_SHN_NORMAL);
	nvme_mmio_write_4(ctrlr, cc, cc);

	/*
	 * RTD3E is the controller's typical shutdown latency, not a limit,
	 * and a controller can take longer than it reports.  Use a timeout
	 * of at least 5 seconds, or RTD3E if that is longer.
	 */
	deadline = getsbinuptime() +
	    ustosbt(MAX(ctrlr->cdata.rtd3e, 5 * 1000 * 1000));
	while (1) {
		csts = nvme_mmio_read_4(ctrlr, csts);
		if (csts == NVME_GONE)		/* Hot unplug. */
			break;
		if (NVME_CSTS_GET_SHST(csts) == NVME_SHST_COMPLETE)
			break;
		if (getsbinuptime() > deadline) {
			nvme_printf(ctrlr, "shutdown timeout\n");
			break;
		}
		pause_sbt("nvmeshut", SBT_1MS, 0, C_PREL(1));

		/*
		 * The clock doesn't advance before the clocks start at boot, or
		 * while the scheduler is stopped after a panic, and pause_sbt()
		 * then only spins.  Move the deadline back by the time spent
		 * instead, so that the loop still ends.
		 */
		if ((cold && curthread == &thread0) || SCHEDULER_STOPPED())
			deadline -= SBT_1MS;
	}
}

void
nvme_ctrlr_submit_admin_request(struct nvme_controller *ctrlr,
    struct nvme_request *req)
{
	nvme_qpair_submit_request(&ctrlr->adminq, req);
}

void
nvme_ctrlr_submit_io_request(struct nvme_controller *ctrlr,
    struct nvme_request *req)
{
	struct nvme_qpair       *qpair;
	int32_t			ioq;

	ioq = req->ioq == NVME_IOQ_DEFAULT ? QP(ctrlr, curcpu) : req->ioq;
	qpair = &ctrlr->ioq[ioq];
	nvme_qpair_submit_request(qpair, req);
}

device_t
nvme_ctrlr_get_device(struct nvme_controller *ctrlr)
{
	return (ctrlr->dev);
}

const struct nvme_controller_data *
nvme_ctrlr_get_data(struct nvme_controller *ctrlr)
{
	return (&ctrlr->cdata);
}

int
nvme_ctrlr_suspend(struct nvme_controller *ctrlr)
{
	int to = hz;

	/*
	 * Can't touch failed controllers, so it's already suspended. User will
	 * need to do an explicit reset to bring it back, if that's even
	 * possible.
	 */
	if (ctrlr->is_failed)
		return (0);

	/*
	 * We don't want the reset taskqueue running, since it does similar
	 * things, so prevent it from running after we start. Wait for any reset
	 * that may have been started to complete. The reset process we follow
	 * will ensure that any new I/O will queue and be given to the hardware
	 * after we resume (though there should be none).
	 */
	while (atomic_cmpset_32(&ctrlr->is_resetting, 0, 1) == 0 && to-- > 0)
		pause("nvmesusp", 1);
	if (to <= 0) {
		nvme_printf(ctrlr,
		    "Competing reset task didn't finish. Try again later.\n");
		return (EWOULDBLOCK);
	}

	if (ctrlr->hmb_nchunks > 0)
		nvme_ctrlr_hmb_enable(ctrlr, false, false);

	/*
	 * Per Section 7.6.2 of NVMe spec 1.4, to properly suspend, we need to
	 * delete the hardware I/O queues, and then shutdown. This properly
	 * flushes any metadata the drive may have stored so it can survive
	 * having its power removed and prevents the unsafe shutdown count from
	 * incriminating. Once we delete the qpairs, we have to disable them
	 * before shutting down.
	 */
	nvme_ctrlr_delete_qpairs(ctrlr);
	nvme_ctrlr_disable_qpairs(ctrlr);
	nvme_ctrlr_shutdown(ctrlr);

	return (0);
}

int
nvme_ctrlr_resume(struct nvme_controller *ctrlr)
{
	/*
	 * Can't touch failed controllers, so nothing to do to resume.
	 */
	if (ctrlr->is_failed)
		return (0);

	if (nvme_ctrlr_hw_reset(ctrlr) != 0)
		goto fail;

	/*
	 * Now that we've reset the hardware, we can restart the controller. Any
	 * I/O that was pending is requeued. Any admin commands are aborted with
	 * an error. Once we've restarted, stop flagging the controller as being
	 * in the reset phase.
	 */
	nvme_ctrlr_start(ctrlr, true);
	(void)atomic_cmpset_32(&ctrlr->is_resetting, 1, 0);
	if (ctrlr->is_initialized && !ctrlr->is_failed)
		nvme_ctrlr_submit_aers(ctrlr);

	return (0);
fail:
	/*
	 * Since we can't bring the controller out of reset, announce and fail
	 * the controller. However, we have to return success for the resume
	 * itself, due to questionable APIs.
	 */
	nvme_printf(ctrlr, "Failed to reset on resume, failing.\n");
	nvme_ctrlr_fail(ctrlr, true);
	(void)atomic_cmpset_32(&ctrlr->is_resetting, 1, 0);
	return (0);
}
