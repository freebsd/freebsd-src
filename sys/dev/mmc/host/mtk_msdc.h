/*
 * Copyright (c) 2026 Hayzam Sherif <hayzam@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _DEV_MMC_HOST_MTK_MSDC_H_
#define	_DEV_MMC_HOST_MTK_MSDC_H_

/*
 * MSDC registers.  The clock fields depend on the divider width of the
 * version, and the TOP registers sit in a second window that not every
 * version has.
 */

#define	MSDC_CFG		0x000
#define	 CFG_MODE		(1u << 0)	/* enable as MMC/SD host */
#define	 CFG_CKPDN		(1u << 1)	/* card clock free-running */
#define	 CFG_RST		(1u << 2)
#define	 CFG_PIO		(1u << 3)
#define	 CFG_CKSTB		(1u << 7)	/* card clock stable */
/* An 8- or 12-bit divider, then the clock mode, then the HS400 source. */
#define	 CFG_CKDIV_SHIFT	8
#define	 CFG_CKDIV_MASK(b)	(((1u << (b)) - 1) << CFG_CKDIV_SHIFT)
#define	 CFG_CKMOD_SHIFT(b)	(CFG_CKDIV_SHIFT + (b))
#define	 CFG_CKMOD_MASK(b)	(3u << CFG_CKMOD_SHIFT(b))
#define	 CFG_CKMOD_NODIV(b)	(1u << CFG_CKMOD_SHIFT(b))
#define	 CFG_HS400(b)		(1u << (CFG_CKMOD_SHIFT(b) + 2))
#define	MSDC_IOCON		0x004
#define	MSDC_PS			0x008
#define	 PS_DAT0		(1u << 16)
#define	MSDC_INT		0x00c
#define	MSDC_INTEN		0x010
#define	 INT_CMDRDY		(1u << 8)
#define	 INT_CMDTMO		(1u << 9)
#define	 INT_RSPCRC		(1u << 10)
#define	 INT_XFER		(1u << 12)
#define	 INT_DMA_DONE		(1u << 13)
#define	 INT_DATTMO		(1u << 14)
#define	 INT_DATCRC		(1u << 15)
#define	 INT_BD_CSUM		(1u << 17)
#define	 INT_GPD_CSUM		(1u << 18)
#define	 INT_DMA_PROTECT	(1u << 19)
#define	 INT_AXI_ERR		(1u << 23)
#define	 INT_CMD_MASK		(INT_CMDRDY | INT_CMDTMO | INT_RSPCRC)
#define	 INT_DATA_ERR		(INT_DATTMO | INT_DATCRC | INT_BD_CSUM | \
				 INT_GPD_CSUM | INT_DMA_PROTECT | INT_AXI_ERR)
#define	 INT_DATA_MASK		(INT_XFER | INT_DMA_DONE | INT_DATA_ERR)
#define	MSDC_FIFOCS		0x014
#define	 FIFO_CLEAR		(1u << 31)
#define	MSDC_TXDATA		0x018
#define	SDC_CFG			0x030
#define	 SDC_BUSWIDTH_MASK	(3u << 16)
#define	 SDC_BUSWIDTH_4		(1u << 16)
#define	 SDC_BUSWIDTH_8		(2u << 16)
#define	 SDC_SDIO		(1u << 19)
#define	 SDC_SDIOIDE		(1u << 20)
#define	 SDC_DTOC_SHIFT		24
#define	 SDC_DTOC_MASK		(0xffu << 24)
#define	SDC_CMD			0x034
#define	 CMD_OPCODE_MAX		0x3f
#define	 CMD_RSP_SHIFT		7
#define	 CMD_RSP_R1		1	/* also R5, R6 and R7 */
#define	 CMD_RSP_R2		2
#define	 CMD_RSP_R3		3	/* no CRC: R3 and R4 */
#define	 CMD_RSP_R1B		7
#define	 CMD_DTYPE_SINGLE	(1u << 11)
#define	 CMD_DTYPE_MULTI	(2u << 11)
#define	 CMD_WRITE		(1u << 13)
#define	 CMD_STOP		(1u << 14)
#define	 CMD_BLKLEN_SHIFT	16
#define	 CMD_BLKLEN_MAX		0xfff
#define	SDC_ARG			0x038
#define	SDC_STS			0x03c
#define	 STS_BUSY		(1u << 0)
#define	 STS_CMD_BUSY		(1u << 1)
#define	SDC_RESP(n)		(0x040 + (n) * 4)
#define	SDC_BLK_NUM		0x050
#define	DMA_HIGH		0x08c
#define	DMA_SA			0x090
#define	DMA_CTRL		0x098
#define	 DMA_START		(1u << 0)
#define	 DMA_STOP		(1u << 1)
#define	 DMA_DESCRIPTOR		(1u << 8)
#define	 DMA_BURST64		(6u << 12)
#define	DMA_CFG			0x09c
#define	 DMA_ACTIVE		(1u << 0)
#define	 DMA_CHECKSUM		(1u << 1)
#define	 DMA_CHECKSUM_12B	(1u << 16)
#define	PATCH0			0x0b0
#define	PATCH1			0x0b4
#define	 PATCH1_BUSY_CHECK_SEL	(1u << 7)
#define	 PATCH1_STOP_DLY_MASK	(0xfu << 8)
#define	 PATCH1_STOP_DLY_3	(3u << 8)
#define	PATCH2			0x0b8
#define	 PATCH2_SUPPORT_64G	(1u << 1)
#define	 PATCH2_RESPWAIT_MASK	(3u << 2)
#define	 PATCH2_RESPWAIT_3	(3u << 2)
#define	 PATCH2_CFGRESP		(1u << 15)
#define	 PATCH2_CFGCRCSTS	(1u << 28)
#define	EMMC50_CFG0		0x208
#define	 EMMC50_CFG_CFCSTS_SEL	(1u << 4)
#define	SDC_FIFO_CFG		0x228
#define	 SDC_FIFO_CFG_WRVALIDSEL	(1u << 24)
#define	 SDC_FIFO_CFG_RDVALIDSEL	(1u << 25)

/* Second register window: pad and sample delay control. */
#define	TOP_CONTROL		0x00
#define	 TOP_DAT_RXDLY_SEL	(1u << 13)
#define	 TOP_RX_ENHANCE		(1u << 15)
#define	TOP_CMD			0x04
#define	 TOP_CMD_RXDLY_SEL	(1u << 11)

/* Descriptor word 0. */
#define	GPD_HWO			(1u << 0)	/* hardware owns the GPD */
#define	GPD_BDP			(1u << 1)	/* GPD points to BDs */
#define	BD_EOL			(1u << 0)	/* last BD */

#define	MSDC_MAX_DATA		(512 * 1024)
#define	MSDC_MAX_SEGS		129
#define	MSDC_MAX_FREQ		52000000
#define	MSDC_POLL_US		10000	/* reset and clock handshakes */
#define	MSDC_TIMEOUT		(10 * SBT_1S)
#define	MSDC_WRITE_TIMEOUT	(30 * SBT_1S)

#endif /* _DEV_MMC_HOST_MTK_MSDC_H_ */
