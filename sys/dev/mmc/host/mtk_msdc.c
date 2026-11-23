/*
 * Copyright (c) 2026 Hayzam Sherif <hayzam@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * MediaTek MSDC SD/MMC host controller.  Requests run as a state machine
 * driven by interrupts and one callout, using descriptor DMA.
 */

#include "opt_mmccam.h"

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/callout.h>
#include <sys/endian.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>
#include <sys/taskqueue.h>

#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/clk/clk.h>
#include <dev/hwreset/hwreset.h>
#include <dev/mmc/bridge.h>
#include <dev/mmc/mmcbrvar.h>
#include <dev/mmc/mmcreg.h>
#include <dev/mmc/mmc_fdt_helpers.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>
#include <dev/regulator/regulator.h>

#include <dev/mmc/host/mtk_msdc.h>

#ifdef MMCCAM
#include <cam/cam.h>
#include <cam/cam_ccb.h>
#include <cam/cam_sim.h>
#include <cam/cam_xpt_sim.h>
#include <cam/mmc/mmc_sim.h>

#include "mmc_sim_if.h"
#endif

#include "mmcbr_if.h"

#define	RD4(sc, reg)		bus_read_4((sc)->res[0], (reg))
#define	WR4(sc, reg, val)	bus_write_4((sc)->res[0], (reg), (val))
#define	MD4(sc, reg, clr, set)	WR4(sc, reg, (RD4(sc, reg) & ~(clr)) | (set))
#define	TOP_WR4(sc, reg, val)	bus_write_4((sc)->res[1], (reg), (val))

enum msdc_state {
	MSDC_IDLE,
	MSDC_START,
	MSDC_COMMAND,
	MSDC_DATA,
	MSDC_DMA_IDLE,
	MSDC_BUSY
};

/* Two 28-byte GPDs (the second terminates the chain), then the BDs. */
struct msdc_dma_descriptors {
	uint32_t	gpd[2][7];
	uint32_t	padding[2];
	uint32_t	bd[MSDC_MAX_SEGS][4];
} __packed;
CTASSERT(offsetof(struct msdc_dma_descriptors, bd) == 64);

/*
 * The binding's clocks: source and hclk are required, and each version has
 * its own set of the others.
 */
static const char *const msdc_clock_names[] = {
	"source", "hclk", "source_cg", "bus_clk", "sys_cg", "pclk_cg",
	"axi_cg", "ahb_cg", "crypto"
};

struct mtk_msdc_softc {
	device_t		dev;
	device_t		child;
	const struct mtk_msdc_conf *conf;
	struct resource		*res[3];
	void			*ih;
	struct mtx		mtx;
	struct callout		timer;
	struct mmc_host		host;
	struct mmc_helper	helper;
	clk_t			clocks[nitems(msdc_clock_names)];
	unsigned		nclocks;
	hwreset_t		reset;
	bus_dma_tag_t		dma_tag;
	bus_dmamap_t		dma_map;
	struct msdc_dma_descriptors *descriptors;
	bus_addr_t		dma_address;
	bus_dma_tag_t		data_tag;
	bus_dmamap_t		data_map;
	bool			dma_loaded;
	bool			data_map_created;
	bool			data_loaded;
	bool			dma_owned;
	bool			gpio_setup;
	bool			detaching;
	bool			host_busy;
	bool			pio;
	struct mmc_request	*req;
	struct mmc_command	*cmd;
	enum msdc_state		state;
	sbintime_t		deadline;
	uint32_t		events;
	uint32_t		source_hz;
	uint32_t		clock_hz;
#ifdef MMCCAM
	struct mmc_sim		mmc_sim;
	union ccb		*ccb;
	struct mmc_request	cam_req;
#endif
};

/*
 * What differs between MSDC versions, as listed in TF-A's MSDC driver: the
 * width of the clock divider (8 or 12 bits), the longest buffer one BD
 * takes (24-bit lengths with SUPPORT_64G, 16-bit without), and the
 * version's setup steps.
 */
struct mtk_msdc_conf {
	u_int		clk_div_bits;
	bus_size_t	max_seg;
	int		(*init)(struct mtk_msdc_softc *);
};

static struct resource_spec msdc_spec[] = {
	{ SYS_RES_MEMORY, 0, RF_ACTIVE },
	{ SYS_RES_MEMORY, 1, RF_ACTIVE | RF_OPTIONAL },	/* TOP */
	{ SYS_RES_IRQ, 0, RF_ACTIVE },
	{ -1, 0, 0 }
};

static struct mmc_request *msdc_advance(struct mtk_msdc_softc *);
static void msdc_timeout(void *);
static int msdc_dma_prepare(struct mtk_msdc_softc *, struct mmc_data *);

static int
msdc_poll(struct mtk_msdc_softc *sc, bus_size_t reg, uint32_t mask,
    uint32_t expected)
{
	unsigned i;

	for (i = 0; i < MSDC_POLL_US; i++) {
		if ((RD4(sc, reg) & mask) == expected)
			return (0);
		DELAY(1);
	}
	return (ETIMEDOUT);
}

static int
msdc_reset_controller(struct mtk_msdc_softc *sc)
{
	WR4(sc, MSDC_INTEN, 0);
	MD4(sc, MSDC_CFG, 0, CFG_RST);
	if (msdc_poll(sc, MSDC_CFG, CFG_RST, 0) != 0)
		return (ETIMEDOUT);
	MD4(sc, MSDC_FIFOCS, 0, FIFO_CLEAR);
	if (msdc_poll(sc, MSDC_FIFOCS, FIFO_CLEAR, 0) != 0)
		return (ETIMEDOUT);
	WR4(sc, MSDC_INT, RD4(sc, MSDC_INT));
	return (0);
}

/*
 * DMA_STOP can leave the engine active when the card never completes a
 * transfer.  A controller reset stopped it on the board, though the manual
 * says the reset leaves DMA alone.
 */
static int
msdc_stop_dma(struct mtk_msdc_softc *sc)
{
	if ((RD4(sc, DMA_CFG) & DMA_ACTIVE) == 0)
		return (0);
	MD4(sc, DMA_CTRL, 0, DMA_STOP);
	if (msdc_poll(sc, DMA_CFG, DMA_ACTIVE, 0) == 0)
		return (0);
	(void)msdc_reset_controller(sc);
	if (msdc_poll(sc, DMA_CFG, DMA_ACTIVE, 0) != 0)
		return (ETIMEDOUT);
	device_printf(sc->dev, "DMA stopped by a controller reset\n");
	return (0);
}

static void
msdc_dma_finish(struct mtk_msdc_softc *sc)
{
	struct mmc_data *data;

	/* The engine may still write to the buffer the request owns. */
	if (msdc_stop_dma(sc) != 0)
		panic("%s: DMA did not stop after a controller reset",
		    device_get_nameunit(sc->dev));
	if (sc->dma_owned) {
		data = sc->cmd->data;
		bus_dmamap_sync(sc->dma_tag, sc->dma_map,
		    BUS_DMASYNC_POSTREAD | BUS_DMASYNC_POSTWRITE);
		bus_dmamap_sync(sc->data_tag, sc->data_map,
		    (data->flags & MMC_DATA_READ) != 0 ? BUS_DMASYNC_POSTREAD :
		    BUS_DMASYNC_POSTWRITE);
		sc->dma_owned = false;
	}
	/* A command can fail after mapping but before starting the engine. */
	if (sc->data_loaded) {
		bus_dmamap_unload(sc->data_tag, sc->data_map);
		sc->data_loaded = false;
	}
}

/*
 * Fed by descriptor DMA, the eMMC bus-test write never leaves the
 * controller and the card is left waiting for it.  It is at most eight
 * bytes, so it goes through the TX FIFO by PIO instead.
 */
static bool
msdc_pio_write(struct mmc_command *cmd)
{
	return (cmd->opcode == MMC_BUSTEST_W && cmd->data != NULL &&
	    (cmd->data->flags & MMC_DATA_WRITE) != 0 &&
	    cmd->data->len <= 8 && cmd->data->len % 4 == 0);
}

static int
msdc_encode(struct mmc_command *cmd, uint32_t *raw, uint32_t *blocks)
{
	struct mmc_data *data = cmd->data;
	size_t block_size;
	uint32_t response, rw;

	/* MMC_IOC_CMD passes opcodes from userland. */
	if (cmd->opcode > CMD_OPCODE_MAX)
		return (MMC_ERR_INVALID);
	response = 0;
	if ((cmd->flags & MMC_RSP_PRESENT) != 0) {
		if ((cmd->flags & MMC_RSP_136) != 0)
			response = CMD_RSP_R2;
		else if ((cmd->flags & MMC_RSP_BUSY) != 0)
			response = CMD_RSP_R1B;
		else if ((cmd->flags & MMC_RSP_CRC) != 0)
			response = CMD_RSP_R1;
		else
			response = CMD_RSP_R3;
	}
	*raw = cmd->opcode | (response << CMD_RSP_SHIFT);
	*blocks = 0;
	if (cmd->opcode == MMC_STOP_TRANSMISSION)
		*raw |= CMD_STOP;
	if (data == NULL)
		return (MMC_ERR_NONE);
	rw = data->flags & (MMC_DATA_READ | MMC_DATA_WRITE);
	if (data->data == NULL || data->len == 0 || data->len > MSDC_MAX_DATA ||
	    (rw != MMC_DATA_READ && rw != MMC_DATA_WRITE))
		return (MMC_ERR_INVALID);
	block_size = (data->flags & MMC_DATA_BLOCK_SIZE) != 0 ?
	    data->block_size : MIN(data->len, MMC_SECTOR_SIZE);
	if (block_size == 0 || block_size > CMD_BLKLEN_MAX ||
	    data->len % block_size != 0)
		return (MMC_ERR_INVALID);
	*blocks = data->len / block_size;
	*raw |= block_size << CMD_BLKLEN_SHIFT;
	*raw |= (*blocks > 1 || (data->flags & MMC_DATA_MULTI) != 0 ||
	    cmd->opcode == MMC_READ_MULTIPLE_BLOCK ||
	    cmd->opcode == MMC_WRITE_MULTIPLE_BLOCK) ?
	    CMD_DTYPE_MULTI : CMD_DTYPE_SINGLE;
	if (rw == MMC_DATA_WRITE)
		*raw |= CMD_WRITE;
	return (MMC_ERR_NONE);
}

static void
msdc_arm_timer(struct mtk_msdc_softc *sc, bool busy)
{
	sbintime_t delay;

	delay = MAX(sc->deadline - getsbinuptime(), 1);
	if (busy)
		delay = MIN(delay, SBT_1MS);
	callout_reset_sbt(&sc->timer, delay, 0, msdc_timeout, sc, C_PREL(1));
}

static struct mmc_request *
msdc_complete(struct mtk_msdc_softc *sc)
{
	struct mmc_request *req;

	mtx_assert(&sc->mtx, MA_OWNED);
	KASSERT(!sc->dma_owned, ("MSDC completion with DMA ownership"));
	KASSERT(!sc->data_loaded, ("MSDC completion with a mapped request"));
	callout_stop(&sc->timer);
	req = sc->req;
	/* mmcsd checks the main command, including completion of its stop. */
	if (req->stop != NULL && req->stop->error != MMC_ERR_NONE &&
	    req->cmd->error == MMC_ERR_NONE)
		req->cmd->error = req->stop->error;
	sc->req = NULL;
	sc->cmd = NULL;
	sc->state = MSDC_IDLE;
	sc->pio = false;
	return (req);
}

static struct mmc_request *
msdc_command_done(struct mtk_msdc_softc *sc)
{
	WR4(sc, MSDC_INTEN, 0);
	if (sc->cmd == sc->req->cmd && sc->req->stop != NULL &&
	    (sc->cmd->error == MMC_ERR_NONE || sc->cmd->data != NULL)) {
		sc->cmd = sc->req->stop;
		sc->state = MSDC_START;
		/* A write stop can also wait for the card's programming. */
		sc->deadline = getsbinuptime() +
		    (sc->req->cmd->data != NULL &&
		    (sc->req->cmd->data->flags & MMC_DATA_WRITE) != 0 ?
		    MSDC_WRITE_TIMEOUT : MSDC_TIMEOUT);
		return (msdc_advance(sc));
	}
	return (msdc_complete(sc));
}

static struct mmc_request *
msdc_fail(struct mtk_msdc_softc *sc, int error)
{
	/* Probing fails routinely, and mmcsd(4) reports failed I/O. */
	if (bootverbose)
		device_printf(sc->dev, "CMD%u error %d in state %u\n",
		    sc->cmd->opcode, error, sc->state);
	sc->cmd->error = error;
	msdc_dma_finish(sc);
	if (msdc_reset_controller(sc) != 0)
		panic("%s: controller reset timed out",
		    device_get_nameunit(sc->dev));
	return (msdc_command_done(sc));
}

static struct mmc_request *
msdc_advance(struct mtk_msdc_softc *sc)
{
	struct mmc_command *cmd = sc->cmd;
	uint32_t raw, blocks, busy;

	mtx_assert(&sc->mtx, MA_OWNED);
	switch (sc->state) {
	case MSDC_START:
		busy = STS_CMD_BUSY;
		if (cmd->opcode != MMC_STOP_TRANSMISSION &&
		    cmd->opcode != MMC_SEND_STATUS)
			busy |= STS_BUSY;
		if ((RD4(sc, SDC_STS) & busy) != 0) {
			msdc_arm_timer(sc, true);
			return (NULL);
		}
		if (msdc_encode(cmd, &raw, &blocks) != MMC_ERR_NONE)
			return (msdc_fail(sc, MMC_ERR_INVALID));
		sc->events = 0;
		WR4(sc, MSDC_INT, RD4(sc, MSDC_INT));
		sc->pio = msdc_pio_write(cmd);
		MD4(sc, MSDC_CFG, CFG_PIO, sc->pio ? CFG_PIO : 0);
		WR4(sc, SDC_BLK_NUM, blocks);
		WR4(sc, SDC_ARG, cmd->arg);
		sc->state = MSDC_COMMAND;
		WR4(sc, MSDC_INTEN, INT_CMD_MASK |
		    (cmd->data != NULL ? INT_DATA_MASK : 0));
		msdc_arm_timer(sc, false);
		WR4(sc, SDC_CMD, raw);
		return (NULL);
	case MSDC_DMA_IDLE:
		if ((RD4(sc, DMA_CFG) & DMA_ACTIVE) != 0) {
			msdc_arm_timer(sc, true);
			return (NULL);
		}
		msdc_dma_finish(sc);
		if (sc->req->stop != NULL)
			return (msdc_command_done(sc));
		if ((cmd->data->flags & MMC_DATA_WRITE) == 0)
			return (msdc_command_done(sc));
		sc->state = MSDC_BUSY;
		/* FALLTHROUGH */
	case MSDC_BUSY:
		/* The controller does not wait for a busy card: poll DAT0. */
		if ((RD4(sc, MSDC_PS) & PS_DAT0) == 0) {
			msdc_arm_timer(sc, true);
			return (NULL);
		}
		return (msdc_command_done(sc));
	default:
		/*
		 * Waiting for an interrupt.  getsbinuptime() advances per tick,
		 * so the callout can fire just before the deadline.
		 */
		msdc_arm_timer(sc, false);
		return (NULL);
	}
}

static void
msdc_dma_start(struct mtk_msdc_softc *sc)
{
	struct mmc_data *data = sc->cmd->data;

	KASSERT(!sc->dma_owned && (RD4(sc, DMA_CFG) & DMA_ACTIVE) == 0,
	    ("MSDC starting an active DMA engine"));
	KASSERT(sc->data_loaded, ("MSDC starting without mapped data"));
	bus_dmamap_sync(sc->data_tag, sc->data_map,
	    (data->flags & MMC_DATA_READ) != 0 ? BUS_DMASYNC_PREREAD :
	    BUS_DMASYNC_PREWRITE);
	/* Hardware consumes the chain and writes back GPD ownership. */
	bus_dmamap_sync(sc->dma_tag, sc->dma_map,
	    BUS_DMASYNC_PREREAD | BUS_DMASYNC_PREWRITE);
	sc->dma_owned = true;
	WR4(sc, DMA_SA, sc->dma_address);
	MD4(sc, DMA_CFG, DMA_CHECKSUM_12B, DMA_CHECKSUM);
	sc->state = MSDC_DATA;
	/* Flash programming can keep DAT0 busy well beyond ten seconds. */
	if ((data->flags & MMC_DATA_WRITE) != 0) {
		sc->deadline = getsbinuptime() + MSDC_WRITE_TIMEOUT;
		msdc_arm_timer(sc, false);
	}
	/* The command and its response precede DMA_START. */
	WR4(sc, DMA_CTRL, DMA_BURST64 | DMA_DESCRIPTOR | DMA_START);
}

static void
msdc_pio_start(struct mtk_msdc_softc *sc)
{
	struct mmc_data *data = sc->cmd->data;
	const uint8_t *p = data->data;

	sc->state = MSDC_DATA;
	for (size_t i = 0; i < data->len; i += 4)
		WR4(sc, MSDC_TXDATA, le32dec(p + i));
}

static void
msdc_intr(void *arg)
{
	struct mtk_msdc_softc *sc = arg;
	struct mmc_request *done = NULL;
	struct mmc_command *cmd;
	uint32_t events;
	unsigned i;

	mtx_lock(&sc->mtx);
	events = RD4(sc, MSDC_INT) & RD4(sc, MSDC_INTEN);
	if (events == 0)
		goto out;
	WR4(sc, MSDC_INT, events);
	KASSERT(sc->req != NULL, ("MSDC interrupt without a request"));
	cmd = sc->cmd;
	if ((events & (INT_CMDTMO | INT_DATTMO)) != 0)
		done = msdc_fail(sc, MMC_ERR_TIMEOUT);
	else if ((events & (INT_RSPCRC | INT_DATCRC)) != 0)
		done = msdc_fail(sc, MMC_ERR_BADCRC);
	else if ((events & (INT_BD_CSUM | INT_GPD_CSUM | INT_DMA_PROTECT |
	    INT_AXI_ERR)) != 0)
		done = msdc_fail(sc, MMC_ERR_FAILED);
	else {
		sc->events |= events & (INT_XFER | INT_DMA_DONE);
		if (sc->state == MSDC_COMMAND && (events & INT_CMDRDY) != 0) {
			if ((cmd->flags & MMC_RSP_136) != 0) {
				for (i = 0; i < 4; i++)
					cmd->resp[i] = RD4(sc, SDC_RESP(3 - i));
			} else if ((cmd->flags & MMC_RSP_PRESENT) != 0)
				cmd->resp[0] = RD4(sc, SDC_RESP(0));
			WR4(sc, MSDC_INTEN,
			    cmd->data != NULL ? INT_DATA_MASK : 0);
			if (cmd->data != NULL && sc->pio)
				msdc_pio_start(sc);
			else if (cmd->data != NULL)
				msdc_dma_start(sc);
			else if ((cmd->flags & MMC_RSP_BUSY) != 0) {
				sc->state = MSDC_BUSY;
				done = msdc_advance(sc);
			} else
				done = msdc_command_done(sc);
		}
		if (sc->state == MSDC_DATA && sc->pio) {
			if ((sc->events & INT_XFER) != 0) {
				sc->state = MSDC_BUSY;
				done = msdc_advance(sc);
			}
		} else if (sc->state == MSDC_DATA) {
			if (sc->events == (INT_XFER | INT_DMA_DONE)) {
				sc->state = MSDC_DMA_IDLE;
				done = msdc_advance(sc);
			}
		}
	}
out:
	mtx_unlock(&sc->mtx);
	if (done != NULL)
		done->done(done);
}

static void
msdc_timeout(void *arg)
{
	struct mtk_msdc_softc *sc = arg;
	struct mmc_request *done;

	mtx_assert(&sc->mtx, MA_OWNED);
	KASSERT(sc->req != NULL, ("MSDC callout without a request"));
	if (getsbinuptime() >= sc->deadline)
		done = msdc_fail(sc, MMC_ERR_TIMEOUT);
	else
		done = msdc_advance(sc);
	mtx_unlock(&sc->mtx);
	if (done != NULL)
		done->done(done);
}

static int
mtk_msdc_request(device_t dev, device_t child, struct mmc_request *req)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);
	struct mmc_request *done;
	uint32_t raw, blocks;
	int error;

	mtx_lock(&sc->mtx);
	if (sc->req != NULL) {
		mtx_unlock(&sc->mtx);
		return (EBUSY);
	}
	req->cmd->error = MMC_ERR_NONE;
	if (req->stop != NULL)
		req->stop->error = MMC_ERR_NONE;
	error = msdc_encode(req->cmd, &raw, &blocks);
	if (error == MMC_ERR_NONE && req->stop != NULL)
		error = msdc_encode(req->stop, &raw, &blocks);
	if (sc->clock_hz == 0)
		error = MMC_ERR_FAILED;
	if (error == MMC_ERR_NONE && req->cmd->data != NULL &&
	    !msdc_pio_write(req->cmd) &&
	    msdc_dma_prepare(sc, req->cmd->data) != 0)
		error = MMC_ERR_NO_MEMORY;
	if (error != MMC_ERR_NONE) {
		req->cmd->error = error;
		done = req;
	} else {
		sc->req = req;
		sc->cmd = req->cmd;
		sc->state = MSDC_START;
		sc->deadline = getsbinuptime() + MSDC_TIMEOUT;
		done = msdc_advance(sc);
	}
	mtx_unlock(&sc->mtx);
	if (done != NULL)
		done->done(done);
	return (0);
}

/*
 * Mode CKMOD_NODIV passes the source clock through.  Mode 0 divides it by
 * 4 * CKDIV, or by 2 when CKDIV is 0.
 */
static int
msdc_clock_values(struct mtk_msdc_softc *sc, uint32_t target, uint32_t *config,
    uint32_t *actual)
{
	u_int bits = sc->conf->clk_div_bits;
	uint32_t source = sc->source_hz;
	uint64_t divisor;

	if (target >= source) {
		*config = CFG_CKMOD_NODIV(bits);
		*actual = source;
	} else if (target >= source / 2) {
		*config = 0;
		*actual = source / 2;
	} else {
		divisor = howmany((uint64_t)source, (uint64_t)target * 4);
		if (divisor > CFG_CKDIV_MASK(bits) >> CFG_CKDIV_SHIFT)
			return (ERANGE);
		*config = divisor << CFG_CKDIV_SHIFT;
		*actual = source / (4 * divisor);
	}
	return (0);
}

static int
msdc_set_clock(struct mtk_msdc_softc *sc, uint32_t target)
{
	u_int bits = sc->conf->clk_div_bits;
	uint32_t config, actual, timeout;
	int error;

	if (target == 0) {
		MD4(sc, MSDC_CFG, CFG_CKPDN, 0);
		sc->clock_hz = 0;
		return (0);
	}
	error = msdc_clock_values(sc, target, &config, &actual);
	if (error != 0)
		return (error);
	MD4(sc, MSDC_CFG, CFG_CKPDN | CFG_CKDIV_MASK(bits) |
	    CFG_CKMOD_MASK(bits) | CFG_HS400(bits), config);
	error = msdc_poll(sc, MSDC_CFG, CFG_CKSTB, CFG_CKSTB);
	if (error != 0) {
		sc->clock_hz = 0;
		return (error);
	}
	MD4(sc, MSDC_CFG, 0, CFG_CKPDN);
	/* Two seconds, rounded up in units of 2^20 card-clock cycles. */
	timeout = howmany((uint64_t)actual * 2, 1u << 20);
	timeout = MIN(MAX(timeout, 1) - 1, SDC_DTOC_MASK >> SDC_DTOC_SHIFT);
	MD4(sc, SDC_CFG, SDC_DTOC_MASK, timeout << SDC_DTOC_SHIFT);
	sc->clock_hz = actual;
	return (0);
}

static int
mtk_msdc_update_ios(device_t dev, device_t child)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);
	struct mmc_ios *ios = &sc->host.ios;
	int error;

	/*
	 * No lock: mmc(4) and CAM change the bus only between requests.
	 */
	if (ios->power_mode == power_off) {
		error = msdc_set_clock(sc, 0);
		mmc_fdt_set_power(&sc->helper, power_off);
		return (error);
	}
	mmc_fdt_set_power(&sc->helper, ios->power_mode);
	MD4(sc, SDC_CFG, SDC_BUSWIDTH_MASK,
	    ios->bus_width == bus_width_8 ? SDC_BUSWIDTH_8 :
	    ios->bus_width == bus_width_4 ? SDC_BUSWIDTH_4 : 0);
	return (msdc_set_clock(sc, ios->clock));
}

#ifndef MMCCAM
static int
mtk_msdc_get_ro(device_t dev, device_t child)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);

	return (mmc_fdt_gpio_get_readonly(&sc->helper));
}

static int
mtk_msdc_acquire_host(device_t dev, device_t child)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);

	mtx_lock(&sc->mtx);
	while (sc->host_busy)
		msleep(sc, &sc->mtx, 0, "msdchost", 0);
	sc->host_busy = true;
	mtx_unlock(&sc->mtx);
	return (0);
}

static int
mtk_msdc_release_host(device_t dev, device_t child)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);

	mtx_lock(&sc->mtx);
	sc->host_busy = false;
	wakeup(sc);
	mtx_unlock(&sc->mtx);
	return (0);
}
#endif /* !MMCCAM */

static int
mtk_msdc_read_ivar(device_t dev, device_t child, int which, uintptr_t *value)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);

	switch (which) {
	case MMCBR_IVAR_BUS_MODE:
		*value = sc->host.ios.bus_mode;
		break;
	case MMCBR_IVAR_BUS_WIDTH:
		*value = sc->host.ios.bus_width;
		break;
	case MMCBR_IVAR_CHIP_SELECT:
		*value = sc->host.ios.chip_select;
		break;
	case MMCBR_IVAR_CLOCK:
		*value = sc->host.ios.clock;
		break;
	case MMCBR_IVAR_F_MIN:
		*value = sc->host.f_min;
		break;
	case MMCBR_IVAR_F_MAX:
		*value = sc->host.f_max;
		break;
	case MMCBR_IVAR_HOST_OCR:
		*value = sc->host.host_ocr;
		break;
	case MMCBR_IVAR_MODE:
		*value = sc->host.mode;
		break;
	case MMCBR_IVAR_OCR:
		*value = sc->host.ocr;
		break;
	case MMCBR_IVAR_POWER_MODE:
		*value = sc->host.ios.power_mode;
		break;
	case MMCBR_IVAR_VDD:
		*value = sc->host.ios.vdd;
		break;
	case MMCBR_IVAR_VCCQ:
		*value = sc->host.ios.vccq;
		break;
	case MMCBR_IVAR_CAPS:
		*value = sc->host.caps;
		break;
	case MMCBR_IVAR_TIMING:
		*value = sc->host.ios.timing;
		break;
	case MMCBR_IVAR_MAX_DATA:
		*value = MSDC_MAX_DATA / MMC_SECTOR_SIZE;
		break;
	case MMCBR_IVAR_MAX_BUSY_TIMEOUT:
		*value = sbttous(MSDC_TIMEOUT);
		break;
	default:
		return (EINVAL);
	}
	return (0);
}

static int
mtk_msdc_write_ivar(device_t dev, device_t child, int which, uintptr_t value)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);

	switch (which) {
	case MMCBR_IVAR_BUS_MODE:
		sc->host.ios.bus_mode = value;
		break;
	case MMCBR_IVAR_BUS_WIDTH:
		sc->host.ios.bus_width = value;
		break;
	case MMCBR_IVAR_CHIP_SELECT:
		sc->host.ios.chip_select = value;
		break;
	case MMCBR_IVAR_CLOCK:
		sc->host.ios.clock = value;
		break;
	case MMCBR_IVAR_MODE:
		sc->host.mode = value;
		break;
	case MMCBR_IVAR_OCR:
		sc->host.ocr = value;
		break;
	case MMCBR_IVAR_POWER_MODE:
		sc->host.ios.power_mode = value;
		break;
	case MMCBR_IVAR_VDD:
		sc->host.ios.vdd = value;
		break;
	case MMCBR_IVAR_VCCQ:
		sc->host.ios.vccq = value;
		break;
	case MMCBR_IVAR_TIMING:
		sc->host.ios.timing = value;
		break;
	default:
		return (EINVAL);
	}
	return (0);
}

#ifdef MMCCAM
static int
mtk_msdc_get_tran_settings(device_t dev, struct ccb_trans_settings_mmc *cts)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);

	cts->host_ocr = sc->host.host_ocr;
	cts->host_f_min = sc->host.f_min;
	cts->host_f_max = sc->host.f_max;
	cts->host_caps = sc->host.caps;
	cts->host_max_data = MSDC_MAX_DATA / MMC_SECTOR_SIZE;
	cts->ios = sc->host.ios;
	return (0);
}

static int
mtk_msdc_set_tran_settings(device_t dev, struct ccb_trans_settings_mmc *cts)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);
	struct mmc_ios *ios = &sc->host.ios;

	if ((cts->ios_valid & MMC_CLK) != 0)
		ios->clock = cts->ios.clock;
	if ((cts->ios_valid & MMC_VDD) != 0)
		ios->vdd = cts->ios.vdd;
	if ((cts->ios_valid & MMC_CS) != 0)
		ios->chip_select = cts->ios.chip_select;
	if ((cts->ios_valid & MMC_BW) != 0)
		ios->bus_width = cts->ios.bus_width;
	if ((cts->ios_valid & MMC_PM) != 0)
		ios->power_mode = cts->ios.power_mode;
	if ((cts->ios_valid & MMC_BT) != 0)
		ios->timing = cts->ios.timing;
	if ((cts->ios_valid & MMC_BM) != 0)
		ios->bus_mode = cts->ios.bus_mode;
	if ((cts->ios_valid & MMC_VCCQ) != 0)
		ios->vccq = cts->ios.vccq;
	return (mtk_msdc_update_ios(dev, NULL));
}

static void
msdc_cam_done(struct mmc_request *req)
{
	struct mtk_msdc_softc *sc = req->done_data;
	union ccb *ccb;

	mtx_lock(&sc->mtx);
	ccb = sc->ccb;
	sc->ccb = NULL;
	mtx_unlock(&sc->mtx);
	ccb->ccb_h.status = req->cmd->error == MMC_ERR_NONE ?
	    CAM_REQ_CMP : CAM_REQ_CMP_ERR;
	xpt_done(ccb);
}

/* A CAM request runs through the mmc(4) request path. */
static int
mtk_msdc_cam_request(device_t dev, union ccb *ccb)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);
	struct ccb_mmcio *mmcio = &ccb->mmcio;

	mtx_lock(&sc->mtx);
	KASSERT(sc->ccb == NULL, ("MSDC CAM request while one is active"));
	sc->ccb = ccb;
	sc->cam_req.cmd = &mmcio->cmd;
	sc->cam_req.stop = mmcio->stop.opcode == MMC_STOP_TRANSMISSION ?
	    &mmcio->stop : NULL;
	sc->cam_req.done = msdc_cam_done;
	sc->cam_req.done_data = sc;
	mtx_unlock(&sc->mtx);
	return (mtk_msdc_request(dev, NULL, &sc->cam_req));
}

/* Dumps run no callouts: also step the states that poll. */
static void
mtk_msdc_cam_poll(device_t dev)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);
	struct mmc_request *done = NULL;

	msdc_intr(sc);
	mtx_lock(&sc->mtx);
	if (sc->req != NULL && (sc->state == MSDC_START ||
	    sc->state == MSDC_DMA_IDLE || sc->state == MSDC_BUSY))
		done = msdc_advance(sc);
	mtx_unlock(&sc->mtx);
	if (done != NULL)
		done->done(done);
}
#endif /* MMCCAM */

static void
msdc_dma_address(void *arg, bus_dma_segment_t *segments, int nsegments,
    int error)
{
	struct mtk_msdc_softc *sc = arg;

	if (error != 0)
		return;
	if (nsegments != 1)
		panic("%s: descriptors in %d segments",
		    device_get_nameunit(sc->dev), nsegments);
	sc->dma_address = segments[0].ds_addr;
}

/*
 * Writes a 16-byte GPD or BD with its checksum (the bytes add up to 0xff).
 * Word 0 holds the GPD's ownership bit and goes last.
 */
static void
msdc_write_descriptor(uint32_t *descriptor, uint32_t word0, uint32_t word1,
    uint32_t word2, uint32_t word3)
{
	const uint32_t words[4] = { word0, word1, word2, word3 };
	uint8_t sum = 0;

	for (unsigned i = 0; i < 4; i++)
		for (unsigned shift = 0; shift < 32; shift += 8)
			sum += words[i] >> shift;
	descriptor[3] = htole32(word3);
	descriptor[2] = htole32(word2);
	descriptor[1] = htole32(word1);
	descriptor[0] = htole32(word0 | (uint32_t)(uint8_t)(0xff - sum) << 8);
}

static void
msdc_data_address(void *arg, bus_dma_segment_t *segments, int count, int error)
{
	struct mtk_msdc_softc *sc = arg;
	struct msdc_dma_descriptors *d = sc->descriptors;
	bus_addr_t bds, next;

	if (error != 0)
		return;
	sc->data_loaded = true;
	memset(d, 0, sizeof(*d));
	bds = sc->dma_address + offsetof(struct msdc_dma_descriptors, bd);
	for (int i = 0; i < count; i++) {
		next = i + 1 < count ? bds + (i + 1) * sizeof(d->bd[0]) : 0;
		msdc_write_descriptor(d->bd[i], i + 1 < count ? 0 : BD_EOL,
		    next, segments[i].ds_addr, segments[i].ds_len);
	}
	msdc_write_descriptor(d->gpd[0], GPD_HWO | GPD_BDP,
	    sc->dma_address + sizeof(d->gpd[0]), bds, 0);
}

static int
msdc_dma_prepare(struct mtk_msdc_softc *sc, struct mmc_data *data)
{
	KASSERT(!sc->data_loaded && !sc->dma_owned,
	    ("MSDC mapping while a previous request owns DMA"));
	/* No deferred load: a shortage of bounce pages fails the request. */
	return (bus_dmamap_load(sc->data_tag, sc->data_map, data->data,
	    data->len, msdc_data_address, sc, BUS_DMA_NOWAIT));
}

/* Descriptors and data stay below 4 GiB; busdma bounces data above. */
static int
msdc_dma_alloc(struct mtk_msdc_softc *sc)
{
	int error;

	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), 64, 0,
	    BUS_SPACE_MAXADDR_32BIT, BUS_SPACE_MAXADDR, NULL, NULL,
	    sizeof(*sc->descriptors), 1, sizeof(*sc->descriptors), 0,
	    NULL, NULL, &sc->dma_tag);
	if (error != 0)
		return (error);
	error = bus_dmamem_alloc(sc->dma_tag, (void **)&sc->descriptors,
	    BUS_DMA_WAITOK | BUS_DMA_ZERO | BUS_DMA_COHERENT, &sc->dma_map);
	if (error != 0)
		return (error);
	error = bus_dmamap_load(sc->dma_tag, sc->dma_map, sc->descriptors,
	    sizeof(*sc->descriptors), msdc_dma_address, sc, BUS_DMA_NOWAIT);
	if (error != 0)
		return (error);
	sc->dma_loaded = true;
	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), 4, 0,
	    BUS_SPACE_MAXADDR_32BIT, BUS_SPACE_MAXADDR, NULL, NULL,
	    MSDC_MAX_DATA, MSDC_MAX_SEGS, sc->conf->max_seg, BUS_DMA_ALLOCNOW,
	    NULL, NULL, &sc->data_tag);
	if (error != 0)
		return (error);
	error = bus_dmamap_create(sc->data_tag, 0, &sc->data_map);
	if (error == 0)
		sc->data_map_created = true;
	return (error);
}

static int
msdc_hw_init(struct mtk_msdc_softc *sc)
{
	int error;

	error = msdc_stop_dma(sc);
	if (error != 0)
		return (error);
	MD4(sc, MSDC_CFG, CFG_PIO, CFG_MODE | CFG_CKPDN);
	error = msdc_reset_controller(sc);
	if (error != 0)
		return (error);
	/*
	 * TF-A's settings for every version.  From the reset values, PATCH0
	 * clears EN_START_BIT_CHK_SUP and sets DESC_UP_SEL; PATCH1 sets
	 * BUSY_CHECK_SEL, ENABLE_SINGLE_BURST, STATE_CLEAR and POP_MARK_WATER
	 * and clears STOP_DLY_SEL.
	 */
	WR4(sc, MSDC_IOCON, 0);
	WR4(sc, PATCH0, 0x403c0046);
	WR4(sc, PATCH1, 0xffff4089);
	MD4(sc, EMMC50_CFG0, 0, EMMC50_CFG_CFCSTS_SEL);
	MD4(sc, SDC_CFG, SDC_SDIOIDE, SDC_SDIO);
	return (sc->conf->init(sc));
}

/*
 * The MT7986 steps, named after the flags of its entry in TF-A
 * (plat/mediatek/mt7986/bl2/bl2_dev_mmc.c).
 */
static int
mt7986_msdc_init(struct mtk_msdc_softc *sc)
{
	if (sc->res[1] == NULL) {
		device_printf(sc->dev, "no TOP registers\n");
		return (ENXIO);
	}
	/* stop_clk_fix */
	MD4(sc, PATCH1, PATCH1_STOP_DLY_MASK, PATCH1_STOP_DLY_3);
	MD4(sc, SDC_FIFO_CFG, SDC_FIFO_CFG_WRVALIDSEL |
	    SDC_FIFO_CFG_RDVALIDSEL, 0);
	/* busy_check: the controller does not wait for busy, see MSDC_BUSY. */
	MD4(sc, PATCH1, PATCH1_BUSY_CHECK_SEL, 0);
	/* async_fifo */
	MD4(sc, PATCH2, PATCH2_RESPWAIT_MASK | PATCH2_CFGRESP |
	    PATCH2_CFGCRCSTS, PATCH2_RESPWAIT_3);
	/* enhance_rx and data_tune, in the second window */
	TOP_WR4(sc, TOP_CONTROL, TOP_RX_ENHANCE | TOP_DAT_RXDLY_SEL);
	TOP_WR4(sc, TOP_CMD, TOP_CMD_RXDLY_SEL);
	/*
	 * support_64g: 24-bit BD lengths, see max_seg.  Addresses stay below
	 * 4 GiB, so their high bits are zero.
	 */
	MD4(sc, PATCH2, 0, PATCH2_SUPPORT_64G);
	WR4(sc, DMA_HIGH, 0);
	return (0);
}

static const struct mtk_msdc_conf mt7986_msdc_conf = {
	.clk_div_bits = 12,
	.max_seg = MSDC_MAX_DATA,
	.init = mt7986_msdc_init,
};

static void
msdc_card_event(device_t dev, bool present)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);

#ifdef MMCCAM
	mmc_cam_sim_discover(&sc->mmc_sim);
#else
	bus_topo_lock();
	if (!sc->detaching) {
		if (present && sc->child == NULL) {
			sc->child = device_add_child(dev, "mmc",
			    DEVICE_UNIT_ANY);
			if (sc->child != NULL)
				bus_attach_children(dev);
		} else if (!present && sc->child != NULL) {
			if (device_delete_child(dev, sc->child) == 0)
				sc->child = NULL;
		}
	}
	bus_topo_unlock();
#endif
}

static void
msdc_release_resources(struct mtk_msdc_softc *sc)
{
	unsigned i;

	if (sc->gpio_setup)
		mmc_fdt_gpio_teardown(&sc->helper);
	callout_drain(&sc->timer);
	if (sc->ih != NULL)
		bus_teardown_intr(sc->dev, sc->res[2], sc->ih);
#ifdef MMCCAM
	mmc_cam_sim_free(&sc->mmc_sim);
#endif
	KASSERT(!sc->data_loaded && !sc->dma_owned,
	    ("MSDC detach with an active DMA request"));
	if (sc->data_map_created)
		bus_dmamap_destroy(sc->data_tag, sc->data_map);
	if (sc->data_tag != NULL)
		bus_dma_tag_destroy(sc->data_tag);
	if (sc->dma_loaded)
		bus_dmamap_unload(sc->dma_tag, sc->dma_map);
	if (sc->descriptors != NULL)
		bus_dmamem_free(sc->dma_tag, sc->descriptors, sc->dma_map);
	if (sc->dma_tag != NULL)
		bus_dma_tag_destroy(sc->dma_tag);
	if (sc->helper.vqmmc_supply != NULL)
		regulator_release(sc->helper.vqmmc_supply);
	if (sc->helper.vmmc_supply != NULL)
		regulator_release(sc->helper.vmmc_supply);
	if (sc->reset != NULL)
		hwreset_release(sc->reset);
	for (i = sc->nclocks; i > 0; i--) {
		clk_disable(sc->clocks[i - 1]);
		clk_release(sc->clocks[i - 1]);
	}
	bus_release_resources(sc->dev, msdc_spec, sc->res);
	mtx_destroy(&sc->mtx);
}

static struct ofw_compat_data compat_data[] = {
	{ "mediatek,mt7986-mmc",	(uintptr_t)&mt7986_msdc_conf },
	{ NULL,				0 }
};

static int
mtk_msdc_probe(device_t dev)
{
	if (!ofw_bus_status_okay(dev))
		return (ENXIO);
	if (ofw_bus_search_compatible(dev, compat_data)->ocd_data == 0)
		return (ENXIO);
	device_set_desc(dev, "MediaTek SD/MMC controller");
	return (BUS_PROBE_DEFAULT);
}

static int
mtk_msdc_attach(device_t dev)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);
	phandle_t node = ofw_bus_get_node(dev);
	uint64_t rate;
	unsigned i;
	int error;

	sc->dev = dev;
	sc->conf = (const struct mtk_msdc_conf *)
	    ofw_bus_search_compatible(dev, compat_data)->ocd_data;
	mtx_init(&sc->mtx, device_get_nameunit(dev), NULL, MTX_DEF);
	callout_init_mtx(&sc->timer, &sc->mtx, CALLOUT_RETURNUNLOCKED);
	error = bus_alloc_resources(dev, msdc_spec, sc->res);
	if (error != 0)
		goto fail;
	/* It reports its own errors; the rate is read back below. */
	clk_set_assigned(dev, node);
	for (i = 0; i < nitems(msdc_clock_names); i++) {
		error = clk_get_by_ofw_name(dev, node, msdc_clock_names[i],
		    &sc->clocks[sc->nclocks]);
		if (error == ENOENT && i >= 2)
			continue;
		if (error != 0)
			goto fail;
		error = clk_enable(sc->clocks[sc->nclocks]);
		if (error != 0) {
			clk_release(sc->clocks[sc->nclocks]);
			goto fail;
		}
		sc->nclocks++;
	}
	error = clk_get_freq(sc->clocks[0], &rate);
	if (error != 0)
		goto fail;
	sc->source_hz = rate;
	/* Optional in the binding; the MT7986 has none. */
	error = hwreset_get_by_ofw_name(dev, node, "hrst", &sc->reset);
	if (error == 0) {
		error = hwreset_assert(sc->reset);
		if (error == 0) {
			DELAY(10);
			error = hwreset_deassert(sc->reset);
		}
		if (error != 0)
			goto fail;
	} else if (error != ENOENT)
		goto fail;
	sc->host.f_min = 400000;
	sc->host.f_max = MSDC_MAX_FREQ;
	sc->host.host_ocr = MMC_OCR_320_330 | MMC_OCR_330_340;
	error = mmc_fdt_parse(dev, node, &sc->helper, &sc->host);
	if (error != 0)
		goto fail;
	/*
	 * Default and high speed only: the DT's max-frequency can lower the
	 * limit, and the UHS, HS200, HS400 and signaling voltage capabilities
	 * mmc_fdt_parse() takes from the DT are dropped.
	 */
	sc->host.f_max = MIN(sc->host.f_max, MSDC_MAX_FREQ);
	sc->host.caps &= MMC_CAP_4_BIT_DATA | MMC_CAP_8_BIT_DATA |
	    MMC_CAP_HSPEED;
	sc->host.caps |= MMC_CAP_WAIT_WHILE_BUSY;
	error = msdc_hw_init(sc);
	if (error != 0)
		goto fail;
	error = msdc_dma_alloc(sc);
	if (error != 0)
		goto fail;
	error = bus_setup_intr(dev, sc->res[2], INTR_TYPE_BIO | INTR_MPSAFE,
	    NULL, msdc_intr, sc, &sc->ih);
	if (error != 0)
		goto fail;
	error = mmc_fdt_gpio_setup(dev, node, &sc->helper, msdc_card_event);
	if (error != 0)
		goto fail;
	sc->gpio_setup = true;
#ifdef MMCCAM
	if (mmc_cam_sim_alloc(dev, "mtk_msdc", &sc->mmc_sim) != 0) {
		error = ENXIO;
		goto fail;
	}
#else
	if (sc->helper.cd_pin == NULL ||
	    mmc_fdt_gpio_get_present(&sc->helper)) {
		sc->child = device_add_child(dev, "mmc", DEVICE_UNIT_ANY);
		if (sc->child == NULL) {
			error = ENXIO;
			goto fail;
		}
		bus_attach_children(dev);
	}
#endif
	return (0);
fail:
	sc->detaching = true;
	msdc_release_resources(sc);
	return (error);
}

static int
mtk_msdc_detach(device_t dev)
{
	struct mtk_msdc_softc *sc = device_get_softc(dev);
	int error;

	error = device_delete_children(dev);
	if (error != 0)
		return (error);
	/* Card events take the topology lock, which detach holds. */
	sc->detaching = true;
	msdc_release_resources(sc);
	return (0);
}

static device_method_t mtk_msdc_methods[] = {
	DEVMETHOD(device_probe,		mtk_msdc_probe),
	DEVMETHOD(device_attach,	mtk_msdc_attach),
	DEVMETHOD(device_detach,	mtk_msdc_detach),
	DEVMETHOD(bus_read_ivar,	mtk_msdc_read_ivar),
	DEVMETHOD(bus_write_ivar,	mtk_msdc_write_ivar),
#ifdef MMCCAM
	DEVMETHOD(bus_add_child,	bus_generic_add_child),
	DEVMETHOD(mmc_sim_get_tran_settings,	mtk_msdc_get_tran_settings),
	DEVMETHOD(mmc_sim_set_tran_settings,	mtk_msdc_set_tran_settings),
	DEVMETHOD(mmc_sim_cam_request,	mtk_msdc_cam_request),
	DEVMETHOD(mmc_sim_cam_poll,	mtk_msdc_cam_poll),
#else
	DEVMETHOD(mmcbr_request,	mtk_msdc_request),
	DEVMETHOD(mmcbr_update_ios,	mtk_msdc_update_ios),
	DEVMETHOD(mmcbr_get_ro,		mtk_msdc_get_ro),
	DEVMETHOD(mmcbr_acquire_host,	mtk_msdc_acquire_host),
	DEVMETHOD(mmcbr_release_host,	mtk_msdc_release_host),
#endif
	DEVMETHOD_END
};

static DEFINE_CLASS_0(mtk_msdc, mtk_msdc_driver, mtk_msdc_methods,
    sizeof(struct mtk_msdc_softc));

DRIVER_MODULE(mtk_msdc, simplebus, mtk_msdc_driver, NULL, NULL);
#ifndef MMCCAM
MMC_DECLARE_BRIDGE(mtk_msdc);
#endif
MODULE_VERSION(mtk_msdc, 1);
SIMPLEBUS_PNP_INFO(compat_data);
