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
 * Capture from the digital microphones on the PDM interface of the AMD
 * ACP, a pcm child of the PCI driver, acp.c.  The register
 * programming follows the Linux driver in sound/soc/amd/ps.
 */

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>

#include <machine/bus.h>

#include <dev/sound/pcm/sound.h>
#include <dev/sound/pci/acp/acp.h>

#include "mixer_if.h"

#define	ACP_PDM_DC_SHIFT	10	/* high-pass at about 7.5 Hz */
#define	ACP_PDM_MUTE_BYTES	(ACP_PDM_RATE / 10 * 8)	/* first 100 ms */

static uint32_t acp_pdm_fmt[] = {
	SND_FORMAT(AFMT_S32_LE, 2, 0),
	0
};

static struct pcmchan_caps acp_pdm_caps = {
	ACP_PDM_RATE, ACP_PDM_RATE, acp_pdm_fmt, 0
};

/* Wait until (register & mask) == want; 0 on success. */
static int
acp_pdm_poll(struct acp_pdm_pcminfo *scp, bus_size_t reg, uint32_t mask,
    uint32_t want)
{
	int retries;

	for (retries = 0; retries < ACP_COUNTER; retries++) {
		if ((acp_read_4(scp, reg) & mask) == want)
			return (0);
		DELAY(5);
	}
	return (ETIMEDOUT);
}

/* 64-bit count of the bytes the PDM DMA wrote since the ACP was reset. */
static uint64_t
acp_pdm_get_byte_count(struct acp_pdm_pcminfo *scp)
{
	uint32_t hi, lo;

	do {
		hi = acp_read_4(scp, ACP_WOV_RX_LINEARPOSITIONCNTR_HIGH);
		lo = acp_read_4(scp, ACP_WOV_RX_LINEARPOSITIONCNTR_LOW);
	} while (hi != acp_read_4(scp, ACP_WOV_RX_LINEARPOSITIONCNTR_HIGH));
	return (((uint64_t)hi << 32) | lo);
}

static void
acp_pdm_set_gain(struct acp_pdm_pcminfo *scp)
{
	uint32_t value;

	mtx_assert(&scp->lock, MA_OWNED);
	value = acp_read_4(scp, ACP_WOV_MISC_CTRL) & ~ACP_WOV_GAIN_CONTROL;
	acp_write_4(scp, ACP_WOV_MISC_CTRL,
	    value | scp->gain << ACP_WOV_GAIN_SHIFT);
}

static void
acp_pdm_stop(struct acp_pdm_pcminfo *scp)
{
	mtx_assert(&scp->lock, MA_OWNED);
	/* Also after a start that timed out: a late DMA must not run. */
	if ((acp_read_4(scp, ACP_WOV_PDM_DMA_ENABLE) & 0x01) != 0) {
		acp_write_4(scp, ACP_WOV_PDM_DMA_ENABLE, 0x02);
		if (acp_pdm_poll(scp, ACP_WOV_PDM_DMA_ENABLE,
		    ACP_PDM_DMA_EN_STATUS, 0) != 0)
			device_printf(scp->dev, "PDM DMA did not stop\n");
	}
	acp_write_4(scp, ACP_WOV_PDM_ENABLE, ACP_PDM_DISABLE);
	acp_write_4(scp, ACP_WOV_PDM_FIFO_FLUSH, 0x01);
	acp_write_4(scp, ACP_EXTERNAL_INTR_CNTL,
	    acp_read_4(scp, ACP_EXTERNAL_INTR_CNTL) & ~PDM_DMA_INTR_MASK);
	scp->rch.run = false;
}

static int
acp_pdm_start(struct acp_pdm_pcminfo *scp)
{
	struct acp_pdm_chinfo *ch = &scp->rch;
	bus_addr_t addr;
	u_int i, npages;

	mtx_assert(&scp->lock, MA_OWNED);
	/* Page table: one entry per 4 KB page of the (contiguous) ring. */
	addr = ch->buffer->buf_addr;
	npages = ch->buffer->bufsize / PAGE_SIZE;
	for (i = 0; i < npages; i++, addr += PAGE_SIZE) {
		acp_write_4(scp, ACP_SCRATCH_REG_0 + i * 8, (uint32_t)addr);
		acp_write_4(scp, ACP_SCRATCH_REG_0 + i * 8 + 4,
		    (uint32_t)(addr >> 32) | (1U << 31));
	}
	acp_write_4(scp, ACPAXI2AXI_ATU_BASE_ADDR_GRP_1,
	    ACP_SRAM_PTE_OFFSET | (1U << 31));
	acp_write_4(scp, ACPAXI2AXI_ATU_PAGE_SIZE_GRP_1, PAGE_SIZE_4K_ENABLE);

	acp_write_4(scp, ACP_WOV_RX_RINGBUFADDR, PDM_MEM_WINDOW_START);
	acp_write_4(scp, ACP_WOV_RX_RINGBUFSIZE, ch->buffer->bufsize);
	acp_write_4(scp, ACP_WOV_RX_INTR_WATERMARK_SIZE, ch->blksz);
	acp_write_4(scp, ACPAXI2AXI_ATU_CTRL, 0x01);

	acp_write_4(scp, ACP_EXTERNAL_INTR_CNTL,
	    acp_read_4(scp, ACP_EXTERNAL_INTR_CNTL) | PDM_DMA_INTR_MASK);
	acp_write_4(scp, ACP_WOV_PDM_NO_OF_CHANNELS, 0x00);
	acp_write_4(scp, ACP_WOV_PDM_DECIMATION_FACTOR, PDM_DECIMATION_FACTOR);
	acp_write_4(scp, ACP_WOV_CLK_CTRL, ACP_PDM_CLK_FREQ_MASK);
	acp_pdm_set_gain(scp);

	/* The count goes on across recordings; the DMA restarts at 0. */
	ch->start_bytecnt = acp_pdm_get_byte_count(scp);
	ch->hpos = 0;
	ch->dc_set[0] = ch->dc_set[1] = false;
	acp_write_4(scp, ACP_WOV_PDM_ENABLE, ACP_PDM_ENABLE);
	acp_write_4(scp, ACP_WOV_PDM_DMA_ENABLE, 0x01);
	ch->run = true;
	if (acp_pdm_poll(scp, ACP_WOV_PDM_DMA_ENABLE, ACP_PDM_DMA_EN_STATUS,
	    ACP_PDM_DMA_EN_STATUS) != 0) {
		device_printf(scp->dev, "PDM DMA did not start\n");
		acp_pdm_stop(scp);
		return (EIO);
	}
	return (0);
}

/* Called by the PCI driver's interrupt handler on a PDM period. */
static void
acp_pdm_intr(struct acp_pdm_pcminfo *scp)
{
	bool run;

	mtx_lock(&scp->lock);
	run = scp->rch.run;
	mtx_unlock(&scp->lock);
	/* chn_intr() takes the channel lock, which ranks above ours. */
	if (run)
		chn_intr(scp->rch.channel);
}

/*
 * Mixer interface.  The recording level sets the PDM gain: 1-24 is gain 0,
 * then one step per 25, and 0 mutes.  The default level, 75, keeps the
 * maximum gain, as Linux does.
 */

static int
acp_pdm_mixer_init(struct snd_mixer *m)
{
	mix_setdevs(m, SOUND_MASK_RECLEV);
	mix_setrecdevs(m, SOUND_MASK_RECLEV);
	return (0);
}

static int
acp_pdm_mixer_set(struct snd_mixer *m, unsigned dev, unsigned left,
    unsigned right)
{
	struct acp_pdm_pcminfo *scp = mix_getdevinfo(m);
	struct acp_pdm_chinfo *ch = &scp->rch;
	u_int level, gain;
	int c;

	if (dev != SOUND_MIXER_RECLEV)
		return (-1);
	level = MAX(left, right);
	gain = MIN(level / 25, ACP_PDM_MAX_GAIN);
	/*
	 * Not the channel lock: mixer_uninit() sets every control after
	 * pcm_unregister() freed the channels.
	 */
	mtx_lock(&scp->lock);
	/* Level 0 mutes: the lowest gain is still 18 dB under the default. */
	scp->muted = level == 0;
	if (ch->run && gain != scp->gain) {
		/* The offset scales with the gain: keep the filter settled. */
		for (c = 0; c < 2; c++)
			ch->dc[c] = gain > scp->gain ?
			    ch->dc[c] * (1 << (gain - scp->gain)) :
			    ch->dc[c] >> (scp->gain - gain);
	}
	scp->gain = gain;
	if (ch->run)
		acp_pdm_set_gain(scp);
	mtx_unlock(&scp->lock);
	return (0);
}

static uint32_t
acp_pdm_mixer_setrecsrc(struct snd_mixer *m, uint32_t src)
{
	return (SOUND_MASK_RECLEV);
}

static kobj_method_t acp_pdm_mixer_methods[] = {
	KOBJMETHOD(mixer_init,		acp_pdm_mixer_init),
	KOBJMETHOD(mixer_set,		acp_pdm_mixer_set),
	KOBJMETHOD(mixer_setrecsrc,	acp_pdm_mixer_setrecsrc),
	KOBJMETHOD_END
};
MIXER_DECLARE(acp_pdm_mixer);

/* Channel interface. */

static void *
acp_pdm_chan_init(kobj_t obj, void *devinfo, struct snd_dbuf *b,
    struct pcm_channel *c, int dir)
{
	struct acp_pdm_pcminfo *scp = devinfo;
	struct acp_pdm_chinfo *ch = &scp->rch;

	if (dir != PCMDIR_REC)
		return (NULL);
	ch->parent = scp;
	ch->buffer = b;
	ch->channel = c;
	ch->blksz = ACP_PDM_BLKSZ_DEFAULT;
	if (sndbuf_alloc(b, scp->dmat, 0, ACP_PDM_BUFSZ) != 0)
		return (NULL);
	if (sndbuf_resize(b, ACP_PDM_BUFSZ / ch->blksz, ch->blksz) != 0)
		return (NULL);
	return (ch);
}

static int
acp_pdm_chan_setformat(kobj_t obj, void *data, uint32_t format)
{
	return (format == acp_pdm_fmt[0] ? 0 : EINVAL);
}

static uint32_t
acp_pdm_chan_setspeed(kobj_t obj, void *data, uint32_t speed)
{
	return (ACP_PDM_RATE);
}

/* The ring stays 64 KB; a block is a power of two from 4 KB to 32 KB. */
static uint32_t
acp_pdm_chan_setblocksize(kobj_t obj, void *data, uint32_t blksz)
{
	struct acp_pdm_chinfo *ch = data;

	blksz = MIN(MAX(blksz, ACP_PDM_BLKSZ_MIN), ACP_PDM_BLKSZ_MAX);
	blksz = 1U << (fls(blksz) - 1);
	if (!ch->run && sndbuf_resize(ch->buffer, ACP_PDM_BUFSZ / blksz,
	    blksz) == 0)
		ch->blksz = blksz;
	return (ch->blksz);
}

static int
acp_pdm_chan_trigger(kobj_t obj, void *data, int go)
{
	struct acp_pdm_chinfo *ch = data;
	struct acp_pdm_pcminfo *scp = ch->parent;
	int error = 0;

	if (!PCMTRIG_COMMON(go))
		return (0);
	mtx_lock(&scp->lock);
	if (go == PCMTRIG_START && !ch->run)
		error = acp_pdm_start(scp);
	else if (go != PCMTRIG_START) {
		/* Stopped while suspended: no restart at resume. */
		ch->resume = false;
		if (ch->run)
			acp_pdm_stop(scp);
	}
	mtx_unlock(&scp->lock);
	return (error);
}

/*
 * Process the samples that arrived since the last call, in place: mute
 * the first 100 ms (the microphones start with a full-scale burst), then
 * remove their DC offset with a first-order high-pass, y = x - mean, the
 * mean being a running average over 2^ACP_PDM_DC_SHIFT samples.
 */
static void
acp_pdm_rec_process(struct acp_pdm_pcminfo *scp, struct acp_pdm_chinfo *ch,
    uint64_t end)
{
	struct snd_dbuf *b = ch->buffer;
	int32_t *s = (int32_t *)b->buf;
	int32_t *p;
	int64_t y;
	uint64_t k;
	int c;
	bool filter;

	/* bitperfect asks for the samples unprocessed, DC offset included. */
	filter = (pcm_getflags(scp->dev) & SD_F_BITPERFECT) == 0;
	if (end - ch->hpos > b->bufsize)
		ch->hpos = end - b->bufsize;	/* overrun */
	if (!filter && !scp->muted && ch->hpos >= ACP_PDM_MUTE_BYTES)
		ch->hpos = end;
	if (ch->hpos == end)
		return;
	bus_dmamap_sync(b->dmatag, b->dmamap, BUS_DMASYNC_POSTREAD);
	for (k = ch->hpos; k < end; k += 4) {
		p = &s[(k % b->bufsize) / 4];
		c = (k / 4) & 1;
		if (k < ACP_PDM_MUTE_BYTES || scp->muted) {
			*p = 0;
			continue;
		}
		/* From the first sample kept, even past an overrun. */
		if (!ch->dc_set[c]) {
			ch->dc[c] = (int64_t)*p * (1 << ACP_PDM_DC_SHIFT);
			ch->dc_set[c] = true;
		}
		if (!filter)
			continue;
		ch->dc[c] += *p - (ch->dc[c] >> ACP_PDM_DC_SHIFT);
		y = *p - (ch->dc[c] >> ACP_PDM_DC_SHIFT);
		*p = MIN(MAX(y, INT32_MIN), INT32_MAX);
	}
	ch->hpos = end;
}

/*
 * The ACP counts every byte its PDM DMA writes, and the DMA restarts at the
 * start of the ring on START: the pointer is the count since START, modulo
 * the ring size, rounded down to a whole frame.
 */
static uint32_t
acp_pdm_chan_getptr(kobj_t obj, void *data)
{
	struct acp_pdm_chinfo *ch = data;
	struct acp_pdm_pcminfo *scp = ch->parent;
	uint64_t pos;

	mtx_lock(&scp->lock);
	pos = (acp_pdm_get_byte_count(scp) - ch->start_bytecnt) & ~7ULL;
	acp_pdm_rec_process(scp, ch, pos);
	mtx_unlock(&scp->lock);
	return ((uint32_t)(pos % ch->buffer->bufsize));
}

static struct pcmchan_caps *
acp_pdm_chan_getcaps(kobj_t obj, void *data)
{
	return (&acp_pdm_caps);
}

static kobj_method_t acp_pdm_chan_methods[] = {
	KOBJMETHOD(channel_init,	 acp_pdm_chan_init),
	KOBJMETHOD(channel_setformat,	 acp_pdm_chan_setformat),
	KOBJMETHOD(channel_setspeed,	 acp_pdm_chan_setspeed),
	KOBJMETHOD(channel_setblocksize, acp_pdm_chan_setblocksize),
	KOBJMETHOD(channel_trigger,	 acp_pdm_chan_trigger),
	KOBJMETHOD(channel_getptr,	 acp_pdm_chan_getptr),
	KOBJMETHOD(channel_getcaps,	 acp_pdm_chan_getcaps),
	KOBJMETHOD_END
};
CHANNEL_DECLARE(acp_pdm_chan);

/* Device interface. */

static int
acp_pdm_probe(device_t dev)
{
	device_set_desc(dev, "AMD ACP digital microphones");
	return (BUS_PROBE_SPECIFIC);
}

static int
acp_pdm_attach(device_t dev)
{
	struct acp_pdm_pcminfo *scp = device_get_ivars(dev);
	char status[SND_STATUSLEN];

	mtx_init(&scp->lock, device_get_nameunit(dev), "snd_acp_pdm", MTX_DEF);
	if (bus_dma_tag_create(bus_get_dma_tag(dev), PAGE_SIZE, 0,
	    BUS_SPACE_MAXADDR_32BIT, BUS_SPACE_MAXADDR, NULL, NULL,
	    ACP_PDM_BUFSZ, 1, ACP_PDM_BUFSZ, 0, NULL, NULL, &scp->dmat) != 0) {
		device_printf(dev, "cannot create DMA tag\n");
		mtx_destroy(&scp->lock);
		return (ENXIO);
	}

	/* The PCI driver's interrupt handler, not snd_setup_intr(). */
	pcm_setflags(dev, pcm_getflags(dev) | SD_F_MPSAFE);
	scp->gain = ACP_PDM_MAX_GAIN;
	pcm_init(dev, scp);
	/* Before pcm_register(), which creates the mixer device. */
	if (mixer_init(dev, &acp_pdm_mixer_class, scp) != 0)
		device_printf(dev, "cannot set up the mixer\n");
	if (pcm_addchan(dev, PCMDIR_REC, &acp_pdm_chan_class, scp) != 0) {
		device_printf(dev, "cannot add the recording channel\n");
		goto bad;
	}
	snprintf(status, SND_STATUSLEN, "on %s",
	    device_get_nameunit(device_get_parent(dev)));
	if (pcm_register(dev, status) != 0)
		goto bad;
	scp->ih = acp_pdm_intr;
	return (0);

bad:
	pcm_unregister(dev);
	bus_dma_tag_destroy(scp->dmat);
	mtx_destroy(&scp->lock);
	return (ENXIO);
}

static int
acp_pdm_detach(device_t dev)
{
	struct acp_pdm_pcminfo *scp = device_get_ivars(dev);
	int error;

	/* acp_pdm_intr() may still run: detach the PCI device instead. */
	if (!scp->intr_gone)
		return (EBUSY);
	mtx_lock(&scp->lock);
	if (scp->rch.run)
		acp_pdm_stop(scp);
	mtx_unlock(&scp->lock);
	if ((error = pcm_unregister(dev)) != 0)
		return (error);
	scp->ih = NULL;
	bus_dma_tag_destroy(scp->dmat);
	mtx_destroy(&scp->lock);
	return (0);
}

/* The PCI driver resets the ACP after this and before resume. */
static int
acp_pdm_suspend(device_t dev)
{
	struct acp_pdm_pcminfo *scp = device_get_ivars(dev);

	mtx_lock(&scp->lock);
	scp->rch.resume = scp->rch.run;
	if (scp->rch.run)
		acp_pdm_stop(scp);
	mtx_unlock(&scp->lock);
	return (0);
}

static int
acp_pdm_resume(device_t dev)
{
	struct acp_pdm_pcminfo *scp = device_get_ivars(dev);
	struct snd_dbuf *b = scp->rch.buffer;

	mtx_lock(&scp->lock);
	if (scp->rch.resume) {
		/*
		 * The DMA restarts at offset 0 while pcm(4) keeps its read
		 * pointer: what pcm(4) reads before catching up is silence,
		 * not the audio recorded before the suspend.
		 */
		bzero(b->buf, b->bufsize);
		bus_dmamap_sync(b->dmatag, b->dmamap, BUS_DMASYNC_PREREAD);
		(void)acp_pdm_start(scp);
	}
	scp->rch.resume = false;
	mtx_unlock(&scp->lock);
	return (0);
}

static device_method_t acp_pdm_methods[] = {
	DEVMETHOD(device_probe,		acp_pdm_probe),
	DEVMETHOD(device_attach,	acp_pdm_attach),
	DEVMETHOD(device_detach,	acp_pdm_detach),
	DEVMETHOD(device_suspend,	acp_pdm_suspend),
	DEVMETHOD(device_resume,	acp_pdm_resume),
	DEVMETHOD_END
};

static driver_t acp_pdm_driver = {
	"pcm",
	acp_pdm_methods,
	PCM_SOFTC_SIZE,
};

DRIVER_MODULE(snd_acp, acp, acp_pdm_driver, 0, 0);
