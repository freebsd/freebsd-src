/*-
 * Copyright (c) 2014-2019 Ruslan Bukin <br@bsdpad.com>
 * All rights reserved.
 *
 * This software was developed by SRI International and the University of
 * Cambridge Computer Laboratory under DARPA/AFRL contract (FA8750-10-C-0237)
 * ("CTSRD"), as part of the DARPA CRASH research programme.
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

/*
 * Synopsys DesignWare Mobile Storage Host Controller
 * Chapter 14, Altera Cyclone V Device Handbook (CV-5V2 2014.07.22)
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/rman.h>
#include <sys/queue.h>
#include <sys/sysctl.h>
#include <sys/taskqueue.h>
#include <sys/time.h>

#include <dev/mmc/bridge.h>
#include <dev/mmc/mmcbrvar.h>
#include <dev/mmc/mmc_fdt_helpers.h>

#include <dev/fdt/fdt_common.h>
#include <dev/ofw/openfirm.h>
#include <dev/ofw/ofw_bus.h>
#include <dev/ofw/ofw_bus_subr.h>

#include <machine/bus.h>
#include <machine/cpu.h>
#include <machine/intr.h>

#include <dev/clk/clk.h>

#include <dev/mmc/host/dwmmc_reg.h>
#include <dev/mmc/host/dwmmc_var.h>

#include "opt_dwmmc.h"
#include "opt_mmccam.h"

#ifdef MMCCAM
#include <cam/cam.h>
#include <cam/cam_ccb.h>
#include <cam/cam_debug.h>
#include <cam/cam_sim.h>
#include <cam/cam_xpt_sim.h>

#include "mmc_sim_if.h"
#endif

#include "mmcbr_if.h"

#ifdef DEBUG
#define dprintf(fmt, args...) printf(fmt, ##args)
#else
#define dprintf(x, arg...)
#endif

#define	READ4(_sc, _reg) \
	bus_read_4((_sc)->res[0], _reg)
#define	WRITE4(_sc, _reg, _val) \
	bus_write_4((_sc)->res[0], _reg, _val)

#define	DIV_ROUND_UP(n, d)		howmany(n, d)

#define	DWMMC_LOCK(_sc)			mtx_lock(&(_sc)->sc_mtx)
#define	DWMMC_UNLOCK(_sc)		mtx_unlock(&(_sc)->sc_mtx)
#define	DWMMC_LOCK_INIT(_sc) \
	mtx_init(&_sc->sc_mtx, device_get_nameunit(_sc->dev), \
	    "dwmmc", MTX_DEF)
#define	DWMMC_LOCK_DESTROY(_sc)		mtx_destroy(&_sc->sc_mtx);
#define	DWMMC_ASSERT_LOCKED(_sc)	mtx_assert(&_sc->sc_mtx, MA_OWNED);
#define	DWMMC_ASSERT_UNLOCKED(_sc)	mtx_assert(&_sc->sc_mtx, MA_NOTOWNED);

#define	PENDING_CMD	0x01
#define	PENDING_STOP	0x02
#define	CARD_INIT_DONE	0x04

#define	DWMMC_DATA_ERR_FLAGS	(SDMMC_INTMASK_DRT | SDMMC_INTMASK_DCRC \
				| SDMMC_INTMASK_SBE | SDMMC_INTMASK_EBE \
				| SDMMC_INTMASK_HTO | SDMMC_INTMASK_FRUN)
#define	DWMMC_CMD_ERR_FLAGS	(SDMMC_INTMASK_RTO | SDMMC_INTMASK_RCRC \
				|SDMMC_INTMASK_RE)
#define	DWMMC_ERR_FLAGS		(DWMMC_DATA_ERR_FLAGS | DWMMC_CMD_ERR_FLAGS \
				|SDMMC_INTMASK_HLE)

#define	DES0_DIC	(1 << 1)	/* Disable Interrupt on Completion */
#define	DES0_LD		(1 << 2)	/* Last Descriptor */
#define	DES0_FS		(1 << 3)	/* First Descriptor */
#define	DES0_CH		(1 << 4)	/* second address CHained */
#define	DES0_ER		(1 << 5)	/* End of Ring */
#define	DES0_CES	(1 << 30)	/* Card Error Summary */
#define	DES0_OWN	(1 << 31)	/* OWN */

#define	DES1_BS1_MASK	0x1fff

struct idmac_desc {
	uint32_t	des0;	/* control */
	uint32_t	des1;	/* bufsize */
	uint32_t	des2;	/* buf1 phys addr */
	uint32_t	des3;	/* buf2 phys addr or next descr */
};

#define	IDMAC_DESC_SEGS	(PAGE_SIZE / (sizeof(struct idmac_desc)))
#define	IDMAC_DESC_SIZE	(sizeof(struct idmac_desc) * IDMAC_DESC_SEGS)
#define	DEF_MSIZE	0x2	/* Burst size of multiple transaction */
/*
 * Size field in DMA descriptor is 13 bits long (up to 4095 bytes),
 * but must be a multiple of the data bus size.Additionally, we must ensure
 * that bus_dmamap_load() doesn't additionally fragments buffer (because it
 * is processed with page size granularity). Thus limit fragment size to half
 * of page.
 * XXX switch descriptor format to array and use second buffer pointer for
 * second half of page
 */
#define	IDMAC_MAX_SIZE	2048
/*
 * Busdma may bounce buffers and split them at page boundaries, so a transfer
 * can need more than one descriptor per IDMAC_MAX_SIZE bytes.  Only use half
 * of the ring for the data, and keep 2 descriptors in reserve (on start and
 * on end) for bounced fragments.
 */
#define	DWMMC_MAX_DATA	\
	((IDMAC_MAX_SIZE * (IDMAC_DESC_SEGS / 2 - 2)) / MMC_SECTOR_SIZE)

static void dwmmc_next_operation(struct dwmmc_softc *);
static int dwmmc_setup_bus(struct dwmmc_softc *, int);
static int dma_done(struct dwmmc_softc *, struct mmc_command *);
static int dma_stop(struct dwmmc_softc *);
static void pio_read(struct dwmmc_softc *, struct mmc_command *);
static void pio_write(struct dwmmc_softc *, struct mmc_command *);
static void dwmmc_handle_card_present(struct dwmmc_softc *sc, bool is_present);
static void dwmmc_req_timeout(void *arg);
static void dwmmc_abort_start(struct dwmmc_softc *, uint32_t, bool);
static void dwmmc_abort_task(void *, int);
static bool dwmmc_wait_busy(struct dwmmc_softc *);

static struct resource_spec dwmmc_spec[] = {
	{ SYS_RES_MEMORY,	0,	RF_ACTIVE },
	{ SYS_RES_IRQ,		0,	RF_ACTIVE },
	{ -1, 0 }
};

#define	HWTYPE_MASK		(0x0000ffff)
#define	HWFLAG_MASK		(0xffff << 16)

/*
 * Cards can legitimately take seconds to accept data or to finish a command
 * (writes to a card that is busy programming its flash, CMD6 with a long
 * switch time), so the watchdog must be generous: it only needs to prevent
 * a wedged controller from hanging the system forever.
 */
#define	DWMMC_REQ_TIMEOUT	10	/* seconds */

/*
 * A command with neither data nor a busy signal completes in microseconds
 * (or times out in hardware), so don't wait long for it: a dead bus, such
 * as an SDIO controller with no working card, must not stall the probing of
 * the other buses, which CAM scans one after the other.
 */
#define	DWMMC_SIMPLE_REQ_TIMEOUT	1	/* seconds */

/*
 * Error recovery (dwmmc_abort_data()), in a task thread of its own: the
 * interrupt handler and the request watchdog only mask the controller's
 * interrupts and queue it.  The wait for the card's busy sleeps; the short
 * ones (CMD12, resets, clock load) spin.
 */
#define	DWMMC_BUSY_TIMEOUT_US	1000000	/* card holds DAT0 low (busy) */
#define	DWMMC_ABORT_TIMEOUT_US	10000	/* CMD12 sent and answered */
#define	DWMMC_RESET_TIMEOUT_US	10000	/* resets, dma_req, clock load */
#define	DWMMC_ERR_PPS		5	/* error log lines per second */

/* dwmmc_send_stop() */
#define	DWMMC_STOP_ANSWERED	0	/* R1 in *resp */
#define	DWMMC_STOP_NORESP	1	/* RTO alone: card not in a transfer */
#define	DWMMC_STOP_ERROR	2	/* RCRC, RE or HLE */
#define	DWMMC_STOP_STUCK	3	/* not taken or not completed in time */

/* inject_kind (options DWMMC_FAULT_INJECT) */
#define	DWMMC_INJECT_DCRC	0	/* data CRC error */
#define	DWMMC_INJECT_EBE	1	/* end bit error: no CMD12 from here */
#define	DWMMC_INJECT_LOST	2	/* interrupts lost: the watchdog */

/* RINTSTS/MINTSTS bits for printf(9) %b. */
#define	DWMMC_INT_BITS	"\020\020EBE\017ACD\016SBE\015HLE\014FRUN" \
	"\013HTO\012DRTO\011RTO\010DCRC\007RCRC\006RXDR\005TXDR\004DTO" \
	"\003CMD_DONE\002RE\001CD"

static void
dwmmc_get1paddr(void *arg, bus_dma_segment_t *segs, int nsegs, int error)
{

	if (nsegs != 1)
		panic("%s: nsegs != 1 (%d)\n", __func__, nsegs);
	if (error != 0)
		panic("%s: error != 0 (%d)\n", __func__, error);

	*(bus_addr_t *)arg = segs[0].ds_addr;
}

static void
dwmmc_ring_setup(void *arg, bus_dma_segment_t *segs, int nsegs, int error)
{
	struct dwmmc_softc *sc;
	int idx;

	sc = arg;
	if (error != 0)
		panic("%s: error != 0 (%d)\n", __func__, error);
	dprintf("nsegs %d seg0len %lu\n", nsegs, segs[0].ds_len);

	for (idx = 0; idx < nsegs; idx++) {
		sc->desc_ring[idx].des0 = DES0_DIC | DES0_CH;
		sc->desc_ring[idx].des1 = segs[idx].ds_len & DES1_BS1_MASK;
		sc->desc_ring[idx].des2 = segs[idx].ds_addr;

		if (idx == 0)
			sc->desc_ring[idx].des0 |= DES0_FS;

		if (idx == (nsegs - 1)) {
			sc->desc_ring[idx].des0 &= ~(DES0_DIC | DES0_CH);
			sc->desc_ring[idx].des0 |= DES0_LD;
		}
		wmb();
		sc->desc_ring[idx].des0 |= DES0_OWN;
	}
}

static int
dwmmc_ctrl_reset(struct dwmmc_softc *sc, int reset_bits)
{
	int reg;
	int i;

	reg = READ4(sc, SDMMC_CTRL);
	reg |= (reset_bits);
	WRITE4(sc, SDMMC_CTRL, reg);

	/* Wait reset done */
	for (i = 0; i < DWMMC_RESET_TIMEOUT_US / 10; i++) {
		if (!(READ4(sc, SDMMC_CTRL) & reset_bits))
			return (0);
		DELAY(10);
	}

	device_printf(sc->dev, "Reset failed\n");

	return (1);
}

static int
dma_setup(struct dwmmc_softc *sc)
{
	int error;
	int nidx;
	int idx;

	/*
	 * Set up TX descriptor ring, descriptors, and dma maps.
	 */
	error = bus_dma_tag_create(
	    bus_get_dma_tag(sc->dev),	/* Parent tag. */
	    4096, 0,			/* alignment, boundary */
	    BUS_SPACE_MAXADDR_32BIT,	/* lowaddr */
	    BUS_SPACE_MAXADDR,		/* highaddr */
	    NULL, NULL,			/* filter, filterarg */
	    IDMAC_DESC_SIZE, 1,		/* maxsize, nsegments */
	    IDMAC_DESC_SIZE,		/* maxsegsize */
	    0,				/* flags */
	    NULL, NULL,			/* lockfunc, lockarg */
	    &sc->desc_tag);
	if (error != 0) {
		device_printf(sc->dev,
		    "could not create ring DMA tag.\n");
		return (1);
	}

	error = bus_dmamem_alloc(sc->desc_tag, (void**)&sc->desc_ring,
	    BUS_DMA_COHERENT | BUS_DMA_WAITOK | BUS_DMA_ZERO,
	    &sc->desc_map);
	if (error != 0) {
		device_printf(sc->dev,
		    "could not allocate descriptor ring.\n");
		return (1);
	}

	error = bus_dmamap_load(sc->desc_tag, sc->desc_map,
	    sc->desc_ring, IDMAC_DESC_SIZE, dwmmc_get1paddr,
	    &sc->desc_ring_paddr, 0);
	if (error != 0) {
		device_printf(sc->dev,
		    "could not load descriptor ring map.\n");
		return (1);
	}

	for (idx = 0; idx < IDMAC_DESC_SEGS; idx++) {
		sc->desc_ring[idx].des0 = DES0_CH;
		sc->desc_ring[idx].des1 = 0;
		nidx = (idx + 1) % IDMAC_DESC_SEGS;
		sc->desc_ring[idx].des3 = sc->desc_ring_paddr + \
		    (nidx * sizeof(struct idmac_desc));
	}
	sc->desc_ring[idx - 1].des3 = sc->desc_ring_paddr;
	sc->desc_ring[idx - 1].des0 |= DES0_ER;

	error = bus_dma_tag_create(
	    bus_get_dma_tag(sc->dev),	/* Parent tag. */
	    8, 0,			/* alignment, boundary */
	    BUS_SPACE_MAXADDR_32BIT,	/* lowaddr */
	    BUS_SPACE_MAXADDR,		/* highaddr */
	    NULL, NULL,			/* filter, filterarg */
	    IDMAC_MAX_SIZE * IDMAC_DESC_SEGS,	/* maxsize */
	    IDMAC_DESC_SEGS,		/* nsegments */
	    IDMAC_MAX_SIZE,		/* maxsegsize */
	    0,				/* flags */
	    NULL, NULL,			/* lockfunc, lockarg */
	    &sc->buf_tag);
	if (error != 0) {
		device_printf(sc->dev,
		    "could not create ring DMA tag.\n");
		return (1);
	}

	error = bus_dmamap_create(sc->buf_tag, 0,
	    &sc->buf_map);
	if (error != 0) {
		device_printf(sc->dev,
		    "could not create TX buffer DMA map.\n");
		return (1);
	}

	return (0);
}

static void
dwmmc_cmd_done(struct dwmmc_softc *sc)
{
	struct mmc_command *cmd;

	DWMMC_ASSERT_LOCKED(sc);

	cmd = sc->curcmd;
	KASSERT(cmd != NULL, ("%s: sc %p curcmd %p == NULL", __func__, sc, cmd));

	if (cmd->flags & MMC_RSP_PRESENT) {
		if (cmd->flags & MMC_RSP_136) {
			cmd->resp[3] = READ4(sc, SDMMC_RESP0);
			cmd->resp[2] = READ4(sc, SDMMC_RESP1);
			cmd->resp[1] = READ4(sc, SDMMC_RESP2);
			cmd->resp[0] = READ4(sc, SDMMC_RESP3);
		} else {
			cmd->resp[3] = 0;
			cmd->resp[2] = 0;
			cmd->resp[1] = 0;
			cmd->resp[0] = READ4(sc, SDMMC_RESP0);
		}
	}
}

static void
dwmmc_tasklet(struct dwmmc_softc *sc)
{
	struct mmc_command *cmd;

	DWMMC_ASSERT_LOCKED(sc);

	cmd = sc->curcmd;
	KASSERT(cmd != NULL, ("%s: sc %p curcmd %p == NULL", __func__, sc, cmd));

	if (!sc->cmd_done)
		return;

	if (cmd->error != MMC_ERR_NONE || !cmd->data) {
		dwmmc_next_operation(sc);

	} else if (cmd->data && sc->dto_rcvd) {
		if ((cmd->opcode == MMC_WRITE_MULTIPLE_BLOCK ||
		     cmd->opcode == MMC_READ_MULTIPLE_BLOCK) &&
		     sc->use_auto_stop) {
			if (sc->acd_rcvd)
				dwmmc_next_operation(sc);
		} else {
			dwmmc_next_operation(sc);
		}
	}
}

/* The MMC error for the data error bits of an interrupt status. */
static int
dwmmc_data_error(uint32_t reg)
{

	if (reg & (SDMMC_INTMASK_DCRC | SDMMC_INTMASK_SBE | SDMMC_INTMASK_EBE))
		return (MMC_ERR_BADCRC);
	if (reg & (SDMMC_INTMASK_DRT | SDMMC_INTMASK_HTO))
		return (MMC_ERR_TIMEOUT);
	if (reg & SDMMC_INTMASK_FRUN)
		return (MMC_ERR_FIFO);
	return (MMC_ERR_FAILED);
}

/* A block read or write: the commands CMD12 ends. */
static bool
dwmmc_block_rw(uint32_t opcode)
{

	return (opcode == MMC_READ_SINGLE_BLOCK ||
	    opcode == MMC_READ_MULTIPLE_BLOCK ||
	    opcode == MMC_WRITE_BLOCK ||
	    opcode == MMC_WRITE_MULTIPLE_BLOCK);
}

static void
dwmmc_intr(void *arg)
{
	struct mmc_command *cmd;
	struct dwmmc_softc *sc;
	uint32_t reg;
	bool injected;

	sc = arg;

	DWMMC_LOCK(sc);

	if (sc->aborting || sc->inject_swallow) {
		/*
		 * The abort task owns the controller (its interrupts are
		 * masked: only one raised before that), or fault injection
		 * drops this command's interrupts for the watchdog to find.
		 */
		WRITE4(sc, SDMMC_RINTSTS, READ4(sc, SDMMC_MINTSTS));
		if (!sc->use_pio) {
			reg = READ4(sc, SDMMC_IDSTS);
			WRITE4(sc, SDMMC_IDSTS, reg & (SDMMC_IDINTEN_TI |
			    SDMMC_IDINTEN_RI | SDMMC_IDINTEN_NI));
		}
		DWMMC_UNLOCK(sc);
		return;
	}

	cmd = sc->curcmd;
	if (cmd == NULL) {
		/*
		 * No command is active: a command that we gave up on (for
		 * instance a tuning command) completed late, or this is a
		 * card detect interrupt.  Acknowledge everything.
		 */
		reg = READ4(sc, SDMMC_MINTSTS);
		if (reg & SDMMC_INTMASK_CD)
			dwmmc_handle_card_present(sc,
			    READ4(sc, SDMMC_CDETECT) == 0 ? true : false);
		WRITE4(sc, SDMMC_RINTSTS, reg);
		if (!sc->use_pio) {
			reg = READ4(sc, SDMMC_IDSTS);
			if (reg) {
				WRITE4(sc, SDMMC_IDSTS, (SDMMC_IDINTEN_TI |
				    SDMMC_IDINTEN_RI));
				WRITE4(sc, SDMMC_IDSTS, SDMMC_IDINTEN_NI);
			}
		}
		DWMMC_UNLOCK(sc);
		return;
	}

	/* First handle SDMMC controller interrupts */
	reg = READ4(sc, SDMMC_MINTSTS);
	injected = false;
#ifdef DWMMC_FAULT_INJECT
	if (sc->inject_pending && cmd->data != NULL &&
	    (reg & SDMMC_INTMASK_CMD_DONE) != 0 &&
	    (reg & DWMMC_ERR_FLAGS) == 0) {
		/*
		 * Fault injection (sysctl inject_data_err): the card has
		 * answered the command and its data is on the bus, where a
		 * real data error would strike.
		 */
		sc->inject_pending = false;
		injected = true;
		switch (sc->inject_kind) {
		case DWMMC_INJECT_EBE:
			reg |= SDMMC_INTMASK_EBE;
			break;
		case DWMMC_INJECT_LOST:
			sc->inject_swallow = true;
			WRITE4(sc, SDMMC_RINTSTS, reg);
			DWMMC_UNLOCK(sc);
			return;
		default:
			reg |= SDMMC_INTMASK_DCRC;
			break;
		}
	}
#endif
	if (reg) {
		dprintf("%s 0x%08x\n", __func__, reg);

		if (reg & DWMMC_CMD_ERR_FLAGS) {
			dprintf("cmd err 0x%08x cmd 0x%08x\n",
				reg, cmd->opcode);
			cmd->error = MMC_ERR_TIMEOUT;
			/* The command is over, don't wait for CMD_DONE. */
			sc->cmd_done = 1;
		}

		if (reg & DWMMC_DATA_ERR_FLAGS) {
			dprintf("data err 0x%08x cmd 0x%08x\n",
				reg, cmd->opcode);
			/* An error of the command itself comes first. */
			if (cmd->error == MMC_ERR_NONE)
				cmd->error = dwmmc_data_error(reg);
		}

		if (reg & SDMMC_INTMASK_CMD_DONE) {
			dwmmc_cmd_done(sc);
			sc->cmd_done = 1;
		}

		if (reg & SDMMC_INTMASK_ACD)
			sc->acd_rcvd = 1;

		if (reg & SDMMC_INTMASK_DTO)
			sc->dto_rcvd = 1;

		if (reg & SDMMC_INTMASK_CD) {
			dwmmc_handle_card_present(sc,
			    READ4(sc, SDMMC_CDETECT) == 0 ? true : false);
		}
	}

	/* Ack interrupts */
	WRITE4(sc, SDMMC_RINTSTS, reg);

	if ((reg & DWMMC_DATA_ERR_FLAGS) != 0 ||
	    (cmd->data != NULL && (reg & DWMMC_CMD_ERR_FLAGS) != 0)) {
		/*
		 * The data path (and the card) are still in the middle of
		 * the transfer: the abort task ends it, resets the controller
		 * and completes the request.
		 */
		dwmmc_abort_start(sc, reg, injected);
		DWMMC_UNLOCK(sc);
		return;
	} else if (sc->use_pio) {
		if (reg & (SDMMC_INTMASK_RXDR|SDMMC_INTMASK_DTO)) {
			pio_read(sc, cmd);
		}
		if (reg & (SDMMC_INTMASK_TXDR|SDMMC_INTMASK_DTO)) {
			pio_write(sc, cmd);
		}
	} else {
		/* Now handle DMA interrupts */
		reg = READ4(sc, SDMMC_IDSTS);
		if (reg) {
			dprintf("dma intr 0x%08x\n", reg);
			if (reg & (SDMMC_IDINTEN_TI | SDMMC_IDINTEN_RI)) {
				WRITE4(sc, SDMMC_IDSTS, (SDMMC_IDINTEN_TI |
							 SDMMC_IDINTEN_RI));
				WRITE4(sc, SDMMC_IDSTS, SDMMC_IDINTEN_NI);
				dma_done(sc, cmd);
			}
		}
	}

	dwmmc_tasklet(sc);

	DWMMC_UNLOCK(sc);
}

static void
dwmmc_handle_card_present(struct dwmmc_softc *sc, bool is_present)
{
	bool was_present;

	if (dumping || SCHEDULER_STOPPED())
		return;

	was_present = sc->child != NULL;

	if (!was_present && is_present) {
		taskqueue_enqueue_timeout(taskqueue_bus,
		  &sc->card_delayed_task, -(hz / 2));
	} else if (was_present && !is_present) {
		taskqueue_enqueue(taskqueue_bus, &sc->card_task);
	}
}

static void
dwmmc_card_task(void *arg, int pending __unused)
{
	struct dwmmc_softc *sc = arg;

#ifdef MMCCAM
	mmc_cam_sim_discover(&sc->mmc_sim);
#else
	bus_topo_lock();
	if (READ4(sc, SDMMC_CDETECT) == 0 ||
	    (sc->mmc_helper.props & MMC_PROP_BROKEN_CD)) {
		if (sc->child == NULL) {
			if (bootverbose)
				device_printf(sc->dev, "Card inserted\n");

			sc->child = device_add_child(sc->dev, "mmc", DEVICE_UNIT_ANY);
			if (sc->child) {
				device_set_ivars(sc->child, sc);
				(void)device_probe_and_attach(sc->child);
			}
		}
	} else {
		/* Card isn't present, detach if necessary */
		if (sc->child != NULL) {
			if (bootverbose)
				device_printf(sc->dev, "Card removed\n");

			device_delete_child(sc->dev, sc->child);
			sc->child = NULL;
		}
	}
	bus_topo_unlock();
#endif /* MMCCAM */
}

static int
parse_fdt(struct dwmmc_softc *sc)
{
	pcell_t dts_value[3];
	phandle_t node;
	uint32_t bus_hz = 0;
	int len;
	int error;

	if ((node = ofw_bus_get_node(sc->dev)) == -1)
		return (ENXIO);

	/* Set some defaults for freq and supported mode */
	sc->host.f_min = 400000;
	sc->host.f_max = 200000000;
	sc->host.host_ocr = MMC_OCR_320_330 | MMC_OCR_330_340;
	sc->host.caps = MMC_CAP_HSPEED | MMC_CAP_SIGNALING_330;
	mmc_fdt_parse(sc->dev, node, &sc->mmc_helper, &sc->host);

	/* fifo-depth */
	if ((len = OF_getproplen(node, "fifo-depth")) > 0) {
		OF_getencprop(node, "fifo-depth", dts_value, len);
		sc->fifo_depth = dts_value[0];
	}

	/* num-slots (Deprecated) */
	sc->num_slots = 1;
	if ((len = OF_getproplen(node, "num-slots")) > 0) {
		device_printf(sc->dev, "num-slots property is deprecated\n");
		OF_getencprop(node, "num-slots", dts_value, len);
		sc->num_slots = dts_value[0];
	}

	/* clock-frequency */
	if ((len = OF_getproplen(node, "clock-frequency")) > 0) {
		OF_getencprop(node, "clock-frequency", dts_value, len);
		bus_hz = dts_value[0];
	}

	/* IP block reset is optional */
	error = hwreset_get_by_ofw_name(sc->dev, 0, "reset", &sc->hwreset);
	if (error != 0 &&
	    error != ENOENT &&
	    error != ENODEV) {
		device_printf(sc->dev, "Cannot get reset\n");
		goto fail;
	}

	/* vmmc regulator is optional */
	error = regulator_get_by_ofw_property(sc->dev, 0, "vmmc-supply",
	     &sc->vmmc);
	if (error != 0 &&
	    error != ENOENT &&
	    error != ENODEV) {
		device_printf(sc->dev, "Cannot get regulator 'vmmc-supply'\n");
		goto fail;
	}

	/* vqmmc regulator is optional */
	error = regulator_get_by_ofw_property(sc->dev, 0, "vqmmc-supply",
	     &sc->vqmmc);
	if (error != 0 &&
	    error != ENOENT &&
	    error != ENODEV) {
		device_printf(sc->dev, "Cannot get regulator 'vqmmc-supply'\n");
		goto fail;
	}

	/* Assert reset first */
	if (sc->hwreset != NULL) {
		error = hwreset_assert(sc->hwreset);
		if (error != 0) {
			device_printf(sc->dev, "Cannot assert reset\n");
			goto fail;
		}
	}

	/* BIU (Bus Interface Unit clock) is optional */
	error = clk_get_by_ofw_name(sc->dev, 0, "biu", &sc->biu);
	if (error != 0 &&
	    error != ENOENT &&
	    error != ENODEV) {
		device_printf(sc->dev, "Cannot get 'biu' clock\n");
		goto fail;
	}

	if (sc->biu) {
		error = clk_enable(sc->biu);
		if (error != 0) {
			device_printf(sc->dev, "cannot enable biu clock\n");
			goto fail;
		}
	}

	/*
	 * CIU (Controller Interface Unit clock) is mandatory
	 * if no clock-frequency property is given
	 */
	error = clk_get_by_ofw_name(sc->dev, 0, "ciu", &sc->ciu);
	if (error != 0 &&
	    error != ENOENT &&
	    error != ENODEV) {
		device_printf(sc->dev, "Cannot get 'ciu' clock\n");
		goto fail;
	}

	if (sc->ciu) {
		if (bus_hz != 0) {
			error = clk_set_freq(sc->ciu, bus_hz, 0);
			if (error != 0)
				device_printf(sc->dev,
				    "cannot set ciu clock to %u\n", bus_hz);
		}
		error = clk_enable(sc->ciu);
		if (error != 0) {
			device_printf(sc->dev, "cannot enable ciu clock\n");
			goto fail;
		}
		clk_get_freq(sc->ciu, &sc->bus_hz);
	}

	/* Enable regulators */
	if (sc->vmmc != NULL) {
		error = regulator_enable(sc->vmmc);
		if (error != 0) {
			device_printf(sc->dev, "Cannot enable vmmc regulator\n");
			goto fail;
		}
	}
	if (sc->vqmmc != NULL) {
		error = regulator_enable(sc->vqmmc);
		if (error != 0) {
			device_printf(sc->dev, "Cannot enable vqmmc regulator\n");
			goto fail;
		}
	}

	/* Take dwmmc out of reset */
	if (sc->hwreset != NULL) {
		error = hwreset_deassert(sc->hwreset);
		if (error != 0) {
			device_printf(sc->dev, "Cannot deassert reset\n");
			goto fail;
		}
	}

	if (sc->bus_hz == 0) {
		device_printf(sc->dev, "No bus speed provided\n");
		goto fail;
	}

	return (0);

fail:
	return (ENXIO);
}

#ifdef DWMMC_FAULT_INJECT
/* inject_data_err: set under the softc mutex; 0 also ends a burst. */
static int
dwmmc_sysctl_inject(SYSCTL_HANDLER_ARGS)
{
	struct dwmmc_softc *sc;
	int error, v;

	sc = arg1;
	v = sc->inject_data_err;
	error = sysctl_handle_int(oidp, &v, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (v < 0)
		return (EINVAL);
	DWMMC_LOCK(sc);
	sc->inject_data_err = v;
	if (v == 0)
		sc->inject_left = 0;
	DWMMC_UNLOCK(sc);
	return (0);
}
#endif

int
dwmmc_attach(device_t dev)
{
	struct dwmmc_softc *sc;
	struct sysctl_ctx_list *ctx;
	struct sysctl_oid_list *tree;
	int error;

	sc = device_get_softc(dev);

	sc->dev = dev;

	/* Why not to use Auto Stop? It save a hundred of irq per second */
	sc->use_auto_stop = 1;

	error = parse_fdt(sc);
	if (error != 0) {
		device_printf(dev, "Can't get FDT property.\n");
		return (ENXIO);
	}

	DWMMC_LOCK_INIT(sc);
	callout_init_mtx(&sc->req_callout, &sc->sc_mtx, 0);
	TASK_INIT(&sc->abort_task, 0, dwmmc_abort_task, sc);
	sc->abort_tq = taskqueue_create("dwmmc_abort", M_WAITOK,
	    taskqueue_thread_enqueue, &sc->abort_tq);
	taskqueue_start_threads(&sc->abort_tq, 1, PRIBIO, "%s abort",
	    device_get_nameunit(dev));

	if (bus_alloc_resources(dev, dwmmc_spec, sc->res)) {
		device_printf(dev, "could not allocate resources\n");
		return (ENXIO);
	}

	/* Setup interrupt handler. */
	error = bus_setup_intr(dev, sc->res[1], INTR_TYPE_NET | INTR_MPSAFE,
	    NULL, dwmmc_intr, sc, &sc->intr_cookie);
	if (error != 0) {
		device_printf(dev, "could not setup interrupt handler.\n");
		return (ENXIO);
	}

	device_printf(dev, "Hardware version ID is %04x\n",
		READ4(sc, SDMMC_VERID) & 0xffff);

	/* Reset all */
	if (dwmmc_ctrl_reset(sc, (SDMMC_CTRL_RESET |
				  SDMMC_CTRL_FIFO_RESET |
				  SDMMC_CTRL_DMA_RESET)))
		return (ENXIO);

	dwmmc_setup_bus(sc, sc->host.f_min);

	if (sc->fifo_depth == 0) {
		sc->fifo_depth = 1 +
		    ((READ4(sc, SDMMC_FIFOTH) >> SDMMC_FIFOTH_RXWMARK_S) & 0xfff);
		device_printf(dev, "No fifo-depth, using FIFOTH %x\n",
		    sc->fifo_depth);
	}

	if (!sc->use_pio) {
		dma_stop(sc);
		if (dma_setup(sc))
			return (ENXIO);

		/* Install desc base */
		WRITE4(sc, SDMMC_DBADDR, sc->desc_ring_paddr);

		/* Enable DMA interrupts */
		WRITE4(sc, SDMMC_IDSTS, SDMMC_IDINTEN_MASK);
		WRITE4(sc, SDMMC_IDINTEN, (SDMMC_IDINTEN_NI |
					   SDMMC_IDINTEN_RI |
					   SDMMC_IDINTEN_TI));
	}

	/* Clear and disable interrups for a while */
	WRITE4(sc, SDMMC_RINTSTS, 0xffffffff);
	WRITE4(sc, SDMMC_INTMASK, 0);

	/* Maximum timeout */
	WRITE4(sc, SDMMC_TMOUT, 0xffffffff);

	/* Enable interrupts */
	WRITE4(sc, SDMMC_RINTSTS, 0xffffffff);
	WRITE4(sc, SDMMC_INTMASK, (SDMMC_INTMASK_CMD_DONE |
				   SDMMC_INTMASK_DTO |
				   SDMMC_INTMASK_ACD |
				   SDMMC_INTMASK_TXDR |
				   SDMMC_INTMASK_RXDR |
				   DWMMC_ERR_FLAGS |
				   SDMMC_INTMASK_CD));
	WRITE4(sc, SDMMC_CTRL, SDMMC_CTRL_INT_ENABLE);

	TASK_INIT(&sc->card_task, 0, dwmmc_card_task, sc);
	TIMEOUT_TASK_INIT(taskqueue_bus, &sc->card_delayed_task, 0,
		dwmmc_card_task, sc);

	ctx = device_get_sysctl_ctx(dev);
	tree = SYSCTL_CHILDREN(device_get_sysctl_tree(dev));
	SYSCTL_ADD_ULONG(ctx, tree, OID_AUTO, "data_errors", CTLFLAG_RD,
	    &sc->data_errors, "Data errors (aborted, controller reset)");
	SYSCTL_ADD_ULONG(ctx, tree, OID_AUTO, "req_timeouts", CTLFLAG_RD,
	    &sc->req_timeouts, "Requests ended by the watchdog");
#ifdef DWMMC_FAULT_INJECT
	SYSCTL_ADD_PROC(ctx, tree, OID_AUTO, "inject_data_err",
	    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_MPSAFE, sc, 0,
	    dwmmc_sysctl_inject, "I",
	    "Test: fake a data error on the Nth block read from now "
	    "(counts down to 0; 0 also ends a burst)");
	SYSCTL_ADD_INT(ctx, tree, OID_AUTO, "inject_writes", CTLFLAG_RW,
	    &sc->inject_writes, 0,
	    "Test: inject_data_err counts block writes too");
	SYSCTL_ADD_INT(ctx, tree, OID_AUTO, "inject_kind", CTLFLAG_RW,
	    &sc->inject_kind, 0,
	    "Test: 0 data CRC error, 1 end bit error (no CMD12 here), "
	    "2 interrupts lost (the watchdog ends the command)");
	SYSCTL_ADD_INT(ctx, tree, OID_AUTO, "inject_burst", CTLFLAG_RW,
	    &sc->inject_burst, 0,
	    "Test: fail that many block commands in a row (default 1)");
	SYSCTL_ADD_UINT(ctx, tree, OID_AUTO, "inject_arg_min", CTLFLAG_RW,
	    &sc->inject_arg_min, 0,
	    "Test: count only commands with arg (block) >= this ...");
	SYSCTL_ADD_UINT(ctx, tree, OID_AUTO, "inject_arg_max", CTLFLAG_RW,
	    &sc->inject_arg_max, 0,
	    "Test: ... and < this (0: any arg)");
#endif

#ifdef MMCCAM
	sc->ccb = NULL;
	sc->tune_buf = malloc(MMC_TUNING_LEN_HS200, M_DEVBUF,
	    M_WAITOK | M_ZERO);
	if (mmc_cam_sim_alloc(dev, "dw_mmc", &sc->mmc_sim) != 0) {
		device_printf(dev, "cannot alloc cam sim\n");
		dwmmc_detach(dev);
		return (ENXIO);
	}
#endif
	/*
	 * Schedule a card detection as we won't get an interrupt
	 * if the card is inserted when we attach
	 */
	dwmmc_card_task(sc, 0);
	return (0);
}

int
dwmmc_detach(device_t dev)
{
	struct dwmmc_softc *sc;
	int ret;

	sc = device_get_softc(dev);

	ret = bus_generic_detach(dev);
	if (ret != 0)
		return (ret);

	callout_drain(&sc->req_callout);
	if (sc->abort_tq != NULL) {
		taskqueue_drain(sc->abort_tq, &sc->abort_task);
		taskqueue_free(sc->abort_tq);
		sc->abort_tq = NULL;
	}
	taskqueue_drain(taskqueue_bus, &sc->card_task);
	taskqueue_drain_timeout(taskqueue_bus, &sc->card_delayed_task);

	if (sc->intr_cookie != NULL) {
		ret = bus_teardown_intr(dev, sc->res[1], sc->intr_cookie);
		if (ret != 0)
			return (ret);
	}
	bus_release_resources(dev, dwmmc_spec, sc->res);

	DWMMC_LOCK_DESTROY(sc);

	if (sc->hwreset != NULL && hwreset_deassert(sc->hwreset) != 0)
		device_printf(sc->dev, "cannot deassert reset\n");
	if (sc->biu != NULL && clk_disable(sc->biu) != 0)
		device_printf(sc->dev, "cannot disable biu clock\n");
	if (sc->ciu != NULL && clk_disable(sc->ciu) != 0)
			device_printf(sc->dev, "cannot disable ciu clock\n");

	if (sc->vmmc && regulator_disable(sc->vmmc) != 0)
		device_printf(sc->dev, "Cannot disable vmmc regulator\n");
	if (sc->vqmmc && regulator_disable(sc->vqmmc) != 0)
		device_printf(sc->dev, "Cannot disable vqmmc regulator\n");

#ifdef MMCCAM
	mmc_cam_sim_free(&sc->mmc_sim);
	free(sc->tune_buf, M_DEVBUF);
#endif

	return (0);
}

static int
dwmmc_setup_bus(struct dwmmc_softc *sc, int freq)
{
	int tout;
	int div;

	if (freq == 0) {
		WRITE4(sc, SDMMC_CLKENA, 0);
		WRITE4(sc, SDMMC_CMD, (SDMMC_CMD_WAIT_PRVDATA |
			SDMMC_CMD_UPD_CLK_ONLY | SDMMC_CMD_START));

		tout = 1000;
		do {
			if (tout-- < 0) {
				device_printf(sc->dev, "Failed update clk\n");
				return (1);
			}
		} while (READ4(sc, SDMMC_CMD) & SDMMC_CMD_START);

		return (0);
	}

	WRITE4(sc, SDMMC_CLKENA, 0);
	WRITE4(sc, SDMMC_CLKSRC, 0);

	div = (sc->bus_hz != freq) ? DIV_ROUND_UP(sc->bus_hz, 2 * freq) : 0;

	WRITE4(sc, SDMMC_CLKDIV, div);
	WRITE4(sc, SDMMC_CMD, (SDMMC_CMD_WAIT_PRVDATA |
			SDMMC_CMD_UPD_CLK_ONLY | SDMMC_CMD_START));

	tout = 1000;
	do {
		if (tout-- < 0) {
			device_printf(sc->dev, "Failed to update clk\n");
			return (1);
		}
	} while (READ4(sc, SDMMC_CMD) & SDMMC_CMD_START);

	WRITE4(sc, SDMMC_CLKENA, (SDMMC_CLKENA_CCLK_EN | SDMMC_CLKENA_LP));
	WRITE4(sc, SDMMC_CMD, SDMMC_CMD_WAIT_PRVDATA |
			SDMMC_CMD_UPD_CLK_ONLY | SDMMC_CMD_START);

	tout = 1000;
	do {
		if (tout-- < 0) {
			device_printf(sc->dev, "Failed to enable clk\n");
			return (1);
		}
	} while (READ4(sc, SDMMC_CMD) & SDMMC_CMD_START);

	return (0);
}

/* Select the DDR or SDR data sampling for the bus timing. */
static void
dwmmc_set_ddr(struct dwmmc_softc *sc, enum mmc_bus_timing timing)
{
	uint32_t reg;

	reg = READ4(sc, SDMMC_UHS_REG);
	if (timing == bus_timing_uhs_ddr50 ||
	    timing == bus_timing_mmc_ddr52 ||
	    timing == bus_timing_mmc_hs400)
		reg |= (SDMMC_UHS_REG_DDR);
	else
		reg &= ~(SDMMC_UHS_REG_DDR);
	WRITE4(sc, SDMMC_UHS_REG, reg);
}

static int
dwmmc_update_ios(device_t brdev, device_t reqdev)
{
	struct dwmmc_softc *sc;
	struct mmc_ios *ios;
	int ret = 0;

	sc = device_get_softc(brdev);
	ios = &sc->host.ios;

	dprintf("Setting up clk %u bus_width %d, timing: %d\n",
		ios->clock, ios->bus_width, ios->timing);

	switch (ios->power_mode) {
	case power_on:
		break;
	case power_off:
		WRITE4(sc, SDMMC_PWREN, 0);
		break;
	case power_up:
		WRITE4(sc, SDMMC_PWREN, 1);
		break;
	}

	mmc_fdt_set_power(&sc->mmc_helper, ios->power_mode);

	if (ios->bus_width == bus_width_8)
		WRITE4(sc, SDMMC_CTYPE, SDMMC_CTYPE_8BIT);
	else if (ios->bus_width == bus_width_4)
		WRITE4(sc, SDMMC_CTYPE, SDMMC_CTYPE_4BIT);
	else
		WRITE4(sc, SDMMC_CTYPE, 0);

	if ((sc->hwtype & HWTYPE_MASK) == HWTYPE_EXYNOS) {
		/* XXX: take care about DDR or SDR use here */
		WRITE4(sc, SDMMC_CLKSEL, sc->sdr_timing);
	}

	dwmmc_set_ddr(sc, ios->timing);

	if (sc->update_ios)
		ret = sc->update_ios(sc, ios);

	dwmmc_setup_bus(sc, ios->clock);

	return (ret);
}

static int
dma_done(struct dwmmc_softc *sc, struct mmc_command *cmd)
{
	struct mmc_data *data;

	/* Once per transfer: the DMA interrupt and error recovery both call. */
	if (!sc->buf_loaded)
		return (0);
	sc->buf_loaded = false;

	data = cmd->data;

	if (data->flags & MMC_DATA_WRITE)
		bus_dmamap_sync(sc->buf_tag, sc->buf_map,
			BUS_DMASYNC_POSTWRITE);
	else
		bus_dmamap_sync(sc->buf_tag, sc->buf_map,
			BUS_DMASYNC_POSTREAD);

	bus_dmamap_sync(sc->desc_tag, sc->desc_map,
	    BUS_DMASYNC_POSTWRITE);

	bus_dmamap_unload(sc->buf_tag, sc->buf_map);

	return (0);
}

static int
dma_stop(struct dwmmc_softc *sc)
{
	int reg;

	reg = READ4(sc, SDMMC_CTRL);
	reg &= ~(SDMMC_CTRL_USE_IDMAC);
	reg |= (SDMMC_CTRL_DMA_RESET);
	WRITE4(sc, SDMMC_CTRL, reg);

	reg = READ4(sc, SDMMC_BMOD);
	reg &= ~(SDMMC_BMOD_DE | SDMMC_BMOD_FB);
	reg |= (SDMMC_BMOD_SWR);
	WRITE4(sc, SDMMC_BMOD, reg);

	return (0);
}

static int
dma_prepare(struct dwmmc_softc *sc, struct mmc_command *cmd)
{
	struct mmc_data *data;
	int err;
	int reg;

	data = cmd->data;

	reg = READ4(sc, SDMMC_INTMASK);
	reg &= ~(SDMMC_INTMASK_TXDR | SDMMC_INTMASK_RXDR);
	WRITE4(sc, SDMMC_INTMASK, reg);
	dprintf("%s: bus_dmamap_load size: %zu\n", __func__, data->len);
	err = bus_dmamap_load(sc->buf_tag, sc->buf_map,
		data->data, data->len, dwmmc_ring_setup,
		sc, BUS_DMA_NOWAIT);
	if (err != 0)
		panic("dmamap_load failed\n");
	sc->buf_loaded = true;

	/* Ensure the device can see the desc */
	bus_dmamap_sync(sc->desc_tag, sc->desc_map,
	    BUS_DMASYNC_PREWRITE);

	if (data->flags & MMC_DATA_WRITE)
		bus_dmamap_sync(sc->buf_tag, sc->buf_map,
			BUS_DMASYNC_PREWRITE);
	else
		bus_dmamap_sync(sc->buf_tag, sc->buf_map,
			BUS_DMASYNC_PREREAD);

	reg = (DEF_MSIZE << SDMMC_FIFOTH_MSIZE_S);
	reg |= ((sc->fifo_depth / 2) - 1) << SDMMC_FIFOTH_RXWMARK_S;
	reg |= (sc->fifo_depth / 2) << SDMMC_FIFOTH_TXWMARK_S;

	WRITE4(sc, SDMMC_FIFOTH, reg);
	wmb();

	reg = READ4(sc, SDMMC_CTRL);
	reg |= (SDMMC_CTRL_USE_IDMAC | SDMMC_CTRL_DMA_ENABLE);
	WRITE4(sc, SDMMC_CTRL, reg);
	wmb();

	reg = READ4(sc, SDMMC_BMOD);
	reg |= (SDMMC_BMOD_DE | SDMMC_BMOD_FB);
	WRITE4(sc, SDMMC_BMOD, reg);

	/* Start */
	WRITE4(sc, SDMMC_PLDMND, 1);

	return (0);
}

static int
pio_prepare(struct dwmmc_softc *sc, struct mmc_command *cmd)
{
	struct mmc_data *data;
	int reg;

	data = cmd->data;
	data->xfer_len = 0;

	reg = (DEF_MSIZE << SDMMC_FIFOTH_MSIZE_S);
	reg |= ((sc->fifo_depth / 2) - 1) << SDMMC_FIFOTH_RXWMARK_S;
	reg |= (sc->fifo_depth / 2) << SDMMC_FIFOTH_TXWMARK_S;

	WRITE4(sc, SDMMC_FIFOTH, reg);
	wmb();

	return (0);
}

static void
pio_read(struct dwmmc_softc *sc, struct mmc_command *cmd)
{
	struct mmc_data *data;
	uint32_t *p, status;

	if (cmd == NULL || cmd->data == NULL)
		return;

	data = cmd->data;
	if ((data->flags & MMC_DATA_READ) == 0)
		return;

	KASSERT((data->xfer_len & 3) == 0, ("xfer_len not aligned"));
	p = (uint32_t *)data->data + (data->xfer_len >> 2);

	while (data->xfer_len < data->len) {
		status = READ4(sc, SDMMC_STATUS);
		if (status & SDMMC_STATUS_FIFO_EMPTY)
			break;
		*p++ = READ4(sc, SDMMC_DATA);
		data->xfer_len += 4;
	}

	WRITE4(sc, SDMMC_RINTSTS, SDMMC_INTMASK_RXDR);
}

static void
pio_write(struct dwmmc_softc *sc, struct mmc_command *cmd)
{
	struct mmc_data *data;
	uint32_t *p, status;

	if (cmd == NULL || cmd->data == NULL)
		return;

	data = cmd->data;
	if ((data->flags & MMC_DATA_WRITE) == 0)
		return;

	KASSERT((data->xfer_len & 3) == 0, ("xfer_len not aligned"));
	p = (uint32_t *)data->data + (data->xfer_len >> 2);

	while (data->xfer_len < data->len) {
		status = READ4(sc, SDMMC_STATUS);
		if (status & SDMMC_STATUS_FIFO_FULL)
			break;
		WRITE4(sc, SDMMC_DATA, *p++);
		data->xfer_len += 4;
	}

	WRITE4(sc, SDMMC_RINTSTS, SDMMC_INTMASK_TXDR);
}

/*
 * Card read threshold: only start a read when the RX FIFO has room for
 * a whole block, so that the card clock is never stopped in the middle
 * of a block.  Needed when the round trip delay is longer than the
 * cclk_in period, as it can be at HS200 speeds.  See SDMMC_CARDTHRCTL
 * and "Card Read Threshold" in the Rockchip RK3568 TRM (Mobile Storage
 * Host Controller).
 */
static void
dwmmc_ctrl_thld(struct dwmmc_softc *sc, struct mmc_data *data, uint32_t blksz)
{
	uint32_t enable, verid;
	int timing;

	verid = READ4(sc, SDMMC_VERID) & 0xffff;

	/* CARDTHRCTL doesn't exist before 2.40a. */
	if (verid < SDMMC_VERID_240A ||
	    (verid < SDMMC_VERID_280A && (data->flags & MMC_DATA_WRITE) != 0))
		return;

	timing = sc->host.ios.timing;

	/* The write threshold (2.80a and later) is only used for HS400. */
	if ((data->flags & MMC_DATA_WRITE) != 0 &&
	    timing != bus_timing_mmc_hs400)
		goto disable;
	enable = (data->flags & MMC_DATA_WRITE) != 0 ?
	    SDMMC_CARD_WR_THR_EN : SDMMC_CARD_RD_THR_EN;

	if (timing != bus_timing_mmc_hs200 &&
	    timing != bus_timing_uhs_sdr104 &&
	    timing != bus_timing_mmc_hs400)
		goto disable;

	if (blksz / 4 > sc->fifo_depth)
		goto disable;

	WRITE4(sc, SDMMC_CARDTHRCTL, SDMMC_SET_THLD(blksz, enable));
	return;

disable:
	WRITE4(sc, SDMMC_CARDTHRCTL, 0);
}

/* Wait for the card to release DAT0 (busy after a write or an R1b command). */
static bool
dwmmc_wait_busy(struct dwmmc_softc *sc)
{
	int i;

	for (i = 0; i < DWMMC_BUSY_TIMEOUT_US / 10; i++) {
		if ((READ4(sc, SDMMC_STATUS) & SDMMC_STATUS_DATA_BUSY) == 0)
			return (true);
		DELAY(10);
	}
	return (false);
}

/*
 * Have the card interface unit load the clock registers again (a controller
 * reset drops them there; the registers themselves keep their values).
 * Without WAIT_PRVDATA: nothing is to be waited for after a reset, and a
 * card still busy must not hold the clock off.
 */
static int
dwmmc_update_clock(struct dwmmc_softc *sc)
{
	int i;

	WRITE4(sc, SDMMC_CMD, SDMMC_CMD_UPD_CLK_ONLY | SDMMC_CMD_START);
	for (i = 0; i < DWMMC_RESET_TIMEOUT_US / 10; i++) {
		if ((READ4(sc, SDMMC_CMD) & SDMMC_CMD_START) == 0)
			return (0);
		DELAY(10);
	}
	return (EIO);
}

/*
 * Bring the controller back to idle after an error: reset the controller,
 * the FIFO and the DMA interface.  With the internal DMA, once the DMA
 * interface has dropped its request, empty the FIFO once more (a burst may
 * have been under way) and set the IDMAC up again: descriptor base, status,
 * interrupts.  Last, the card clock is loaded into the card interface unit
 * again.
 */
static int
dwmmc_recover(struct dwmmc_softc *sc)
{
	int error, i;

	DWMMC_ASSERT_LOCKED(sc);

	error = 0;
	if (!sc->use_pio)
		dma_stop(sc);
	if (dwmmc_ctrl_reset(sc, SDMMC_CTRL_RESET | SDMMC_CTRL_FIFO_RESET |
	    SDMMC_CTRL_DMA_RESET) != 0)
		error = EIO;
	WRITE4(sc, SDMMC_RINTSTS, 0xffffffff);
	if (!sc->use_pio) {
		for (i = 0; i < DWMMC_RESET_TIMEOUT_US / 10 &&
		    (READ4(sc, SDMMC_STATUS) & SDMMC_STATUS_DMA_REQ) != 0; i++)
			DELAY(10);
		if ((READ4(sc, SDMMC_STATUS) & SDMMC_STATUS_DMA_REQ) != 0) {
			device_printf(sc->dev,
			    "DMA request still pending after reset\n");
			error = EIO;
		}
		if (dwmmc_ctrl_reset(sc, SDMMC_CTRL_FIFO_RESET) != 0)
			error = EIO;
		WRITE4(sc, SDMMC_DBADDR, sc->desc_ring_paddr);
		WRITE4(sc, SDMMC_IDSTS, SDMMC_IDINTEN_MASK);
		WRITE4(sc, SDMMC_IDINTEN, (SDMMC_IDINTEN_NI |
		    SDMMC_IDINTEN_RI | SDMMC_IDINTEN_TI));
	}
	if (dwmmc_update_clock(sc) != 0) {
		device_printf(sc->dev, "clock update failed after reset\n");
		error = EIO;
	}
	WRITE4(sc, SDMMC_RINTSTS, 0xffffffff);
	return (error);
}

/*
 * Send CMD12 with the stop/abort flag: the card interface unit ends the
 * transfer under way, the card goes back to the transfer state.  Polled
 * (the controller's interrupts are masked); *resp is the R1 status when the
 * card answered.  A response timeout alone means the card was not in a
 * transfer (CMD12 is illegal in the transfer state): nothing to stop.
 */
static int
dwmmc_send_stop(struct dwmmc_softc *sc, uint32_t *resp)
{
	uint32_t done, reg;
	int i;

	*resp = 0;
	done = SDMMC_INTMASK_CMD_DONE | DWMMC_CMD_ERR_FLAGS |
	    SDMMC_INTMASK_HLE;
	/* The command register must have taken the previous command. */
	for (i = 0; i < DWMMC_ABORT_TIMEOUT_US / 10 &&
	    (READ4(sc, SDMMC_CMD) & SDMMC_CMD_START) != 0; i++)
		DELAY(10);
	if ((READ4(sc, SDMMC_CMD) & SDMMC_CMD_START) != 0)
		return (DWMMC_STOP_STUCK);
	WRITE4(sc, SDMMC_RINTSTS, done);
	WRITE4(sc, SDMMC_CMDARG, 0);
	wmb();
	WRITE4(sc, SDMMC_CMD, MMC_STOP_TRANSMISSION | SDMMC_CMD_STOP_ABORT |
	    SDMMC_CMD_RESP_EXP | SDMMC_CMD_RESP_CRC | SDMMC_CMD_USE_HOLD_REG |
	    SDMMC_CMD_START);
	reg = 0;
	for (i = 0; i < DWMMC_ABORT_TIMEOUT_US / 10; i++) {
		reg = READ4(sc, SDMMC_RINTSTS) & done;
		if (reg != 0)
			break;
		DELAY(10);
	}
	if (reg == SDMMC_INTMASK_CMD_DONE)
		*resp = READ4(sc, SDMMC_RESP0);
	else if (reg != 0) {
		/*
		 * After an error the command FSM still runs out its NCC
		 * wait; a command issued before it is idle can get lost.
		 */
		for (i = 0; i < 1000 && (READ4(sc, SDMMC_STATUS) &
		    SDMMC_STATUS_CMD_FSM_MASK) != 0; i++)
			DELAY(1);
	}
	WRITE4(sc, SDMMC_RINTSTS, done);
	if (reg == 0)
		return (DWMMC_STOP_STUCK);
	if (reg == SDMMC_INTMASK_CMD_DONE)
		return (DWMMC_STOP_ANSWERED);
	if ((reg & ~SDMMC_INTMASK_CMD_DONE) == SDMMC_INTMASK_RTO)
		return (DWMMC_STOP_NORESP);
	*resp = reg;
	return (DWMMC_STOP_ERROR);
}

static const char *
dwmmc_stop_str(int r)
{

	switch (r) {
	case DWMMC_STOP_ANSWERED:
		return ("answered");
	case DWMMC_STOP_NORESP:
		return ("no response (card not in a transfer)");
	case DWMMC_STOP_ERROR:
		return ("error");
	default:
		return ("did not complete");
	}
}

/*
 * The card's busy after CMD12 (programming, after a write): sleep-wait, in
 * the abort task, the softc mutex dropped while asleep.
 */
static bool
dwmmc_wait_busy_sleep(struct dwmmc_softc *sc)
{
	sbintime_t end;

	DWMMC_ASSERT_LOCKED(sc);
	end = getsbinuptime() + DWMMC_BUSY_TIMEOUT_US * SBT_1US;
	while ((READ4(sc, SDMMC_STATUS) & SDMMC_STATUS_DATA_BUSY) != 0) {
		if (getsbinuptime() >= end)
			return (false);
		msleep_sbt(&sc->aborting, &sc->sc_mtx, 0, "dwmmcbsy", SBT_1MS,
		    0, 0);
	}
	return (true);
}

/*
 * End a data command that failed -- a data error, an error of the command
 * itself (status: MINTSTS), or the request watchdog (status 0) -- and bring
 * the controller back to idle.  Left alone, the card interface unit still
 * waits for the rest of the transfer: the next data command (WAIT_PRVDATA)
 * never starts, and the card stays in the data or receive state.
 *
 * CMD12 goes first, while the DMA still drains the FIFO: with the FIFO full
 * the card clock stops, and no command could go out.  Then the DMA is
 * stopped, the card's busy after CMD12 (R1b) waited for, the controller
 * reset, and the buffer unloaded.  A CMD12 that did not complete before the
 * reset (card clock stopped, controller wedged) is sent once more after it.
 * Like the Linux driver, no CMD12 after a data read timeout or an end bit
 * error; mmcsd(4) checks the card state (CMD13) before it retries.
 */
static void
dwmmc_abort_data(struct dwmmc_softc *sc, struct mmc_command *cmd,
    uint32_t status, bool injected)
{
	struct timespec dt;
	uint32_t bytcnt, idsts, resp, rintsts, st, tbbcnt, tcbcnt;
	int error, r1, r2;
	bool notbusy, stop;
	char cmd12[64];

	DWMMC_ASSERT_LOCKED(sc);

	if (status != 0)
		sc->data_errors++;
	rintsts = READ4(sc, SDMMC_RINTSTS);
	st = READ4(sc, SDMMC_STATUS);
	idsts = READ4(sc, SDMMC_IDSTS);
	bytcnt = READ4(sc, SDMMC_BYTCNT);
	tcbcnt = READ4(sc, SDMMC_TCBCNT);
	tbbcnt = READ4(sc, SDMMC_TBBCNT);

	stop = cmd->data != NULL && dwmmc_block_rw(cmd->opcode) &&
	    (status & (SDMMC_INTMASK_DRT | SDMMC_INTMASK_EBE)) == 0;
	r1 = r2 = -1;
	resp = 0;
	if (stop)
		r1 = dwmmc_send_stop(sc, &resp);
	if (cmd->data != NULL && !sc->use_pio)
		dma_stop(sc);
	notbusy = dwmmc_wait_busy_sleep(sc);
	error = dwmmc_recover(sc);
	if (cmd->data != NULL && !sc->use_pio)
		dma_done(sc, cmd);
	if (r1 == DWMMC_STOP_STUCK) {
		r2 = dwmmc_send_stop(sc, &resp);
		notbusy = dwmmc_wait_busy_sleep(sc);
		/* Its status bits must not reach the next command. */
		WRITE4(sc, SDMMC_RINTSTS, ~SDMMC_INTMASK_CD);
	}

	if (r1 < 0)
		snprintf(cmd12, sizeof(cmd12), "not sent");
	else if (r2 < 0)
		snprintf(cmd12, sizeof(cmd12), "%s %#x", dwmmc_stop_str(r1),
		    resp);
	else
		snprintf(cmd12, sizeof(cmd12), "%s, after reset %s %#x",
		    dwmmc_stop_str(r1), dwmmc_stop_str(r2), resp);
	nanouptime(&dt);
	timespecsub(&dt, &sc->abort_t0, &dt);
	if (ppsratecheck(&sc->err_time, &sc->err_pps, DWMMC_ERR_PPS))
		device_printf(sc->dev, "CMD%u arg %#x len %zu: %s, "
		    "MINTSTS %b%s RINTSTS %#x STATUS %#x IDSTS %#x BYTCNT %u "
		    "TCBCNT %u TBBCNT %u; CMD12 %s%s%s; abort %jd us\n",
		    cmd->opcode, cmd->arg,
		    cmd->data != NULL ? cmd->data->len : 0,
		    status != 0 ? "error" : "timeout", status, DWMMC_INT_BITS,
		    injected ? " (injected)" : "", rintsts, st, idsts, bytcnt,
		    tcbcnt, tbbcnt, cmd12, notbusy ? "" : ", card still busy",
		    error != 0 ? ", controller reset FAILED" : "",
		    (intmax_t)dt.tv_sec * 1000000 + dt.tv_nsec / 1000);
}

/*
 * A command failed in a way that leaves the controller busy (see
 * dwmmc_abort_data()): mask the controller's interrupts and hand it to the
 * abort task, which completes the request.  Called from the interrupt
 * handler and the request watchdog, with the softc mutex held.
 */
static void
dwmmc_abort_start(struct dwmmc_softc *sc, uint32_t status, bool injected)
{

	DWMMC_ASSERT_LOCKED(sc);

	nanouptime(&sc->abort_t0);
	sc->aborting = true;
	sc->abort_status = status;
	sc->abort_injected = injected;
	sc->inject_pending = false;
	sc->inject_swallow = false;
	callout_stop(&sc->req_callout);
	sc->abort_intmask = READ4(sc, SDMMC_INTMASK);
	WRITE4(sc, SDMMC_INTMASK, 0);
	if (!sc->use_pio)
		WRITE4(sc, SDMMC_IDINTEN, 0);
	taskqueue_enqueue(sc->abort_tq, &sc->abort_task);
}

static void
dwmmc_abort_task(void *arg, int pending __unused)
{
	struct dwmmc_softc *sc;
	struct mmc_command *cmd;

	sc = arg;
	DWMMC_LOCK(sc);
	if (!sc->aborting) {
		DWMMC_UNLOCK(sc);
		return;
	}
	cmd = sc->curcmd;
	if (cmd != NULL)
		dwmmc_abort_data(sc, cmd, sc->abort_status,
		    sc->abort_injected);
	else
		/* Given up on meanwhile (a tuning command): just reset. */
		(void)dwmmc_recover(sc);
	WRITE4(sc, SDMMC_INTMASK, sc->abort_intmask);
	if (cmd != NULL) {
		/*
		 * Still "aborting" here: dwmmc_next_operation() completes the
		 * request without waiting for the card's busy once more
		 * (dwmmc_abort_data() has just done that).
		 */
		sc->cmd_done = 1;
		sc->flags &= ~(PENDING_CMD | PENDING_STOP);
		dwmmc_next_operation(sc);
	}
	sc->aborting = false;
	DWMMC_UNLOCK(sc);
}

/*
 * Watchdog for commands whose completion interrupt never arrives: dump the
 * controller state and have the abort task reset the data path and fail
 * the command.
 */
static void
dwmmc_req_timeout(void *arg)
{
	struct dwmmc_softc *sc = arg;
	struct mmc_command *cmd;

	DWMMC_ASSERT_LOCKED(sc);

	cmd = sc->curcmd;
	if (cmd == NULL || sc->aborting)
		return;

	device_printf(sc->dev, "request timeout: cmd %u arg %#x "
	    "RINTSTS %#x MINTSTS %#x STATUS %#x IDSTS %#x CMD %#x "
	    "BYTCNT %u TCBCNT %u TBBCNT %u CLKDIV %#x\n", cmd->opcode,
	    cmd->arg, READ4(sc, SDMMC_RINTSTS), READ4(sc, SDMMC_MINTSTS),
	    READ4(sc, SDMMC_STATUS), READ4(sc, SDMMC_IDSTS),
	    READ4(sc, SDMMC_CMD), READ4(sc, SDMMC_BYTCNT),
	    READ4(sc, SDMMC_TCBCNT), READ4(sc, SDMMC_TBBCNT),
	    READ4(sc, SDMMC_CLKDIV));

	sc->req_timeouts++;
	cmd->error = MMC_ERR_TIMEOUT;
	dwmmc_abort_start(sc, 0, false);
}

static void
dwmmc_start_cmd(struct dwmmc_softc *sc, struct mmc_command *cmd)
{
	struct mmc_data *data;
	uint32_t blksz;
	uint32_t cmdr;

	dprintf("%s\n", __func__);

	DWMMC_ASSERT_LOCKED(sc);

	sc->curcmd = cmd;
	data = cmd->data;

#ifndef MMCCAM
	/* XXX Upper layers don't always set this */
	cmd->mrq = sc->req;
#endif
	/* Begin setting up command register. */

	cmdr = cmd->opcode;

	dprintf("cmd->opcode 0x%08x\n", cmd->opcode);

	if (cmd->opcode == MMC_STOP_TRANSMISSION ||
	    cmd->opcode == MMC_GO_IDLE_STATE ||
	    cmd->opcode == MMC_GO_INACTIVE_STATE)
		cmdr |= SDMMC_CMD_STOP_ABORT;
	else if (cmd->opcode != MMC_SEND_STATUS && data)
		cmdr |= SDMMC_CMD_WAIT_PRVDATA;

	/* Set up response handling. */
	if (MMC_RSP(cmd->flags) != MMC_RSP_NONE) {
		cmdr |= SDMMC_CMD_RESP_EXP;
		if (cmd->flags & MMC_RSP_136)
			cmdr |= SDMMC_CMD_RESP_LONG;
	}

	if (cmd->flags & MMC_RSP_CRC)
		cmdr |= SDMMC_CMD_RESP_CRC;

	/*
	 * XXX: Not all platforms want this.
	 */
	cmdr |= SDMMC_CMD_USE_HOLD_REG;

	if ((sc->flags & CARD_INIT_DONE) == 0) {
		sc->flags |= (CARD_INIT_DONE);
		cmdr |= SDMMC_CMD_SEND_INIT;
	}

	if (data) {
		if ((cmd->opcode == MMC_WRITE_MULTIPLE_BLOCK ||
		     cmd->opcode == MMC_READ_MULTIPLE_BLOCK) &&
		     sc->use_auto_stop)
			cmdr |= SDMMC_CMD_SEND_ASTOP;

		cmdr |= SDMMC_CMD_DATA_EXP;
		if (data->flags & MMC_DATA_STREAM)
			cmdr |= SDMMC_CMD_MODE_STREAM;
		if (data->flags & MMC_DATA_WRITE)
			cmdr |= SDMMC_CMD_DATA_WRITE;

		WRITE4(sc, SDMMC_TMOUT, 0xffffffff);
#ifdef MMCCAM
		if (cmd->data->flags & MMC_DATA_BLOCK_SIZE) {
			WRITE4(sc, SDMMC_BLKSIZ, cmd->data->block_size);
			WRITE4(sc, SDMMC_BYTCNT, cmd->data->len);
		} else
#endif
		{
			WRITE4(sc, SDMMC_BYTCNT, data->len);
			blksz = (data->len < MMC_SECTOR_SIZE) ? \
				data->len : MMC_SECTOR_SIZE;
			WRITE4(sc, SDMMC_BLKSIZ, blksz);
		}

		dwmmc_ctrl_thld(sc, data, READ4(sc, SDMMC_BLKSIZ));

		if (sc->use_pio) {
			pio_prepare(sc, cmd);
		} else {
			dma_prepare(sc, cmd);
		}
		wmb();
	}

	dprintf("cmdr 0x%08x\n", cmdr);

#ifdef DWMMC_FAULT_INJECT
	/*
	 * Fault injection: the inject_data_err'th block read (or write), and
	 * the inject_burst - 1 after it.
	 */
	sc->inject_pending = false;
	sc->inject_swallow = false;
	if (sc->inject_burst <= 1)
		sc->inject_left = 0;
	if (data != NULL && dwmmc_block_rw(cmd->opcode) &&
	    ((data->flags & MMC_DATA_READ) != 0 || sc->inject_writes != 0) &&
	    (sc->inject_arg_max == 0 || (cmd->arg >= sc->inject_arg_min &&
	    cmd->arg < sc->inject_arg_max))) {
		if (sc->inject_left > 0) {
			sc->inject_left--;
			sc->inject_pending = true;
		} else if (sc->inject_data_err > 0 &&
		    --sc->inject_data_err == 0) {
			sc->inject_pending = true;
			sc->inject_left = imax(sc->inject_burst, 1) - 1;
		}
	}
#endif

	callout_reset_sbt(&sc->req_callout,
	    (data != NULL || (cmd->flags & MMC_RSP_BUSY) != 0 ?
	    DWMMC_REQ_TIMEOUT : DWMMC_SIMPLE_REQ_TIMEOUT) * SBT_1S, 0,
	    dwmmc_req_timeout, sc, 0);
	WRITE4(sc, SDMMC_CMDARG, cmd->arg);
	wmb();
	WRITE4(sc, SDMMC_CMD, cmdr | SDMMC_CMD_START);
};

static void
dwmmc_next_operation(struct dwmmc_softc *sc)
{
#ifdef MMCCAM
	union ccb *ccb;
#else
	struct mmc_request *req;
#endif
	struct mmc_command *cmd;

	dprintf("%s\n", __func__);
	DWMMC_ASSERT_LOCKED(sc);

#ifdef MMCCAM
	ccb = sc->ccb;
	if (ccb != NULL)
		cmd = &ccb->mmcio.cmd;
	else if (sc->tune_cmd != NULL)
		cmd = sc->tune_cmd;
	else
		return;
#else
	req = sc->req;
	if (req == NULL)
		return;
	cmd = req->cmd;
#endif

	sc->acd_rcvd = 0;
	sc->dto_rcvd = 0;
	sc->cmd_done = 0;

	/*
	 * XXX: Wait until card is still busy.
	 * We do need this to prevent data timeouts,
	 * mostly caused by multi-block write command
	 * followed by single-read.
	 * A card that stays busy fails the command about to be sent (not
	 * the system): the request completes with an error.  The abort task
	 * has waited already when it completes the request.
	 */
	if (!(sc->aborting && (sc->flags & PENDING_CMD) == 0) &&
	    !dwmmc_wait_busy(sc)) {
		if (ppsratecheck(&sc->err_time, &sc->err_pps, DWMMC_ERR_PPS))
			device_printf(sc->dev,
			    "card still busy after %d ms%s\n",
			    DWMMC_BUSY_TIMEOUT_US / 1000,
			    (sc->flags & PENDING_CMD) != 0 ?
			    ", command not sent" : "");
		if (sc->flags & PENDING_CMD) {
			sc->flags &= ~PENDING_CMD;
			cmd->error = MMC_ERR_TIMEOUT;
		}
	}

	if (sc->flags & PENDING_CMD) {
		sc->flags &= ~PENDING_CMD;
		dwmmc_start_cmd(sc, cmd);
		return;
	} else if (sc->flags & PENDING_STOP && !sc->use_auto_stop) {
		sc->flags &= ~PENDING_STOP;
		/// XXX: What to do with this?
		//dwmmc_start_cmd(sc, req->stop);
		return;
	}

	/* A command that succeeded has had its buffer synced and unloaded. */
	KASSERT(cmd->error != MMC_ERR_NONE || !sc->buf_loaded,
	    ("%s: CMD%u done with its DMA buffer still loaded", __func__,
	    cmd->opcode));
	callout_stop(&sc->req_callout);
	sc->curcmd = NULL;
#ifdef MMCCAM
	if (ccb == NULL) {
		/* Internal tuning command, wake up the waiter. */
		sc->tune_done = 1;
		wakeup(&sc->tune_done);
		return;
	}
	ccb->ccb_h.status =
		(ccb->mmcio.cmd.error == 0 ? CAM_REQ_CMP : CAM_REQ_CMP_ERR);
	xpt_done(ccb);
	sc->ccb = NULL;
#else
	req->done(req);
	sc->req = NULL;
#endif
}

#ifndef MMCCAM
static int
dwmmc_request(device_t brdev, device_t reqdev, struct mmc_request *req)
{
	struct dwmmc_softc *sc;

	dprintf("%s\n", __func__);

	sc = device_get_softc(brdev);

	DWMMC_LOCK(sc);
	if (sc->req != NULL) {
		DWMMC_UNLOCK(sc);
		return (EBUSY);
	}
	sc->req = req;
	sc->flags |= PENDING_CMD;
	if (sc->req->stop)
		sc->flags |= PENDING_STOP;

	dwmmc_next_operation(sc);
	DWMMC_UNLOCK(sc);

	return (0);
}

static int
dwmmc_get_ro(device_t brdev, device_t reqdev)
{

	dprintf("%s\n", __func__);

	return (0);
}

static int
dwmmc_acquire_host(device_t brdev, device_t reqdev)
{
	struct dwmmc_softc *sc;

	sc = device_get_softc(brdev);

	DWMMC_LOCK(sc);
	while (sc->bus_busy)
		msleep(sc, &sc->sc_mtx, PZERO, "dwmmcah", hz / 5);
	sc->bus_busy++;
	DWMMC_UNLOCK(sc);
	return (0);
}

static int
dwmmc_release_host(device_t brdev, device_t reqdev)
{
	struct dwmmc_softc *sc;

	sc = device_get_softc(brdev);

	DWMMC_LOCK(sc);
	sc->bus_busy--;
	wakeup(sc);
	DWMMC_UNLOCK(sc);
	return (0);
}
#endif	/* !MMCCAM */

static int
dwmmc_read_ivar(device_t bus, device_t child, int which, uintptr_t *result)
{
	struct dwmmc_softc *sc;

	sc = device_get_softc(bus);

	switch (which) {
	default:
		return (EINVAL);
	case MMCBR_IVAR_BUS_MODE:
		*(int *)result = sc->host.ios.bus_mode;
		break;
	case MMCBR_IVAR_BUS_WIDTH:
		*(int *)result = sc->host.ios.bus_width;
		break;
	case MMCBR_IVAR_CHIP_SELECT:
		*(int *)result = sc->host.ios.chip_select;
		break;
	case MMCBR_IVAR_CLOCK:
		*(int *)result = sc->host.ios.clock;
		break;
	case MMCBR_IVAR_F_MIN:
		*(int *)result = sc->host.f_min;
		break;
	case MMCBR_IVAR_F_MAX:
		*(int *)result = sc->host.f_max;
		break;
	case MMCBR_IVAR_HOST_OCR:
		*(int *)result = sc->host.host_ocr;
		break;
	case MMCBR_IVAR_MODE:
		*(int *)result = sc->host.mode;
		break;
	case MMCBR_IVAR_OCR:
		*(int *)result = sc->host.ocr;
		break;
	case MMCBR_IVAR_POWER_MODE:
		*(int *)result = sc->host.ios.power_mode;
		break;
	case MMCBR_IVAR_VDD:
		*(int *)result = sc->host.ios.vdd;
		break;
	case MMCBR_IVAR_VCCQ:
		*(int *)result = sc->host.ios.vccq;
		break;
	case MMCBR_IVAR_CAPS:
		*(int *)result = sc->host.caps;
		break;
	case MMCBR_IVAR_MAX_DATA:
		*(int *)result = DWMMC_MAX_DATA;
		break;
	case MMCBR_IVAR_TIMING:
		*(int *)result = sc->host.ios.timing;
		break;
	}
	return (0);
}

static int
dwmmc_write_ivar(device_t bus, device_t child, int which, uintptr_t value)
{
	struct dwmmc_softc *sc;

	sc = device_get_softc(bus);

	switch (which) {
	default:
		return (EINVAL);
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
	case MMCBR_IVAR_TIMING:
		sc->host.ios.timing = value;
		break;
	case MMCBR_IVAR_VCCQ:
		sc->host.ios.vccq = value;
		break;
	/* These are read-only */
	case MMCBR_IVAR_CAPS:
	case MMCBR_IVAR_HOST_OCR:
	case MMCBR_IVAR_F_MIN:
	case MMCBR_IVAR_F_MAX:
	case MMCBR_IVAR_MAX_DATA:
		return (EINVAL);
	}
	return (0);
}

#ifdef MMCCAM
/* Note: this function likely belongs to the specific driver impl */
static int
dwmmc_switch_vccq(device_t dev, device_t child __unused)
{
	struct dwmmc_softc *sc;
	int error, max_uvolt, min_uvolt;

	sc = device_get_softc(dev);

	switch (sc->host.ios.vccq) {
	case vccq_120:
		min_uvolt = 1100000;
		max_uvolt = 1300000;
		break;
	case vccq_180:
		min_uvolt = 1700000;
		max_uvolt = 1950000;
		break;
	case vccq_330:
		min_uvolt = 2700000;
		max_uvolt = 3600000;
		break;
	default:
		return (EOPNOTSUPP);
	}

	/*
	 * Without a VQMMC regulator the signaling voltage is fixed by the
	 * board; only assume the default 3.3V is available.
	 */
	if (sc->vqmmc == NULL)
		return (sc->host.ios.vccq == vccq_330 ? 0 : EOPNOTSUPP);

	error = regulator_set_voltage(sc->vqmmc, min_uvolt, max_uvolt);
	if (error != 0) {
		device_printf(dev, "cannot set vqmmc to %d-%d uV: %d\n",
		    min_uvolt, max_uvolt, error);
		return (error);
	}

	return (0);
}

/*
 * Standard JEDEC eMMC tuning block patterns.  These could be shared with
 * other host drivers and may be moved to a generic MMC helper later.
 */
static const uint8_t tuning_blk_pattern_4bit[MMC_TUNING_LEN] = {
	0xff, 0x0f, 0xff, 0x00, 0xff, 0xcc, 0xc3, 0xcc,
	0xc3, 0x3c, 0xcc, 0xff, 0xfe, 0xff, 0xfe, 0xef,
	0xff, 0xdf, 0xff, 0xdd, 0xff, 0xfb, 0xff, 0xfb,
	0xbf, 0xff, 0x7f, 0xff, 0x77, 0xf7, 0xbd, 0xef,
	0xff, 0xf0, 0xff, 0xf0, 0x0f, 0xfc, 0xcc, 0x3c,
	0xcc, 0x33, 0xcc, 0xcf, 0xff, 0xef, 0xff, 0xee,
	0xff, 0xfd, 0xff, 0xfd, 0xdf, 0xff, 0xbf, 0xff,
	0xbb, 0xff, 0xf7, 0xff, 0xf7, 0x7f, 0x7b, 0xde,
};

static const uint8_t tuning_blk_pattern_8bit[MMC_TUNING_LEN_HS200] = {
	0xff, 0xff, 0x00, 0xff, 0xff, 0xff, 0x00, 0x00,
	0xff, 0xff, 0xcc, 0xcc, 0xcc, 0x33, 0xcc, 0xcc,
	0xcc, 0x33, 0x33, 0xcc, 0xcc, 0xcc, 0xff, 0xff,
	0xff, 0xee, 0xff, 0xff, 0xff, 0xee, 0xee, 0xff,
	0xff, 0xff, 0xdd, 0xff, 0xff, 0xff, 0xdd, 0xdd,
	0xff, 0xff, 0xff, 0xbb, 0xff, 0xff, 0xff, 0xbb,
	0xbb, 0xff, 0xff, 0xff, 0x77, 0xff, 0xff, 0xff,
	0x77, 0x77, 0xff, 0x77, 0xbb, 0xdd, 0xee, 0xff,
	0xff, 0xff, 0xff, 0x00, 0xff, 0xff, 0xff, 0x00,
	0x00, 0xff, 0xff, 0xcc, 0xcc, 0xcc, 0x33, 0xcc,
	0xcc, 0xcc, 0x33, 0x33, 0xcc, 0xcc, 0xcc, 0xff,
	0xff, 0xff, 0xee, 0xff, 0xff, 0xff, 0xee, 0xee,
	0xff, 0xff, 0xff, 0xdd, 0xff, 0xff, 0xff, 0xdd,
	0xdd, 0xff, 0xff, 0xff, 0xbb, 0xff, 0xff, 0xff,
	0xbb, 0xbb, 0xff, 0xff, 0xff, 0x77, 0xff, 0xff,
	0xff, 0x77, 0x77, 0xff, 0x77, 0xbb, 0xdd, 0xee,
};

int
dwmmc_send_tuning(struct dwmmc_softc *sc, uint32_t opcode)
{
	struct mmc_command cmd;
	struct mmc_data data;
	const uint8_t *pattern;
	size_t len;
	int error, rv;

	switch (sc->host.ios.bus_width) {
	case bus_width_8:
		pattern = tuning_blk_pattern_8bit;
		len = sizeof(tuning_blk_pattern_8bit);
		break;
	case bus_width_4:
		pattern = tuning_blk_pattern_4bit;
		len = sizeof(tuning_blk_pattern_4bit);
		break;
	default:
		return (EINVAL);
	}

	memset(&cmd, 0, sizeof(cmd));
	memset(&data, 0, sizeof(data));
	memset(sc->tune_buf, 0, len);
	cmd.opcode = opcode;
	cmd.flags = MMC_RSP_R1 | MMC_CMD_ADTC;
	cmd.data = &data;
	data.data = sc->tune_buf;
	data.len = len;
	data.flags = MMC_DATA_READ;

	DWMMC_LOCK(sc);
	if (sc->ccb != NULL || sc->tune_cmd != NULL) {
		DWMMC_UNLOCK(sc);
		return (EBUSY);
	}
	sc->tune_cmd = &cmd;
	sc->tune_done = 0;
	sc->flags |= PENDING_CMD;
	dwmmc_next_operation(sc);

	/*
	 * Wait for the interrupt handler.  A tuning block takes microseconds
	 * to transfer and errors complete the command, so give up after 50ms.
	 */
	error = 0;
	while (sc->tune_done == 0 && (error == 0 || sc->aborting))
		error = msleep(&sc->tune_done, &sc->sc_mtx, 0, "dwmmctune",
		    hz / 20 + 1);	/* the abort task completes it */

	if (sc->tune_done == 0) {
		/*
		 * The command never completed: abort it and tear down the
		 * DMA mapping.  If it did complete, the interrupt handler
		 * has already done that.
		 */
		callout_stop(&sc->req_callout);
		sc->flags &= ~PENDING_CMD;
		sc->curcmd = NULL;
		cmd.error = MMC_ERR_TIMEOUT;
		if (!sc->use_pio) {
			dma_done(sc, &cmd);
			dma_stop(sc);
		}
	}
	/* Leave the controller in a clean state for the next try. */
	if (cmd.error != MMC_ERR_NONE)
		(void)dwmmc_recover(sc);
	sc->tune_cmd = NULL;
	DWMMC_UNLOCK(sc);

	if (cmd.error == MMC_ERR_TIMEOUT)
		rv = ETIMEDOUT;
	else if (cmd.error != MMC_ERR_NONE)
		rv = EIO;
	else if (memcmp(sc->tune_buf, pattern, len) != 0)
		rv = EBADMSG;
	else
		rv = 0;
	return (rv);
}

static int
dwmmc_get_tran_settings(device_t dev, struct ccb_trans_settings_mmc *cts)
{
	struct dwmmc_softc *sc;

	sc = device_get_softc(dev);

	cts->host_ocr = sc->host.host_ocr;
	cts->host_f_min = sc->host.f_min;
	cts->host_f_max = sc->host.f_max;
	cts->host_caps = sc->host.caps;
	cts->host_max_data = DWMMC_MAX_DATA;
	memcpy(&cts->ios, &sc->host.ios, sizeof(struct mmc_ios));

	return (0);
}

static int
dwmmc_set_tran_settings(device_t dev, struct ccb_trans_settings_mmc *cts)
{
	struct dwmmc_softc *sc;
	struct mmc_ios *ios;
	struct mmc_ios *new_ios;
	int res;

	sc = device_get_softc(dev);
	ios = &sc->host.ios;

	new_ios = &cts->ios;

	/* Update only requested fields */
	if (cts->ios_valid & MMC_CLK) {
		ios->clock = new_ios->clock;
		if (bootverbose)
			device_printf(sc->dev, "Clock => %d\n", ios->clock);
	}
	if (cts->ios_valid & MMC_VDD) {
		ios->vdd = new_ios->vdd;
		if (bootverbose)
			device_printf(sc->dev, "VDD => %d\n", ios->vdd);
	}
	if (cts->ios_valid & MMC_CS) {
		ios->chip_select = new_ios->chip_select;
		if (bootverbose)
			device_printf(sc->dev, "CS => %d\n", ios->chip_select);
	}
	if (cts->ios_valid & MMC_BW) {
		ios->bus_width = new_ios->bus_width;
		if (bootverbose)
			device_printf(sc->dev, "Bus width => %d\n", ios->bus_width);
	}
	if (cts->ios_valid & MMC_PM) {
		ios->power_mode = new_ios->power_mode;
		if (bootverbose)
			device_printf(sc->dev, "Power mode => %d\n", ios->power_mode);
	}
	if (cts->ios_valid & MMC_BT) {
		ios->timing = new_ios->timing;
		if (bootverbose)
			device_printf(sc->dev, "Timing => %d\n", ios->timing);
	}
	if (cts->ios_valid & MMC_BM) {
		ios->bus_mode = new_ios->bus_mode;
		if (bootverbose)
			device_printf(sc->dev, "Bus mode => %d\n", ios->bus_mode);
	}
	if (cts->ios_valid & MMC_VCCQ) {
		ios->vccq = new_ios->vccq;
		if (bootverbose)
			device_printf(sc->dev, "VCCQ => %d\n", ios->vccq);
		res = dwmmc_switch_vccq(sc->dev, NULL);
	}

	res = dwmmc_update_ios(sc->dev, NULL);

	/*
	 * Tune the sampling point once the clock has been raised for HS200.
	 */
	if (res == 0 && (cts->ios_valid & MMC_CLK) != 0 &&
	    ios->timing == bus_timing_mmc_hs200 && ios->clock > 0 &&
	    sc->execute_tuning != NULL) {
		res = sc->execute_tuning(sc, MMC_SEND_TUNING_BLOCK_HS200);
		if (res != 0)
			device_printf(sc->dev, "HS200 tuning failed: %d\n",
			    res);
	}

	return (res);
}

static int
dwmmc_cam_request(device_t dev, union ccb *ccb)
{
	struct dwmmc_softc *sc;
	struct ccb_mmcio *mmcio;

	sc = device_get_softc(dev);
	DWMMC_LOCK(sc);

	KASSERT(ccb->ccb_h.pinfo.index == CAM_ACTIVE_INDEX,
	    ("%s: ccb %p index %d != CAM_ACTIVE_INDEX: func=%#x %s status %#x\n",
	    __func__, ccb, ccb->ccb_h.pinfo.index, ccb->ccb_h.func_code,
	    xpt_action_name(ccb->ccb_h.func_code), ccb->ccb_h.status));

	mmcio = &ccb->mmcio;

#ifdef DEBUG
	if (__predict_false(bootverbose)) {
		device_printf(sc->dev, "CMD%u arg %#x flags %#x dlen %u dflags %#x\n",
			    mmcio->cmd.opcode, mmcio->cmd.arg, mmcio->cmd.flags,
			    mmcio->cmd.data != NULL ? (unsigned int) mmcio->cmd.data->len : 0,
			    mmcio->cmd.data != NULL ? mmcio->cmd.data->flags: 0);
	}
#endif
	if (mmcio->cmd.data != NULL) {
		if (mmcio->cmd.data->len == 0 || mmcio->cmd.data->flags == 0)
			panic("%s: data %p data->len = %d, data->flags = %d -- something is b0rked",
			      __func__, mmcio->cmd.data, (int)mmcio->cmd.data->len, mmcio->cmd.data->flags);
	}

	if (sc->ccb != NULL) {
		device_printf(sc->dev, "%s: Controller still has an active command: "
		    "sc->ccb %p new ccb %p\n", __func__, sc->ccb, ccb);
		DWMMC_UNLOCK(sc);
		return (EBUSY);
	}
	sc->ccb = ccb;
	sc->flags |= PENDING_CMD;

	dwmmc_next_operation(sc);
	DWMMC_UNLOCK(sc);

	return (0);
}

static void
dwmmc_cam_poll(device_t dev)
{
	struct dwmmc_softc *sc;

	sc = device_get_softc(dev);
	dwmmc_intr(sc);
}
#endif /* MMCCAM */

static device_method_t dwmmc_methods[] = {
	/* Bus interface */
	DEVMETHOD(bus_read_ivar,	dwmmc_read_ivar),
	DEVMETHOD(bus_write_ivar,	dwmmc_write_ivar),

#ifndef MMCCAM
	/* mmcbr_if */
	DEVMETHOD(mmcbr_update_ios,	dwmmc_update_ios),
	DEVMETHOD(mmcbr_request,	dwmmc_request),
	DEVMETHOD(mmcbr_get_ro,		dwmmc_get_ro),
	DEVMETHOD(mmcbr_acquire_host,	dwmmc_acquire_host),
	DEVMETHOD(mmcbr_release_host,	dwmmc_release_host),
#endif

#ifdef MMCCAM
	/* MMCCAM interface */
	DEVMETHOD(mmc_sim_get_tran_settings,	dwmmc_get_tran_settings),
	DEVMETHOD(mmc_sim_set_tran_settings,	dwmmc_set_tran_settings),
	DEVMETHOD(mmc_sim_cam_request,		dwmmc_cam_request),
	DEVMETHOD(mmc_sim_cam_poll,		dwmmc_cam_poll),

	DEVMETHOD(bus_add_child,		bus_generic_add_child),
#endif

	DEVMETHOD_END
};

DEFINE_CLASS_0(dwmmc, dwmmc_driver, dwmmc_methods,
    sizeof(struct dwmmc_softc));
