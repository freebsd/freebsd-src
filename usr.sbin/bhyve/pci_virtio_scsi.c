/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2016 Jakub Klama <jceel@FreeBSD.org>.
 * Copyright (c) 2018 Marcelo Araujo <araujo@FreeBSD.org>.
 * Copyright (c) 2026 Hans Rosenfeld
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer
 *    in this position and unchanged.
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

#include <sys/param.h>
#include <sys/linker_set.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/time.h>
#include <sys/queue.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <assert.h>
#include <pthread.h>
#include <pthread_np.h>

#include "bhyverun.h"
#include "config.h"
#include "debug.h"
#include "pci_emul.h"
#include "virtio.h"
#include "iov.h"

#include "pci_virtio_scsi.h"

enum pci_vtscsi_walk {
	PCI_VTSCSI_WALK_CONTINUE = 0,
	PCI_VTSCSI_WALK_STOP,
};

typedef enum pci_vtscsi_walk pci_vtscsi_walk_t;
typedef pci_vtscsi_walk_t pci_vtscsi_walk_request_queue_cb_t(
    struct pci_vtscsi_queue *, struct pci_vtscsi_request *, void *);

static void pci_vtscsi_print_supported_backends(void);

static void *pci_vtscsi_proc(void *);
static void pci_vtscsi_reset(void *);
static void pci_vtscsi_neg_features(void *, uint64_t);
static int pci_vtscsi_cfgread(void *, int, int, uint32_t *);
static int pci_vtscsi_cfgwrite(void *, int, int, uint32_t);

static pci_vtscsi_walk_request_queue_cb_t pci_vtscsi_tmf_handle_abort_task;
static pci_vtscsi_walk_request_queue_cb_t pci_vtscsi_tmf_handle_abort_task_set;
static pci_vtscsi_walk_request_queue_cb_t pci_vtscsi_tmf_handle_clear_aca;
static pci_vtscsi_walk_request_queue_cb_t pci_vtscsi_tmf_handle_clear_task_set;
static pci_vtscsi_walk_request_queue_cb_t pci_vtscsi_tmf_handle_i_t_nexus_reset;
static pci_vtscsi_walk_request_queue_cb_t pci_vtscsi_tmf_handle_lun_reset;
static pci_vtscsi_walk_request_queue_cb_t pci_vtscsi_tmf_handle_query_task;
static pci_vtscsi_walk_request_queue_cb_t pci_vtscsi_tmf_handle_query_task_set;

static pci_vtscsi_walk_t pci_vtscsi_walk_request_queue(
    struct pci_vtscsi_queue *, pci_vtscsi_walk_request_queue_cb_t *, void *);

static void pci_vtscsi_tmf_handle(struct pci_vtscsi_softc *,
    struct pci_vtscsi_ctrl_tmf *);
static void pci_vtscsi_an_handle(struct pci_vtscsi_softc *,
    struct pci_vtscsi_ctrl_an *);
static void pci_vtscsi_control_handle(struct pci_vtscsi_softc *, void *,
    size_t);

static struct pci_vtscsi_request *pci_vtscsi_alloc_request(
    struct pci_vtscsi_softc *);
static void pci_vtscsi_free_request(struct pci_vtscsi_softc *,
    struct pci_vtscsi_request *);
static struct pci_vtscsi_request *pci_vtscsi_get_request(
    struct pci_vtscsi_req_queue *);
static void pci_vtscsi_put_request(struct pci_vtscsi_req_queue *,
    struct pci_vtscsi_request *);
static void pci_vtscsi_queue_request(struct pci_vtscsi_softc *,
    struct vqueue_info *);
static void pci_vtscsi_return_request(struct pci_vtscsi_queue *,
    struct pci_vtscsi_request *, int);
static int pci_vtscsi_request_handle(struct pci_vtscsi_softc *, int,
    struct pci_vtscsi_request *);

static void pci_vtscsi_controlq_notify(void *, struct vqueue_info *);
static void pci_vtscsi_eventq_notify(void *, struct vqueue_info *);
static void pci_vtscsi_requestq_notify(void *, struct vqueue_info *);

static int pci_vtscsi_add_target_config(nvlist_t *, const char *, int);
static int pci_vtscsi_init_queue(struct pci_vtscsi_softc *,
    struct pci_vtscsi_queue *, int);
static void pci_vtscsi_destroy_queue(struct pci_vtscsi_softc *,
    struct pci_vtscsi_queue *);
static int pci_vtscsi_init(struct pci_devinst *, nvlist_t *);

SET_DECLARE(pci_vtscsi_backend_set, struct pci_vtscsi_backend);

static struct virtio_consts vtscsi_vi_consts = {
	.vc_name =	"vtscsi",
	.vc_nvq =	VTSCSI_DEF_REQUESTQ + VIRTIO_SCSI_ADDL_Q,
	.vc_cfgsize =	sizeof(struct pci_vtscsi_config),
	.vc_reset =	pci_vtscsi_reset,
	.vc_cfgread =	pci_vtscsi_cfgread,
	.vc_cfgwrite =	pci_vtscsi_cfgwrite,
	.vc_apply_features = pci_vtscsi_neg_features,
	.vc_hv_caps =	VIRTIO_RING_F_INDIRECT_DESC,
};

static const struct pci_vtscsi_config vtscsi_config = {
	.num_queues = VTSCSI_DEF_REQUESTQ,
	/* Leave room for the request and the response. */
	.seg_max = VTSCSI_DEF_MAXSEG - VIRTIO_SCSI_HDR_SEG,
	.max_sectors = 0,
	.cmd_per_lun = 1,
	.event_info_size = sizeof(struct pci_vtscsi_event),
	.sense_size = 96,
	.cdb_size = 32,
	.max_channel = VIRTIO_SCSI_MAX_CHANNEL,
	.max_target = VIRTIO_SCSI_MAX_TARGET,
	.max_lun = VIRTIO_SCSI_MAX_LUN
};

int pci_vtscsi_debug = 0;


static void
pci_vtscsi_print_supported_backends(void)
{
	struct pci_vtscsi_backend **vbpp;

	if (SET_COUNT(pci_vtscsi_backend_set) == 0) {
		printf("No virtio-scsi backends available");
		return;
	}

	SET_FOREACH(vbpp, pci_vtscsi_backend_set) {
		struct pci_vtscsi_backend *vbp = *vbpp;
		printf("%s\n", vbp->vsb_name);
	}
}

static void *
pci_vtscsi_proc(void *arg)
{
	struct pci_vtscsi_worker *worker = (struct pci_vtscsi_worker *)arg;
	struct pci_vtscsi_queue *q = worker->vsw_queue;
	struct pci_vtscsi_softc *sc = q->vsq_sc;

	for (;;) {
		struct pci_vtscsi_request *req;
		uint8_t target;
		int iolen;
		int fd;

		pthread_mutex_lock(&q->vsq_rmtx);

		while (STAILQ_EMPTY(&q->vsq_requests) && !worker->vsw_exiting)
			pthread_cond_wait(&q->vsq_cv, &q->vsq_rmtx);

		if (worker->vsw_exiting) {
			pthread_mutex_unlock(&q->vsq_rmtx);
			return (NULL);
		}

		req = pci_vtscsi_get_request(&q->vsq_requests);
		pthread_mutex_unlock(&q->vsq_rmtx);

		target = pci_vtscsi_get_target(sc, req->vsr_cmd_rd->lun);
		fd = sc->vss_targets[target].vst_fd;

		DPRINTF("I/O request tgt %u, lun %d, data_niov_in %zu, "
		    "data_niov_out %zu", target,
		    pci_vtscsi_get_lun(sc, req->vsr_cmd_rd->lun),
		    req->vsr_data_niov_in, req->vsr_data_niov_out);

		iolen = pci_vtscsi_request_handle(sc, fd, req);

		pci_vtscsi_return_request(q, req, iolen);
	}
}

static void
pci_vtscsi_reset(void *vsc)
{
	struct pci_vtscsi_softc *sc;

	sc = vsc;

	DPRINTF("device reset requested");
	vi_reset_dev(&sc->vss_vs);

	/* initialize config structure */
	sc->vss_config = sc->vss_default_config;

	sc->vss_config.max_target = MAX(1, sc->vss_num_target) - 1;

	sc->vss_backend->vsb_reset(sc);
}

static void
pci_vtscsi_neg_features(void *vsc, uint64_t negotiated_features)
{
	struct pci_vtscsi_softc *sc = vsc;

	sc->vss_features = negotiated_features;
}

static int
pci_vtscsi_cfgread(void *vsc, int offset, int size, uint32_t *retval)
{
	struct pci_vtscsi_softc *sc = vsc;
	void *ptr;

	ptr = (uint8_t *)&sc->vss_config + offset;
	memcpy(retval, ptr, size);
	return (0);
}

static int
pci_vtscsi_cfgwrite(void *vsc __unused, int offset __unused, int size __unused,
    uint32_t val __unused)
{
	return (0);
}

/*
 * ABORT TASK: Abort the specifed task queued for this LUN.
 *
 * We can stop once we have found the specified task queued for this LUN.
 */
static pci_vtscsi_walk_t
pci_vtscsi_tmf_handle_abort_task(struct pci_vtscsi_queue *q,
    struct pci_vtscsi_request *req, void *arg)
{
	struct pci_vtscsi_ctrl_tmf *tmf = arg;

	assert(tmf->subtype == VIRTIO_SCSI_T_TMF_ABORT_TASK);

	if (pci_vtscsi_get_target(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_target(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	if (pci_vtscsi_get_lun(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_lun(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	if (tmf->id != req->vsr_cmd_rd->id)
		return (PCI_VTSCSI_WALK_CONTINUE);

	req->vsr_cmd_wr->response = VIRTIO_SCSI_S_ABORTED;
	STAILQ_REMOVE(&q->vsq_requests, req, pci_vtscsi_request, vsr_link);
	pci_vtscsi_return_request(q, req, 0);

	return (PCI_VTSCSI_WALK_STOP);
}

/*
 * ABORT TASK SET: Abort all tasks queued for this LUN.
 */
static pci_vtscsi_walk_t
pci_vtscsi_tmf_handle_abort_task_set(struct pci_vtscsi_queue *q,
    struct pci_vtscsi_request *req, void *arg)
{
	struct pci_vtscsi_ctrl_tmf *tmf = arg;

	assert(tmf->subtype == VIRTIO_SCSI_T_TMF_ABORT_TASK_SET);

	if (pci_vtscsi_get_target(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_target(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	if (pci_vtscsi_get_lun(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_lun(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	req->vsr_cmd_wr->response = VIRTIO_SCSI_S_ABORTED;
	STAILQ_REMOVE(&q->vsq_requests, req, pci_vtscsi_request, vsr_link);
	pci_vtscsi_return_request(q, req, 0);

	return (PCI_VTSCSI_WALK_CONTINUE);
}

/*
 * CLEAR ACA: Clear ACA (auto contingent allegiance) state.
 */
static pci_vtscsi_walk_t
pci_vtscsi_tmf_handle_clear_aca(struct pci_vtscsi_queue *q __unused,
    struct pci_vtscsi_request *req __unused, void *arg)
{
	struct pci_vtscsi_ctrl_tmf *tmf = arg;

	assert(tmf->subtype == VIRTIO_SCSI_T_TMF_CLEAR_ACA);

	/*
	 * We don't implement handling of NACA=1 in the CONTROL byte at all.
	 *
	 * Thus, we probably should start filtering NORMACA in INQUIRY and
	 * reject any command that sets NACA=1.
	 *
	 * In any case, there isn't anything we need to do with our queued
	 * requests, so stop right here.
	 */

	return (PCI_VTSCSI_WALK_STOP);
}

/*
 * CLEAR TASK SET: Clear all tasks queued for this LUN.
 *
 * All tasks in our queue were placed there by us, so there can be no other
 * I_T nexus involved. Hence, this is handled the same as ABORT TASK SET.
 */
static pci_vtscsi_walk_t
pci_vtscsi_tmf_handle_clear_task_set(struct pci_vtscsi_queue *q,
    struct pci_vtscsi_request *req, void *arg)
{
	struct pci_vtscsi_ctrl_tmf *tmf = arg;

	assert(tmf->subtype == VIRTIO_SCSI_T_TMF_CLEAR_TASK_SET);

	if (pci_vtscsi_get_target(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_target(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	if (pci_vtscsi_get_lun(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_lun(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	req->vsr_cmd_wr->response = VIRTIO_SCSI_S_ABORTED;
	STAILQ_REMOVE(&q->vsq_requests, req, pci_vtscsi_request, vsr_link);
	pci_vtscsi_return_request(q, req, 0);

	return (PCI_VTSCSI_WALK_CONTINUE);
}

/*
 * I_T NEXUS RESET: Abort all tasks queued for any LUN of this target.
 */
static pci_vtscsi_walk_t
pci_vtscsi_tmf_handle_i_t_nexus_reset(struct pci_vtscsi_queue *q,
    struct pci_vtscsi_request *req, void *arg)
{
	struct pci_vtscsi_ctrl_tmf *tmf = arg;

	assert(tmf->subtype == VIRTIO_SCSI_T_TMF_I_T_NEXUS_RESET);

	if (pci_vtscsi_get_target(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_target(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	/*
	 * T10 "06-026r4 SAM-4 TASK ABORTED status clarifications" indicates
	 * that we should actually return ABORTED here, but other documents
	 * such as the VirtIO spec suggest RESET.
	 */
	req->vsr_cmd_wr->response = VIRTIO_SCSI_S_RESET;
	STAILQ_REMOVE(&q->vsq_requests, req, pci_vtscsi_request, vsr_link);
	pci_vtscsi_return_request(q, req, 0);

	return (PCI_VTSCSI_WALK_CONTINUE);
}

/*
 * LOGICAL UNIT RESET: Abort all tasks queued for this LUN.
 */
static pci_vtscsi_walk_t
pci_vtscsi_tmf_handle_lun_reset(struct pci_vtscsi_queue *q,
    struct pci_vtscsi_request *req, void *arg)
{
	struct pci_vtscsi_ctrl_tmf *tmf = arg;

	assert(tmf->subtype == VIRTIO_SCSI_T_TMF_LOGICAL_UNIT_RESET);

	if (pci_vtscsi_get_target(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_target(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	if (pci_vtscsi_get_lun(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_lun(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	/*
	 * T10 "06-026r4 SAM-4 TASK ABORTED status clarifications" indicates
	 * that we should actually return ABORTED here, but other documents
	 * such as the VirtIO spec suggest RESET.
	 */
	req->vsr_cmd_wr->response = VIRTIO_SCSI_S_RESET;
	STAILQ_REMOVE(&q->vsq_requests, req, pci_vtscsi_request, vsr_link);
	pci_vtscsi_return_request(q, req, 0);

	return (PCI_VTSCSI_WALK_CONTINUE);
}

/*
 * QUERY TASK: Is the specified task present in this LUN?
 *
 * We can stop once we have found the specified task queued for this LUN.
 *
 * Note that this function may cause false negatives under the following
 * rare circumstances:
 * (1) the specified task is still in the virtqueue, not yet having been
 *     processed by pci_vtscsi_requestq_notify()
 * (2) the specified task was actively being processed by a worker thread
 *     but not yet processed by the backend by the time the QUERY TASK
 *     request was handled by the backend
 *
 * While a false negative may be confusing for a guest OS looking for the
 * state of an I/O request it sent, it is not considered a fatal error of
 * any kind and is easy to recover from. Also, in both of the above cases,
 * the QUERY TASK TMF request would need to overtake the I/O request in
 * question, which can only happen if the TMF request is sent immediately
 * after the I/O request. While it is technically perfectly fine for a
 * guest to do so, any normal use of QUERY TASK would involve a certain
 * delay before the TMF request is sent, giving the I/O request time to
 * be processed.
 */
static pci_vtscsi_walk_t
pci_vtscsi_tmf_handle_query_task(struct pci_vtscsi_queue *q,
    struct pci_vtscsi_request *req, void *arg)
{
	struct pci_vtscsi_ctrl_tmf *tmf = arg;

	assert(tmf->subtype == VIRTIO_SCSI_T_TMF_QUERY_TASK);

	if (pci_vtscsi_get_target(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_target(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	if (pci_vtscsi_get_lun(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_lun(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	if (tmf->id != req->vsr_cmd_rd->id)
		return (PCI_VTSCSI_WALK_CONTINUE);

	tmf->response = VIRTIO_SCSI_S_FUNCTION_SUCCEEDED;
	return (PCI_VTSCSI_WALK_STOP);
}

/*
 * QUERY TASK SET: Are there any tasks present in this LUN?
 *
 * We can stop as soon as we've found at least one task queued for this LUN.
 */
static pci_vtscsi_walk_t
pci_vtscsi_tmf_handle_query_task_set(struct pci_vtscsi_queue *q,
    struct pci_vtscsi_request *req, void *arg)
{
	struct pci_vtscsi_ctrl_tmf *tmf = arg;

	assert(tmf->subtype == VIRTIO_SCSI_T_TMF_QUERY_TASK_SET);

	if (pci_vtscsi_get_target(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_target(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	if (pci_vtscsi_get_lun(q->vsq_sc, tmf->lun) !=
	    pci_vtscsi_get_lun(q->vsq_sc, req->vsr_cmd_rd->lun))
		return (PCI_VTSCSI_WALK_CONTINUE);

	tmf->response = VIRTIO_SCSI_S_FUNCTION_SUCCEEDED;
	return (PCI_VTSCSI_WALK_STOP);
}

static pci_vtscsi_walk_t
pci_vtscsi_walk_request_queue(struct pci_vtscsi_queue *q,
    pci_vtscsi_walk_request_queue_cb_t cb, void *arg)
{
	struct pci_vtscsi_request *req, *tmp;

	STAILQ_FOREACH_SAFE(req, &q->vsq_requests, vsr_link, tmp) {
		if (cb(q, req, arg) == PCI_VTSCSI_WALK_STOP)
			return (PCI_VTSCSI_WALK_STOP);
	}

	return (PCI_VTSCSI_WALK_CONTINUE);
}

static pci_vtscsi_walk_request_queue_cb_t *const pci_vtscsi_tmf_handler_cb[] = {
	pci_vtscsi_tmf_handle_abort_task,
	pci_vtscsi_tmf_handle_abort_task_set,
	pci_vtscsi_tmf_handle_clear_aca,
	pci_vtscsi_tmf_handle_clear_task_set,
	pci_vtscsi_tmf_handle_i_t_nexus_reset,
	pci_vtscsi_tmf_handle_lun_reset,
	pci_vtscsi_tmf_handle_query_task,
	pci_vtscsi_tmf_handle_query_task_set
};

static void
pci_vtscsi_tmf_handle(struct pci_vtscsi_softc *sc,
    struct pci_vtscsi_ctrl_tmf *tmf)
{
	uint8_t target;
	int fd;

	if (tmf->subtype > VIRTIO_SCSI_T_TMF_MAX_FUNC) {
		WPRINTF("pci_vtscsi_tmf_handle: invalid subtype %u",
		    tmf->subtype);
		tmf->response = VIRTIO_SCSI_S_FUNCTION_REJECTED;
		return;
	}

	if (pci_vtscsi_check_lun(sc, tmf->lun) == false) {
		DPRINTF("TMF request to invalid LUN %.2hhx%.2hhx-%.2hhx%.2hhx-"
		    "%.2hhx%.2hhx-%.2hhx%.2hhx", tmf->lun[0], tmf->lun[1],
		    tmf->lun[2], tmf->lun[3], tmf->lun[4], tmf->lun[5],
		    tmf->lun[6], tmf->lun[7]);

		tmf->response = VIRTIO_SCSI_S_BAD_TARGET;
		return;
	}

	target = pci_vtscsi_get_target(sc, tmf->lun);

	fd = sc->vss_targets[target].vst_fd;

	DPRINTF("TMF request tgt %d, lun %d, subtype %d, id %lu",
	    target, pci_vtscsi_get_lun(sc, tmf->lun), tmf->subtype, tmf->id);

	/*
	 * Lock out all the worker threads from processing any waiting requests
	 * while we're processing the TMF request. This also effectively blocks
	 * pci_vtscsi_requestq_notify() from adding any new requests to the
	 * request queue. This in turn means we will miss any I/O requests which
	 * may still be in the virtqueue.
	 *
	 * This does not prevent any requests currently being processed by the
	 * backend from being completed and returned, which we must guarantee to
	 * adhere to the ordering requirements for any TMF function which aborts
	 * tasks.
	 */
	for (uint32_t i = 0; i < sc->vss_config.num_queues; i++) {
		struct pci_vtscsi_queue *q = &sc->vss_queues[i];

		pthread_mutex_lock(&q->vsq_rmtx);
	}

	/*
	 * The backend may set response to FAILURE for the TMF request.
	 *
	 * The default response of all TMF functions is FUNCTION COMPLETE if
	 * there was no error, regardless of whether it actually succeeded or
	 * not. The two notable exceptions are QUERY TASK and QUERY TASK SET,
	 * which will explicitly return FUNCTION SUCCEEDED if the specified
	 * task or any task was active in the target/LUN, respectively.
	 *
	 * Thus, we will call the backend first. Only if the response we get is
	 * FUNCTION COMPLETE we'll continue processing the TMF function on our
	 * queues. Note that there's a slim chance that we're racing against a
	 * worker thread that is actively processing an I/O request, which may
	 * lead to our TMF request being processed by the backend before the
	 * same I/O request, in which case it won't be on any queue either.
	 */
	sc->vss_backend->vsb_tmf_hdl(sc, fd, tmf);

	if (tmf->response != VIRTIO_SCSI_S_FUNCTION_COMPLETE) {
		/*
		 * If this is either a FAILURE or FUNCTION REJECTED, we must
		 * not continue to process the TMF function on our queued
		 * requests.
		 *
		 * If it is FUNCTION SUCCEEDED, we do not need to process the
		 * TMF function on our queued requests.
		 *
		 * If it is anything else, log a warning, but handle it the
		 * same as above.
		 */
		if (tmf->response != VIRTIO_SCSI_S_FAILURE &&
		    tmf->response != VIRTIO_SCSI_S_FUNCTION_REJECTED &&
		    tmf->response != VIRTIO_SCSI_S_FUNCTION_SUCCEEDED) {
			WPRINTF("pci_vtscsi_tmf_hdl: unexpected response from "
			    "backend: %d", tmf->response);
		}
	} else {
		pci_vtscsi_walk_t ret = PCI_VTSCSI_WALK_CONTINUE;
		uint32_t i;

		for (i = 0; i < sc->vss_config.num_queues; i++) {
			struct pci_vtscsi_queue *q = &sc->vss_queues[i];

			ret = pci_vtscsi_walk_request_queue(q,
			    pci_vtscsi_tmf_handler_cb[tmf->subtype], tmf);

			if (ret == PCI_VTSCSI_WALK_STOP)
				break;
		}
	}

	/* Unlock the request queues before we return. */
	for (uint32_t i = 0; i < sc->vss_config.num_queues; i++) {
		struct pci_vtscsi_queue *q = &sc->vss_queues[i];

		pthread_mutex_unlock(&q->vsq_rmtx);
	}
}

static void
pci_vtscsi_an_handle(struct pci_vtscsi_softc *sc, struct pci_vtscsi_ctrl_an *an)
{
	int target;
	int fd;

	if (pci_vtscsi_check_lun(sc, an->lun) == false) {
		DPRINTF("AN request to invalid LUN %.2hhx%.2hhx-%.2hhx%.2hhx-"
		    "%.2hhx%.2hhx-%.2hhx%.2hhx", an->lun[0], an->lun[1],
		    an->lun[2], an->lun[3], an->lun[4], an->lun[5], an->lun[6],
		    an->lun[7]);
		an->response = VIRTIO_SCSI_S_BAD_TARGET;
		return;
	}

	target = pci_vtscsi_get_target(sc, an->lun);

	fd = sc->vss_targets[target].vst_fd;

	DPRINTF("AN request tgt %d, lun %d, event requested %x",
	    target, pci_vtscsi_get_lun(sc, an->lun), an->event_requested);

	sc->vss_backend->vsb_an_hdl(sc, fd, an);
}

static void
pci_vtscsi_control_handle(struct pci_vtscsi_softc *sc, void *buf,
    size_t bufsize)
{
	uint32_t type;

	if (bufsize < sizeof(uint32_t)) {
		WPRINTF("ignoring truncated control request");
		return;
	}

	type = *(uint32_t *)buf;

	if (type == VIRTIO_SCSI_T_TMF) {
		if (bufsize != sizeof(struct pci_vtscsi_ctrl_tmf)) {
			WPRINTF("ignoring TMF request with size %zu", bufsize);
			return;
		}

		pci_vtscsi_tmf_handle(sc, buf);
	} else if (type == VIRTIO_SCSI_T_AN_QUERY) {
		if (bufsize != sizeof(struct pci_vtscsi_ctrl_an)) {
			WPRINTF("ignoring AN request with size %zu", bufsize);
			return;
		}

		pci_vtscsi_an_handle(sc, buf);
	} else {
		WPRINTF("ignoring unknown control request type = %u", type);
	}
}

static struct pci_vtscsi_request *
pci_vtscsi_alloc_request(struct pci_vtscsi_softc *sc)
{
	struct pci_vtscsi_request *req;

	req = calloc(1, sizeof(struct pci_vtscsi_request));
	if (req == NULL)
		goto fail;

	req->vsr_iov = calloc(sc->vss_config.seg_max + VIRTIO_SCSI_HDR_SEG +
	    SPLIT_IOV_ADDL_IOV, sizeof(struct iovec));
	if (req->vsr_iov == NULL)
		goto fail;

	req->vsr_cmd_rd = calloc(1, VTSCSI_IN_HEADER_LEN(sc));
	if (req->vsr_cmd_rd == NULL)
		goto fail;
	req->vsr_cmd_wr = calloc(1, VTSCSI_OUT_HEADER_LEN(sc));
	if (req->vsr_cmd_wr == NULL)
		goto fail;

	req->vsr_backend = sc->vss_backend->vsb_req_alloc(sc);
	if (req->vsr_backend == NULL)
		goto fail;

	return (req);

fail:
	EPRINTLN("failed to allocate request: %s", strerror(errno));

	if (req != NULL)
		pci_vtscsi_free_request(sc, req);

	return (NULL);
}

static void
pci_vtscsi_free_request(struct pci_vtscsi_softc *sc,
    struct pci_vtscsi_request *req)
{
	if (req->vsr_backend != NULL)
		sc->vss_backend->vsb_req_free(req->vsr_backend);
	if (req->vsr_cmd_rd != NULL)
		free(req->vsr_cmd_rd);
	if (req->vsr_cmd_wr != NULL)
		free(req->vsr_cmd_wr);
	if (req->vsr_iov != NULL)
		free(req->vsr_iov);

	free(req);
}

static struct pci_vtscsi_request *
pci_vtscsi_get_request(struct pci_vtscsi_req_queue *req_queue)
{
	struct pci_vtscsi_request *req;

	assert(!STAILQ_EMPTY(req_queue));

	req = STAILQ_FIRST(req_queue);
	STAILQ_REMOVE_HEAD(req_queue, vsr_link);

	return (req);
}

static void
pci_vtscsi_put_request(struct pci_vtscsi_req_queue *req_queue,
    struct pci_vtscsi_request *req)
{
	STAILQ_INSERT_TAIL(req_queue, req, vsr_link);
}

static void
pci_vtscsi_queue_request(struct pci_vtscsi_softc *sc, struct vqueue_info *vq)
{
	struct pci_vtscsi_queue *q;
	struct pci_vtscsi_request *req;
	struct vi_req vireq;
	size_t res __maybe_unused;
	int n, numseg;

	q = &sc->vss_queues[vq->vq_num - VIRTIO_SCSI_ADDL_Q];

	pthread_mutex_lock(&q->vsq_fmtx);
	req = pci_vtscsi_get_request(&q->vsq_free_requests);
	assert(req != NULL);
	pthread_mutex_unlock(&q->vsq_fmtx);

	numseg = (int)(sc->vss_config.seg_max + VIRTIO_SCSI_HDR_SEG);

	n = vq_getchain(vq, req->vsr_iov, numseg, &vireq);
	assert(n >= 1 && n <= numseg);

	req->vsr_idx = vireq.idx;
	req->vsr_queue = q;
	req->vsr_iov_in = &req->vsr_iov[0];
	req->vsr_niov_in = vireq.readable;
	req->vsr_iov_out = &req->vsr_iov[vireq.readable];
	req->vsr_niov_out = vireq.writable;

	/*
	 * Make sure we got at least enough space for the VirtIO-SCSI
	 * command headers. If not, return this request immediately.
	 */
	if (check_iov_len(req->vsr_iov_out, req->vsr_niov_out,
	    VTSCSI_OUT_HEADER_LEN(q->vsq_sc)) == false) {
		WPRINTF("ignoring request with insufficient output");
		req->vsr_cmd_wr->response = VIRTIO_SCSI_S_FAILURE;
		pci_vtscsi_return_request(q, req, 1);
		return;
	}

	if (check_iov_len(req->vsr_iov_in, req->vsr_niov_in,
	    VTSCSI_IN_HEADER_LEN(q->vsq_sc)) == false) {
		WPRINTF("ignoring request with incomplete header");
		req->vsr_cmd_wr->response = VIRTIO_SCSI_S_FAILURE;
		pci_vtscsi_return_request(q, req, 1);
		return;
	}

	/*
	 * We have to split the iovec array into a header and data portion each
	 * for input and output.
	 *
	 * We need to start with the output section (at the end of iov) in case
	 * the iovec covering the final part of the output header needs to be
	 * split, in which case split_iov() will move all reamaining iovecs up
	 * by one to make room for a new iovec covering the first part of the
	 * output data portion.
	 */
	req->vsr_data_iov_out = split_iov(req->vsr_iov_out, &req->vsr_niov_out,
	    VTSCSI_OUT_HEADER_LEN(q->vsq_sc), &req->vsr_data_niov_out);

	/*
	 * Similarly, to not overwrite the first iovec of the output section,
	 * the 2nd call to split_iov() to split the input section must actually
	 * cover the entire iovec array (both input and the already split output
	 * sections).
	 */
	req->vsr_niov_in += req->vsr_niov_out + req->vsr_data_niov_out;

	req->vsr_data_iov_in = split_iov(req->vsr_iov_in, &req->vsr_niov_in,
	    VTSCSI_IN_HEADER_LEN(q->vsq_sc), &req->vsr_data_niov_in);

	/*
	 * And of course we now have to adjust data_niov_in accordingly.
	 */
	req->vsr_data_niov_in -= req->vsr_niov_out + req->vsr_data_niov_out;

	/*
	 * iov_to_buf() realloc()s the buffer given as 3rd argument to the
	 * total size of all iovecs it will be copying. Since we've just
	 * truncated it in split_iov(), we know that the size will be
	 * VTSCSI_IN_HEADER_LEN(q->vsq_sc).
	 *
	 * Since we pre-allocated req->vsr_cmd_rd to this size, the realloc()
	 * should never fail.
	 *
	 * This will have to change if we begin allowing config space writes
	 * to change sense size.
	 */
	res = iov_to_buf(req->vsr_iov_in, req->vsr_niov_in,
	    (void **)&req->vsr_cmd_rd);
	assert(res == VTSCSI_IN_HEADER_LEN(q->vsq_sc));

	/* Make sure this request addresses a valid LUN. */
	if (pci_vtscsi_check_lun(sc, req->vsr_cmd_rd->lun) == false) {
		DPRINTF("I/O request to invalid LUN "
		    "%.2hhx%.2hhx-%.2hhx%.2hhx-%.2hhx%.2hhx-%.2hhx%.2hhx",
		    req->vsr_cmd_rd->lun[0], req->vsr_cmd_rd->lun[1],
		    req->vsr_cmd_rd->lun[2], req->vsr_cmd_rd->lun[3],
		    req->vsr_cmd_rd->lun[4], req->vsr_cmd_rd->lun[5],
		    req->vsr_cmd_rd->lun[6], req->vsr_cmd_rd->lun[7]);
		req->vsr_cmd_wr->response = VIRTIO_SCSI_S_BAD_TARGET;
		pci_vtscsi_return_request(q, req, 1);
		return;
	}

	pthread_mutex_lock(&q->vsq_rmtx);
	pci_vtscsi_put_request(&q->vsq_requests, req);
	pthread_cond_signal(&q->vsq_cv);
	pthread_mutex_unlock(&q->vsq_rmtx);

	DPRINTF("request <idx=%d> enqueued", vireq.idx);
}

static void
pci_vtscsi_return_request(struct pci_vtscsi_queue *q,
    struct pci_vtscsi_request *req, int iolen)
{
	struct pci_vtscsi_softc *sc = q->vsq_sc;
	void *iov = req->vsr_iov;
	void *cmd_rd = req->vsr_cmd_rd;
	void *cmd_wr = req->vsr_cmd_wr;
	void *backend = req->vsr_backend;
	int idx = req->vsr_idx;

	DPRINTF("request <idx=%d> completed, response %d", idx,
	    req->vsr_cmd_wr->response);

	iolen += buf_to_iov(cmd_wr, VTSCSI_OUT_HEADER_LEN(q->vsq_sc),
	    req->vsr_iov_out, req->vsr_niov_out);

	sc->vss_backend->vsb_req_clear(backend);

	memset(iov, 0, sizeof(struct iovec) * (sc->vss_config.seg_max +
	    VIRTIO_SCSI_HDR_SEG + SPLIT_IOV_ADDL_IOV));
	memset(cmd_rd, 0, VTSCSI_IN_HEADER_LEN(q->vsq_sc));
	memset(cmd_wr, 0, VTSCSI_OUT_HEADER_LEN(q->vsq_sc));
	memset(req, 0, sizeof(struct pci_vtscsi_request));

	req->vsr_iov = iov;
	req->vsr_cmd_rd = cmd_rd;
	req->vsr_cmd_wr = cmd_wr;
	req->vsr_backend = backend;

	pthread_mutex_lock(&q->vsq_fmtx);
	pci_vtscsi_put_request(&q->vsq_free_requests, req);
	pthread_mutex_unlock(&q->vsq_fmtx);

	pthread_mutex_lock(&q->vsq_qmtx);
	vq_relchain(q->vsq_vq, idx, iolen);
	vq_endchains(q->vsq_vq, 0);
	pthread_mutex_unlock(&q->vsq_qmtx);
}

static int
pci_vtscsi_request_handle(struct pci_vtscsi_softc *sc, int fd,
    struct pci_vtscsi_request *req)
{
	return (sc->vss_backend->vsb_req_hdl(sc, fd, req));
}

static void
pci_vtscsi_controlq_notify(void *vsc, struct vqueue_info *vq)
{
	struct pci_vtscsi_softc *sc = vsc;
	int numseg = (int)(sc->vss_config.seg_max + VIRTIO_SCSI_HDR_SEG);
	struct iovec *iov = calloc(numseg, sizeof (struct iovec));
	struct vi_req req;
	void *buf = NULL;
	size_t bufsize, rdlen, wrlen;
	int n;

	while (vq_has_descs(vq)) {
		n = vq_getchain(vq, iov, numseg, &req);
		assert(n >= 1 && n <= numseg);

		bufsize = iov_to_buf(iov, n, &buf);
		pci_vtscsi_control_handle(sc, buf, bufsize);

		/*
		 * Copy back only the device-writable part of the chain.
		 */
		rdlen = count_iov(iov, req.readable);
		wrlen = 0;
		if (bufsize > rdlen)
			wrlen = buf_to_iov((uint8_t *)buf + rdlen,
			    bufsize - rdlen, iov + req.readable, req.writable);

		/*
		 * Release this chain and handle more
		 */
		vq_relchain(vq, req.idx, wrlen);
	}
	vq_endchains(vq, 1);	/* Generate interrupt if appropriate. */
	free(buf);
	free(iov);
}

static void
pci_vtscsi_eventq_notify(void *vsc __unused, struct vqueue_info *vq)
{
	vq_kick_disable(vq);
}

static void
pci_vtscsi_requestq_notify(void *vsc, struct vqueue_info *vq)
{
	while (vq_has_descs(vq)) {
		pci_vtscsi_queue_request(vsc, vq);
	}
}

static int
pci_vtscsi_init_queue(struct pci_vtscsi_softc *sc,
    struct pci_vtscsi_queue *queue, int num)
{
	struct pci_vtscsi_worker *workers;
	char tname[MAXCOMLEN + 1];
	uint32_t i;

	queue->vsq_sc = sc;
	queue->vsq_vq = &sc->vss_vq[num];

	pthread_mutex_init(&queue->vsq_rmtx, NULL);
	pthread_mutex_init(&queue->vsq_fmtx, NULL);
	pthread_mutex_init(&queue->vsq_qmtx, NULL);
	pthread_cond_init(&queue->vsq_cv, NULL);
	STAILQ_INIT(&queue->vsq_requests);
	STAILQ_INIT(&queue->vsq_free_requests);
	LIST_INIT(&queue->vsq_workers);

	for (i = 0; i < sc->vss_req_ringsz; i++) {
		struct pci_vtscsi_request *req;

		req = pci_vtscsi_alloc_request(sc);
		if (req == NULL)
			goto fail;

		pci_vtscsi_put_request(&queue->vsq_free_requests, req);
	}

	workers = calloc(sc->vss_thr_per_q, sizeof(struct pci_vtscsi_worker));
	if (workers == NULL)
		goto fail;

	for (i = 0; i < sc->vss_thr_per_q; i++) {
		workers[i].vsw_queue = queue;

		pthread_create(&workers[i].vsw_thread, NULL, &pci_vtscsi_proc,
		    (void *)&workers[i]);

		snprintf(tname, sizeof(tname), "vtscsi:%d-%d", num, i);
		pthread_set_name_np(workers[i].vsw_thread, tname);
		LIST_INSERT_HEAD(&queue->vsq_workers, &workers[i], vsw_link);
	}

	return (0);

fail:
	pci_vtscsi_destroy_queue(sc, queue);

	return (-1);
}

static void
pci_vtscsi_destroy_queue(struct pci_vtscsi_softc *sc,
    struct pci_vtscsi_queue *queue)
{
	if (queue->vsq_sc == NULL)
		return;

	for (int i =  sc->vss_req_ringsz; i > 0; i--) {
		struct pci_vtscsi_request *req;

		if (STAILQ_EMPTY(&queue->vsq_free_requests))
			break;

		req = pci_vtscsi_get_request(&queue->vsq_free_requests);
		pci_vtscsi_free_request(queue->vsq_sc, req);
	}

	pthread_cond_destroy(&queue->vsq_cv);
	pthread_mutex_destroy(&queue->vsq_qmtx);
	pthread_mutex_destroy(&queue->vsq_fmtx);
	pthread_mutex_destroy(&queue->vsq_rmtx);
}

/*
 * Create a target config node, return target id. If the target number isn't
 * given as part of the path argument, use last_id + 1.
 */
static int
pci_vtscsi_add_target_config(nvlist_t *nvl, const char *path, int last_id)
{
	uint64_t target;
	char *id;
	char tmp[4];

	if (path == NULL) {
		EPRINTLN("target path must be specified");
		return (-1);
	}

	if (path[0] != '/' && (id = strchr(path, ':')) != NULL) {
		const char *errstr;
		int len = id - path;

		id = strndup(path, len);
		if (id == NULL) {
			EPRINTLN("failed to get id string: %s",
			    strerror(errno));
			return (-1);
		}

		target = strtonumx(id, 0, VIRTIO_SCSI_MAX_TARGET, &errstr, 0);
		if (errstr != NULL) {
			EPRINTLN("invalid target %s: target ID is %s", id,
			    errstr);
			free(id);
			return (-1);
		}

		free(id);
		path += len + 1;
	} else {
		target = last_id + 1;

		if (target > VIRTIO_SCSI_MAX_TARGET) {
			EPRINTLN("max target (%d) reached, can't add another",
			    VIRTIO_SCSI_MAX_TARGET);
			return (-1);
		}
	}

	snprintf(tmp, sizeof(tmp), "%lu", target);

	if (get_config_value_node(nvl, tmp) != NULL) {
		EPRINTLN("cannot add '%s' as target %s: already exits as '%s'",
		    path, tmp, get_config_value_node(nvl, tmp));
		return (-1);
	}

	set_config_value_node(nvl, tmp, path);

	return (target);
}

/*
 * The following forms are accepted for legacy config options to configure a
 * single target:
 *
 * (0) -s B:D:F,virtio-scsi
 * (1) -s B:D:F,virtio-scsi,<dev>
 * (2) -s B:D:F,virtio-scsi,<dev>,<name=value>,...
 * (3) -s B:D:F,virtio-scsi,<name=value>,...
 * (4) -s B:D:F,virtio-scsi,<name=value>
 *
 * To configure multiple targets, the following form is accepted:
 * (5) -s B:D:F,virtio-scsi,[target=[id:]<dev>,...]
 */
static int
pci_vtscsi_legacy_config(nvlist_t *nvl, const char *opts)
{
	int last_id = -1;
	char *config, *tofree, *name, *value;
	nvlist_t *targets;
	size_t n;

	/* Make sure no one accidentally sets "dev" anymore. */
	(void) create_relative_config_node(nvl, "dev");

	targets = create_relative_config_node(nvl, "target");

	/* Legacy form (0) is handled in pci_vtscsi_init(). */
	if (opts == NULL)
		return (0);

	if (strcmp("help", opts) == 0) {
		pci_vtscsi_print_supported_backends();
		exit(0);
	}

	n = strcspn(opts, ",=");

	/* Handle legacy form (1) and (2). */
	if (opts[n] == ',' || opts[n] == '\0') {
		char *tmp = strndup(opts, n);

		last_id = pci_vtscsi_add_target_config(targets, tmp, last_id);
		free(tmp);

		if (last_id < 0)
			return (-1);

		opts += n;
		if (opts[0] == ',' && opts[1] != '\0')
			opts++;
	}

	/* If this was form (1), we're done. */
	if (opts[0] == '\0')
		return (0);

	/*
	 * For form (2), (3), (4), and (5), parse the remaining options.
	 *
	 * Contrary to other options, multiple target=<dev> options create a new
	 * target for each such option.
	 *
	 * For compatibility reasons we also accept dev=<dev> options for
	 * targets.
	 */
	config = tofree = strdup(opts);
	while ((name = strsep(&config, ",")) != NULL) {
		value = strchr(name, '=');
		if (value != NULL)
			*value++ = '\0';

		if (strcmp(name, "dev") == 0 || strcmp(name, "target") == 0) {
			int new_id = pci_vtscsi_add_target_config(targets,
			    value, last_id);

			if (new_id < 0) {
				free(tofree);
				return (-1);
			}

			if (new_id > last_id)
				last_id = new_id;

		} else if (value != NULL) {
			set_config_value_node(nvl, name, value);
		} else {
			set_config_bool_node(nvl, name, true);
		}
	}

	free(tofree);
	return (0);
}

static int
pci_vtscsi_count_targets(const char *prefix __unused,
    const nvlist_t *parent __unused, const char *name, int type, void *arg)
{
	struct pci_vtscsi_softc *sc = arg;
	const char *errstr;
	uint64_t target;

	if (type != NV_TYPE_STRING) {
		EPRINTLN("invalid target \"%s\" type: not a string", name);
		errno = EINVAL;
		return (-1);
	}

	target = strtonumx(name, 0, VIRTIO_SCSI_MAX_TARGET, &errstr, 0);
	if (errstr != NULL) {
		EPRINTLN("invalid target %s: target ID is %s", name, errstr);
		return (-1);
	}

	if (target >= sc->vss_num_target)
		sc->vss_num_target = target + 1;

	return (0);
}

static int
pci_vtscsi_init_target(const char *prefix __unused, const nvlist_t *parent,
    const char *name, int type, void *arg)
{
	struct pci_vtscsi_softc *sc = arg;
	const char *value;
	const char *errstr;
	uint64_t target;
	int ret;

	assert(type == NV_TYPE_STRING);

	/*
	 * Get the numeric value of the target id from 'name'.
	 */
	target = strtonumx(name, 0, sc->vss_num_target - 1, &errstr, 0);
	assert(errstr == NULL);
	sc->vss_targets[target].vst_target = target;

	/*
	 * 'value' contains the backend path. Call the backend to open it.
	 */
	value = nvlist_get_string(parent, name);
	ret = sc->vss_backend->vsb_open(sc, value, target);
	if (ret != 0)
		EPRINTLN("cannot open target %lu at %s: %s", target, value,
		    strerror(errno));
	return (ret);
}

static int
pci_vtscsi_get_config_num(nvlist_t *nvl, const char *name, uint32_t lim_lo,
    uint32_t lim_hi, uint32_t *res)
{
	const char *value;
	const char *errstr;
	long long val;

	value = get_config_value_node(nvl, name);
	if (value == NULL)
		return (0);

	val = strtonumx(value, lim_lo, lim_hi, &errstr, 0);
	if (errstr != NULL) {
		EPRINTLN("Invalid value for %s: %s", name, value);
		return (-1);
	}

	*res = (uint32_t)val;
	return (0);
}

static int
pci_vtscsi_init(struct pci_devinst *pi, nvlist_t *nvl)
{
	struct pci_vtscsi_softc *sc;
	struct pci_vtscsi_backend *backend, **vbpp;
	const char *value;
	uint32_t val;
	size_t i;
	int q, err;

	sc = calloc(1, sizeof(struct pci_vtscsi_softc));
	if (sc == NULL)
		return (-1);

	sc->vss_vi_consts = vtscsi_vi_consts;
	sc->vss_ctl_ringsz = VTSCSI_DEF_RINGSZ;
	sc->vss_evt_ringsz = VTSCSI_DEF_RINGSZ;
	sc->vss_req_ringsz = VTSCSI_DEF_RINGSZ;
	sc->vss_thr_per_q = VTSCSI_DEF_THR_PER_Q;
	sc->vss_default_config = vtscsi_config;

	value = get_config_value_node(nvl, "bootindex");
	if (value != NULL) {
		if (pci_emul_add_boot_device(pi, atoi(value))) {
			EPRINTLN("Invalid bootindex %d", atoi(value));
			errno = EINVAL;
			goto fail;
		}
	}

	val = vtscsi_config.seg_max;
	if (pci_vtscsi_get_config_num(nvl, "seg_max", VTSCSI_MIN_MAXSEG,
	    VTSCSI_MAX_MAXSEG, &val) != 0)
		goto fail;
	sc->vss_default_config.seg_max = val;

	val = vtscsi_config.num_queues;
	if (pci_vtscsi_get_config_num(nvl, "num_queues", VTSCSI_MIN_REQUESTQ,
	    VTSCSI_MAX_REQUESTQ, &val) != 0)
		goto fail;
	sc->vss_default_config.num_queues = val;

	/*
	 * num_queues is only the number of request queues, but nvq must
	 * account for the control and event queues.
	 */
	sc->vss_vi_consts.vc_nvq = val + VIRTIO_SCSI_ADDL_Q;

	/*
	 * Allocate queues early, so that they're there for the call to
	 * vi_softc_linkup().
	 */
	sc->vss_vq = calloc(sc->vss_vi_consts.vc_nvq,
	    sizeof(struct vqueue_info));
	if (sc->vss_vq == NULL) {
		EPRINTLN("can't allocate space for %d virtqueues",
		    sc->vss_vi_consts.vc_nvq);
		goto fail;
	}

	sc->vss_queues = calloc(sc->vss_default_config.num_queues,
	    sizeof(struct pci_vtscsi_queue));
	if (sc->vss_queues == NULL) {
		EPRINTLN("can't allocate space for %d request queues",
		    sc->vss_config.num_queues);
		goto fail;
	}

	if (pci_vtscsi_get_config_num(nvl, "ctl_ringsz", VTSCSI_MIN_RINGSZ,
	    VTSCSI_MAX_RINGSZ, &sc->vss_ctl_ringsz) != 0)
		goto fail;

	if (pci_vtscsi_get_config_num(nvl, "evt_ringsz", VTSCSI_MIN_RINGSZ,
	    VTSCSI_MAX_RINGSZ, &sc->vss_evt_ringsz) != 0)
		goto fail;

	if (pci_vtscsi_get_config_num(nvl, "req_ringsz", VTSCSI_MIN_RINGSZ,
	    VTSCSI_MAX_RINGSZ, &sc->vss_req_ringsz) != 0)
		goto fail;

	if (pci_vtscsi_get_config_num(nvl, "thr_per_q", VTSCSI_MIN_THR_PER_Q,
	    VTSCSI_MAX_THR_PER_Q, &sc->vss_thr_per_q) != 0)
		goto fail;

	value = get_config_value_node(nvl, "backend");
	if (value == NULL) {
		if (SET_COUNT(pci_vtscsi_backend_set) == 0) {
			WPRINTF("No virtio-scsi backends available");
			errno = EINVAL;
			goto fail;
		}
		backend = SET_ITEM(pci_vtscsi_backend_set, 0);
	} else {
		backend = NULL;
		SET_FOREACH(vbpp, pci_vtscsi_backend_set) {
			if (strcasecmp(value, (*vbpp)->vsb_name) == 0) {
				backend = *vbpp;
				break;
			}
		}
		if (backend == NULL) {
			WPRINTF("No such virtio-scsi backend: %s", value);
			errno = EINVAL;
			goto fail;
		}
	}

	err = backend->vsb_init(sc, backend, nvl);
	if (err != 0) {
		errno = EINVAL;
		goto fail;
	}

	nvl = find_relative_config_node(nvl, "target");
	if (nvl != NULL) {
		err = walk_config_nodes("", nvl, sc, pci_vtscsi_count_targets);
		if (err != 0)
			goto fail;
	}

	if (sc->vss_num_target > 0) {
		sc->vss_targets = malloc(sc->vss_num_target *
		    sizeof(struct pci_vtscsi_target));
		if (sc->vss_targets == NULL) {
			EPRINTLN("can't allocate space for %lu targets",
			    sc->vss_num_target);
			goto fail;
		}

		memset(sc->vss_targets, -1, sc->vss_num_target *
		    sizeof(struct pci_vtscsi_target));

		err = walk_config_nodes("", nvl, sc, pci_vtscsi_init_target);
		if (err != 0)
			goto fail;
	}

	/*
	 * All targets should be open now and have a valid fd.
	 */
	for (i = 0; i < sc->vss_num_target; i++)
		if (sc->vss_targets[i].vst_target == i)
			assert(sc->vss_targets[i].vst_fd > 0);

	pthread_mutex_init(&sc->vss_mtx, NULL);

	vi_softc_linkup(&sc->vss_vs, &sc->vss_vi_consts, sc, pi, sc->vss_vq);
	sc->vss_vs.vs_mtx = &sc->vss_mtx;

	/*
	 * Perform a "reset" before we set up our queues.
	 *
	 * This will write the default config into vss_config, which is used
	 * by the rest of the driver to get the request header size. Note that
	 * if we ever allow the guest to override sense size through config
	 * space writes, pre-allocation of I/O requests will have to change
	 * accordingly.
	 */
	pthread_mutex_lock(&sc->vss_mtx);
	pci_vtscsi_reset(sc);
	pthread_mutex_unlock(&sc->vss_mtx);

	/* virtqueue 0: control queue */
	sc->vss_vq[0].vq_qsize = sc->vss_ctl_ringsz;
	sc->vss_vq[0].vq_notify = pci_vtscsi_controlq_notify;

	/* virtqueue 1: event queue */
	sc->vss_vq[1].vq_qsize = sc->vss_evt_ringsz;
	sc->vss_vq[1].vq_notify = pci_vtscsi_eventq_notify;

	/* virtqueue 2-n: request queues */
	for (q = VIRTIO_SCSI_ADDL_Q; q < sc->vss_vi_consts.vc_nvq; q++) {
		int rq = q - VIRTIO_SCSI_ADDL_Q;

		sc->vss_vq[q].vq_qsize = sc->vss_req_ringsz;
		sc->vss_vq[q].vq_notify = pci_vtscsi_requestq_notify;

		err = pci_vtscsi_init_queue(sc, &sc->vss_queues[rq], q);
		if (err != 0)
			goto fail;
	}

	/* initialize config space */
	pci_set_cfgdata16(pi, PCIR_DEVICE, VIRTIO_DEV_SCSI);
	pci_set_cfgdata16(pi, PCIR_VENDOR, VIRTIO_VENDOR);
	pci_set_cfgdata8(pi, PCIR_CLASS, PCIC_STORAGE);
	pci_set_cfgdata16(pi, PCIR_SUBDEV_0, VIRTIO_ID_SCSI);
	pci_set_cfgdata16(pi, PCIR_SUBVEND_0, VIRTIO_VENDOR);

	err = vi_intr_init(&sc->vss_vs, 1, fbsdrun_virtio_msix());
	if (err != 0)
		goto fail;

	vi_set_io_bar(&sc->vss_vs, 0);

	return (0);

fail:
	if (sc->vss_queues != NULL) {
		for (q = VIRTIO_SCSI_ADDL_Q;
		     q < sc->vss_vi_consts.vc_nvq;
		     q++) {
			int rq = q - VIRTIO_SCSI_ADDL_Q;

			pci_vtscsi_destroy_queue(sc, &sc->vss_queues[rq]);
		}
	}

	pthread_mutex_destroy(&sc->vss_mtx);

	for (i = 0; i < sc->vss_num_target; i++) {
		if (sc->vss_targets[i].vst_target == i &&
		    sc->vss_targets[i].vst_fd >= 0) {
			close(sc->vss_targets[i].vst_fd);
		}
	}

	free(sc->vss_targets);
	free(sc->vss_backend);
	free(sc->vss_queues);
	free(sc->vss_vq);
	free(sc);
	return (-1);
}


static const struct pci_devemu pci_de_vscsi = {
	.pe_emu =	"virtio-scsi",
	.pe_init =	pci_vtscsi_init,
	.pe_legacy_config = pci_vtscsi_legacy_config,
	.pe_barwrite =	vi_pci_write,
	.pe_barread =	vi_pci_read
};
PCI_EMUL_SET(pci_de_vscsi);
