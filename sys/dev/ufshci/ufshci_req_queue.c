/*-
 * Copyright (c) 2025, Samsung Electronics Co., Ltd.
 * Written by Jaeyoon Choi
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/conf.h>
#include <sys/domainset.h>
#include <sys/module.h>

#include <cam/scsi/scsi_all.h>

#include "sys/kassert.h"
#include "ufshci_private.h"

static void ufshci_req_queue_submit_tracker(struct ufshci_req_queue *req_queue,
    struct ufshci_tracker *tr, enum ufshci_data_direction data_direction);

static const struct ufshci_qops sdb_utmr_qops = {
	.construct = ufshci_req_sdb_construct,
	.destroy = ufshci_req_sdb_destroy,
	.get_hw_queue = ufshci_req_sdb_get_hw_queue,
	.enable = ufshci_req_sdb_enable,
	.disable = ufshci_req_sdb_disable,
	.reserve_slot = ufshci_req_sdb_reserve_slot,
	.ring_doorbell = ufshci_req_sdb_utmr_ring_doorbell,
	.is_completed = ufshci_req_sdb_utmr_is_completed,
	.clear_cpl_ntf = ufshci_req_sdb_utmr_clear_cpl_ntf,
	.process_cpl = ufshci_req_sdb_process_cpl,
	.get_inflight_io = ufshci_req_sdb_get_inflight_io,
};

static const struct ufshci_qops sdb_utr_qops = {
	.construct = ufshci_req_sdb_construct,
	.destroy = ufshci_req_sdb_destroy,
	.get_hw_queue = ufshci_req_sdb_get_hw_queue,
	.enable = ufshci_req_sdb_enable,
	.disable = ufshci_req_sdb_disable,
	.reserve_slot = ufshci_req_sdb_reserve_slot,
	.ring_doorbell = ufshci_req_sdb_utr_ring_doorbell,
	.is_completed = ufshci_req_sdb_utr_is_completed,
	.clear_cpl_ntf = ufshci_req_sdb_utr_clear_cpl_ntf,
	.clear_slot = ufshci_req_sdb_utr_clear_slot,
	.process_cpl = ufshci_req_sdb_process_cpl,
	.get_inflight_io = ufshci_req_sdb_get_inflight_io,
};

int
ufshci_utmr_req_queue_construct(struct ufshci_controller *ctrlr)
{
	struct ufshci_req_queue *req_queue;
	int error;

	/*
	 * UTP Task Management Request only supports Legacy Single Doorbell
	 * Queue.
	 */
	req_queue = &ctrlr->task_mgmt_req_queue;
	req_queue->queue_mode = UFSHCI_Q_MODE_SDB;
	req_queue->qops = sdb_utmr_qops;

	error = req_queue->qops.construct(ctrlr, req_queue, UFSHCI_UTRM_ENTRIES,
	    /*is_task_mgmt*/ true);

	return (error);
}

void
ufshci_utmr_req_queue_destroy(struct ufshci_controller *ctrlr)
{
	/* Attach may fail before the queue ops are set up. */
	if (ctrlr->task_mgmt_req_queue.qops.destroy == NULL)
		return;

	ctrlr->task_mgmt_req_queue.qops.destroy(ctrlr,
	    &ctrlr->task_mgmt_req_queue);
}

void
ufshci_utmr_req_queue_disable(struct ufshci_controller *ctrlr)
{
	ctrlr->task_mgmt_req_queue.qops.disable(ctrlr,
	    &ctrlr->task_mgmt_req_queue);
}

int
ufshci_utmr_req_queue_enable(struct ufshci_controller *ctrlr)
{
	return (ctrlr->task_mgmt_req_queue.qops.enable(ctrlr,
	    &ctrlr->task_mgmt_req_queue));
}

int
ufshci_utr_req_queue_construct(struct ufshci_controller *ctrlr)
{
	struct ufshci_req_queue *req_queue;
	int error;

	/*
	 * Currently, it does not support MCQ mode, so it should be set to SDB
	 * mode by default.
	 * TODO: Determine queue mode by checking Capability Registers
	 */
	req_queue = &ctrlr->transfer_req_queue;
	req_queue->queue_mode = UFSHCI_Q_MODE_SDB;
	req_queue->qops = sdb_utr_qops;

	error = req_queue->qops.construct(ctrlr, req_queue, UFSHCI_UTR_ENTRIES,
	    /*is_task_mgmt*/ false);

	return (error);
}

void
ufshci_utr_req_queue_destroy(struct ufshci_controller *ctrlr)
{
	/* Attach may fail before the queue ops are set up. */
	if (ctrlr->transfer_req_queue.qops.destroy == NULL)
		return;

	ctrlr->transfer_req_queue.qops.destroy(ctrlr,
	    &ctrlr->transfer_req_queue);
}

void
ufshci_utr_req_queue_disable(struct ufshci_controller *ctrlr)
{
	ctrlr->transfer_req_queue.qops.disable(ctrlr,
	    &ctrlr->transfer_req_queue);
}

int
ufshci_utr_req_queue_enable(struct ufshci_controller *ctrlr)
{
	return (ctrlr->transfer_req_queue.qops.enable(ctrlr,
	    &ctrlr->transfer_req_queue));
}

/* Let the held I/O go out, once the controller is ready for I/O. */
void
ufshci_req_queue_resume(struct ufshci_req_queue *req_queue)
{
	struct ufshci_hw_queue *hwq;
	uint32_t qid;

	for (qid = 0; qid < req_queue->num_q; qid++) {
		hwq = req_queue->qops.get_hw_queue(req_queue, qid);
		mtx_lock(&hwq->qlock);
		ufshci_req_queue_submit_queued(hwq);
		mtx_unlock(&hwq->qlock);
	}
}

/*
 * Stop the watchdog of every hardware queue. The trackers stay in
 * place, so a reset that is still running can finish with them.
 */
void
ufshci_req_queue_stop_watchdog(struct ufshci_req_queue *req_queue)
{
	struct ufshci_hw_queue *hwq;
	uint32_t qid;

	/* Attach may fail before the queue is set up. */
	if (req_queue->hwq == NULL)
		return;

	for (qid = 0; qid < req_queue->num_q; qid++) {
		hwq = req_queue->qops.get_hw_queue(req_queue, qid);

		/* Submits arm the timer under qlock. None can after this. */
		mtx_lock(&hwq->qlock);
		hwq->watchdog_stopped = true;
		mtx_unlock(&hwq->qlock);

		mtx_lock(&hwq->recovery_lock);
		hwq->timer_armed = false;
		mtx_unlock(&hwq->recovery_lock);
		callout_drain(&hwq->timer);
	}
}

static void
ufshci_ucd_map(void *arg, bus_dma_segment_t *seg, int nseg, int error)
{
	struct ufshci_hw_queue *hwq = arg;
	int i;

	if (error != 0) {
		printf("ufshci: Failed to map UCD, error = %d\n", error);
		return;
	}

	if (hwq->num_trackers != nseg) {
		printf(
		    "ufshci: Failed to map UCD, num_trackers = %d, nseg = %d\n",
		    hwq->num_trackers, nseg);
		return;
	}

	for (i = 0; i < nseg; i++) {
		hwq->ucd_bus_addr[i] = seg[i].ds_addr;
	}
}

int
ufshci_req_queue_cmd_desc_construct(struct ufshci_hw_queue *hwq)
{
	struct ufshci_controller *ctrlr = hwq->ctrlr;
	size_t ucd_allocsz, payload_allocsz;
	uint8_t *ucdmem;
	uint32_t i;
	int error;

	hwq->ucd_bus_addr = malloc(sizeof(bus_addr_t) * hwq->num_trackers,
	    M_UFSHCI, M_ZERO | M_NOWAIT);
	if (hwq->ucd_bus_addr == NULL)
		return (ENOMEM);

	/*
	 * ufshci_ucd_map() needs one segment per tracker, so do not round
	 * the descriptor area up to a page.
	 */
	ucd_allocsz = hwq->num_trackers * sizeof(struct ufshci_utp_cmd_desc);

	/*
	 * Each component must be page aligned, and individual PRP lists
	 * cannot cross a page boundary.
	 */
	payload_allocsz = hwq->num_trackers * ctrlr->max_xfer_size;

	/*
	 * Allocate physical memory for UTP Command Descriptor (UCD)
	 * Note: UFSHCI UCD format is restricted to 128-byte alignment.
	 */
	error = bus_dma_tag_create(bus_get_dma_tag(ctrlr->dev), 128, 0,
	    BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL, NULL, ucd_allocsz,
	    howmany(ucd_allocsz, sizeof(struct ufshci_utp_cmd_desc)),
	    sizeof(struct ufshci_utp_cmd_desc), 0, NULL, NULL,
	    &hwq->dma_tag_ucd);
	if (error != 0) {
		ufshci_printf(ctrlr, "request cmd desc tag create failed %d\n",
		    error);
		return (error);
	}

	error = bus_dmamem_alloc(hwq->dma_tag_ucd, (void **)&ucdmem,
	    BUS_DMA_COHERENT | BUS_DMA_NOWAIT, &hwq->ucdmem_map);
	if (error != 0) {
		ufshci_printf(ctrlr, "failed to allocate cmd desc memory\n");
		return (error);
	}

	error = bus_dmamap_load(hwq->dma_tag_ucd, hwq->ucdmem_map, ucdmem,
	    ucd_allocsz, ufshci_ucd_map, hwq, 0);
	if (error != 0) {
		ufshci_printf(ctrlr, "failed to load cmd desc memory\n");
		bus_dmamem_free(hwq->dma_tag_ucd, ucdmem, hwq->ucdmem_map);
		return (error);
	}

	hwq->ucd = (struct ufshci_utp_cmd_desc *)ucdmem;

	/*
	 * Allocate physical memory for PRDT
	 * Note: UFSHCI PRDT format is restricted to 8-byte alignment.
	 */
	error = bus_dma_tag_create(bus_get_dma_tag(ctrlr->dev), 8,
	    ctrlr->page_size, BUS_SPACE_MAXADDR, BUS_SPACE_MAXADDR, NULL,
	    NULL, payload_allocsz,
	    howmany(payload_allocsz, ctrlr->page_size) + 1, ctrlr->page_size,
	    0, NULL, NULL, &hwq->dma_tag_payload);
	if (error != 0) {
		ufshci_printf(ctrlr, "request prdt tag create failed %d\n",
		    error);
		return (error);
	}

	for (i = 0; i < hwq->num_trackers; i++) {
		error = bus_dmamap_create(hwq->dma_tag_payload, 0,
		    &hwq->act_tr[i]->payload_dma_map);
		if (error != 0) {
			ufshci_printf(ctrlr,
			    "request payload map create failed %d\n", error);
			return (error);
		}

		hwq->act_tr[i]->ucd = (struct ufshci_utp_cmd_desc *)ucdmem;
		hwq->act_tr[i]->ucd_bus_addr = hwq->ucd_bus_addr[i];

		ucdmem += sizeof(struct ufshci_utp_cmd_desc);
	}

	return (0);
}

void
ufshci_req_queue_cmd_desc_destroy(struct ufshci_hw_queue *hwq)
{
	struct ufshci_tracker *tr;
	uint32_t i;

	if (hwq->dma_tag_payload != NULL) {
		for (i = 0; i < hwq->num_trackers; i++) {
			tr = hwq->act_tr[i];
			if (tr->payload_dma_map != NULL)
				bus_dmamap_destroy(hwq->dma_tag_payload,
				    tr->payload_dma_map);
		}

		bus_dma_tag_destroy(hwq->dma_tag_payload);
		hwq->dma_tag_payload = NULL;
	}

	if (hwq->ucd) {
		bus_dmamap_unload(hwq->dma_tag_ucd, hwq->ucdmem_map);
		bus_dmamem_free(hwq->dma_tag_ucd, hwq->ucd, hwq->ucdmem_map);
		hwq->ucd = NULL;
	}

	if (hwq->dma_tag_ucd) {
		bus_dma_tag_destroy(hwq->dma_tag_ucd);
		hwq->dma_tag_ucd = NULL;
	}

	free(hwq->ucd_bus_addr, M_UFSHCI);
	hwq->ucd_bus_addr = NULL;
}

static bool
ufshci_req_queue_response_is_error(struct ufshci_req_queue *req_queue,
    uint8_t ocs, union ufshci_reponse_upiu *response)
{
	bool is_error = false;

	/* Check request descriptor */
	if (ocs != UFSHCI_DESC_SUCCESS) {
		ufshci_printf(req_queue->ctrlr, "Invalid OCS = 0x%x\n", ocs);
		is_error = true;
	}

	/*
	 * Check response UPIU header. A SCSI command that ends in CHECK
	 * CONDITION reports a target failure here, which is a normal
	 * answer rather than a driver problem. The status and the sense
	 * in that response say what happened, so do not log it.
	 */
	if (response->header.response != UFSHCI_RESPONSE_CODE_TARGET_SUCCESS) {
		if (response->header.trans_code !=
		    UFSHCI_UPIU_TRANSACTION_CODE_RESPONSE)
			ufshci_printf(req_queue->ctrlr,
			    "Function(0x%x) Invalid response code = 0x%x\n",
			    response->header.ext_iid_or_function,
			    response->header.response);
		is_error = true;
	}

	return (is_error);
}

static void
ufshci_req_queue_manual_complete_tracker(struct ufshci_tracker *tr, uint8_t ocs,
    uint8_t rc)
{
	struct ufshci_req_queue *req_queue = tr->req_queue;
	struct ufshci_hw_queue *hwq = tr->hwq;
	struct ufshci_upiu_header *resp_header;

	mtx_assert(&hwq->qlock, MA_NOTOWNED);

	/*
	 * Write the fake response where the completion path reads it.
	 */
	if (req_queue->is_task_mgmt) {
		resp_header = (struct ufshci_upiu_header *)
		    hwq->utmrd[tr->slot_num].response_upiu;
	} else {
		resp_header = (struct ufshci_upiu_header *)
		    tr->ucd->response_upiu;
	}
	tr->ocs = ocs;
	resp_header->response = rc;
	/*
	 * The hardware never wrote a response. Copy the task tag from
	 * the request so the completion checks pass.
	 */
	resp_header->task_tag = tr->req->request_upiu.header.task_tag;

	ufshci_req_queue_complete_tracker(tr);
}

/*
 * Complete a request that never got a tracker, so there is no
 * descriptor to write the response into. The caller must not hold
 * the queue lock, because the callback may submit a request.
 */
static void
ufshci_req_queue_manual_complete_request(struct ufshci_request *req,
    uint8_t ocs, uint8_t rc)
{
	struct ufshci_completion cpl;

	memset(&cpl, 0, sizeof(cpl));
	cpl.size = req->response_size;
	cpl.response_upiu.header.response = rc;
	cpl.ocs = ocs;

	if (req->cb_fn)
		req->cb_fn(req->cb_arg, &cpl, true);

	ufshci_free_request(req);
}

/*
 * Complete every tracker the reset claimed. The claim keeps the
 * completion scan away, so no tracker completes twice.
 */
void
ufshci_req_queue_complete_aborted_hwq(struct ufshci_hw_queue *hwq)
{
	struct ufshci_tracker *tr;
	uint32_t i;
	uint8_t ocs;

	mtx_lock(&hwq->qlock);

	for (i = 0; i < hwq->num_trackers; i++) {
		tr = hwq->act_tr[i];

		if (tr->slot_state != UFSHCI_SLOT_STATE_NEED_ERROR_HANDLING)
			continue;

		tr->slot_state = UFSHCI_SLOT_STATE_COMPLETING;
		/*
		 * A request whose abort failed or never went out takes a
		 * retry, so a command the device never answers ends in an
		 * error. TODO: With aborts off, a request that timed out is
		 * requeued without a retry, so it repeats timeout and reset
		 * forever.
		 */
		ocs = tr->abort_failed ? UFSHCI_DESC_INVALID :
		    UFSHCI_DESC_ABORTED;
		mtx_unlock(&hwq->qlock);
		ufshci_req_queue_manual_complete_tracker(tr, ocs,
		    UFSHCI_RESPONSE_CODE_GENERAL_FAILURE);
		mtx_lock(&hwq->qlock);
	}

	mtx_unlock(&hwq->qlock);
}

static void
ufshci_req_queue_fail_hwq(struct ufshci_hw_queue *hwq)
{
	struct ufshci_tracker *tr;
	struct ufshci_request *req;
	uint32_t i;

	if (!mtx_initialized(&hwq->qlock))
		return;

	mtx_lock(&hwq->qlock);

	for (i = 0; i < hwq->num_trackers; i++) {
		tr = hwq->act_tr[i];

		/*
		 * A slot in UFSHCI_SLOT_STATE_RESERVED is visible here
		 * only while its submit thread is failing a PRDT setup.
		 * That thread completes the request, so leave the slot
		 * alone. A reset that failed before it enabled the queue
		 * again leaves its claimed slots behind, and nothing
		 * else completes those.
		 */
		if (tr->slot_state != UFSHCI_SLOT_STATE_SCHEDULED &&
		    tr->slot_state != UFSHCI_SLOT_STATE_NEED_ERROR_HANDLING)
			continue;

		/*
		 * Claim the tracker under the lock. Every other walker
		 * skips a slot in this state, so the tracker cannot
		 * complete twice while the lock is dropped.
		 */
		tr->slot_state = UFSHCI_SLOT_STATE_COMPLETING;
		mtx_unlock(&hwq->qlock);
		ufshci_req_queue_manual_complete_tracker(tr,
		    UFSHCI_DESC_ABORTED,
		    UFSHCI_RESPONSE_CODE_GENERAL_FAILURE);
		mtx_lock(&hwq->qlock);
	}

	/* The held I/O never reached the hardware, so no slot to clear. */
	while ((req = STAILQ_FIRST(&hwq->queued_req)) != NULL) {
		STAILQ_REMOVE_HEAD(&hwq->queued_req, stailq);
		mtx_unlock(&hwq->qlock);
		ufshci_req_queue_manual_complete_request(req,
		    UFSHCI_DESC_ABORTED,
		    UFSHCI_RESPONSE_CODE_GENERAL_FAILURE);
		mtx_lock(&hwq->qlock);
	}

	mtx_unlock(&hwq->qlock);
}

/*
 * Put a tracker back on the free list and send the held I/O that waits
 * for one. The caller holds the queue lock.
 */
static void
ufshci_req_queue_free_tracker(struct ufshci_hw_queue *hwq,
    struct ufshci_tracker *tr)
{
	struct ufshci_controller *ctrlr = hwq->ctrlr;

	mtx_assert(&hwq->qlock, MA_OWNED);

	tr->slot_state = UFSHCI_SLOT_STATE_FREE;
	TAILQ_INSERT_HEAD(&hwq->free_tr, tr, tailq);

	if (ctrlr->io_ready && !ctrlr->is_failed)
		ufshci_req_queue_submit_queued(hwq);
}

void
ufshci_req_queue_fail(struct ufshci_controller *ctrlr __unused,
    struct ufshci_req_queue *req_queue)
{
	struct ufshci_hw_queue *hwq;
	uint32_t qid;

	for (qid = 0; qid < req_queue->num_q; qid++) {
		hwq = req_queue->qops.get_hw_queue(req_queue, qid);
		ufshci_req_queue_fail_hwq(hwq);
	}
}

void
ufshci_req_queue_complete_tracker(struct ufshci_tracker *tr)
{
	struct ufshci_req_queue *req_queue = tr->req_queue;
	struct ufshci_hw_queue *hwq = tr->hwq;
	struct ufshci_request *req = tr->req;
	struct ufshci_completion cpl;
	uint8_t ocs;
	bool retry, error, retriable;

	mtx_assert(&hwq->qlock, MA_NOTOWNED);

	/* Copy the response from the Request Descriptor or UTP Command
	 * Descriptor. */
	cpl.size = tr->response_size;
	if (req_queue->is_task_mgmt) {
		memcpy(&cpl.response_upiu,
		    (void *)hwq->utmrd[tr->slot_num].response_upiu, cpl.size);
	} else {
		bus_dmamap_sync(hwq->dma_tag_ucd, hwq->ucdmem_map,
		    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);

		memcpy(&cpl.response_upiu, (void *)tr->ucd->response_upiu,
		    cpl.size);
	}
	ocs = tr->ocs;

	cpl.ocs = ocs;

	error = ufshci_req_queue_response_is_error(req_queue, ocs,
	    &cpl.response_upiu);

	/* Retry for admin commands. A failed controller must not retry. */
	retriable = req->is_admin && !req_queue->ctrlr->is_failed;
	retry = error && retriable &&
	    req->retries < req_queue->ctrlr->retry_count;
	if (retry)
		hwq->num_retries++;
	if (error && req->retries >= req_queue->ctrlr->retry_count && retriable)
		hwq->num_failures++;

	KASSERT(tr->req, ("there is no request assigned to the tracker\n"));
	/*
	 * A request that the controller failed by itself carries no
	 * response, so its task tag is only checked on success.
	 */
	KASSERT(ocs != UFSHCI_DESC_SUCCESS ||
		cpl.response_upiu.header.task_tag ==
		req->request_upiu.header.task_tag,
	    ("response task_tag does not match request task_tag\n"));

	if (!retry && req->payload_valid) {
		bus_dmamap_sync(hwq->dma_tag_payload,
		    tr->payload_dma_map,
		    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);
	}

	mtx_lock(&hwq->qlock);

	/* Clear the UTRL Completion Notification register */
	req_queue->qops.clear_cpl_ntf(req_queue->ctrlr, tr);

	if (retry) {
		req->retries++;
		ufshci_req_queue_submit_tracker(req_queue, tr,
		    req->data_direction);
		mtx_unlock(&hwq->qlock);
		return;
	}

	if (req->payload_valid) {
		bus_dmamap_unload(hwq->dma_tag_payload,
		    tr->payload_dma_map);
	}

	/*
	 * Free the slot before the callback. CAM sends its next request
	 * from inside the callback, and with every slot in use that
	 * request needs this one.
	 */
	tr->req = NULL;
	TAILQ_REMOVE(&hwq->outstanding_tr, tr, tailq);

	/*
	 * An abort that is still out names this slot by its task tag, and
	 * its callback holds this tracker. Keep the slot until then.
	 */
	if (tr->abort_pending)
		tr->slot_state = UFSHCI_SLOT_STATE_ABORT_WAIT;
	else
		ufshci_req_queue_free_tracker(hwq, tr);

	mtx_unlock(&hwq->qlock);

	if (req->cb_fn)
		req->cb_fn(req->cb_arg, &cpl, error);
	ufshci_free_request(req);
}

bool
ufshci_req_queue_process_completions(struct ufshci_req_queue *req_queue)
{
	struct ufshci_hw_queue *hwq;
	uint32_t qid;
	bool done = false;

	for (qid = 0; qid < req_queue->num_q; qid++) {
		hwq = req_queue->qops.get_hw_queue(req_queue, qid);

		mtx_lock(&hwq->recovery_lock);
		done |= req_queue->qops.process_cpl(hwq);
		mtx_unlock(&hwq->recovery_lock);
	}

	return (done);
}

static void
ufshci_payload_map(void *arg, bus_dma_segment_t *seg, int nseg, int error)
{
	struct ufshci_tracker *tr = arg;
	struct ufshci_prdt_entry *prdt_entry;
	int i;

	/*
	 * If the mapping operation failed, return immediately. The caller
	 * is responsible for detecting the error status and failing the
	 * tracker manually.
	 */
	if (error != 0) {
		ufshci_printf(tr->req_queue->ctrlr,
		    "Failed to map payload %d\n", error);
		return;
	}

	prdt_entry = (struct ufshci_prdt_entry *)tr->ucd->prd_table;

	tr->prdt_entry_cnt = nseg;

	for (i = 0; i < nseg; i++) {
		prdt_entry->data_base_address = htole64(seg[i].ds_addr) &
		    0xffffffff;
		prdt_entry->data_base_address_upper = htole64(seg[i].ds_addr) >>
		    32;
		prdt_entry->data_byte_count = htole32(seg[i].ds_len - 1);

		++prdt_entry;
	}

	bus_dmamap_sync(tr->hwq->dma_tag_payload, tr->payload_dma_map,
	    BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE);
}

static int
ufshci_req_queue_prepare_prdt(struct ufshci_tracker *tr)
{
	struct ufshci_request *req = tr->req;
	struct ufshci_utp_cmd_desc *cmd_desc = tr->ucd;
	int error;

	tr->prdt_off = UFSHCI_UTP_XFER_REQ_SIZE + UFSHCI_UTP_XFER_RESP_SIZE;

	memset(cmd_desc->prd_table, 0, sizeof(cmd_desc->prd_table));

	/* Filling PRDT enrties with payload */
	error = bus_dmamap_load_mem(tr->hwq->dma_tag_payload,
	    tr->payload_dma_map, &req->payload, ufshci_payload_map, tr,
	    BUS_DMA_NOWAIT);
	if (error != 0) {
		/*
		 * The dmamap operation failed, so we manually fail the
		 *  tracker here with UFSHCI_DESC_INVALID_PRDT_ATTRIBUTES.
		 *
		 * ufshci_req_queue_manual_complete_tracker must not be called
		 *  with the req_queue lock held.
		 */
		ufshci_printf(tr->req_queue->ctrlr,
		    "bus_dmamap_load_mem returned with error:0x%x!\n", error);

		mtx_unlock(&tr->hwq->qlock);
		ufshci_req_queue_manual_complete_tracker(tr,
		    UFSHCI_DESC_INVALID_PRDT_ATTRIBUTES,
		    UFSHCI_RESPONSE_CODE_GENERAL_FAILURE);
		mtx_lock(&tr->hwq->qlock);
	}

	return (error);
}

static void
ufshci_req_queue_fill_utmr_descriptor(
    struct ufshci_utp_task_mgmt_req_desc *desc, struct ufshci_request *req)
{
	memset(desc, 0, sizeof(struct ufshci_utp_task_mgmt_req_desc));
	desc->interrupt = true;
	/* Set the initial value to Invalid. */
	desc->overall_command_status = UFSHCI_UTMR_OCS_INVALID;

	memcpy(desc->request_upiu, &req->request_upiu, req->request_size);
}

static void
ufshci_req_queue_fill_utr_descriptor(struct ufshci_utp_xfer_req_desc *desc,
    uint8_t data_direction, const uint64_t paddr, const uint16_t response_off,
    const uint16_t response_len, const uint16_t prdt_off,
    const uint16_t prdt_entry_cnt, const uint8_t total_ehs_length)
{
	uint8_t command_type;
	/* Value to convert bytes to dwords */
	const uint16_t dword_size = 4;

	/*
	 * Set command type to UFS storage.
	 * The UFS 4.1 spec only defines 'UFS Storage' as a command type.
	 */
	command_type = UFSHCI_COMMAND_TYPE_UFS_STORAGE;

	memset(desc, 0, sizeof(struct ufshci_utp_xfer_req_desc));
	desc->command_type = command_type;
	desc->data_direction = data_direction;
	desc->interrupt = true;
	desc->total_ehs_length = total_ehs_length;
	/* Set the initial value to Invalid. */
	desc->overall_command_status = UFSHCI_UTR_OCS_INVALID;
	desc->utp_command_descriptor_base_address = (uint32_t)(paddr &
	    0xffffffff);
	desc->utp_command_descriptor_base_address_upper = (uint32_t)(paddr >>
	    32);

	desc->response_upiu_offset = response_off / dword_size;
	desc->response_upiu_length = response_len / dword_size;
	desc->prdt_offset = prdt_off / dword_size;
	desc->prdt_length = prdt_entry_cnt;
}

static void
ufshci_req_queue_timeout_recovery(struct ufshci_controller *ctrlr,
    struct ufshci_hw_queue *hwq)
{
	/* TODO: Step 2. Logical unit reset */
	/* TODO: Step 3. Target device reset */
	/* TODO: Step 4. Bus reset */

	/*
	 * Step 5. All previous commands were timeout.
	 * Recovery failed, reset the host controller.
	 */
	mtx_assert(&hwq->recovery_lock, MA_OWNED);

	ufshci_printf(ctrlr,
	    "Recovery step 5: Resetting controller due to a timeout.\n");
	hwq->recovery_state = RECOVERY_WAITING;

	ufshci_ctrlr_reset(ctrlr);
}

static void
ufshci_abort_complete(void *arg, const struct ufshci_completion *status,
    bool error)
{
	struct ufshci_tracker *tr = arg;
	uint32_t output_param1;
	uint8_t task_tag;
	bool busy = false;

	/*
	 * We still need to check the active tracker array, to cover race where
	 * I/O timed out at same time controller was completing the I/O. An
	 * abort request always is on the Task Management Request queue, but
	 * affects either an Task Management Request or an I/O (UTRL) queue, so
	 * take the appropriate queue lock for the original command's queue,
	 * since we'll need it to avoid races with the completion code and to
	 * complete the command manually.
	 */
	mtx_lock(&tr->hwq->qlock);
	tr->abort_pending = false;

	/* The request completed while its abort was out. */
	if (tr->slot_state == UFSHCI_SLOT_STATE_ABORT_WAIT) {
		ufshci_req_queue_free_tracker(tr->hwq, tr);
		mtx_unlock(&tr->hwq->qlock);
		return;
	}

	/*
	 * A reset took the request while its abort was out, so the abort
	 * did not take it off the device either.
	 */
	if (error && tr->slot_state == UFSHCI_SLOT_STATE_NEED_ERROR_HANDLING)
		tr->abort_failed = true;

	/* Only a scheduled slot still waits on the controller. */
	if (tr->slot_state != UFSHCI_SLOT_STATE_SCHEDULED) {
		mtx_unlock(&tr->hwq->qlock);
		return;
	}

	/*
	 * The controller may have completed the request just before the
	 * abort reached the device. Complete it with its own status.
	 */
	if (tr->req_queue->qops.is_completed(tr->hwq->ctrlr, tr->slot_num)) {
		tr->slot_state = UFSHCI_SLOT_STATE_COMPLETING;
		mtx_unlock(&tr->hwq->qlock);
		bus_dmamap_sync(tr->hwq->dma_tag_queue, tr->hwq->queuemem_map,
		    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);
		ufshci_req_queue_complete_tracker(tr);
		return;
	}

	/* The service response means nothing if the abort itself failed. */
	output_param1 = be32toh(
	    status->response_upiu.task_mgmt_response_upiu.output_param1);
	if (!error &&
	    (output_param1 ==
		UFSHCI_TASK_MGMT_SERVICE_RESPONSE_FUNCTION_COMPLETE ||
	    output_param1 ==
		UFSHCI_TASK_MGMT_SERVICE_RESPONSE_FUNCTION_SUCCEEDED)) {
		/*
		 * The device dropped the request, so the controller will
		 * never complete it and keeps its doorbell bit set. Clear
		 * the slot, as the UFSHCI specification asks after a
		 * Function Complete. The queue lock keeps a reset from
		 * stopping the list meanwhile.
		 */
		if (tr->req_queue->qops.clear_slot != NULL &&
		    tr->req_queue->qops.clear_slot(tr->hwq->ctrlr, tr)) {
			/* Claim it, so no other path completes it as well. */
			tr->slot_state = UFSHCI_SLOT_STATE_COMPLETING;
			mtx_unlock(&tr->hwq->qlock);
			ufshci_printf(tr->hwq->ctrlr, "aborted task %u\n",
			    tr->req->request_upiu.header.task_tag);
			/* Not ABORTED, which the SIM requeues for free. */
			ufshci_req_queue_manual_complete_tracker(tr,
			    UFSHCI_DESC_INVALID,
			    UFSHCI_RESPONSE_CODE_GENERAL_FAILURE);
			return;
		}
		busy = true;
	}

	/*
	 * The controller may still work on the request, so leave it
	 * scheduled. The reset stops the controller before it completes
	 * the request.
	 */
	tr->abort_failed = true;
	/* The reset may complete the request once the lock is dropped. */
	task_tag = tr->req->request_upiu.header.task_tag;
	mtx_unlock(&tr->hwq->qlock);

	if (busy)
		ufshci_printf(tr->hwq->ctrlr, "could not clear task %u after "
		    "its abort, resetting the controller\n", task_tag);
	else
		ufshci_printf(tr->hwq->ctrlr,
		    "abort task request failed, resetting the controller\n");

	/*
	 * Perform recovery steps 2-5 under the recovery lock, as the
	 * watchdog does.
	 */
	mtx_lock(&tr->hwq->recovery_lock);
	ufshci_req_queue_timeout_recovery(tr->hwq->ctrlr, tr->hwq);
	mtx_unlock(&tr->hwq->recovery_lock);
}

static void
ufshci_req_queue_timeout(void *arg)
{
	struct ufshci_hw_queue *hwq = arg;
	struct ufshci_controller *ctrlr = hwq->ctrlr;
	struct ufshci_tracker *tr;
	sbintime_t now;
	bool idle = true;
	bool fast;

	mtx_assert(&hwq->recovery_lock, MA_OWNED);

	/*
	 * If the controller is failed, then stop polling. This ensures that any
	 * failure processing that races with the hwq timeout will fail safely.
	 */
	if (ctrlr->is_failed) {
		ufshci_printf(ctrlr,
		    "Failed controller, stopping watchdog timeout.\n");
		hwq->timer_armed = false;
		return;
	}

	/*
	 * Shutdown condition: timer_armed is cleared before callout_drain
	 * when the watchdog stops and when the hwq is destroyed. This
	 * routine might get called one last time then. Exit w/o setting a
	 * timeout.
	 */
	if (!hwq->timer_armed) {
		ufshci_printf(ctrlr,
		    "Timeout fired while the watchdog stopped\n");
		return;
	}

	switch (hwq->recovery_state) {
	case RECOVERY_NONE:
		/*
		 * See if there's any recovery needed. First, do a fast check to
		 * see if anything could have timed out. If not, then skip
		 * everything else.
		 */
		fast = false;
		mtx_lock(&hwq->qlock);
		now = getsbinuptime();
		TAILQ_FOREACH(tr, &hwq->outstanding_tr, tailq) {
			/*
			 * If the first real transaction is not in timeout, then
			 * we're done. Otherwise, we try recovery.
			 */
			idle = false;
			if (now <= tr->deadline)
				fast = true;
			break;
		}
		mtx_unlock(&hwq->qlock);
		if (idle || fast)
			break;

		/*
		 * There's a stale transaction at the start of the queue whose
		 * deadline has passed. Poll the competions as a last-ditch
		 * effort in case an interrupt has been missed.
		 */
		hwq->req_queue->qops.process_cpl(hwq);

		/*
		 * Now that we've run the ISR, re-rheck to see if there's any
		 * timed out commands and abort them or reset the card if so.
		 */
		mtx_lock(&hwq->qlock);
		idle = true;
		TAILQ_FOREACH(tr, &hwq->outstanding_tr, tailq) {
			/*
			 * If we know this tracker hasn't timed out, we also
			 * know all subsequent ones haven't timed out. The tr
			 * queue is in submission order and all normal commands
			 * in a queue have the same timeout (or the timeout was
			 * changed by the user, but we eventually timeout then).
			 */
			idle = false;
			if (now <= tr->deadline)
				break;

			/*
			 * The abort sent on an earlier pass is still out, it
			 * failed and the reset takes the request, or another
			 * path has claimed the slot to complete it.
			 */
			if (tr->abort_pending || tr->abort_failed ||
			    tr->slot_state != UFSHCI_SLOT_STATE_SCHEDULED)
				continue;

			/*
			 * Timeout recovery is performed in five steps. If
			 * recovery fails at any step, the process continues to
			 * the next one:
			 * next steps:
			 * Step 1. Abort task
			 * Step 2. Logical unit reset 	(TODO)
			 * Step 3. Target device reset 	(TODO)
			 * Step 4. Bus reset 		(TODO)
			 * Step 5. Host controller reset
			 *
			 * If the timeout occurred in the Task Management
			 * Request queue, ignore Step 1.
			 */
			if (ctrlr->enable_aborts &&
			    !hwq->req_queue->is_task_mgmt &&
			    tr->req->cb_fn != ufshci_abort_complete) {
				/*
				 * Step 1. Timeout expired, abort the task.
				 *
				 * This isn't an abort command, ask for a
				 * hardware abort. This goes to the Task
				 * Management Request queue which will reset the
				 * task if it times out.
				 */
				ufshci_printf(ctrlr,
				    "Recovery step 1: Timeout occurred. aborting the task(%d).\n",
				    tr->req->request_upiu.header.task_tag);
				tr->abort_pending = true;
				if (ufshci_ctrlr_cmd_send_task_mgmt_request(ctrlr,
					ufshci_abort_complete, tr,
					UFSHCI_TASK_MGMT_FUNCTION_ABORT_TASK,
					tr->req->request_upiu.header.lun,
					tr->req->request_upiu.header.task_tag,
					0) != 0) {
					tr->abort_pending = false;
					tr->abort_failed = true;
					ufshci_req_queue_timeout_recovery(ctrlr,
					    hwq);
					idle = false;
					break;
				}
			} else {
				/* Recovery Step 2-5 */
				ufshci_req_queue_timeout_recovery(ctrlr, hwq);
				idle = false;
				break;
			}
		}
		mtx_unlock(&hwq->qlock);
		break;

	case RECOVERY_WAITING:
		/*
		 * These messages aren't interesting while we're suspended. We
		 * put the queues into waiting state while suspending.
		 * Suspending takes a while, so we'll see these during that time
		 * and they aren't diagnostic. At other times, they indicate a
		 * problem that's worth complaining about.
		 */
		if (!device_is_suspended(ctrlr->dev))
			ufshci_printf(ctrlr, "Waiting for reset to complete\n");
		idle = false; /* We want to keep polling */
		break;
	}

	/*
	 * Rearm the timeout.
	 */
	if (!idle) {
		callout_schedule_sbt(&hwq->timer, SBT_1S / 2, SBT_1S / 2, 0);
	} else {
		hwq->timer_armed = false;
	}
}

static bool
ufshci_req_queue_debug_drop(struct ufshci_controller *ctrlr,
    struct ufshci_request *req)
{
	uint32_t *count;

	count = req->is_admin ? &ctrlr->debug_drop_admins :
	    &ctrlr->debug_drop_ios;
	if (*count == 0)
		return (false);
	(*count)--;
	return (true);
}

/*
 * Submit the tracker to the hardware.
 */
static void
ufshci_req_queue_submit_tracker(struct ufshci_req_queue *req_queue,
    struct ufshci_tracker *tr, enum ufshci_data_direction data_direction)
{
	struct ufshci_controller *ctrlr = req_queue->ctrlr;
	struct ufshci_request *req = tr->req;
	struct ufshci_hw_queue *hwq;
	uint64_t ucd_paddr;
	uint16_t request_len, response_off, response_len;
	uint8_t slot_num = tr->slot_num;
	int timeout;

	hwq = tr->hwq;

	mtx_assert(&hwq->qlock, MA_OWNED);

	if (req->cb_fn == ufshci_completion_poll_cb)
		timeout = 1;
	else
		timeout = ctrlr->timeout_period;
	tr->deadline = getsbinuptime() + timeout * SBT_1S;
	tr->abort_failed = false;
	if (!hwq->timer_armed && !hwq->watchdog_stopped) {
		hwq->timer_armed = true;
		/*
		 * It wakes up once every 0.5 seconds to check if the deadline
		 * has passed.
		 */
		callout_reset_sbt_on(&hwq->timer, SBT_1S / 2, SBT_1S / 2,
		    ufshci_req_queue_timeout, hwq, hwq->cpu, 0);
	}

	if (req_queue->is_task_mgmt) {
		/* Prepare UTP Task Management Request Descriptor. */
		ufshci_req_queue_fill_utmr_descriptor(&tr->hwq->utmrd[slot_num],
		    req);
	} else {
		KASSERT(req->request_size <= UFSHCI_UTP_XFER_REQ_SIZE &&
		    req->response_size <= UFSHCI_UTP_XFER_RESP_SIZE,
		    ("UPIU does not fit in the UTP command descriptor"));
		request_len = req->request_size;
		response_off = UFSHCI_UTP_XFER_REQ_SIZE;
		response_len = req->response_size;

		/* Prepare UTP Command Descriptor */
		memcpy(tr->ucd, &req->request_upiu, request_len);
		memset((uint8_t *)tr->ucd + response_off, 0, response_len);

		/*
		 * Prepare PRDT. If the payload could not be mapped, the
		 * tracker has already been completed and released by the
		 * manual completion path, so the descriptor must not be
		 * built and the doorbell must not be rung.
		 */
		if (req->payload_valid &&
		    ufshci_req_queue_prepare_prdt(tr) != 0)
			return;

		/* Prepare UTP Transfer Request Descriptor. */
		ucd_paddr = tr->ucd_bus_addr;
		ufshci_req_queue_fill_utr_descriptor(&tr->hwq->utrd[slot_num],
		    data_direction, ucd_paddr, response_off, response_len,
		    tr->prdt_off, tr->prdt_entry_cnt,
		    req->request_upiu.header.ehs_length);

		bus_dmamap_sync(hwq->dma_tag_ucd, hwq->ucdmem_map,
		    BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE);
	}

	bus_dmamap_sync(tr->hwq->dma_tag_queue, tr->hwq->queuemem_map,
	    BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE);

	tr->slot_state = UFSHCI_SLOT_STATE_SCHEDULED;

	/*
	 * Debug aid: leave the request for the watchdog to find. The
	 * aborts the watchdog then sends must go out, so the task
	 * management queue is never dropped.
	 */
	if (!req_queue->is_task_mgmt &&
	    __predict_false(ufshci_req_queue_debug_drop(ctrlr, req))) {
		ufshci_printf(ctrlr,
		    "debug: dropped the doorbell for task tag %u\n",
		    req->request_upiu.header.task_tag);
		return;
	}

	/* Ring the doorbell */
	req_queue->qops.ring_doorbell(ctrlr, tr);
}

static int
_ufshci_req_queue_submit_request(struct ufshci_req_queue *req_queue,
    struct ufshci_request *req, struct ufshci_hw_queue *hwq)
{
	struct ufshci_tracker *tr = NULL;
	int error;

	mtx_assert(&hwq->qlock, MA_OWNED);

	if (req_queue->ctrlr->is_failed)
		return (ENXIO);

	/*
	 * The controller is not ready for I/O: a reset was asked for, or
	 * the bring-up has not finished. Hold the I/O until it is. Admin
	 * and task management requests still go out, because the reset
	 * task waits on its own commands and the watchdog sends the aborts.
	 */
	if (!req->is_admin && !req_queue->is_task_mgmt &&
	    !req_queue->ctrlr->io_ready) {
		STAILQ_INSERT_TAIL(&hwq->queued_req, req, stailq);
		return (0);
	}

	/*
	 * EBUSY means that no tracker is free. CAM retries an I/O request,
	 * so do not log it. A full task management queue means that aborts
	 * piled up.
	 */
	error = req_queue->qops.reserve_slot(hwq, &tr, req->is_admin);
	if (error != 0) {
		if (req_queue->is_task_mgmt)
			ufshci_printf(req_queue->ctrlr,
			    "no free task management slot\n");
		return (error);
	}
	KASSERT(tr, ("There is no tracker allocated."));

	if (tr->slot_state == UFSHCI_SLOT_STATE_RESERVED ||
	    tr->slot_state == UFSHCI_SLOT_STATE_SCHEDULED)
		return (EBUSY);
	KASSERT(!tr->abort_pending, ("slot %u still has an abort out",
	    tr->slot_num));

	/* Set the task_tag value to slot_num for traceability. */
	req->request_upiu.header.task_tag = tr->slot_num;

	tr->slot_state = UFSHCI_SLOT_STATE_RESERVED;
	tr->response_size = req->response_size;
	tr->deadline = SBT_MAX;
	tr->req = req;

	TAILQ_REMOVE(&tr->hwq->free_tr, tr, tailq);
	TAILQ_INSERT_TAIL(&tr->hwq->outstanding_tr, tr, tailq);

	ufshci_req_queue_submit_tracker(req_queue, tr, req->data_direction);

	return (0);
}

/*
 * Send the held I/O in order, as far as the free slots go. The rest
 * waits for the next completion.
 */
void
ufshci_req_queue_submit_queued(struct ufshci_hw_queue *hwq)
{
	struct ufshci_req_queue *req_queue = hwq->req_queue;
	struct ufshci_request *req;
	struct ufshci_tracker *tr;

	mtx_assert(&hwq->qlock, MA_OWNED);

	while ((req = STAILQ_FIRST(&hwq->queued_req)) != NULL) {
		/*
		 * A reset can start while this runs. The submit would then put
		 * each request back at the tail, and this loop would never end.
		 */
		if (!req_queue->ctrlr->io_ready || req_queue->ctrlr->is_failed)
			break;
		/* Probe for an I/O slot first, so a full queue stays quiet. */
		if (req_queue->qops.reserve_slot(hwq, &tr, false) != 0)
			break;
		STAILQ_REMOVE_HEAD(&hwq->queued_req, stailq);
		if (_ufshci_req_queue_submit_request(req_queue, req,
		    hwq) != 0) {
			/* The failure path completes what is left here. */
			STAILQ_INSERT_HEAD(&hwq->queued_req, req, stailq);
			break;
		}
	}
}

/*
 * Pick the hardware queue that carries this request.
 * TODO: MCQs should use a separate Admin queue.
 */
static struct ufshci_hw_queue *
ufshci_req_queue_select_hwq(struct ufshci_req_queue *req_queue,
    struct ufshci_request *req __unused)
{
	return (req_queue->qops.get_hw_queue(req_queue, UFSHCI_SDB_Q));
}

int
ufshci_req_queue_submit_request(struct ufshci_req_queue *req_queue,
    struct ufshci_request *req)
{
	struct ufshci_hw_queue *hwq;
	uint32_t error;

	hwq = ufshci_req_queue_select_hwq(req_queue, req);
	KASSERT(hwq, ("There is no HW queue allocated."));

	mtx_lock(&hwq->qlock);
	error = _ufshci_req_queue_submit_request(req_queue, req, hwq);
	mtx_unlock(&hwq->qlock);

	return (error);
}
