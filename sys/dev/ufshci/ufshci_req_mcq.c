/*
 * Copyright (c) 2026, Samsung Electronics Co., Ltd.
 * Written by Jaeyoon Choi
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/domainset.h>
#include <sys/module.h>
#include <sys/smp.h>

#include "ufshci_private.h"
#include "ufshci_reg.h"

/*
 * Each hardware queue pairs a submission queue ring with a completion
 * queue ring. Both rings share one two-page DMA allocation. The SQ
 * ring starts at the first page and the CQ ring at the second page.
 */
int
ufshci_req_mcq_construct(struct ufshci_controller *ctrlr,
    struct ufshci_req_queue *req_queue, uint32_t num_entries,
    bool is_task_mgmt)
{
	struct ufshci_hw_queue *hwq;
	struct ufshci_tracker *tr;
	uint64_t queuemem_phys;
	uint8_t *queuemem;
	size_t alloc_size;
	uint32_t num_q, qid, i;
	uint8_t qcfgptr;
	int cpu, error;

	KASSERT(!is_task_mgmt,
	    ("Task management requests support only the single doorbell"));
	KASSERT(num_entries * sizeof(struct ufshci_utp_xfer_req_desc) <=
		ctrlr->page_size,
	    ("The submission queue ring must fit in one page"));

	req_queue->ctrlr = ctrlr;
	req_queue->is_task_mgmt = is_task_mgmt;
	req_queue->num_entries = num_entries;
	/*
	 * A CQ reads as empty when its head equals its tail, so it holds
	 * one completion fewer than its entries. Each request makes one.
	 */
	req_queue->num_trackers = num_entries - 1;
	/* Queue 0 is the admin queue. The I/O queues follow it. */
	num_q = ctrlr->num_io_queues + 1;

	req_queue->hwq = malloc(sizeof(struct ufshci_hw_queue) * num_q,
	    M_UFSHCI, M_ZERO | M_NOWAIT);
	if (req_queue->hwq == NULL)
		return (ENOMEM);

	/* Destroy walks every queue and skips the ones not reached. */
	req_queue->num_q = num_q;

	qcfgptr = UFSHCIV(UFSHCI_MCQCAP_REG_QCFGPTR, ctrlr->mcqcap);
	for (qid = 0; qid < req_queue->num_q; qid++) {
		hwq = &req_queue->hwq[qid];

		hwq->id = qid;
		hwq->qcfg = UFSHCI_MCQ_QCFG(qcfgptr, qid);
		hwq->num_entries = req_queue->num_entries;
		hwq->num_trackers = req_queue->num_trackers;
		hwq->ctrlr = ctrlr;
		hwq->req_queue = req_queue;
		hwq->domain = req_queue->domain;
		/*
		 * Run the watchdog on a CPU that submits to this queue.
		 * The callout needs a present CPU, and CPU ids can be
		 * sparse, so walk the present ones. The admin queue
		 * stays on the first CPU.
		 */
		hwq->cpu = CPU_FIRST();
		if (qid != UFSHCI_MCQ_ADMIN_Q) {
			CPU_FOREACH(cpu) {
				if (UFSHCI_QP(ctrlr, cpu) == qid - 1) {
					hwq->cpu = cpu;
					break;
				}
			}
		}

		mtx_init(&hwq->qlock, "ufshci mcq lock", NULL, MTX_DEF);
		mtx_init(&hwq->recovery_lock, "ufshci mcq recovery lock",
		    NULL, MTX_DEF);

		callout_init_mtx(&hwq->timer, &hwq->recovery_lock, 0);
		hwq->timer_armed = false;
		hwq->recovery_state = RECOVERY_WAITING;

		/*
		 * Allocate physical memory for the SQ and CQ rings.
		 * Note: The ring base addresses are restricted to
		 * 1024-byte alignment. Page alignment keeps the CQ ring
		 * page-aligned as well.
		 */
		alloc_size = 2 * ctrlr->page_size;
		error = bus_dma_tag_create(bus_get_dma_tag(ctrlr->dev),
		    ctrlr->page_size, 0, BUS_SPACE_MAXADDR,
		    BUS_SPACE_MAXADDR, NULL, NULL, alloc_size, 1, alloc_size,
		    0, NULL, NULL, &hwq->dma_tag_queue);
		if (error != 0) {
			ufshci_printf(ctrlr,
			    "queue ring tag create failed %d\n", error);
			goto out;
		}

		error = bus_dmamem_alloc(hwq->dma_tag_queue,
		    (void **)&queuemem, BUS_DMA_COHERENT | BUS_DMA_NOWAIT,
		    &hwq->queuemem_map);
		if (error != 0) {
			ufshci_printf(ctrlr,
			    "failed to allocate queue ring memory\n");
			goto out;
		}

		error = bus_dmamap_load(hwq->dma_tag_queue,
		    hwq->queuemem_map, queuemem, alloc_size,
		    ufshci_single_map, &queuemem_phys, 0);
		if (error != 0) {
			ufshci_printf(ctrlr,
			    "failed to load queue ring memory\n");
			bus_dmamem_free(hwq->dma_tag_queue, queuemem,
			    hwq->queuemem_map);
			goto out;
		}

		hwq->utrd = (struct ufshci_utp_xfer_req_desc *)queuemem;
		hwq->cqe = (struct ufshci_completion_queue_entry *)(queuemem +
		    ctrlr->page_size);
		hwq->req_queue_addr = queuemem_phys;
		hwq->cq_queue_addr = queuemem_phys + ctrlr->page_size;

		hwq->num_cmds = 0;
		hwq->num_intr_handler_calls = 0;
		hwq->num_retries = 0;
		hwq->num_failures = 0;

		hwq->sq_head = 0;
		hwq->sq_tail = 0;
		hwq->cq_head = 0;

		/* Allocate trackers */
		hwq->act_tr = malloc_domainset(
		    sizeof(struct ufshci_tracker *) * hwq->num_trackers,
		    M_UFSHCI, DOMAINSET_PREF(hwq->domain), M_ZERO | M_WAITOK);

		TAILQ_INIT(&hwq->free_tr);
		TAILQ_INIT(&hwq->outstanding_tr);
		STAILQ_INIT(&hwq->queued_req);

		for (i = 0; i < hwq->num_trackers; i++) {
			tr = malloc_domainset(sizeof(struct ufshci_tracker),
			    M_UFSHCI, DOMAINSET_PREF(hwq->domain),
			    M_ZERO | M_WAITOK);

			tr->req_queue = req_queue;
			tr->hwq = hwq;
			tr->slot_num = i;
			tr->slot_state = UFSHCI_SLOT_STATE_FREE;
			TAILQ_INSERT_HEAD(&hwq->free_tr, tr, tailq);

			hwq->act_tr[i] = tr;
		}

		error = ufshci_req_queue_cmd_desc_construct(hwq);
		if (error != 0) {
			ufshci_printf(ctrlr,
			    "failed to construct cmd descriptor memory\n");
			goto out;
		}
	}

	/*
	 * No queue register is programmed here. A host controller
	 * reset may clear the queue registers, so the enable path
	 * programs the ones the driver uses on each enable.
	 */
	return (0);
out:
	ufshci_req_mcq_destroy(ctrlr, req_queue);
	return (error);
}

void
ufshci_req_mcq_destroy(struct ufshci_controller *ctrlr,
    struct ufshci_req_queue *req_queue)
{
	struct ufshci_hw_queue *hwq;
	uint32_t qid, i;

	if (req_queue->hwq == NULL)
		return;

	for (qid = 0; qid < req_queue->num_q; qid++) {
		hwq = &req_queue->hwq[qid];

		/* Skip the queues a failed construct never reached. */
		if (!mtx_initialized(&hwq->recovery_lock))
			continue;

		/* Stop the watchdog before freeing what it reads. */
		mtx_lock(&hwq->recovery_lock);
		hwq->timer_armed = false;
		mtx_unlock(&hwq->recovery_lock);
		callout_drain(&hwq->timer);

		if (hwq->act_tr != NULL) {
			ufshci_req_queue_cmd_desc_destroy(hwq);

			for (i = 0; i < hwq->num_trackers; i++)
				free(hwq->act_tr[i], M_UFSHCI);

			free(hwq->act_tr, M_UFSHCI);
			hwq->act_tr = NULL;
		}

		if (hwq->utrd != NULL) {
			bus_dmamap_unload(hwq->dma_tag_queue,
			    hwq->queuemem_map);
			bus_dmamem_free(hwq->dma_tag_queue, hwq->utrd,
			    hwq->queuemem_map);
			hwq->utrd = NULL;
			hwq->cqe = NULL;
		}

		if (hwq->dma_tag_queue) {
			bus_dma_tag_destroy(hwq->dma_tag_queue);
			hwq->dma_tag_queue = NULL;
		}

		mtx_destroy(&hwq->recovery_lock);
		mtx_destroy(&hwq->qlock);
	}

	free(req_queue->hwq, M_UFSHCI);
	req_queue->hwq = NULL;
	req_queue->num_q = 0;
}

struct ufshci_hw_queue *
ufshci_req_mcq_get_hw_queue(struct ufshci_req_queue *req_queue, uint32_t qid)
{
	KASSERT(qid < req_queue->num_q, ("Invalid queue id"));
	return (&req_queue->hwq[qid]);
}

/*
 * Read the offset of a runtime register bank from the qcfg register at
 * 'reg'. Return 0 unless the bank is dword aligned, starts past the
 * standard registers, and fits in the register window.
 */
static uint32_t
ufshci_req_mcq_read_runtime_offset(struct ufshci_controller *ctrlr,
    uint32_t reg, uint32_t size)
{
	uint32_t off;

	off = ufshci_mmio_read_4_off(ctrlr, reg);
	if ((off & 3) != 0 || off < sizeof(struct ufshci_registers) ||
	    off > rman_get_size(ctrlr->resource) - size)
		return (0);
	return (off);
}

/* Read and check the offset of the runtime bank 'bank'. */
#define UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, qcfg, bank)             \
	ufshci_req_mcq_read_runtime_offset((ctrlr),              \
	    (qcfg) + offsetof(struct ufshci_mcq_qcfg_regs, bank), \
	    sizeof(struct ufshci_mcq_##bank##_regs))

/*
 * Check where the controller puts the queue registers before anything
 * is written through them. The driver does not program the runtime
 * offsets, so they must already be valid after a controller reset.
 * Select MCQ in CONFIG.QT first, as the offsets need not be valid before.
 */
int
ufshci_req_mcq_check_layout(struct ufshci_controller *ctrlr, uint32_t num_q)
{
	uint32_t qcfg, qid;
	uint8_t qcfgptr;

	qcfgptr = UFSHCIV(UFSHCI_MCQCAP_REG_QCFGPTR, ctrlr->mcqcap);

	/*
	 * QCFGPTR counts in units of 200h. A value of 0 or 1 puts the bank
	 * of queue 0 at 0h or 200h, inside the standard registers.
	 */
	if (UFSHCI_MCQ_QCFG(qcfgptr, 0) < sizeof(struct ufshci_registers)) {
		ufshci_printf(ctrlr,
		    "MCQ queue config pointer %u overlaps the standard "
		    "registers\n", qcfgptr);
		return (ENXIO);
	}
	/* The bank of the last queue must end inside the register window. */
	if (UFSHCI_MCQ_QCFG(qcfgptr, num_q - 1) + UFSHCI_MCQ_QCFG_SIZE >
	    rman_get_size(ctrlr->resource)) {
		ufshci_printf(ctrlr,
		    "MCQ queue config pointer %u does not fit the register "
		    "window\n", qcfgptr);
		return (ENXIO);
	}

	for (qid = 0; qid < num_q; qid++) {
		qcfg = UFSHCI_MCQ_QCFG(qcfgptr, qid);
		if (UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, qcfg, sqdao) == 0 ||
		    UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, qcfg, sqisao) == 0 ||
		    UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, qcfg, cqdao) == 0 ||
		    UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, qcfg, cqisao) == 0) {
			ufshci_printf(ctrlr,
			    "MCQ queue %u reports bad runtime register "
			    "offsets\n", qid);
			return (ENXIO);
		}
	}

	return (0);
}

/*
 * The SQ and CQ pointer registers hold byte offsets into their ring.
 * A value read from the controller is reduced to a slot in the ring.
 */
static inline uint32_t
ufshci_req_mcq_sq_slot(struct ufshci_hw_queue *hwq, uint32_t off)
{
	return ((off / sizeof(struct ufshci_utp_xfer_req_desc)) %
	    hwq->num_entries);
}

static inline uint32_t
ufshci_req_mcq_sq_off(uint32_t slot)
{
	return (slot * sizeof(struct ufshci_utp_xfer_req_desc));
}

static inline uint32_t
ufshci_req_mcq_cq_slot(struct ufshci_hw_queue *hwq, uint32_t off)
{
	return ((off / sizeof(struct ufshci_completion_queue_entry)) %
	    hwq->num_entries);
}

static inline uint32_t
ufshci_req_mcq_cq_off(uint32_t slot)
{
	return (slot * sizeof(struct ufshci_completion_queue_entry));
}

/*
 * The spec sets no limit on how long a ring takes to stop. Give up
 * after 10 ms, so a stuck controller cannot hold the enable path.
 */
#define UFSHCI_MCQ_RING_OFF_TIMEOUT_US 10000

/*
 * Turn off the SQ, then the CQ it points at. A ring may take the
 * controller a while to stop, so the host must poll each enable bit
 * until it reads 0 (UFSHCI 4.1, sections 5.9.4.1 and 5.9.5.1).
 */
static bool
ufshci_req_mcq_disable_rings(struct ufshci_hw_queue *hwq)
{
	int timeout;

	/* Clear SQEN to turn the SQ off. */
	ufshci_hwq_write_4(hwq, qcfg, sqattr, 0);
	for (timeout = UFSHCI_MCQ_RING_OFF_TIMEOUT_US / 10;
	    ufshci_hwq_read_4(hwq, qcfg, sqattr) &
	    UFSHCIM(UFSHCI_SQATTR_REG_SQEN); timeout--) {
		if (timeout == 0)
			return (false);
		DELAY(10);
	}

	/* Clear CQEN to turn the CQ off. */
	ufshci_hwq_write_4(hwq, qcfg, cqattr, 0);
	for (timeout = UFSHCI_MCQ_RING_OFF_TIMEOUT_US / 10;
	    ufshci_hwq_read_4(hwq, qcfg, cqattr) &
	    UFSHCIM(UFSHCI_CQATTR_REG_CQEN); timeout--) {
		if (timeout == 0)
			return (false);
		DELAY(10);
	}

	return (true);
}

static int
ufshci_req_mcq_enable_hwq(struct ufshci_controller *ctrlr,
    struct ufshci_hw_queue *hwq)
{
	uint32_t qid = hwq->id;
	uint32_t sqattr, cqattr, size;
	uint32_t sqdao, sqisao, cqdao, cqisao;
	uint32_t sqtp, cqtp, sq_off, cq_off;
	int error = 0;

	mtx_lock(&hwq->recovery_lock);
	mtx_lock(&hwq->qlock);

	/*
	 * Disable the queues first. The controller registers a queue
	 * when its enable bit rises from zero to one, so a re-enable
	 * must pass through zero to pick up the ring addresses again.
	 */
	if (!ufshci_req_mcq_disable_rings(hwq)) {
		ufshci_printf(ctrlr, "queue %u did not turn off\n", qid);
		error = ENXIO;
		goto out;
	}

	/*
	 * Program the ring addresses and sizes with the rings still off,
	 * so the pointers below are set on rings of their final size.
	 * SIZE is a 0's based value in dword units.
	 */
	ufshci_hwq_write_4(hwq, qcfg, cqlba, hwq->cq_queue_addr & 0xffffffff);
	ufshci_hwq_write_4(hwq, qcfg, cquba, hwq->cq_queue_addr >> 32);
	ufshci_hwq_write_4(hwq, qcfg, sqlba, hwq->req_queue_addr & 0xffffffff);
	ufshci_hwq_write_4(hwq, qcfg, squba, hwq->req_queue_addr >> 32);

	/* Write the CQ size while CQEN stays clear. */
	size = (hwq->num_entries *
	    sizeof(struct ufshci_completion_queue_entry) /
	    sizeof(uint32_t)) - 1;
	cqattr = UFSHCIF(UFSHCI_CQATTR_REG_SIZE, size);
	ufshci_hwq_write_4(hwq, qcfg, cqattr, cqattr);

	/* Write the SQ size and its CQ while SQEN stays clear. */
	size = (hwq->num_entries * sizeof(struct ufshci_utp_xfer_req_desc) /
	    sizeof(uint32_t)) - 1;
	sqattr = UFSHCIF(UFSHCI_SQATTR_REG_CQID, qid) |
	    UFSHCIF(UFSHCI_SQATTR_REG_SIZE, size);
	ufshci_hwq_write_4(hwq, qcfg, sqattr, sqattr);

	/* The controller reports where its runtime registers live. */
	sqdao = UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, hwq->qcfg, sqdao);
	sqisao = UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, hwq->qcfg, sqisao);
	cqdao = UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, hwq->qcfg, cqdao);
	cqisao = UFSHCI_MCQ_RUNTIME_OFFSET(ctrlr, hwq->qcfg, cqisao);
	if (sqdao == 0 || sqisao == 0 || cqdao == 0 || cqisao == 0) {
		/* Zero offsets mark a queue that has no registers to touch. */
		hwq->sqdao = hwq->sqisao = hwq->cqdao = hwq->cqisao = 0;
		ufshci_printf(ctrlr,
		    "queue %u reports bad runtime register offsets\n", qid);
		error = ENXIO;
		goto out;
	}
	hwq->sqdao = sqdao;
	hwq->sqisao = sqisao;
	hwq->cqdao = cqdao;
	hwq->cqisao = cqisao;

	/* Clear a stale completion interrupt and enable it. */
	ufshci_hwq_write_4(hwq, cqisao, cqis, UFSHCIM(UFSHCI_CQIS_REG_TEPS));
	ufshci_hwq_write_4(hwq, cqisao, cqie, UFSHCIM(UFSHCI_CQIE_REG_TEPE));

	/*
	 * The ring pointers have implementation specific values after a
	 * reset, and a ring that comes up with head != tail holds entries.
	 * SQHP is writable only while the SQ is off, so move each head onto
	 * its tail now. A tail is written only to align it, because QEMU
	 * cannot take an SQ tail write while the SQ is off.
	 */
	cqtp = ufshci_hwq_read_4(hwq, cqdao, cqtp);
	cq_off = ufshci_req_mcq_cq_off(ufshci_req_mcq_cq_slot(hwq, cqtp));
	if (cq_off != cqtp)
		ufshci_hwq_write_4(hwq, cqdao, cqtp, cq_off);
	ufshci_hwq_write_4(hwq, cqdao, cqhp, cq_off);

	sqtp = ufshci_hwq_read_4(hwq, sqdao, sqtp);
	sq_off = ufshci_req_mcq_sq_off(ufshci_req_mcq_sq_slot(hwq, sqtp));
	if (sq_off != sqtp)
		ufshci_hwq_write_4(hwq, sqdao, sqtp, sq_off);
	ufshci_hwq_write_4(hwq, sqdao, sqhp, sq_off);

	/*
	 * Enable the queues. The CQ must exist before the SQ that
	 * points at it.
	 */
	ufshci_hwq_write_4(hwq, qcfg, cqattr,
	    cqattr | UFSHCIM(UFSHCI_CQATTR_REG_CQEN));
	ufshci_hwq_write_4(hwq, qcfg, sqattr,
	    sqattr | UFSHCIM(UFSHCI_SQATTR_REG_SQEN));

	/* The queues must report themselves as enabled. */
	if (!(ufshci_hwq_read_4(hwq, qcfg, cqattr) &
		UFSHCIM(UFSHCI_CQATTR_REG_CQEN)) ||
	    !(ufshci_hwq_read_4(hwq, qcfg, sqattr) &
		UFSHCIM(UFSHCI_SQATTR_REG_SQEN))) {
		ufshci_printf(ctrlr, "queue %u did not come up\n", qid);
		error = ENXIO;
		goto out;
	}

	/*
	 * Start the driver state where the pointers now are. QEMU ignores
	 * SQHP writes, so move its SQ tail onto the head here, which it
	 * accepts only once the SQ is on.
	 */
	hwq->sq_head = hwq->sq_tail =
	    ufshci_req_mcq_sq_slot(hwq, ufshci_hwq_read_4(hwq, sqdao, sqhp));
	ufshci_hwq_write_4(hwq, sqdao, sqtp,
	    ufshci_req_mcq_sq_off(hwq->sq_tail));

	/* Move CQHP onto CQTP so the CQ starts empty. */
	hwq->cq_head =
	    ufshci_req_mcq_cq_slot(hwq, ufshci_hwq_read_4(hwq, cqdao, cqtp));
	ufshci_hwq_write_4(hwq, cqdao, cqhp,
	    ufshci_req_mcq_cq_off(hwq->cq_head));

	KASSERT(!ctrlr->is_failed, ("Enabling a failed hwq\n"));

	/* The queue is up and takes requests again. */
	hwq->recovery_state = RECOVERY_NONE;

out:
	mtx_unlock(&hwq->qlock);
	mtx_unlock(&hwq->recovery_lock);
	return (error);
}

int
ufshci_req_mcq_enable(struct ufshci_controller *ctrlr,
    struct ufshci_req_queue *req_queue)
{
	uint32_t config, mcqconfig;
	uint32_t max_active_cmds, qid;
	int error;

	/* Select the MCQ queue type. */
	config = ufshci_mmio_read_4(ctrlr, config);
	config |= UFSHCIM(UFSHCI_CONFIG_REG_QT);
	ufshci_mmio_write_4(ctrlr, config, config);

	/*
	 * Let the device hold as many active commands as the
	 * controller supports. Both fields are 0's based values.
	 */
	max_active_cmds = UFSHCIV(UFSHCI_CAP_REG_NUTRS, ctrlr->cap) + 1;
	mcqconfig = ufshci_mmio_read_4(ctrlr, mcqconfig);
	mcqconfig &= ~UFSHCIM(UFSHCI_MCQCONFIG_REG_MAC);
	mcqconfig |= UFSHCIF(UFSHCI_MCQCONFIG_REG_MAC, max_active_cmds - 1);
	ufshci_mmio_write_4(ctrlr, mcqconfig, mcqconfig);

	/* A bad layout would send the bank writes to other registers. */
	error = ufshci_req_mcq_check_layout(ctrlr, req_queue->num_q);
	if (error != 0)
		goto fail;

	for (qid = 0; qid < req_queue->num_q; qid++) {
		error = ufshci_req_mcq_enable_hwq(ctrlr, &req_queue->hwq[qid]);
		if (error != 0) {
			/*
			 * Put the queues that already came up back into
			 * recovery. Every reader of recovery_state, such as
			 * the watchdog, then treats them as down.
			 */
			while (qid-- > 0) {
				mtx_lock(&req_queue->hwq[qid].recovery_lock);
				req_queue->hwq[qid].recovery_state =
				    RECOVERY_WAITING;
				mtx_unlock(&req_queue->hwq[qid].recovery_lock);
			}
			goto fail;
		}
	}

	return (0);

fail:
	/* Without the single doorbell, the tunable cannot help. */
	if (ctrlr->is_single_db_supported)
		ufshci_printf(ctrlr, "MCQ setup failed, set "
		    "hw.ufshci.use_mcq=0 to use the single doorbell mode\n");
	else
		ufshci_printf(ctrlr, "MCQ setup failed\n");
	return (error);
}

void
ufshci_req_mcq_disable(struct ufshci_controller *ctrlr,
    struct ufshci_req_queue *req_queue)
{
	struct ufshci_hw_queue *hwq;
	struct ufshci_tracker *tr, *tr_temp;
	uint32_t qid;

	for (qid = 0; qid < req_queue->num_q; qid++) {
		hwq = &req_queue->hwq[qid];

		mtx_lock(&hwq->recovery_lock);
		mtx_lock(&hwq->qlock);

		/*
		 * Mark the queue down, and keep the watchdog from timing out
		 * its requests during the reset.
		 */
		hwq->recovery_state = RECOVERY_WAITING;
		TAILQ_FOREACH_SAFE(tr, &hwq->outstanding_tr, tailq, tr_temp) {
			tr->deadline = SBT_MAX;
		}

		mtx_unlock(&hwq->qlock);
		mtx_unlock(&hwq->recovery_lock);
	}
}
