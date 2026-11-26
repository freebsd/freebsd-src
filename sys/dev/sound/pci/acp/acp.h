/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Vladimir Kondratyev <wulf@FreeBSD.org>
 * Copyright (c) 2026 Olivier Cochard <olivier@FreeBSD.org>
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
 * AMD Audio Coprocessor (ACP): registers and the state shared between the
 * PCI driver, acp.c, and the PDM capture driver, acp-pdm.c.
 */

#ifndef _DEV_SOUND_PCI_ACP_ACP_H_
#define	_DEV_SOUND_PCI_ACP_ACP_H_

#define	ACPAXI2AXI_ATU_PAGE_SIZE_GRP_1		0x0C00
#define	ACPAXI2AXI_ATU_BASE_ADDR_GRP_1		0x0C04
#define	ACPAXI2AXI_ATU_CTRL			0x0C40
#define	ACP_SOFT_RESET				0x1000
#define	ACP_CONTROL				0x1004
#define	ACP_ZSC_DSP_CTRL			0x1014
#define	ACP_PGFSM_CONTROL			0x1024
#define	ACP_PGFSM_STATUS			0x1028
#define	ACP_CLKMUX_SEL				0x102C
#define	ACP_PIN_CONFIG				0x1440
#define	ACP_EXTERNAL_INTR_ENB			0x1A00
#define	ACP_EXTERNAL_INTR_CNTL			0x1A04
#define	ACP_EXTERNAL_INTR_STAT			0x1A0C
#define	ACP_WOV_PDM_ENABLE			0x2C04
#define	ACP_WOV_PDM_DMA_ENABLE			0x2C08
#define	ACP_WOV_RX_RINGBUFADDR			0x2C0C
#define	ACP_WOV_RX_RINGBUFSIZE			0x2C10
#define	ACP_WOV_RX_LINEARPOSITIONCNTR_HIGH	0x2C18
#define	ACP_WOV_RX_LINEARPOSITIONCNTR_LOW	0x2C1C
#define	ACP_WOV_RX_INTR_WATERMARK_SIZE		0x2C20
#define	ACP_WOV_PDM_FIFO_FLUSH			0x2C24
#define	ACP_WOV_PDM_NO_OF_CHANNELS		0x2C28
#define	ACP_WOV_PDM_DECIMATION_FACTOR		0x2C2C
#define	ACP_WOV_MISC_CTRL			0x2C5C
#define	ACP_WOV_CLK_CTRL			0x2C60
#define	ACP_SCRATCH_REG_0			0x10000

#define	ACP_SOFT_RESET_SOFTRESET_AUDDONE_MASK	0x00010001
#define	ACP_EXT_INTR_STAT_CLEAR_MASK		0xFFFFFFFF
#define	PDM_DMA_STAT				0x10
#define	PDM_DMA_INTR_MASK			0x10000

#define	ACP_PDM_ENABLE				0x01
#define	ACP_PDM_DISABLE				0x00
#define	ACP_PDM_DMA_EN_STATUS			0x02
#define	PDM_DECIMATION_FACTOR			2
#define	ACP_PDM_CLK_FREQ_MASK			0x07
#define	ACP_WOV_GAIN_CONTROL			0x18	/* 0 to 3, 6 dB steps */
#define	ACP_WOV_GAIN_SHIFT			3
#define	ACP_PDM_MAX_GAIN			3
#define	ACP_COUNTER				20000	/* polls of 5 us */

#define	ACP_SRAM_PTE_OFFSET			0x03800000
#define	PAGE_SIZE_4K_ENABLE			0x02
#define	PDM_MEM_WINDOW_START			0x4000000

#define	ACP_PDM_RATE				48000
#define	ACP_PDM_BUFSZ				65536
#define	ACP_PDM_BLKSZ_MIN			4096
#define	ACP_PDM_BLKSZ_MAX			32768
#define	ACP_PDM_BLKSZ_DEFAULT			8192

#define	acp_write_4(sc, reg, val)	bus_write_4((sc)->io, reg, val)
#define	acp_read_4(sc, reg)	bus_read_4((sc)->io, reg)

struct acp_pdm_pcminfo;

struct acp_pdm_chinfo {
	struct snd_dbuf		*buffer;
	struct pcm_channel	*channel;
	struct acp_pdm_pcminfo	*parent;
	uint64_t		start_bytecnt;
	uint64_t		hpos;	/* bytes since start, processed */
	int64_t			dc[2];	/* DC estimate per channel, Q10 */
	uint32_t		blksz;
	bool			run;
	bool			resume;	/* was running at suspend */
	bool			dc_set[2];	/* dc[] seeded */
};

/*
 * The PCI driver fills dev and io before it attaches the pcm child, calls
 * ih from its interrupt handler once the child set it, and sets intr_gone
 * once that handler is torn down: only then may the child detach.
 */
struct acp_pdm_pcminfo {
	device_t		dev;	/* the pcm child */
	struct resource		*io;
	void			(*ih)(struct acp_pdm_pcminfo *);
	struct mtx		lock;
	struct acp_pdm_chinfo	rch;
	bus_dma_tag_t		dmat;
	unsigned int		gain;
	bool			intr_gone;
	bool			muted;	/* recording level 0 */
};

#endif /* _DEV_SOUND_PCI_ACP_ACP_H_ */
