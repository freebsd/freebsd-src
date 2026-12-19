/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Register level behavior derived from the Linux facetimehd driver,
 * github.com/patjak/facetimehd.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/firmware.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/sysctl.h>
#include <sys/taskqueue.h>
#include <sys/vmem.h>

#include <machine/bus.h>
#include <machine/resource.h>
#include <sys/rman.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include <contrib/dev/acpica/include/acpi.h>
#include <dev/acpica/acpivar.h>

#include <dev/ftcam/ftcam_reg.h>
#include <dev/ftcam/ftcam_var.h>

MALLOC_DECLARE(M_FTCAM);

#define	FTCAM_VMEM_BASE		((vmem_addr_t)1 << 32)
#define	FTCAM_CMD_TIMEOUT	2000

void
ftcam_msleep(int ms)
{

	pause_sbt("ftcam", ms * SBT_1MS, 0, C_HARDCLOCK);
}

void
ftcam_mem_to(struct ftcam_softc *sc, bus_size_t off, const void *src,
    size_t len)
{
	size_t words;

	if (((uintptr_t)src & 3) != 0 || (off & 3) != 0) {
		bus_write_region_1(sc->s2_mem, off, src, len);
		return;
	}
	words = len / 4;
	bus_write_region_4(sc->s2_mem, off, src, words);
	if (len & 3)
		bus_write_region_1(sc->s2_mem, off + words * 4,
		    (const uint8_t *)src + words * 4, len & 3);
}

bool
ftcam_mem_ok(struct ftcam_softc *sc, uint64_t off, uint64_t len)
{

	return (off + len >= off && off + len <= rman_get_size(sc->s2_mem));
}

void
ftcam_mem_from(struct ftcam_softc *sc, void *dst, bus_size_t off, size_t len)
{
	size_t words;

	if (((uintptr_t)dst & 3) != 0 || (off & 3) != 0) {
		bus_read_region_1(sc->s2_mem, off, dst, len);
		return;
	}
	words = len / 4;
	bus_read_region_4(sc->s2_mem, off, dst, words);
	if (len & 3)
		bus_read_region_1(sc->s2_mem, off + words * 4,
		    (uint8_t *)dst + words * 4, len & 3);
}

int
ftcam_isp_alloc(struct ftcam_softc *sc, vmem_size_t size, int flags,
    vmem_addr_t *off)
{
	vmem_addr_t addr;
	int error;

	error = vmem_alloc(sc->mem, size, M_BESTFIT | flags, &addr);
	if (error != 0)
		return (error);
	*off = addr - FTCAM_VMEM_BASE;
	return (0);
}

void
ftcam_isp_free(struct ftcam_softc *sc, vmem_addr_t off, vmem_size_t size)
{

	vmem_free(sc->mem, off + FTCAM_VMEM_BASE, size);
}

static bool
ftcam_ring_ready(struct ftcam_softc *sc, struct ftcam_chan *ch, uint32_t entry)
{
	uint32_t flags;

	flags = mem_read(sc, entry + RING_ADDRESS_FLAGS);
	return (((flags & 1) != 0) ^ (ch->type != RING_TYPE_H2T));
}

static void
ftcam_ring_advance(struct ftcam_chan *ch)
{

	if (++ch->idx >= ch->size)
		ch->idx = 0;
}

int
ftcam_ring_send(struct ftcam_softc *sc, struct ftcam_chan *ch, uint32_t data,
    uint32_t req, uint32_t resp, uint32_t *entryp)
{
	uint32_t entry;

	FTCAM_LOCK(sc);
	entry = ch->offset + ch->idx * RING_ENTRY_SIZE;
	if (!ftcam_ring_ready(sc, ch, entry)) {
		FTCAM_UNLOCK(sc);
		return (EAGAIN);
	}
	ftcam_ring_advance(ch);
	mem_write(sc, entry + RING_REQUEST_SIZE, req);
	mem_write(sc, entry + RING_RESPONSE_SIZE, resp);
	wmb();
	mem_write(sc, entry + RING_ADDRESS_FLAGS,
	    data | (ch->type == RING_TYPE_H2T ? 0 : 1));
	isp_write(sc, ISP_DOORBELL, ISP_DOORBELL_SRC(ch->source));
	FTCAM_UNLOCK(sc);

	if (entryp != NULL)
		*entryp = entry;
	return (0);
}

uint32_t
ftcam_ring_receive(struct ftcam_softc *sc, struct ftcam_chan *ch)
{
	uint32_t entry;

	FTCAM_LOCK(sc);
	entry = ch->offset + ch->idx * RING_ENTRY_SIZE;
	if (!ftcam_ring_ready(sc, ch, entry)) {
		FTCAM_UNLOCK(sc);
		return (UINT32_MAX);
	}
	if (ch->type == RING_TYPE_H2T)
		ftcam_ring_advance(ch);
	FTCAM_UNLOCK(sc);
	return (entry);
}

void
ftcam_ring_release(struct ftcam_softc *sc, struct ftcam_chan *ch,
    uint32_t entry)
{

	FTCAM_LOCK(sc);
	mem_write(sc, entry + RING_ADDRESS_FLAGS, 1);
	ftcam_ring_advance(ch);
	FTCAM_UNLOCK(sc);
}

int
ftcam_ring_wait(struct ftcam_softc *sc, struct ftcam_chan *ch, uint32_t entry,
    int ms)
{
	sbintime_t deadline;

	deadline = getsbinuptime() + SBT_1MS * ms;
	FTCAM_LOCK(sc);
	while (!ftcam_ring_ready(sc, ch, entry)) {
		if (getsbinuptime() >= deadline) {
			FTCAM_UNLOCK(sc);
			device_printf(sc->dev, "%s channel timeout\n",
			    ch->name);
			return (ETIMEDOUT);
		}
		mtx_sleep(ch, &sc->mtx, 0, "ftcamch", MAX(1, hz / 50));
	}
	FTCAM_UNLOCK(sc);
	return (0);
}

static int
ftcam_cmd(struct ftcam_softc *sc, uint16_t op, void *buf, int reqlen,
    int resplen)
{
	struct isp_cmd_hdr hdr;
	vmem_addr_t req;
	vmem_size_t len;
	uint32_t entry, addr;
	int error;

	len = MAX(reqlen, resplen) + sizeof(hdr);
	sx_xlock(&sc->cmd_sx);
	if ((error = ftcam_isp_alloc(sc, len, M_WAITOK, &req)) != 0) {
		sx_xunlock(&sc->cmd_sx);
		return (error);
	}

	bzero(&hdr, sizeof(hdr));
	hdr.opcode = op;
	ftcam_mem_to(sc, req, &hdr, sizeof(hdr));
	if (reqlen > 0)
		ftcam_mem_to(sc, req + sizeof(hdr), buf, reqlen);

	error = ftcam_ring_send(sc, sc->ch_io, req, reqlen + 8, resplen + 8,
	    &entry);
	if (error != 0 || op == CISP_CMD_POWER_DOWN)
		goto out;

	if ((error = ftcam_ring_wait(sc, sc->ch_io, entry,
	    FTCAM_CMD_TIMEOUT)) != 0) {
		device_printf(sc->dev, "command 0x%04x timed out\n", op);
		goto out;
	}

	ftcam_mem_from(sc, &hdr, req, sizeof(hdr));
	addr = mem_read(sc, entry + RING_ADDRESS_FLAGS) & ~3u;
	if (resplen > 0 && !ftcam_mem_ok(sc, addr, sizeof(hdr) + resplen))
		error = EIO;
	else if (resplen > 0)
		ftcam_mem_from(sc, buf, addr + sizeof(hdr), resplen);
	if (error == 0 && hdr.status != 0) {
		device_printf(sc->dev, "command 0x%04x status 0x%04x\n", op,
		    hdr.status);
		error = EIO;
	}
out:
	ftcam_isp_free(sc, req, len);
	sx_xunlock(&sc->cmd_sx);
	return (error);
}

static int
ftcam_cmd_ch(struct ftcam_softc *sc, uint16_t op, bool resp)
{
	uint32_t ch = 0;

	return (ftcam_cmd(sc, op, &ch, sizeof(ch), resp ? sizeof(ch) : 0));
}

static int
ftcam_cmd_ch_u32(struct ftcam_softc *sc, uint16_t op, uint32_t v)
{
	struct isp_cmd_channel_u32 c = { .channel = 0, .value = v };

	return (ftcam_cmd(sc, op, &c, sizeof(c), sizeof(c)));
}

static int
ftcam_cmd_ch_u16(struct ftcam_softc *sc, uint16_t op, uint16_t v, uint16_t v2)
{
	struct isp_cmd_channel_u16 c = { .channel = 0, .value = v,
	    .value2 = v2 };

	return (ftcam_cmd(sc, op, &c, sizeof(c), sizeof(c)));
}

static void
ftcam_shm_free(struct ftcam_softc *sc, struct ftcam_shm *shm)
{

	TAILQ_REMOVE(&sc->shm, shm, link);
	ftcam_isp_free(sc, shm->off, shm->size);
	free(shm, M_FTCAM);
}

void
ftcam_shm_request(struct ftcam_softc *sc, struct ftcam_chan *ch,
    uint32_t entry)
{
	struct ftcam_shm *shm;
	uint32_t req, addr;
	vmem_addr_t off;

	req = mem_read(sc, entry + RING_REQUEST_SIZE);
	addr = mem_read(sc, entry + RING_ADDRESS_FLAGS) & ~3u;

	if (addr != 0) {
		TAILQ_FOREACH(shm, &sc->shm, link) {
			if (shm->off + 64 == addr)
				break;
		}
		if (shm != NULL)
			ftcam_shm_free(sc, shm);
		else
			device_printf(sc->dev, "firmware freed unknown %08x\n",
			    addr);
		(void)ftcam_ring_send(sc, ch, 0, 0, 0, NULL);
		return;
	}

	if (req == 0 || req > rman_get_size(sc->s2_mem))
		return;
	shm = malloc(sizeof(*shm), M_FTCAM, M_NOWAIT | M_ZERO);
	if (shm == NULL)
		return;
	shm->size = req + 64;
	if (ftcam_isp_alloc(sc, shm->size, M_NOWAIT, &off) != 0) {
		device_printf(sc->dev, "firmware malloc of %u failed\n", req);
		free(shm, M_FTCAM);
		return;
	}
	shm->off = off;
	TAILQ_INSERT_TAIL(&sc->shm, shm, link);
	(void)ftcam_ring_send(sc, ch, off + 64, 0, 0, NULL);
}

static int
ftcam_load_firmware(struct ftcam_softc *sc)
{
	const struct firmware *fw;

	fw = firmware_get_flags("ftcam/firmware.bin", FIRMWARE_GET_NOWARN);
	if (fw == NULL) {
		device_printf(sc->dev,
		    "no /boot/firmware/ftcam/firmware.bin\n");
		return (ENOENT);
	}
	if (fw->datasize > FTCAM_MEM_FW_SIZE || sc->fw_off != 0) {
		firmware_put(fw, FIRMWARE_UNLOAD);
		return (EFBIG);
	}
	ftcam_mem_to(sc, sc->fw_off, fw->data, fw->datasize);
	firmware_put(fw, FIRMWARE_UNLOAD);
	return (0);
}

int
ftcam_cmpe(struct ftcam_softc *sc, int on)
{
	ACPI_HANDLE h;
	ACPI_STATUS st;

	if ((h = acpi_get_handle(sc->dev)) == NULL)
		return (ENXIO);
	st = acpi_SetInteger(h, "CMPE", on);
	if (ACPI_FAILURE(st)) {
		device_printf(sc->dev, "CMPE(%d) failed: %s\n", on,
		    AcpiFormatException(st));
		return (ENXIO);
	}
	return (0);
}

static struct ftcam_chan *
ftcam_chan_find(struct ftcam_softc *sc, const char *name)
{

	for (int i = 0; i < sc->nchan; i++)
		if (strcasecmp(sc->chan[i].name, name) == 0)
			return (&sc->chan[i]);
	return (NULL);
}

static int
ftcam_fill_channels(struct ftcam_softc *sc, uint32_t table, uint32_t n)
{
	struct isp_channel_info info;
	struct ftcam_chan *ch;

	if (!ftcam_mem_ok(sc, table, (uint64_t)n * 256))
		return (EIO);
	for (uint32_t i = 0; i < n; i++) {
		ftcam_mem_from(sc, &info, table + i * 256, sizeof(info));
		info.name[sizeof(info.name) - 1] = '\0';
		ch = &sc->chan[i];
		strlcpy(ch->name, info.name, sizeof(ch->name));
		ch->type = info.type;
		ch->source = info.source;
		ch->size = info.size;
		ch->offset = info.offset;
		ch->idx = 0;
		if (ch->source > 3 || ch->size == 0 || !ftcam_mem_ok(sc,
		    ch->offset, (uint64_t)ch->size * RING_ENTRY_SIZE)) {
			device_printf(sc->dev, "bad channel %s\n", ch->name);
			return (EIO);
		}
	}
	sc->nchan = n;

	sc->ch_debug = ftcam_chan_find(sc, "DEBUG");
	sc->ch_shared_malloc = ftcam_chan_find(sc, "SHAREDMALLOC");
	sc->ch_io = ftcam_chan_find(sc, "IO");
	sc->ch_buf_h2t = ftcam_chan_find(sc, "BUF_H2T");
	sc->ch_buf_t2h = ftcam_chan_find(sc, "BUF_T2H");
	sc->ch_io_t2h = ftcam_chan_find(sc, "IO_T2H");
	if (sc->ch_debug == NULL || sc->ch_shared_malloc == NULL ||
	    sc->ch_io == NULL || sc->ch_buf_h2t == NULL ||
	    sc->ch_buf_t2h == NULL || sc->ch_io_t2h == NULL) {
		device_printf(sc->dev, "firmware lacks a required channel\n");
		return (EIO);
	}

	for (int i = 0; i < sc->nchan; i++) {
		ch = &sc->chan[i];
		if (ch->type != RING_TYPE_H2T)
			continue;
		for (uint32_t e = 0; e < ch->size; e++) {
			uint32_t ent = ch->offset + e * RING_ENTRY_SIZE;

			mem_write(sc, ent + RING_ADDRESS_FLAGS, 1);
			mem_write(sc, ent + RING_REQUEST_SIZE, 0);
			mem_write(sc, ent + RING_RESPONSE_SIZE, 0);
		}
	}
	return (0);
}

static int
ftcam_isp_wait_irq(struct ftcam_softc *sc)
{

	for (int i = 0; i < 1000; i++) {
		if (isp_read(sc, ISP_IRQ_STATUS) & ISP_IRQ_CHAN_MASK)
			return (0);
		ftcam_msleep(10);
	}
	return (ETIMEDOUT);
}

int
ftcam_isp_init(struct ftcam_softc *sc)
{
	struct isp_fw_args args;
	uint32_t nchan, qsize, heap, table;
	int error;

	sc->mem = vmem_create("ftcam isp", FTCAM_VMEM_BASE,
	    rman_get_size(sc->s2_mem), PAGE_SIZE, 0, M_WAITOK);
	TAILQ_INIT(&sc->shm);
	if ((error = ftcam_isp_alloc(sc, FTCAM_MEM_FW_SIZE, M_WAITOK,
	    &sc->fw_off)) != 0) {
		vmem_destroy(sc->mem);
		sc->mem = NULL;
		return (error);
	}
	sc->isp_up = true;

	if ((error = ftcam_load_firmware(sc)) != 0)
		return (error);

	pci_set_powerstate(sc->dev, PCI_POWERSTATE_D0);
	ftcam_msleep(10);

	isp_write(sc, ISP_MBOX_CHANNELS, 0);
	isp_write(sc, ISP_MBOX_QUEUE, 0);
	isp_write(sc, ISP_MBOX_FW_SIZE, 0);
	isp_write(sc, ISP_MBOX_HEAP, 0);
	isp_write(sc, ISP_MBOX_HEAP_ADDR, 0);
	isp_write(sc, ISP_MBOX_HEAP_SIZE, 0);
	isp_write(sc, ISP_MBOX_PLATFORM, 0);
	isp_write(sc, ISP_MBOX_BOOT_ARGS, 0);
	isp_write(sc, ISP_IRQ_CLEAR, ISP_IRQ_CLEAR_ALL);
	isp_write(sc, ISP_CPU_BOOT, ISP_CPU_BOOT_DDR);
	isp_write(sc, ISP_CPU_CTL, ISP_CPU_RUN);

	if (ftcam_isp_wait_irq(sc) != 0) {
		device_printf(sc->dev, "ISP did not wake up\n");
		return (EIO);
	}
	isp_write(sc, ISP_IRQ_CLEAR, ISP_IRQ_CLEAR_ALL);

	nchan = isp_read(sc, ISP_MBOX_CHANNELS);
	qsize = isp_read(sc, ISP_MBOX_QUEUE) + 1;
	heap = isp_read(sc, ISP_MBOX_HEAP);
	if (nchan == 0 || nchan > FTCAM_MAX_CHANNELS || qsize == 0 ||
	    heap == 0) {
		device_printf(sc->dev, "unexpected firmware handshake\n");
		return (EIO);
	}
	heap = MAX(heap, ISP_HEAP_MIN);
	if (heap > ISP_HEAP_MAX)
		return (ENOMEM);

	sc->q_size = qsize;
	sc->heap_size = heap;
	if ((error = ftcam_isp_alloc(sc, qsize, M_WAITOK, &sc->q_off)) != 0)
		return (error);
	sc->q_alloc = true;
	if ((error = ftcam_isp_alloc(sc, heap, M_WAITOK, &sc->heap_off)) != 0)
		return (error);
	sc->heap_alloc = true;
	if ((error = ftcam_isp_alloc(sc, sizeof(args), M_WAITOK,
	    &sc->args_off)) != 0)
		return (error);
	sc->args_alloc = true;

	isp_write(sc, ISP_MBOX_CHANNELS, 0);
	isp_write(sc, ISP_MBOX_QUEUE, sc->q_off);
	isp_write(sc, ISP_MBOX_FW_SIZE, FTCAM_MEM_FW_SIZE);
	isp_write(sc, ISP_MBOX_HEAP, FTCAM_MEM_TOTAL - FTCAM_MEM_FW_SIZE);
	isp_write(sc, ISP_MBOX_HEAP_ADDR, sc->heap_off);
	isp_write(sc, ISP_MBOX_HEAP_SIZE, heap);
	isp_write(sc, ISP_MBOX_PLATFORM, sc->platform);

	args.unknown = 2;
	args.fw_arg = 0;
	args.full_stats_mode = 0;
	ftcam_mem_to(sc, sc->args_off, &args, sizeof(args));
	isp_write(sc, ISP_MBOX_BOOT_ARGS, sc->args_off);
	isp_write(sc, ISP_DOORBELL, ISP_DOORBELL_BOOT);

	if (ftcam_isp_wait_irq(sc) != 0) {
		device_printf(sc->dev, "ISP did not acknowledge its heap\n");
		return (EIO);
	}

	table = isp_read(sc, ISP_MBOX_CHANNELS);
	if ((error = ftcam_fill_channels(sc, table, nchan)) != 0)
		return (error);

	isp_write(sc, ISP_MBOX_HEAP, ISP_BOOT_MAGIC);
	for (int i = 0; i < 1000; i++) {
		if (isp_read(sc, ISP_MBOX_HEAP) == 0)
			return (0);
		ftcam_msleep(10);
	}
	device_printf(sc->dev, "ISP never consumed the magic value\n");
	return (EIO);
}

void
ftcam_isp_uninit(struct ftcam_softc *sc)
{
	static const bus_size_t ones[] = { ISP_DMA_MASK0, ISP_DMA_MASK1,
	    ISP_DMA_MASK2, ISP_DMA_IRQ_CLR0, ISP_DMA_IRQ_CLR1,
	    ISP_DMA_IRQ_CLR2 };
	struct ftcam_shm *shm;

	if (!sc->isp_up)
		return;

	isp_write(sc, ISP_CPU_CTL, ISP_CPU_HALT);
	isp_write(sc, ISP_IRQ_ENABLE, 0);
	for (u_int i = 0; i < nitems(ones); i++)
		isp_write(sc, ones[i], 0xffffffff);
	isp_write(sc, ISP_DMA_IRQ_EN0, 0);
	isp_write(sc, ISP_DMA_IRQ_EN1, 0);
	DELAY(1000);
	for (bus_size_t r = ISP_DMA_CTL_FIRST; r <= ISP_DMA_CTL_LAST; r += 4)
		isp_write(sc, r, 0);
	isp_write(sc, ISP_IRQ_CLEAR, ISP_IRQ_CLEAR_ALL);

	while ((shm = TAILQ_FIRST(&sc->shm)) != NULL)
		ftcam_shm_free(sc, shm);
	if (sc->set_size != 0) {
		ftcam_isp_free(sc, sc->set_off, sc->set_size);
		sc->set_size = 0;
	}
	if (sc->args_alloc)
		ftcam_isp_free(sc, sc->args_off, sizeof(struct isp_fw_args));
	if (sc->heap_alloc)
		ftcam_isp_free(sc, sc->heap_off, sc->heap_size);
	if (sc->q_alloc)
		ftcam_isp_free(sc, sc->q_off, sc->q_size);
	sc->args_alloc = sc->heap_alloc = sc->q_alloc = false;
	ftcam_isp_free(sc, sc->fw_off, FTCAM_MEM_FW_SIZE);
	vmem_destroy(sc->mem);
	sc->mem = NULL;
	sc->nchan = 0;
	sc->isp_up = false;
}

void
ftcam_isp_powerdown(struct ftcam_softc *sc)
{

	isp_write(sc, ISP_MBOX_CHANNELS, ISP_POWERDOWN_MAGIC);
	(void)ftcam_cmd(sc, CISP_CMD_POWER_DOWN, NULL, 0, 0);
	for (int i = 0; i < 100; i++) {
		if (isp_read(sc, ISP_MBOX_CHANNELS) == ISP_BOOT_MAGIC)
			return;
		ftcam_msleep(10);
	}
	device_printf(sc->dev, "ISP power down did not complete\n");
}

static const char *
ftcam_set_file(struct ftcam_softc *sc)
{
	switch (sc->sensor_id1) {
	case FTCAM_SENSOR_8221:
		return ("ftcam/8221_01XX.dat");
	case FTCAM_SENSOR_1222:
		return ("ftcam/1222_01XX.dat");
	case FTCAM_SENSOR_157X:
		return ((sc->sensor_id0 >> 4) == 5 ? "ftcam/1575_01XX.dat" :
		    "ftcam/1571_01XX.dat");
	case FTCAM_SENSOR_9112:
		return ("ftcam/9112_01XX.dat");
	case FTCAM_SENSOR_17XX:
		if (sc->platform == 0x13 || sc->platform == 0x14)
			return ("ftcam/1771_01XX.dat");
		return (sc->sensor_id0 == 4 ? "ftcam/1874_01XX.dat" :
		    "ftcam/1871_01XX.dat");
	case FTCAM_SENSOR_167X:
		if (sc->sensor_id0 == 4)
			return ("ftcam/1674_01XX.dat");
		if (sc->sensor_id0 == 5)
			return ("ftcam/1675_01XX.dat");
		return ("ftcam/1671_01XX.dat");
	}
	return (NULL);
}

static void
ftcam_load_set_file(struct ftcam_softc *sc)
{
	struct isp_cmd_set_loadfile cmd;
	const struct firmware *fw;
	const char *name;

	name = ftcam_set_file(sc);
	if (name == NULL) {
		device_printf(sc->dev, "no set file for sensor %04x/%04x\n",
		    sc->sensor_id0, sc->sensor_id1);
		return;
	}
	fw = firmware_get_flags(name, FIRMWARE_GET_NOWARN);
	if (fw == NULL) {
		device_printf(sc->dev, "set file %s missing, uncalibrated\n",
		    name);
		return;
	}
	if (ftcam_isp_alloc(sc, fw->datasize, M_WAITOK, &sc->set_off) == 0) {
		sc->set_size = fw->datasize;
		ftcam_mem_to(sc, sc->set_off, fw->data, fw->datasize);
		cmd.unknown = 0;
		cmd.addr = sc->set_off;
		cmd.length = fw->datasize;
		(void)ftcam_cmd(sc, CISP_CMD_CH_SET_FILE_LOAD, &cmd,
		    sizeof(cmd), 0);
	}
	firmware_put(fw, FIRMWARE_UNLOAD);
}

static int
ftcam_camera_config(struct ftcam_softc *sc)
{
	struct isp_cmd_channel_camera_config cfg;
	int error = 0;

	for (uint32_t i = 0; i < sc->sensor_count; i++) {
		bzero(&cfg, sizeof(cfg));
		cfg.channel = i;
		error = ftcam_cmd(sc, CISP_CMD_CH_CAMERA_CONFIG_GET, &cfg,
		    sizeof(cfg), sizeof(cfg));
		if (error != 0)
			break;
		if (i == 0) {
			uint32_t w = cfg.data[0] | (cfg.data[1] << 8);
			uint32_t h = cfg.data[2] | (cfg.data[3] << 8);

			if (w != 0 && h != 0) {
				sc->sensor_width = w;
				sc->sensor_height = h;
			}
		}
	}
	return (error);
}

int
ftcam_isp_firmware_start(struct ftcam_softc *sc)
{
	struct isp_cmd_channel_info info;
	uint32_t cfg[8], one = 1;
	int error;

	if ((error = ftcam_cmd(sc, CISP_CMD_START, NULL, 0, 0)) != 0)
		return (error);
	if ((error = ftcam_cmd(sc, CISP_CMD_PRINT_ENABLE, &one, sizeof(one),
	    0)) != 0)
		return (error);
	bzero(cfg, sizeof(cfg));
	if ((error = ftcam_cmd(sc, CISP_CMD_CONFIG_GET, cfg, sizeof(cfg),
	    sizeof(cfg))) != 0)
		return (error);

	bzero(&info, sizeof(info));
	if ((error = ftcam_cmd(sc, CISP_CMD_CH_INFO_GET, &info, sizeof(info),
	    sizeof(info))) != 0)
		return (error);
	sc->sensor_id0 = info.sensorid0;
	sc->sensor_id1 = info.sensorid1;
	sc->sensor_count = MIN(info.sensor_count, FTCAM_MAX_SENSORS);
	(void)ftcam_camera_config(sc);
	ftcam_load_set_file(sc);
	return (0);
}

int
ftcam_isp_start_channel(struct ftcam_softc *sc)
{
	struct isp_cmd_channel_crop crop;
	struct isp_cmd_channel_output_config out;
	struct isp_cmd_channel_u8x2 sif;
	uint32_t sw, sh, ow, oh, cw, ch;
	int error;

	if ((error = ftcam_camera_config(sc)) != 0)
		return (error);
	if ((error = ftcam_cmd_ch_u32(sc, CISP_CMD_CH_CAMERA_CONFIG_SELECT,
	    0)) != 0)
		return (error);

	ow = sc->width;
	oh = sc->height;
	sw = sc->sensor_width != 0 ? sc->sensor_width : ow;
	sh = sc->sensor_height != 0 ? sc->sensor_height : oh;
	if ((uint64_t)ow * sh >= (uint64_t)sw * oh) {
		cw = sw;
		ch = sw * oh / ow;
	} else {
		ch = sh;
		cw = sh * ow / oh;
	}
	cw &= ~1u;

	crop = (struct isp_cmd_channel_crop) { .channel = 0,
	    .x = (sw - cw) / 2, .y = (sh - ch) / 2, .width = cw, .height = ch };
	if ((error = ftcam_cmd(sc, CISP_CMD_CH_CROP_SET, &crop, sizeof(crop),
	    sizeof(crop))) != 0)
		return (error);

	out = (struct isp_cmd_channel_output_config) { .channel = 0,
	    .width = ow, .height = oh, .format = sc->fmt->code,
	    .stride0 = sc->stride,
	    .stride1 = sc->fmt->planes == 2 ? sc->stride : ow,
	    .misc = FTCAM_OUTPUT_MISC };
	if ((error = ftcam_cmd(sc, CISP_CMD_CH_OUTPUT_CONFIG_SET, &out,
	    sizeof(out), sizeof(out))) != 0)
		return (error);

	if ((error = ftcam_cmd_ch_u32(sc, CISP_CMD_CH_BUFFER_RECYCLE_MODE_SET,
	    1)) != 0 ||
	    (error = ftcam_cmd_ch_u32(sc, CISP_CMD_CH_BUFFER_RECYCLE_START,
	    0)) != 0 ||
	    (error = ftcam_cmd_ch_u32(sc,
	    CISP_CMD_APPLE_CH_AE_METERING_MODE_SET, 3)) != 0 ||
	    (error = ftcam_cmd_ch(sc, CISP_CMD_CH_DRC_START, true)) != 0 ||
	    (error = ftcam_cmd_ch(sc,
	    CISP_CMD_APPLE_CH_TONE_CURVE_ADAPTATION_START, true)) != 0 ||
	    (error = ftcam_cmd_ch_u16(sc, CISP_CMD_CH_AE_SPEED_SET, 60,
	    0)) != 0 ||
	    (error = ftcam_cmd_ch_u16(sc, CISP_CMD_CH_AE_STABILITY_SET, 75,
	    0)) != 0 ||
	    (error = ftcam_cmd_ch_u16(sc,
	    CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET, 8, 0)) != 0)
		return (error);

	sif = (struct isp_cmd_channel_u8x2) { .channel = 0, .param1 = 1,
	    .param2 = 1 };
	if ((error = ftcam_cmd(sc, CISP_CMD_CH_SIF_PIXEL_FORMAT_SET, &sif,
	    sizeof(sif), sizeof(sif))) != 0)
		return (error);

	if ((error = ftcam_cmd_ch_u16(sc, CISP_CMD_CH_CAMERA_ERR_HANDLE_CONFIG,
	    2, 1)) != 0 ||
	    (error = ftcam_cmd_ch(sc, CISP_CMD_CH_FACE_DETECTION_ENABLE,
	    true)) != 0 ||
	    (error = ftcam_cmd_ch(sc, CISP_CMD_CH_FACE_DETECTION_START,
	    true)) != 0 ||
	    (error = ftcam_isp_frame_rate(sc, sc->fps)) != 0 ||
	    (error = ftcam_cmd_ch(sc, CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START,
	    true)) != 0 ||
	    (error = ftcam_cmd_ch(sc, CISP_CMD_APPLE_CH_MOTION_HISTORY_START,
	    true)) != 0 ||
	    (error = ftcam_cmd_ch(sc, CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE,
	    true)) != 0 ||
	    (error = ftcam_cmd_ch_u16(sc, CISP_CMD_APPLE_CH_STREAMING_MODE_SET,
	    0, 0)) != 0 ||
	    (error = ftcam_cmd_ch(sc, CISP_CMD_CH_START, false)) != 0)
		return (error);

	ftcam_msleep(200);
	return (0);
}

int
ftcam_isp_stop_channel(struct ftcam_softc *sc)
{
	int error;

	if ((error = ftcam_cmd_ch(sc, CISP_CMD_CH_STOP, false)) != 0 ||
	    (error = ftcam_cmd_ch(sc, CISP_CMD_CH_BUFFER_RETURN, true)) != 0)
		return (error);
	(void)ftcam_cmd_ch(sc, CISP_CMD_CH_FACE_DETECTION_STOP, true);
	(void)ftcam_cmd_ch(sc, CISP_CMD_CH_FACE_DETECTION_DISABLE, true);
	(void)ftcam_cmd_ch(sc, CISP_CMD_APPLE_CH_TEMPORAL_FILTER_DISABLE, true);
	(void)ftcam_cmd_ch(sc, CISP_CMD_APPLE_CH_MOTION_HISTORY_STOP, true);
	(void)ftcam_cmd_ch(sc, CISP_CMD_APPLE_CH_TEMPORAL_FILTER_STOP, true);
	return (0);
}

int
ftcam_isp_stop(struct ftcam_softc *sc)
{

	return (ftcam_cmd(sc, CISP_CMD_STOP, NULL, 0, 0));
}

int
ftcam_isp_scaler(struct ftcam_softc *sc, uint16_t op, uint32_t v)
{

	return (ftcam_cmd_ch_u32(sc, op, v));
}

int
ftcam_isp_knob(struct ftcam_softc *sc, uint32_t knob, uint16_t op,
    uint32_t v)
{
	int error;

	if ((error = ftcam_cmd_ch_u32(sc,
	    CISP_CMD_CH_KNOB_MANUAL_CONTROL_ENABLE, knob)) != 0)
		return (error);
	return (ftcam_cmd_ch_u32(sc, op, v));
}

int
ftcam_isp_exposure_bias(struct ftcam_softc *sc, int mev)
{
	static const uint16_t frac[] = { 256, 265, 274, 284, 294, 304, 315,
	    326, 338, 350, 362, 375, 388, 402, 416, 431, 446, 461, 478, 495 };
	struct isp_cmd_channel_bias c = { .channel = 0 };
	int n, q, r;

	n = mev / FTCAM_BIAS_STEP_MEV;
	q = n >= 0 ? n / (int)nitems(frac) :
	    -((-n + (int)nitems(frac) - 1) / (int)nitems(frac));
	r = n - q * (int)nitems(frac);
	c.gain = q >= 0 ? frac[r] << q : frac[r] >> -q;
	return (ftcam_cmd(sc, CISP_CMD_CH_AE_BIAS_EXPOSURE_SET, &c, sizeof(c),
	    sizeof(c)));
}

int
ftcam_isp_awb(struct ftcam_softc *sc, bool on)
{

	return (ftcam_cmd_ch(sc, on ? CISP_CMD_CH_AWB_START :
	    CISP_CMD_CH_AWB_STOP, true));
}

int
ftcam_isp_frame_rate(struct ftcam_softc *sc, uint32_t fps)
{
	int error;

	if ((error = ftcam_cmd_ch_u16(sc, CISP_CMD_CH_AE_FRAME_RATE_MAX_SET,
	    fps * 256, 0)) != 0)
		return (error);
	return (ftcam_cmd_ch_u16(sc, CISP_CMD_CH_AE_FRAME_RATE_MIN_SET,
	    fps * 256, 0));
}
