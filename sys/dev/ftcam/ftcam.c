/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Broadcom 1570 "S2" FaceTime HD camera ISP found in 2013-2015 Macs.
 * Register level behavior derived from the Linux facetimehd driver,
 * github.com/patjak/facetimehd.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/priority.h>
#include <sys/sx.h>
#include <sys/taskqueue.h>
#include <sys/vmem.h>
#include <sys/videoio.h>
#include <sys/vnode.h>

#include <machine/bus.h>
#include <machine/resource.h>
#include <sys/rman.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include <dev/video/video.h>

#include <dev/ftcam/ftcam_reg.h>
#include <dev/ftcam/ftcam_var.h>

#include "video_if.h"

MALLOC_DEFINE(M_FTCAM, "ftcam", "FaceTime HD camera");

#define	FTCAM_IOMMU_BASE	((vmem_addr_t)1 << 32)

static const struct {
	uint32_t	w;
	uint32_t	h;
} ftcam_sizes[] = {
	{ 1280, 720 },
	{ 960, 540 },
	{ 640, 480 },
	{ 640, 360 },
	{ 320, 240 },
};

static const uint32_t ftcam_rates[] = { 30, 25, 20, 15, 10, 5 };

static const struct ftcam_ident {
	uint16_t	vendor;
	uint16_t	device;
	const char	*desc;
} ftcam_ids[] = {
	{ 0x14e4, 0x1570, "FaceTime HD camera" },
};

enum ftcam_ctrl_kind { FTCAM_SCALER, FTCAM_KNOB, FTCAM_AWB, FTCAM_BIAS };

static const struct ftcam_ctrl {
	uint32_t		id;
	uint32_t		type;
	const char		*name;
	int32_t			min;
	int32_t			max;
	int32_t			step;
	int32_t			def;
	enum ftcam_ctrl_kind	kind;
	uint16_t		op;
	uint16_t		knob;
} ftcam_ctrls[FTCAM_NCTRLS] = {
	{ V4L2_CID_BRIGHTNESS, V4L2_CTRL_TYPE_INTEGER, "Brightness",
	    0, 255, 1, 128, FTCAM_SCALER, CISP_CMD_CH_SCALER_BRIGHTNESS_SET },
	{ V4L2_CID_CONTRAST, V4L2_CTRL_TYPE_INTEGER, "Contrast",
	    0, 255, 1, 128, FTCAM_SCALER, CISP_CMD_CH_SCALER_CONTRAST_SET },
	{ V4L2_CID_SATURATION, V4L2_CTRL_TYPE_INTEGER, "Saturation",
	    0, 255, 1, 128, FTCAM_SCALER, CISP_CMD_CH_SCALER_SATURATION_SET },
	{ V4L2_CID_HUE, V4L2_CTRL_TYPE_INTEGER, "Hue",
	    0, 255, 1, 128, FTCAM_SCALER, CISP_CMD_CH_SCALER_HUE_SET },
	{ V4L2_CID_AUTO_WHITE_BALANCE, V4L2_CTRL_TYPE_BOOLEAN,
	    "White Balance, Automatic", 0, 1, 1, 1, FTCAM_AWB },
	{ V4L2_CID_SHARPNESS, V4L2_CTRL_TYPE_INTEGER, "Sharpness",
	    0, 255, 1, 128, FTCAM_KNOB, CISP_CMD_CH_SHARPNESS_SET,
	    FTCAM_KNOB_SHARPNESS },
	{ V4L2_CID_PRIVATE_BASE, V4L2_CTRL_TYPE_INTEGER, "Noise Reduction",
	    0, 255, 1, 128, FTCAM_KNOB, CISP_CMD_CH_NOISE_REDUCTION_SET,
	    FTCAM_KNOB_NOISE_REDUCTION },
	{ V4L2_CID_AUTO_EXPOSURE_BIAS, V4L2_CTRL_TYPE_INTEGER,
	    "Auto Exposure, Bias", -FTCAM_BIAS_MAX_MEV, FTCAM_BIAS_MAX_MEV,
	    FTCAM_BIAS_STEP_MEV, 0, FTCAM_BIAS },
};

static void	ftcam_dma_fini(struct ftcam_softc *);

static const struct ftcam_fmt ftcam_fmts[] = {
	{ V4L2_PIX_FMT_YUYV, FTCAM_PIXFMT_YUYV, 1 },
	{ V4L2_PIX_FMT_UYVY, FTCAM_PIXFMT_UYVY, 1 },
	{ V4L2_PIX_FMT_NV12, FTCAM_PIXFMT_NV12, 2 },
};

static const struct {
	const char	*board;
	uint32_t	platform;
} ftcam_platforms[] = {
	{ "Mac-35C1E88140C3E6CF", 0x13 },
	{ "Mac-7DF21CB3ED6977E5", 0x14 },
	{ "Mac-189A3D4F975D5FFC", 0x15 },
	{ "Mac-DE7BD64444AAB4FC", 0x15 },
	{ "Mac-3CBD00A369F9DE2F", 0x15 },
	{ "Mac-D1FF70AF6D8C849A", 0x15 },
	{ "Mac-3CBD00234E554E41", 0x16 },
	{ "Mac-2BD1B31983FE1663", 0x16 },
	{ "Mac-BE0E8AC46FE800CC", 0x17 },
	{ "Mac-F305150B0C7DEEEF", 0x17 },
	{ "Mac-E43C1C25D4880AD6", 0x18 },
	{ "Mac-C08A65A66A9A3BA2", 0x19 },
	{ "Mac-06F11FD93F0323C5", 0x1a },
	{ "Mac-06F11F11946D27C5", 0x1a },
	{ "Mac-9F18E312C5C2BF0B", 0x1b },
	{ "Mac-937CB26E2E02BB01", 0x1c },
	{ "Mac-9AE82516C7C6B903", 0x1d },
	{ "Mac-473D31EABEB93F9B", 0x1e },
	{ "Mac-EE2EBD4B90B839A8", 0x1f },
};

static uint32_t
ftcam_platform(void)
{
	char *board;
	uint32_t platform = FTCAM_PLATFORM_DEFAULT;

	if ((board = kern_getenv("smbios.planar.product")) == NULL)
		return (platform);
	for (u_int i = 0; i < nitems(ftcam_platforms); i++) {
		if (strcmp(board, ftcam_platforms[i].board) == 0) {
			platform = ftcam_platforms[i].platform;
			break;
		}
	}
	freeenv(board);
	return (platform);
}

static int
ftcam_probe(device_t dev)
{

	for (u_int i = 0; i < nitems(ftcam_ids); i++) {
		if (pci_get_vendor(dev) == ftcam_ids[i].vendor &&
		    pci_get_device(dev) == ftcam_ids[i].device) {
			device_set_desc(dev, ftcam_ids[i].desc);
			return (BUS_PROBE_DEFAULT);
		}
	}
	return (ENXIO);
}

static void
ftcam_buf_returned(struct ftcam_softc *sc, uint32_t entry)
{
	struct dma_descriptor_list list;
	uint32_t addr, resp;
	bool queued = false;

	addr = mem_read(sc, entry + RING_ADDRESS_FLAGS);
	resp = mem_read(sc, entry + RING_RESPONSE_SIZE);
	if ((addr & 1) != 0 || !ftcam_mem_ok(sc, addr & ~3u, sizeof(list)))
		return;

	ftcam_mem_from(sc, &list, addr & ~3u, sizeof(list));
	FTCAM_LOCK(sc);
	for (uint32_t i = 0; i < MIN(list.count, nitems(list.desc)); i++) {
		uint64_t tag = list.desc[i].tag;

		if (tag >= FTCAM_NBUFS || sc->bufs[tag].state != FTCAM_BUF_HW)
			continue;
		sc->bufs[tag].state = FTCAM_BUF_DONE;
		sc->done_q[(sc->done_head + sc->done_count) % FTCAM_NBUFS] =
		    tag;
		sc->done_count++;
		queued = true;
	}
	FTCAM_UNLOCK(sc);

	(void)ftcam_ring_send(sc, sc->ch_buf_t2h,
	    (resp & FTCAM_BUF_T2H_ECHO) ? addr : 0, 0, FTCAM_BUF_T2H_ACK, NULL);
	if (queued)
		taskqueue_enqueue(sc->tq, &sc->frame_task);
}

static void
ftcam_chan_intr(struct ftcam_softc *sc, struct ftcam_chan *ch)
{
	uint32_t entry;

	if (ch == sc->ch_io || ch == sc->ch_buf_h2t || ch == sc->ch_debug) {
		FTCAM_LOCK(sc);
		wakeup(ch);
		FTCAM_UNLOCK(sc);
		return;
	}

	for (uint32_t n = 0; n < ch->size; n++) {
		entry = ftcam_ring_receive(sc, ch);
		if (entry == UINT32_MAX)
			return;
		if (ch == sc->ch_shared_malloc)
			ftcam_shm_request(sc, ch, entry);
		else if (ch == sc->ch_buf_t2h)
			ftcam_buf_returned(sc, entry);
		else if (ch->type == RING_TYPE_UNI)
			ftcam_ring_release(sc, ch, entry);
		else
			(void)ftcam_ring_send(sc, ch, 0, 0, 0, NULL);
	}
}

static void
ftcam_clear_errors(struct ftcam_softc *sc)
{
	static const bus_size_t regs[] = { ISP_ERR_STATUS0, ISP_ERR_STATUS1 };
	uint32_t err;

	for (u_int i = 0; i < nitems(regs); i++)
		if ((err = isp_read(sc, regs[i])) & ISP_ERR_BIT)
			isp_write(sc, regs[i], err);
}

static void
ftcam_irq_task(void *arg, int pending __unused)
{
	struct ftcam_softc *sc = arg;
	uint32_t status;
	int n;

	for (n = 0; n < 500; n++) {
		status = isp_read(sc, ISP_IRQ_STATUS);
		if ((status & ISP_IRQ_CHAN_MASK) == 0)
			break;
		pci_write_config(sc->dev, FTCAM_PCIR_INTR_MASK, 0, 4);
		isp_write(sc, ISP_IRQ_CLEAR, status);
		pci_write_config(sc->dev, FTCAM_PCIR_INTR_ACK, FTCAM_PCI_INTR,
		    4);
		if (status & ISP_IRQ_ERR)
			ftcam_clear_errors(sc);
		for (int i = 0; i < sc->nchan; i++)
			if (status & ISP_IRQ_CHAN(sc->chan[i].source))
				ftcam_chan_intr(sc, &sc->chan[i]);
	}
	if (n == 500) {
		device_printf(sc->dev, "interrupt storm, disabling\n");
		ftcam_irq_disable(sc);
		return;
	}
	pci_write_config(sc->dev, FTCAM_PCIR_INTR_MASK, FTCAM_PCI_INTR, 4);
}

static int
ftcam_intr(void *arg)
{
	struct ftcam_softc *sc = arg;
	uint32_t status;

	if (sc->chip_off)
		return (FILTER_STRAY);
	status = isp_read(sc, ISP_IRQ_STATUS);
	if (status == 0xffffffff || (status & ISP_IRQ_CHAN_MASK) == 0)
		return (FILTER_STRAY);
	taskqueue_enqueue(sc->irq_tq, &sc->irq_task);
	return (FILTER_HANDLED);
}

static void
ftcam_fill_format(struct video_format *f, const struct ftcam_fmt *fmt,
    uint32_t w, uint32_t h)
{

	bzero(f, sizeof(*f));
	f->pixelformat = fmt->fourcc;
	f->width = w;
	f->height = h;
	if (fmt->planes == 2) {
		f->bytesperline = roundup2(w, FTCAM_STRIDE_ALIGN);
		f->sizeimage = f->bytesperline * h * 3 / 2;
	} else {
		f->bytesperline = roundup2(w * 2, FTCAM_STRIDE_ALIGN);
		f->sizeimage = f->bytesperline * h;
	}
	f->field = V4L2_FIELD_NONE;
	f->colorspace = V4L2_COLORSPACE_SRGB;
}

static size_t
ftcam_frame_size(struct ftcam_softc *sc)
{
	struct video_format f;

	ftcam_fill_format(&f, sc->fmt, sc->width, sc->height);
	return (f.sizeimage);
}

static int
ftcam_buf_submit(struct ftcam_softc *sc, int i)
{
	struct dma_descriptor_list list;
	struct ftcam_buf *b = &sc->bufs[i];
	uint32_t entry;
	int error;

	bzero(&list, sizeof(list));
	list.type = FTCAM_BUF_LIST;
	list.count = 1;
	list.desc[0].count = sc->fmt->planes;
	list.desc[0].pool = FTCAM_BUF_POOL;
	list.desc[0].addr0 = (b->iommu_slot << S2_IOMMU_PAGE_SHIFT) |
	    S2_IOMMU_DEVADDR;
	if (sc->fmt->planes == 2)
		list.desc[0].addr1 = list.desc[0].addr0 +
		    sc->stride * sc->height;
	list.desc[0].tag = i;
	ftcam_mem_to(sc, b->desc, &list, sizeof(list));

	bus_dmamap_sync(sc->buf_tag, b->map, BUS_DMASYNC_PREREAD);
	FTCAM_LOCK(sc);
	b->state = FTCAM_BUF_HW;
	FTCAM_UNLOCK(sc);

	error = ftcam_ring_send(sc, sc->ch_buf_h2t, b->desc, sizeof(list),
	    FTCAM_BUF_H2T_ARG, &entry);
	if (error == 0)
		error = ftcam_ring_wait(sc, sc->ch_buf_h2t, entry, 2000);
	if (error != 0) {
		device_printf(sc->dev, "buffer %d submit failed: %d\n", i,
		    error);
		FTCAM_LOCK(sc);
		b->state = FTCAM_BUF_IDLE;
		wakeup(&sc->bufs);
		FTCAM_UNLOCK(sc);
	}
	return (error);
}

struct ftcam_map_arg {
	struct ftcam_softc	*sc;
	uint32_t		slot;
	uint32_t		end;
	int			error;
};

static void
ftcam_buf_map_cb(void *arg, bus_dma_segment_t *segs, int nseg, int error)
{
	struct ftcam_map_arg *ma = arg;

	ma->error = error;
	if (error != 0)
		return;
	for (int i = 0; i < nseg; i++) {
		for (bus_addr_t pa = trunc_page(segs[i].ds_addr);
		    pa < segs[i].ds_addr + segs[i].ds_len; pa += PAGE_SIZE) {
			if (ma->slot >= ma->end) {
				ma->error = EFBIG;
				return;
			}
			bus_write_4(ma->sc->s2_io, S2_IOMMU_BASE + ma->slot * 4,
			    (uint32_t)(pa >> PAGE_SHIFT));
			ma->slot++;
		}
	}
	ftcam_pci_post(ma->sc);
}

static void
ftcam_buf_park(struct ftcam_softc *sc, struct ftcam_buf *b)
{

	if (!b->mapped || b->kva == NULL)
		return;
	for (uint32_t p = 0; p < b->npages; p++)
		bus_write_4(sc->s2_io, S2_IOMMU_BASE + (b->iommu_slot + p) * 4,
		    sc->scratch_pfn);
	ftcam_pci_post(sc);
	bus_dmamap_unload(sc->buf_tag, b->map);
	b->kva = NULL;
}

static void
ftcam_buf_unmap(struct ftcam_softc *sc, struct ftcam_buf *b)
{

	if (!b->mapped)
		return;
	ftcam_buf_park(sc, b);
	vmem_free(sc->iommu, b->iommu_slot + FTCAM_IOMMU_BASE, b->npages);
	b->mapped = false;
}

static int
ftcam_buf_map(struct ftcam_softc *sc, struct ftcam_buf *b,
    struct video_buf *vb)
{
	struct ftcam_map_arg ma;
	vmem_addr_t slot;
	void *kva = video_buf_data(vb);
	size_t len = video_buf_size(vb);
	int error;

	if (b->mapped && b->kva == kva && b->len == len)
		return (0);
	ftcam_buf_unmap(sc, b);

	b->npages = atop(round_page(len));
	error = vmem_alloc(sc->iommu, b->npages, M_BESTFIT | M_NOWAIT, &slot);
	if (error != 0)
		return (error);
	b->iommu_slot = slot - FTCAM_IOMMU_BASE;
	ma = (struct ftcam_map_arg) { .sc = sc, .slot = b->iommu_slot,
	    .end = b->iommu_slot + b->npages };
	error = bus_dmamap_load(sc->buf_tag, b->map, kva, len,
	    ftcam_buf_map_cb, &ma, BUS_DMA_NOWAIT);
	if (error == 0 && ma.error != 0) {
		bus_dmamap_unload(sc->buf_tag, b->map);
		error = ma.error;
	}
	if (error != 0) {
		vmem_free(sc->iommu, slot, b->npages);
		return (error);
	}
	b->kva = kva;
	b->len = len;
	b->mapped = true;
	return (0);
}

static void
ftcam_fill(struct ftcam_softc *sc)
{
	struct video_buf *vb;
	struct ftcam_buf *b;
	u_int i;

	while (sc->streaming && (vb = video_buf_acquire(sc->vd)) != NULL) {
		i = video_buf_index(vb);
		if (i >= FTCAM_NBUFS || sc->bufs[i].state != FTCAM_BUF_IDLE ||
		    video_buf_size(vb) < ftcam_frame_size(sc)) {
			video_buf_error(vb);
			continue;
		}
		b = &sc->bufs[i];
		if (ftcam_buf_map(sc, b, vb) != 0) {
			device_printf(sc->dev, "cannot map buffer %u\n", i);
			video_buf_error(vb);
			continue;
		}
		b->vb = vb;
		if (ftcam_buf_submit(sc, i) != 0) {
			b->vb = NULL;
			video_buf_error(vb);
		}
	}
}

static void
ftcam_frame_task(void *arg, int pending __unused)
{
	struct ftcam_softc *sc = arg;
	struct video_buf *vb;
	struct ftcam_buf *b;
	bool streaming;
	int i;

	for (;;) {
		FTCAM_LOCK(sc);
		if (sc->done_count == 0) {
			streaming = sc->streaming;
			FTCAM_UNLOCK(sc);
			break;
		}
		i = sc->done_q[sc->done_head];
		sc->done_head = (sc->done_head + 1) % FTCAM_NBUFS;
		sc->done_count--;
		streaming = sc->streaming;
		b = &sc->bufs[i];
		vb = b->vb;
		b->vb = NULL;
		FTCAM_UNLOCK(sc);

		if (vb != NULL)
			bus_dmamap_sync(sc->buf_tag, b->map,
			    BUS_DMASYNC_POSTREAD);
		if (vb != NULL && streaming)
			video_buf_done(vb, ftcam_frame_size(sc),
			    sc->sequence++);
		else if (vb != NULL)
			video_buf_error(vb);
		FTCAM_LOCK(sc);
		b->state = FTCAM_BUF_IDLE;
		wakeup(&sc->bufs);
		FTCAM_UNLOCK(sc);
	}
	if (streaming)
		ftcam_fill(sc);
}

static void
ftcam_scratch_cb(void *arg, bus_dma_segment_t *segs, int nseg, int error)
{
	struct ftcam_softc *sc = arg;

	if (error == 0 && nseg == 1)
		sc->scratch_pfn = (uint32_t)(segs[0].ds_addr >> PAGE_SHIFT);
}

static int
ftcam_dma_init(struct ftcam_softc *sc)
{
	struct ftcam_buf *b;
	size_t max;
	int error;

	if (sc->buf_tag != NULL)
		return (0);

	max = round_page((size_t)MAX(sc->sensor_width, FTCAM_DEF_WIDTH) *
	    MAX(sc->sensor_height, FTCAM_DEF_HEIGHT) * 2);
	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), PAGE_SIZE, 0,
	    ((bus_addr_t)1 << 44) - 1, BUS_SPACE_MAXADDR, NULL, NULL,
	    max, atop(max), PAGE_SIZE, 0, NULL, NULL, &sc->buf_tag);
	if (error != 0)
		return (error);
	sc->iommu = vmem_create("ftcam iommu", FTCAM_IOMMU_BASE,
	    S2_IOMMU_SLOTS, 1, 0, M_WAITOK);

	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), PAGE_SIZE, 0,
	    ((bus_addr_t)1 << 44) - 1, BUS_SPACE_MAXADDR, NULL, NULL,
	    PAGE_SIZE, 1, PAGE_SIZE, 0, NULL, NULL, &sc->scratch_tag);
	if (error == 0)
		error = bus_dmamem_alloc(sc->scratch_tag, &sc->scratch,
		    BUS_DMA_WAITOK | BUS_DMA_ZERO, &sc->scratch_map);
	if (error == 0)
		error = bus_dmamap_load(sc->scratch_tag, sc->scratch_map,
		    sc->scratch, PAGE_SIZE, ftcam_scratch_cb, sc,
		    BUS_DMA_NOWAIT);
	if (error == 0 && sc->scratch_pfn == 0)
		error = ENOMEM;
	if (error != 0) {
		ftcam_dma_fini(sc);
		return (error);
	}

	for (int i = 0; i < FTCAM_NBUFS; i++) {
		b = &sc->bufs[i];
		b->state = FTCAM_BUF_IDLE;
		error = bus_dmamap_create(sc->buf_tag, 0, &b->map);
		if (error == 0)
			error = ftcam_isp_alloc(sc,
			    sizeof(struct dma_descriptor_list), M_WAITOK,
			    &b->desc);
		if (error != 0) {
			if (b->map != NULL) {
				bus_dmamap_destroy(sc->buf_tag, b->map);
				b->map = NULL;
			}
			ftcam_dma_fini(sc);
			return (error);
		}
	}
	return (0);
}

static void
ftcam_dma_fini(struct ftcam_softc *sc)
{
	struct ftcam_buf *b;

	if (sc->buf_tag == NULL)
		return;
	for (int i = 0; i < FTCAM_NBUFS; i++) {
		b = &sc->bufs[i];
		if (b->map == NULL)
			continue;
		ftcam_buf_unmap(sc, b);
		ftcam_isp_free(sc, b->desc, sizeof(struct dma_descriptor_list));
		bus_dmamap_destroy(sc->buf_tag, b->map);
		b->map = NULL;
	}
	vmem_destroy(sc->iommu);
	sc->iommu = NULL;
	if (sc->scratch_map != NULL) {
		bus_dmamap_unload(sc->scratch_tag, sc->scratch_map);
		bus_dmamem_free(sc->scratch_tag, sc->scratch, sc->scratch_map);
		sc->scratch_map = NULL;
		sc->scratch_pfn = 0;
	}
	if (sc->scratch_tag != NULL) {
		bus_dma_tag_destroy(sc->scratch_tag);
		sc->scratch_tag = NULL;
	}
	bus_dma_tag_destroy(sc->buf_tag);
	sc->buf_tag = NULL;
}

static void
ftcam_shutdown_isp(struct ftcam_softc *sc)
{

	if (sc->booted) {
		(void)ftcam_isp_stop(sc);
		ftcam_isp_powerdown(sc);
		sc->booted = false;
	}
	if (sc->isp_up) {
		ftcam_irq_disable(sc);
		isp_write(sc, ISP_DOORBELL, 0);
		taskqueue_drain_all(sc->irq_tq);
		taskqueue_drain_all(sc->tq);
		ftcam_dma_fini(sc);
		ftcam_isp_uninit(sc);
	}
}

static void
ftcam_disable_aspm(device_t dev)
{

	if (pci_find_cap(dev, PCIY_EXPRESS, NULL) == 0)
		pcie_adjust_config(dev, PCIER_LINK_CTL,
		    PCIEM_LINK_CTL_ASPMC | PCIEM_LINK_CTL_ECPM, 0, 2);
}

static device_t
ftcam_bridge(struct ftcam_softc *sc)
{

	return (device_get_parent(device_get_parent(sc->dev)));
}

static int
ftcam_chip_on(struct ftcam_softc *sc)
{
	sbintime_t deadline;

	if (!sc->chip_off)
		return (0);
	(void)ftcam_cmpe(sc, FTCAM_CMPE_ON);
	ftcam_msleep(FTCAM_CMPE_ON_SETTLE_MS);
	pci_restore_state(ftcam_bridge(sc));
	pcie_adjust_config(ftcam_bridge(sc), PCIER_LINK_CTL,
	    PCIEM_LINK_CTL_LINK_DIS, 0, 2);
	deadline = getsbinuptime() + FTCAM_LINK_UP_TIMEOUT_MS * SBT_1MS;
	while (pci_read_config(sc->dev, PCIR_DEVVENDOR, 4) == 0xffffffff) {
		if (getsbinuptime() >= deadline) {
			device_printf(sc->dev, "no link after power on\n");
			return (ETIMEDOUT);
		}
		ftcam_msleep(1);
	}
	pci_restore_state(sc->dev);
	ftcam_disable_aspm(sc->dev);
	ftcam_disable_aspm(ftcam_bridge(sc));
	sc->chip_off = false;
	return (0);
}

static void
ftcam_chip_off(struct ftcam_softc *sc)
{

	if (sc->chip_off)
		return;
	pci_save_state(sc->dev);
	pci_save_state(ftcam_bridge(sc));
	if (ftcam_cmpe(sc, FTCAM_CMPE_OFF) != 0)
		return;
	ftcam_msleep(FTCAM_CMPE_OFF_SETTLE_MS);
	sc->chip_off = true;
}

static void
ftcam_wake_off(void *arg, int pending __unused)
{
	struct ftcam_softc *sc = arg;

	sx_xlock(&sc->state_sx);
	if (!sc->owned)
		ftcam_chip_off(sc);
	sx_xunlock(&sc->state_sx);
}

static void
ftcam_power_off(struct ftcam_softc *sc)
{

	ftcam_shutdown_isp(sc);
	ftcam_chip_off(sc);
}

static int
ftcam_boot(struct ftcam_softc *sc)
{
	int error;

	if (sc->booted)
		return (0);
	if (rootvnode == NULL)
		return (EAGAIN);
	if ((error = ftcam_chip_on(sc)) != 0)
		return (error);

	for (int i = 0; i < S2_IOMMU_SLOTS; i++)
		s2_write(sc, S2_IOMMU_BASE + i * 4, 0);

	error = ftcam_hw_init(sc);
	if (error == 0) {
		sc->booted = true;
		error = ftcam_isp_firmware_start(sc);
	}
	if (error != 0) {
		device_printf(sc->dev, "ISP bring-up failed: %d\n", error);
		ftcam_power_off(sc);
	}
	return (error);
}

static int
ftcam_attach(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	int count, rid, error;

	sc->dev = dev;
	sc->ddr_speed = 450;
	sc->ddr_model = 4;
	sc->platform = ftcam_platform();
	sc->width = FTCAM_DEF_WIDTH;
	sc->height = FTCAM_DEF_HEIGHT;
	sc->fmt = &ftcam_fmts[0];
	sc->stride = roundup2(FTCAM_DEF_WIDTH * 2, FTCAM_STRIDE_ALIGN);
	sc->fps = FTCAM_FPS;
	for (int i = 0; i < FTCAM_NCTRLS; i++)
		sc->ctrl[i] = ftcam_ctrls[i].def;
	mtx_init(&sc->mtx, device_get_nameunit(dev), NULL, MTX_DEF);
	sx_init(&sc->cmd_sx, "ftcam cmd");
	sx_init(&sc->state_sx, "ftcam state");
	TASK_INIT(&sc->irq_task, 0, ftcam_irq_task, sc);
	TASK_INIT(&sc->frame_task, 0, ftcam_frame_task, sc);
	TIMEOUT_TASK_INIT(taskqueue_thread, &sc->wake_off_task, 0,
	    ftcam_wake_off, sc);

	pci_enable_busmaster(dev);
	ftcam_disable_aspm(dev);
	ftcam_disable_aspm(device_get_parent(device_get_parent(dev)));

	rid = FTCAM_BAR_S2_IO;
	sc->s2_io = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid,
	    RF_ACTIVE);
	rid = FTCAM_BAR_S2_MEM;
	sc->s2_mem = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid,
	    RF_ACTIVE);
	rid = FTCAM_BAR_ISP_IO;
	sc->isp_io = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &rid,
	    RF_ACTIVE);
	if (sc->s2_io == NULL || sc->s2_mem == NULL || sc->isp_io == NULL) {
		device_printf(dev, "cannot map BARs\n");
		error = ENXIO;
		goto fail;
	}

	count = 1;
	rid = 0;
	if (pci_alloc_msi(dev, &count) == 0) {
		sc->msi = true;
		rid = 1;
	}
	sc->irq_res = bus_alloc_resource_any(dev, SYS_RES_IRQ, &rid,
	    RF_ACTIVE | (sc->msi ? 0 : RF_SHAREABLE));
	if (sc->irq_res == NULL) {
		device_printf(dev, "cannot allocate interrupt\n");
		error = ENXIO;
		goto fail;
	}

	sc->irq_tq = taskqueue_create_fast("ftcam irq", M_WAITOK,
	    taskqueue_thread_enqueue, &sc->irq_tq);
	taskqueue_start_threads(&sc->irq_tq, 1, PI_SWI(SWI_TQ), "%s irq",
	    device_get_nameunit(dev));
	sc->tq = taskqueue_create_fast("ftcam", M_WAITOK,
	    taskqueue_thread_enqueue, &sc->tq);
	taskqueue_start_threads(&sc->tq, 1, PI_SWI(SWI_TQ), "%s taskq",
	    device_get_nameunit(dev));

	error = bus_setup_intr(dev, sc->irq_res, INTR_TYPE_MISC | INTR_MPSAFE,
	    ftcam_intr, NULL, sc, &sc->irq_cookie);
	if (error != 0) {
		device_printf(dev, "cannot set up interrupt\n");
		goto fail;
	}

	error = ftcam_boot(sc);
	if (error != 0 && error != EAGAIN)
		goto fail;
	if (error == 0)
		ftcam_power_off(sc);

	error = video_register(dev, &sc->vd);
	if (error != 0)
		goto fail;
	return (0);
fail:
	ftcam_shutdown_isp(sc);
	(void)ftcam_chip_on(sc);
	if (sc->irq_cookie != NULL)
		bus_teardown_intr(dev, sc->irq_res, sc->irq_cookie);
	if (sc->irq_tq != NULL)
		taskqueue_free(sc->irq_tq);
	if (sc->tq != NULL)
		taskqueue_free(sc->tq);
	if (sc->irq_res != NULL)
		bus_release_resource(dev, sc->irq_res);
	if (sc->msi)
		pci_release_msi(dev);
	if (sc->isp_io != NULL)
		bus_release_resource(dev, sc->isp_io);
	if (sc->s2_mem != NULL)
		bus_release_resource(dev, sc->s2_mem);
	if (sc->s2_io != NULL)
		bus_release_resource(dev, sc->s2_io);
	sx_destroy(&sc->state_sx);
	sx_destroy(&sc->cmd_sx);
	mtx_destroy(&sc->mtx);
	return (error);
}

static int
ftcam_detach(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	if (sc->vd != NULL)
		video_unregister(sc->vd);
	taskqueue_cancel_timeout(taskqueue_thread, &sc->wake_off_task, NULL);
	taskqueue_drain_timeout(taskqueue_thread, &sc->wake_off_task);
	sx_xlock(&sc->state_sx);
	ftcam_shutdown_isp(sc);
	(void)ftcam_chip_on(sc);
	sx_xunlock(&sc->state_sx);
	bus_teardown_intr(dev, sc->irq_res, sc->irq_cookie);
	taskqueue_free(sc->irq_tq);
	taskqueue_free(sc->tq);
	bus_release_resource(dev, sc->irq_res);
	if (sc->msi)
		pci_release_msi(dev);
	bus_release_resource(dev, sc->isp_io);
	bus_release_resource(dev, sc->s2_mem);
	bus_release_resource(dev, sc->s2_io);
	sx_destroy(&sc->state_sx);
	sx_destroy(&sc->cmd_sx);
	mtx_destroy(&sc->mtx);
	return (0);
}

static int
ftcam_hw_open(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	int error;

	sx_xlock(&sc->state_sx);
	error = ftcam_boot(sc);
	if (error == 0)
		sc->owned = true;
	sx_xunlock(&sc->state_sx);
	return (error);
}

static void
ftcam_hw_close(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	sx_xlock(&sc->state_sx);
	sc->owned = false;
	ftcam_power_off(sc);
	sx_xunlock(&sc->state_sx);
}

static int
ftcam_hw_querycap(device_t dev, struct video_caps *caps)
{

	bzero(caps, sizeof(*caps));
	strlcpy(caps->driver, "ftcam", sizeof(caps->driver));
	strlcpy(caps->card, "FaceTime HD Camera", sizeof(caps->card));
	snprintf(caps->bus_info, sizeof(caps->bus_info), "pci:%s",
	    device_get_nameunit(dev));
	caps->version = 1 << 16;
	caps->capabilities = VIDEO_CAP_CAPTURE | VIDEO_CAP_READWRITE |
	    VIDEO_CAP_STREAMING;
	return (0);
}

static bool
ftcam_size_ok(struct ftcam_softc *sc, uint32_t w, uint32_t h)
{

	return ((sc->sensor_width == 0 || w <= sc->sensor_width) &&
	    (sc->sensor_height == 0 || h <= sc->sensor_height));
}

static int
ftcam_hw_enum_mode(device_t dev, uint32_t index, struct video_format *f)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	uint32_t n = 0;

	for (u_int j = 0; j < nitems(ftcam_fmts); j++) {
		for (u_int i = 0; i < nitems(ftcam_sizes); i++) {
			if (!ftcam_size_ok(sc, ftcam_sizes[i].w,
			    ftcam_sizes[i].h))
				continue;
			if (n++ == index) {
				ftcam_fill_format(f, &ftcam_fmts[j],
				    ftcam_sizes[i].w, ftcam_sizes[i].h);
				return (0);
			}
		}
	}
	return (EINVAL);
}

static const struct ftcam_fmt *
ftcam_fmt_find(uint32_t fourcc)
{

	for (u_int i = 0; i < nitems(ftcam_fmts); i++)
		if (ftcam_fmts[i].fourcc == fourcc)
			return (&ftcam_fmts[i]);
	return (NULL);
}

static int
ftcam_hw_enum_frameintervals(device_t dev, struct video_frmivalenum *fi)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	if (fi->index >= nitems(ftcam_rates) ||
	    ftcam_fmt_find(fi->pixelformat) == NULL ||
	    !ftcam_size_ok(sc, fi->width, fi->height))
		return (EINVAL);
	for (u_int i = 0; i < nitems(ftcam_sizes); i++) {
		if (ftcam_sizes[i].w != fi->width ||
		    ftcam_sizes[i].h != fi->height)
			continue;
		fi->type = V4L2_FRMIVAL_TYPE_DISCRETE;
		fi->discrete.numerator = 1;
		fi->discrete.denominator = ftcam_rates[fi->index];
		return (0);
	}
	return (EINVAL);
}

static int
ftcam_hw_get_parm(device_t dev, struct video_fract *fr)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	fr->numerator = 1;
	fr->denominator = sc->fps;
	return (0);
}

static int
ftcam_hw_set_parm(device_t dev, struct video_fract *fr)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	uint32_t fps;

	if (fr->numerator == 0)
		return (EINVAL);
	fps = MAX(1, fr->denominator / fr->numerator);
	sx_xlock(&sc->state_sx);
	if (sc->streaming && ftcam_isp_frame_rate(sc, fps) != 0) {
		(void)ftcam_isp_frame_rate(sc, sc->fps);
		sx_xunlock(&sc->state_sx);
		return (EIO);
	}
	sc->fps = fps;
	sx_xunlock(&sc->state_sx);
	fr->numerator = 1;
	fr->denominator = fps;
	return (0);
}

static int
ftcam_hw_set_format(device_t dev, const struct video_format *f)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	struct video_format t = *f;
	int error;

	if (sc->streaming)
		return (EBUSY);
	if ((error = video_mode_find(dev, &t, NULL)) != 0)
		return (error);
	sc->width = t.width;
	sc->height = t.height;
	sc->fmt = ftcam_fmt_find(t.pixelformat);
	sc->stride = t.bytesperline;
	return (0);
}

static int
ftcam_hw_get_format(device_t dev, struct video_format *f)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	ftcam_fill_format(f, sc->fmt, sc->width, sc->height);
	return (0);
}

static int
ftcam_ctrl_find(uint32_t id)
{

	for (int i = 0; i < FTCAM_NCTRLS; i++)
		if (ftcam_ctrls[i].id == id)
			return (i);
	return (-1);
}

static int
ftcam_ctrl_apply(struct ftcam_softc *sc, int i)
{

	const struct ftcam_ctrl *c = &ftcam_ctrls[i];

	switch (c->kind) {
	case FTCAM_AWB:
		return (ftcam_isp_awb(sc, sc->ctrl[i] != 0));
	case FTCAM_KNOB:
		return (ftcam_isp_knob(sc, c->knob, c->op, sc->ctrl[i]));
	case FTCAM_BIAS:
		return (ftcam_isp_exposure_bias(sc, sc->ctrl[i]));
	default:
		return (ftcam_isp_scaler(sc, c->op, sc->ctrl[i]));
	}
}

static int
ftcam_hw_query_control(device_t dev, struct video_control_desc *d)
{
	const struct ftcam_ctrl *c;
	int i;

	if ((i = ftcam_ctrl_find(d->id)) < 0)
		return (EINVAL);
	c = &ftcam_ctrls[i];
	d->type = c->type;
	strlcpy(d->name, c->name, sizeof(d->name));
	d->minimum = c->min;
	d->maximum = c->max;
	d->step = c->step;
	d->default_value = c->def;
	d->flags = 0;
	return (0);
}

static int
ftcam_hw_get_control(device_t dev, struct video_control *vc)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	int i;

	if ((i = ftcam_ctrl_find(vc->id)) < 0)
		return (EINVAL);
	vc->value = sc->ctrl[i];
	return (0);
}

static int
ftcam_hw_set_control(device_t dev, const struct video_control *vc)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	const struct ftcam_ctrl *c;
	int32_t old;
	int error, i;

	if ((i = ftcam_ctrl_find(vc->id)) < 0)
		return (EINVAL);
	c = &ftcam_ctrls[i];
	if (vc->value < c->min || vc->value > c->max)
		return (ERANGE);
	error = 0;
	sx_xlock(&sc->state_sx);
	old = sc->ctrl[i];
	sc->ctrl[i] = rounddown(vc->value - c->min, c->step) + c->min;
	if (sc->streaming && ftcam_ctrl_apply(sc, i) != 0) {
		sc->ctrl[i] = old;
		error = EIO;
	}
	sx_xunlock(&sc->state_sx);
	return (error);
}

static int
ftcam_start_stream(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	int error;

	if ((error = ftcam_boot(sc)) != 0)
		return (error);
	if ((error = ftcam_dma_init(sc)) != 0)
		return (error);

	FTCAM_LOCK(sc);
	sc->sequence = 0;
	sc->done_head = sc->done_count = 0;
	sc->streaming = true;
	FTCAM_UNLOCK(sc);

	error = ftcam_isp_start_channel(sc);
	if (error != 0) {
		device_printf(dev, "channel start failed: %d\n", error);
		FTCAM_LOCK(sc);
		sc->streaming = false;
		FTCAM_UNLOCK(sc);
		return (EIO);
	}
	for (int i = 0; i < FTCAM_NCTRLS; i++)
		(void)ftcam_ctrl_apply(sc, i);
	taskqueue_enqueue(sc->tq, &sc->frame_task);
	return (0);
}

static int
ftcam_hw_start_stream(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	int error;

	sx_xlock(&sc->state_sx);
	error = ftcam_start_stream(dev);
	sx_xunlock(&sc->state_sx);
	return (error);
}

static bool
ftcam_bufs_busy(struct ftcam_softc *sc)
{

	for (int i = 0; i < FTCAM_NBUFS; i++)
		if (sc->bufs[i].state != FTCAM_BUF_IDLE)
			return (true);
	return (false);
}

static void
ftcam_stop_stream(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);
	sbintime_t deadline;

	FTCAM_LOCK(sc);
	sc->streaming = false;
	FTCAM_UNLOCK(sc);
	taskqueue_drain(sc->tq, &sc->frame_task);

	if (ftcam_isp_stop_channel(sc) != 0)
		device_printf(dev, "channel stop failed\n");

	deadline = getsbinuptime() + SBT_1S * 2;
	FTCAM_LOCK(sc);
	while (ftcam_bufs_busy(sc) && getsbinuptime() < deadline)
		mtx_sleep(&sc->bufs, &sc->mtx, 0, "ftcamst", hz / 10);
	FTCAM_UNLOCK(sc);
	taskqueue_drain(sc->tq, &sc->frame_task);
	for (int i = 0; i < FTCAM_NBUFS; i++) {
		if (sc->bufs[i].state != FTCAM_BUF_IDLE) {
			device_printf(dev, "firmware kept buffer %d\n", i);
			FTCAM_LOCK(sc);
			sc->bufs[i].vb = NULL;
			FTCAM_UNLOCK(sc);
			ftcam_buf_park(sc, &sc->bufs[i]);
			continue;
		}
		sc->bufs[i].vb = NULL;
		ftcam_buf_unmap(sc, &sc->bufs[i]);
	}
}

static void
ftcam_hw_stop_stream(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	sx_xlock(&sc->state_sx);
	ftcam_stop_stream(dev);
	sx_xunlock(&sc->state_sx);
}

static int
ftcam_suspend(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	taskqueue_cancel_timeout(taskqueue_thread, &sc->wake_off_task, NULL);
	taskqueue_drain_timeout(taskqueue_thread, &sc->wake_off_task);
	sx_xlock(&sc->state_sx);
	if (sc->streaming) {
		sx_xunlock(&sc->state_sx);
		device_printf(dev, "streaming, refusing to suspend\n");
		return (EBUSY);
	}
	ftcam_shutdown_isp(sc);
	(void)ftcam_chip_on(sc);
	sx_xunlock(&sc->state_sx);
	return (0);
}

static int
ftcam_resume(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	ftcam_disable_aspm(dev);
	ftcam_disable_aspm(ftcam_bridge(sc));
	taskqueue_enqueue_timeout(taskqueue_thread, &sc->wake_off_task,
	    FTCAM_WAKE_OFF_DELAY_S * hz);
	return (0);
}

static void
ftcam_hw_buf_queued(device_t dev)
{
	struct ftcam_softc *sc = device_get_softc(dev);

	taskqueue_enqueue(sc->tq, &sc->frame_task);
}

static device_method_t ftcam_methods[] = {
	DEVMETHOD(device_probe,		ftcam_probe),
	DEVMETHOD(device_attach,	ftcam_attach),
	DEVMETHOD(device_detach,	ftcam_detach),
	DEVMETHOD(device_suspend,	ftcam_suspend),
	DEVMETHOD(device_resume,	ftcam_resume),

	DEVMETHOD(video_open,		ftcam_hw_open),
	DEVMETHOD(video_close,		ftcam_hw_close),
	DEVMETHOD(video_querycap,	ftcam_hw_querycap),
	DEVMETHOD(video_enum_mode,	ftcam_hw_enum_mode),
	DEVMETHOD(video_enum_frameintervals, ftcam_hw_enum_frameintervals),
	DEVMETHOD(video_set_format,	ftcam_hw_set_format),
	DEVMETHOD(video_get_format,	ftcam_hw_get_format),
	DEVMETHOD(video_get_parm,	ftcam_hw_get_parm),
	DEVMETHOD(video_set_parm,	ftcam_hw_set_parm),
	DEVMETHOD(video_query_control,	ftcam_hw_query_control),
	DEVMETHOD(video_get_control,	ftcam_hw_get_control),
	DEVMETHOD(video_set_control,	ftcam_hw_set_control),
	DEVMETHOD(video_start_stream,	ftcam_hw_start_stream),
	DEVMETHOD(video_stop_stream,	ftcam_hw_stop_stream),
	DEVMETHOD(video_buf_queued,	ftcam_hw_buf_queued),

	DEVMETHOD_END
};

static driver_t ftcam_driver = {
	"ftcam",
	ftcam_methods,
	sizeof(struct ftcam_softc),
};

DRIVER_MODULE(ftcam, pci, ftcam_driver, NULL, NULL);
MODULE_VERSION(ftcam, 1);
MODULE_DEPEND(ftcam, pci, 1, 1, 1);
MODULE_DEPEND(ftcam, acpi, 1, 1, 1);
MODULE_DEPEND(ftcam, video, 1, 1, 1);
MODULE_DEPEND(ftcam, firmware, 1, 1, 1);
MODULE_PNP_INFO("U16:vendor;U16:device;D:#", pci, ftcam, ftcam_ids,
    nitems(ftcam_ids));
