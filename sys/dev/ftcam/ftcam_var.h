/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _DEV_FTCAM_FTCAM_VAR_H_
#define _DEV_FTCAM_FTCAM_VAR_H_

#define	FTCAM_NBUFS		8
#define	FTCAM_MAX_CHANNELS	32
#define	FTCAM_MAX_SENSORS	4
#define	FTCAM_DEF_WIDTH		1280
#define	FTCAM_DEF_HEIGHT	720
#define	FTCAM_FPS		30
#define	FTCAM_NCTRLS		8

struct ftcam_chan {
	char		name[16];
	uint32_t	type;
	uint32_t	source;
	uint32_t	size;
	uint32_t	offset;
	uint32_t	idx;
};

enum ftcam_buf_state {
	FTCAM_BUF_IDLE,
	FTCAM_BUF_HW,
	FTCAM_BUF_DONE,
};

struct ftcam_buf {
	struct video_buf	*vb;
	bus_dmamap_t		map;
	void			*kva;
	size_t			len;
	bool			mapped;
	uint32_t		iommu_slot;
	uint32_t		npages;
	vmem_addr_t		desc;
	enum ftcam_buf_state	state;
};

struct ftcam_shm {
	TAILQ_ENTRY(ftcam_shm)	link;
	vmem_addr_t		off;
	vmem_size_t		size;
};

#define	FTCAM_PHY_REGS	     111

struct ftcam_fmt {
	uint32_t	fourcc;
	uint32_t	code;
	uint32_t	planes;
};

struct ftcam_softc {
	device_t		dev;
	struct mtx		mtx;
	struct sx		cmd_sx;
	struct sx		state_sx;

	struct resource		*s2_io;
	struct resource		*s2_mem;
	struct resource		*isp_io;
	struct resource		*irq_res;
	void			*irq_cookie;
	bool			msi;

	struct taskqueue	*tq;
	struct taskqueue	*irq_tq;
	struct task		irq_task;
	struct task		frame_task;
	struct timeout_task	wake_off_task;

	vmem_t			*mem;
	vmem_t			*iommu;
	vmem_addr_t		fw_off;
	vmem_addr_t		set_off;
	vmem_addr_t		q_off;
	vmem_size_t		q_size;
	vmem_addr_t		heap_off;
	vmem_size_t		heap_size;
	vmem_addr_t		args_off;
	bool			q_alloc;
	bool			heap_alloc;
	bool			args_alloc;
	vmem_size_t		set_size;
	TAILQ_HEAD(, ftcam_shm)	shm;

	uint32_t		ddr_speed;
	uint32_t		ddr_model;
	uint32_t		ddr_rd_dly;
	uint32_t		ddr_addr;
	bool			ddr_calibrated;
	uint32_t		phy_cache[FTCAM_PHY_REGS];
	uint32_t		platform;

	int			nchan;
	struct ftcam_chan	chan[FTCAM_MAX_CHANNELS];
	struct ftcam_chan	*ch_io;
	struct ftcam_chan	*ch_debug;
	struct ftcam_chan	*ch_buf_h2t;
	struct ftcam_chan	*ch_buf_t2h;
	struct ftcam_chan	*ch_shared_malloc;
	struct ftcam_chan	*ch_io_t2h;

	uint16_t		sensor_id0;
	uint16_t		sensor_id1;
	uint32_t		sensor_count;
	uint32_t		sensor_width;
	uint32_t		sensor_height;

	bool			booted;
	bool			chip_off;
	bool			owned;
	bool			isp_up;
	bool			streaming;
	uint32_t		width;
	uint32_t		height;
	const struct ftcam_fmt	*fmt;
	uint32_t		stride;
	uint32_t		sequence;
	uint32_t		fps;
	int32_t			ctrl[FTCAM_NCTRLS];

	bus_dma_tag_t		buf_tag;
	bus_dma_tag_t		scratch_tag;
	bus_dmamap_t		scratch_map;
	void			*scratch;
	uint32_t		scratch_pfn;
	struct ftcam_buf	bufs[FTCAM_NBUFS];
	int			done_q[FTCAM_NBUFS];
	int			done_head;
	int			done_count;

	struct video_device	*vd;
};

#define	FTCAM_LOCK(sc)		mtx_lock(&(sc)->mtx)
#define	FTCAM_UNLOCK(sc)	mtx_unlock(&(sc)->mtx)

static inline void
ftcam_pci_post(struct ftcam_softc *sc)
{

	pci_write_config(sc->dev, PCIR_DEVVENDOR, FTCAM_PCI_FLUSH, 4);
}

static inline uint32_t
s2_read(struct ftcam_softc *sc, bus_size_t off)
{

	return (bus_read_4(sc->s2_io, off));
}

static inline void
s2_write(struct ftcam_softc *sc, bus_size_t off, uint32_t val)
{

	bus_write_4(sc->s2_io, off, val);
	ftcam_pci_post(sc);
}

static inline uint32_t
mem_read(struct ftcam_softc *sc, bus_size_t off)
{

	return (bus_read_4(sc->s2_mem, off));
}

static inline void
mem_write(struct ftcam_softc *sc, bus_size_t off, uint32_t val)
{

	bus_write_4(sc->s2_mem, off, val);
}

static inline uint32_t
isp_read(struct ftcam_softc *sc, bus_size_t off)
{

	return (bus_read_4(sc->isp_io, off));
}

static inline void
isp_write(struct ftcam_softc *sc, bus_size_t off, uint32_t val)
{

	bus_write_4(sc->isp_io, off, val);
	ftcam_pci_post(sc);
}

void	ftcam_msleep(int ms);
int	ftcam_cmpe(struct ftcam_softc *, int);
void	ftcam_mem_to(struct ftcam_softc *, bus_size_t, const void *, size_t);
void	ftcam_mem_from(struct ftcam_softc *, void *, bus_size_t, size_t);
bool	ftcam_mem_ok(struct ftcam_softc *, uint64_t, uint64_t);

int	ftcam_hw_init(struct ftcam_softc *);
void	ftcam_irq_enable(struct ftcam_softc *);
void	ftcam_irq_disable(struct ftcam_softc *);

int	ftcam_isp_init(struct ftcam_softc *);
void	ftcam_isp_uninit(struct ftcam_softc *);
int	ftcam_isp_alloc(struct ftcam_softc *, vmem_size_t, int, vmem_addr_t *);
void	ftcam_isp_free(struct ftcam_softc *, vmem_addr_t, vmem_size_t);
int	ftcam_isp_firmware_start(struct ftcam_softc *);
void	ftcam_isp_powerdown(struct ftcam_softc *);
int	ftcam_isp_start_channel(struct ftcam_softc *);
int	ftcam_isp_stop(struct ftcam_softc *);
int	ftcam_isp_stop_channel(struct ftcam_softc *);
int	ftcam_isp_scaler(struct ftcam_softc *, uint16_t, uint32_t);
int	ftcam_isp_awb(struct ftcam_softc *, bool);
int	ftcam_isp_knob(struct ftcam_softc *, uint32_t, uint16_t, uint32_t);
int	ftcam_isp_exposure_bias(struct ftcam_softc *, int);
int	ftcam_isp_frame_rate(struct ftcam_softc *, uint32_t);

int	ftcam_ring_send(struct ftcam_softc *, struct ftcam_chan *, uint32_t,
	    uint32_t, uint32_t, uint32_t *);
uint32_t ftcam_ring_receive(struct ftcam_softc *, struct ftcam_chan *);
void	ftcam_ring_release(struct ftcam_softc *, struct ftcam_chan *,
	    uint32_t);
int	ftcam_ring_wait(struct ftcam_softc *, struct ftcam_chan *, uint32_t,
	    int);
void	ftcam_shm_request(struct ftcam_softc *, struct ftcam_chan *,
	    uint32_t);

#endif /* _DEV_FTCAM_FTCAM_VAR_H_ */
