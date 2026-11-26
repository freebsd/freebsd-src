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
 * AMD Audio Coprocessor 6.x, 6.3 and 7.x: power, reset and interrupt of
 * the PCI function, and a pcm child (acp-pdm.c) for the digital
 * microphones.  The register programming follows the Linux drivers in
 * sound/soc/amd/yc (6.x) and sound/soc/amd/ps (6.3 and 7.x).
 */

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>
#include <sys/uuid.h>

#include <machine/bus.h>

#include <contrib/dev/acpica/include/acpi.h>
#include <dev/acpica/acpivar.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include <dev/sound/pci/acp/acp.h>

#define	ACP_TIMEOUT		400	/* polls of 5 us */
#define	ACP_DMIC_ADDR		0x02	/* _ADR of the DMIC node */
#define	ACP_DMIC_DEV		0x02	/* acp-audio-device-type */

/*
 * What differs between generations: bit N of pdm_configs is set when pin
 * config N routes the PDM interface; where used, ACP_CLKMUX_SEL and
 * ACP_ZSC_DSP_CTRL get their on values in acp_init(), off in acp_deinit().
 */
struct acp_gen {
	const char	*desc;
	uint32_t	pgfsm_on;	/* ACP_PGFSM_CONTROL to power on */
	uint32_t	pgfsm_mask;	/* state bits of ACP_PGFSM_STATUS */
	uint32_t	pgfsm_busy;	/* state that needs no power-on write */
	uint32_t	pdm_configs;	/* ACP_PIN_CONFIG values routing PDM */
	bool		clkmux;		/* ACP_CLKMUX_SEL used */
	bool		zsc;		/* ACP_ZSC_DSP_CTRL used */
	bool		control_off;	/* ACP_CONTROL 0 at deinit */
	bool		dmic_node;	/* DMIC child node, else _DSD and DMI */
};

static const struct acp_gen acp6x_gen = {
	.desc = "AMD ACP 6.x Audio Coprocessor",
	.pgfsm_on = 0x01,
	.pgfsm_mask = 0x03,
	.pgfsm_busy = 0x01,	/* power-on in progress */
	.pdm_configs = 0x7DF0,	/* 4-8, 10-14 */
	.clkmux = true,
	.control_off = true,
};

static const struct acp_gen acp63_gen = {
	.desc = "AMD ACP 6.3 Audio Coprocessor",
	.pgfsm_on = 0x01,
	.pgfsm_mask = 0x03,
	.pgfsm_busy = 0x01,	/* power-on in progress */
	.pdm_configs = 0x7DF0,	/* 4-8, 10-14 */
	.zsc = true,
	.control_off = true,
	.dmic_node = true,
};

static const struct acp_gen acp70_gen = {
	.desc = "AMD ACP 7.x Audio Coprocessor",
	.pgfsm_on = 0x1F,
	.pgfsm_mask = 0xFF,
	.pgfsm_busy = 0x00,	/* powered on */
	.pdm_configs = 0x1E7DF0, /* 4-8, 10-14, 17-20 */
	.zsc = true,
	.dmic_node = true,
};

struct acp_softc {
	struct acp_pdm_pcminfo	pdm;
	device_t		dev;
	const struct acp_gen	*gen;
	struct resource		*io;
	int			ioid;
	struct resource		*irq;
	int			irqid;
	void			*ih;
};

/*
 * ACP 6.x laptops with digital microphones but no AcpDmicConnected
 * property, as in Linux's yc_acp_quirk_table: board vendor, product name,
 * board name, product version; NULL matches any, others are substrings.
 */
static const struct acp_dmi {
	const char	*maker;		/* smbios.planar.maker */
	const char	*product;	/* smbios.system.product */
	const char	*board;		/* smbios.planar.product */
	const char	*version;	/* smbios.system.version */
} acp6x_dmi[] = {
	{ "Acer", "Aspire AG14-22P" },
	{ "Lecoo", "Bellator N176" },
	{ "HP", "HP Laptop 15-fc0xxx" },
	{ "HP", "OMEN Gaming Laptop 16-ap0xxx" },
	{ "Dell Inc.", "Dell G15 5525" },
	{ "LENOVO", "21D0" },
	{ "LENOVO", "21D1" },
	{ "LENOVO", "21D2" },
	{ "LENOVO", "21D3" },
	{ "LENOVO", "21D4" },
	{ "LENOVO", "21D5" },
	{ "LENOVO", "21CF" },
	{ "LENOVO", "21CG" },
	{ "LENOVO", "21CQ" },
	{ "LENOVO", "21CR" },
	{ "LENOVO", "21CM" },
	{ "LENOVO", "21CN" },
	{ "LENOVO", "21CH" },
	{ "LENOVO", "21CJ" },
	{ "LENOVO", "21CK" },
	{ "LENOVO", "21CL" },
	{ "LENOVO", "21EF" },
	{ "LENOVO", "21EM" },
	{ "LENOVO", "21EN" },
	{ "LENOVO", "21HY" },
	{ "LENOVO", "21J0" },
	{ "LENOVO", "21J5" },
	{ "LENOVO", "21J6" },
	{ "LENOVO", "21JN" },
	{ "LENOVO", "21M1" },
	{ "LENOVO", "21M3" },
	{ "LENOVO", "21M4" },
	{ "LENOVO", "21M5" },
	{ "LENOVO", "21M6" },
	{ "LENOVO", "21ME" },
	{ "LENOVO", "82QF" },
	{ "LENOVO", "82TL" },
	{ "LENOVO", "82UG" },
	{ "LENOVO", "82UU" },
	{ "LENOVO", "82V2" },
	{ "LENOVO", "82YM" },
	{ "LENOVO", "83AS" },
	{ "LENOVO", "83BS" },
	{ "LENOVO", "83HN" },
	{ "LENOVO", "83L3" },
	{ "LENOVO", "83N6" },
	{ "LENOVO", "83Q2" },
	{ "LENOVO", "83Q3" },
	{ "LENOVO", "83UU" },
	{ "LENOVO", "84CS" },
	{ "LENOVO", "83VD" },
	{ "RB", "Nitro ANV15-41" },
	{ "RB", "Nitro AN16-41" },
	{ "RB", "Nitro AN17-41" },
	{ "LENOVO", "83J2" },
	{ "LENOVO", "83J3" },
	{ "ASUSTeK COMPUTER INC.", "UM5302TA" },
	{ "ASUSTeK COMPUTER INC.", "M5402RA" },
	{ "ASUSTeK COMPUTER INC.", "M5602RA" },
	{ "ASUSTeK COMPUTER INC.", "M6400RC" },
	{ "ASUSTeK COMPUTER INC.", "M3402RA" },
	{ "ASUSTeK COMPUTER INC.", "M6500RC" },
	{ "ASUSTeK COMPUTER INC.", "M6500RE" },
	{ "ASUSTeK COMPUTER INC.", "M6501RM" },
	{ "ASUSTeK COMPUTER INC.", "E1404FA" },
	{ "ASUSTeK COMPUTER INC.", "E1504FA" },
	{ "ASUSTeK COMPUTER INC.", "M7600RE" },
	{ "ASUSTeK COMPUTER INC.", "M3502RA" },
	{ "Micro-Star International Co., Ltd.", "Bravo 15 B7ED" },
	{ "Micro-Star International Co., Ltd.", "Crosshair A17 HX D8WFKG" },
	{ "Micro-Star International Co., Ltd.", "Bravo 15 C7VE" },
	{ "Micro-Star International Co., Ltd.", "Bravo 15 C7VF" },
	{ "Micro-Star International Co., Ltd.", "Alpha 17 C7VF" },
	{ "Micro-Star International Co., Ltd.", "Bravo 17 D7VEK" },
	{ "Micro-Star International Co., Ltd.", "Bravo 17 D7VF" },
	{ "Micro-Star International Co., Ltd.", "Vector A16 HX A8WHG" },
	{ "Micro-Star International Co., Ltd.", "Crosshair A16 HX D7WFKG" },
	{ "Micro-Star International Co., Ltd.", "Raider A18 HX A7VHG" },
	{ "Micro-Star International Co., Ltd.", "Vector A16 HX A8WIG" },
	{ "Micro-Star International Co., Ltd.", "Raider A18 HX A9WJG" },
	{ "Alienware", "Alienware m15 R7 AMD" },
	{ "Alienware", "Alienware m17 R5 AMD" },
	{ "Alienware", "Alienware m18 R1 AMD" },
	{ "TIMI", "Redmi Book Pro 14 2022" },
	{ "TIMI", "Redmi Book Pro 15 2022" },
	{ "TIMI", "Xiaomi Book Pro 14 2022" },
	{ "TIMI", "Redmi G 2022" },
	{ "Razer", "Blade 14 (2022) - RZ09-0427" },
	{ "RB", "Swift SFA16-41" },
	{ "IRBIS", "15NBC1011" },
	{ "ASUSTeK COMPUTER INC.", "ASUS EXPERTBOOK PM1503CDA" },
	{ "HP", "OMEN by HP Gaming Laptop 16z-n000" },
	{ "HP", "Victus by HP Gaming Laptop 15-fb1xxx" },
	{ "HP", "Victus by HP Gaming Laptop 15-fb2xxx" },
	{ "HP", NULL, "8A42" },
	{ "HP", NULL, "8A43" },
	{ "HP", NULL, "8A44" },
	{ "HP", NULL, "8A22" },
	{ "HP", NULL, "8A3E" },
	{ "HP", NULL, "8A7F" },
	{ "HP", NULL, "8A81" },
	{ "HP", NULL, "8B27" },
	{ "HP", NULL, "8B2F" },
	{ "HP", NULL, "8BD6" },
	{ "HP", NULL, "8DC2" },
	{ "HP", NULL, "8EE3" },
	{ "HP", NULL, "8EE4" },
	{ "HP", NULL, "8E35" },
	{ "HP", NULL, "8F06" },
	{ "HP", "Victus by HP Laptop 16-e1xxx" },
	{ "MECHREVO", NULL, "MRID6" },
	{ "MDC", NULL, "Herbag_MDU" },
	{ "MDC", NULL, "Herbag2_MDU" },
	{ "System76", NULL, NULL, "pang12" },
	{ "System76", NULL, NULL, "pang13" },
	{ "Micro-Star International Co., Ltd.", "Bravo 15 C7UCX" },
	{ "HONOR", "GOH-X" },
	{ "RB", NULL, "XyloD5_RBU" },
	{ "ASUSTeK COMPUTER INC.", "Vivobook_ASUSLaptop M6501RR_M6501RR" },
	{ "ASUSTeK COMPUTER INC.", "ASUS EXPERTBOOK BM1503CDA" },
	{ "ASUSTeK COMPUTER INC.", NULL, "PM1503CDA" },
	{ "ASUSTeK COMPUTER INC.", NULL, "BM1403CDA" },
	{ "Micro-Star International Co., Ltd.", "Thin A15 B7VF" },
	{ "Micro-Star International Co., Ltd.", "Thin A15 B7VE" },
	{ "Micro-Star International Co., Ltd.", "Thin A15 B7UC" },
	{ "ASUSTeK COMPUTER INC.", "M7601RM" },
	{ "Micro-Star International Co., Ltd.", NULL, "MS-17LN" },
	{ "ASUSTeK COMPUTER INC.", NULL, "PM1403CDA" },
	{ "ASUSTeK COMPUTER INC.", "Vivobook_ASUSLaptop M6500RE_M6500RE" },
	{ "XIAOMI", NULL, "TM2423" },
	{ "Hewlett-Packard", "HP 255R 15.6 inch G10 Notebook PC" },
	{ "ASUSTeK COMPUTER INC.", "TUF Gaming A16 FA607NUQ" },
	{ "GIGABYTE", "GIGABYTE EAGLE 9MJ" },
};

/* "Device Properties UUID for _DSD", daffd814-6eba-4d8c-8a91-bc9bbf4aa301 */
static const struct uuid acp_dsd_uuid = {
	0xdaffd814, 0x6eba, 0x4d8c, 0x8a, 0x91,
	{ 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01 }
};

static void
acp_intr(void *arg)
{
	struct acp_softc *sc = arg;

	if ((acp_read_4(sc, ACP_EXTERNAL_INTR_STAT) &
	    (1U << PDM_DMA_STAT)) == 0)
		return;
	acp_write_4(sc, ACP_EXTERNAL_INTR_STAT, 1U << PDM_DMA_STAT);
	if (sc->pdm.ih != NULL)
		sc->pdm.ih(&sc->pdm);
}

/* Wait until (register & mask) == want; 0 on success. */
static int
acp_poll(struct acp_softc *sc, bus_size_t reg, uint32_t mask, uint32_t want)
{
	int retries;

	for (retries = 0; retries < ACP_TIMEOUT; retries++) {
		if ((acp_read_4(sc, reg) & mask) == want)
			return (0);
		DELAY(5);
	}
	return (ETIMEDOUT);
}

static int
acp_reset(struct acp_softc *sc)
{
	int retries;

	acp_write_4(sc, ACP_SOFT_RESET, 1);
	for (retries = 0; (acp_read_4(sc, ACP_SOFT_RESET) &
	    ACP_SOFT_RESET_SOFTRESET_AUDDONE_MASK) == 0; retries++) {
		if (retries == ACP_TIMEOUT)
			return (ETIMEDOUT);
		DELAY(5);
	}
	acp_write_4(sc, ACP_SOFT_RESET, 0);
	return (acp_poll(sc, ACP_SOFT_RESET, 0xffffffff, 0));
}

static int
acp_init(struct acp_softc *sc)
{
	const struct acp_gen *gen = sc->gen;
	uint32_t st;

	st = acp_read_4(sc, ACP_PGFSM_STATUS);
	if (st != 0) {
		if ((st & gen->pgfsm_mask) != gen->pgfsm_busy)
			acp_write_4(sc, ACP_PGFSM_CONTROL, gen->pgfsm_on);
		if (acp_poll(sc, ACP_PGFSM_STATUS, 0xffffffff, 0) != 0) {
			device_printf(sc->dev, "power on failed (status %#x)\n",
			    acp_read_4(sc, ACP_PGFSM_STATUS));
			return (ETIMEDOUT);
		}
	}
	acp_write_4(sc, ACP_CONTROL, 0x01);
	if (acp_reset(sc) != 0) {
		device_printf(sc->dev, "reset failed\n");
		return (ETIMEDOUT);
	}
	if (gen->clkmux)
		acp_write_4(sc, ACP_CLKMUX_SEL, 0x03);
	if (gen->zsc)
		acp_write_4(sc, ACP_ZSC_DSP_CTRL, 0);
	/* Only the PDM source, which acp-pdm.c enables while it records. */
	acp_write_4(sc, ACP_EXTERNAL_INTR_STAT, ACP_EXT_INTR_STAT_CLEAR_MASK);
	acp_write_4(sc, ACP_EXTERNAL_INTR_CNTL, 0);
	acp_write_4(sc, ACP_EXTERNAL_INTR_ENB, 0x01);
	return (0);
}

static void
acp_deinit(struct acp_softc *sc)
{
	const struct acp_gen *gen = sc->gen;

	acp_write_4(sc, ACP_EXTERNAL_INTR_STAT, ACP_EXT_INTR_STAT_CLEAR_MASK);
	acp_write_4(sc, ACP_EXTERNAL_INTR_CNTL, 0);
	acp_write_4(sc, ACP_EXTERNAL_INTR_ENB, 0);
	if (acp_reset(sc) != 0)
		device_printf(sc->dev, "reset failed\n");
	if (gen->clkmux)
		acp_write_4(sc, ACP_CLKMUX_SEL, 0);
	if (gen->control_off)
		acp_write_4(sc, ACP_CONTROL, 0);
	if (gen->zsc)
		acp_write_4(sc, ACP_ZSC_DSP_CTRL, 0x01);
}

/* The integer _DSD property propname of handle; 0 on success. */
static int
acp_get_dsd_int(ACPI_HANDLE handle, const char *propname, UINT64 *value)
{
	ACPI_BUFFER buf = { ACPI_ALLOCATE_BUFFER, NULL };
	ACPI_OBJECT *dsd, *uuid, *props, *pkg;
	int error;
	UINT32 i;

	if (ACPI_FAILURE(AcpiEvaluateObject(handle, "_DSD", NULL, &buf)))
		return (ENOENT);
	error = ENOENT;
	dsd = buf.Pointer;
	if (dsd->Type != ACPI_TYPE_PACKAGE)
		goto out;
	/* Pairs of a UUID and a package: find the device properties. */
	props = NULL;
	for (i = 0; i + 1 < dsd->Package.Count; i += 2) {
		uuid = &dsd->Package.Elements[i];
		if (uuid->Type == ACPI_TYPE_BUFFER &&
		    uuid->Buffer.Length == sizeof(acp_dsd_uuid) &&
		    memcmp(uuid->Buffer.Pointer, &acp_dsd_uuid,
		    sizeof(acp_dsd_uuid)) == 0 &&
		    dsd->Package.Elements[i + 1].Type == ACPI_TYPE_PACKAGE) {
			props = &dsd->Package.Elements[i + 1];
			break;
		}
	}
	if (props == NULL)
		goto out;
	for (i = 0; i < props->Package.Count; i++) {
		pkg = &props->Package.Elements[i];
		if (pkg->Type != ACPI_TYPE_PACKAGE || pkg->Package.Count != 2 ||
		    pkg->Package.Elements[0].Type != ACPI_TYPE_STRING ||
		    strcmp(pkg->Package.Elements[0].String.Pointer,
		    propname) != 0)
			continue;
		if (pkg->Package.Elements[1].Type == ACPI_TYPE_INTEGER) {
			*value = pkg->Package.Elements[1].Integer.Value;
			error = 0;
		}
		break;
	}
out:
	AcpiOsFree(buf.Pointer);
	return (error);
}

static ACPI_STATUS
acp_find_dmic_node(ACPI_HANDLE handle, UINT32 level, void *context,
    void **retval)
{
	UINT32 adr;

	if (ACPI_FAILURE(acpi_GetInteger(handle, "_ADR", &adr)) ||
	    adr != ACP_DMIC_ADDR)
		return (AE_OK);
	*retval = handle;
	return (AE_CTRL_TERMINATE);
}

/* want is NULL or a substring of the kenv value have. */
static bool
acp_dmi_str(const char *want, const char *have)
{
	return (want == NULL || (have != NULL && strstr(have, want) != NULL));
}

static bool
acp6x_dmi_match(void)
{
	const struct acp_dmi *d;
	char *maker, *product, *board, *version;
	bool found;

	maker = kern_getenv("smbios.planar.maker");
	product = kern_getenv("smbios.system.product");
	board = kern_getenv("smbios.planar.product");
	version = kern_getenv("smbios.system.version");
	found = false;
	for (d = acp6x_dmi; d < acp6x_dmi + nitems(acp6x_dmi); d++) {
		if (acp_dmi_str(d->maker, maker) &&
		    acp_dmi_str(d->product, product) &&
		    acp_dmi_str(d->board, board) &&
		    acp_dmi_str(d->version, version)) {
			found = true;
			break;
		}
	}
	freeenv(maker);
	freeenv(product);
	freeenv(board);
	freeenv(version);
	return (found);
}

/*
 * As Linux: the pin configuration routes the PDM interface and _WOV of the
 * ACP, when present, is not 0.  On 6.3 and 7.x, the DMIC node below the
 * ACP says it is one.  On 6.x, the ACP's AcpDmicConnected property is 1
 * while _WOV is present, or the laptop is in acp6x_dmi[].
 */
static bool
acp_has_dmic(struct acp_softc *sc)
{
	ACPI_HANDLE h, dmic = NULL;
	UINT64 val;
	UINT32 config, wov;
	bool has_wov;

	config = acp_read_4(sc, ACP_PIN_CONFIG);
	if (config >= 32 || (sc->gen->pdm_configs & (1U << config)) == 0)
		return (false);
	if ((h = acpi_get_handle(sc->dev)) == NULL)
		return (false);
	has_wov = ACPI_SUCCESS(acpi_GetInteger(h, "_WOV", &wov));
	if (has_wov && wov == 0)
		return (false);
	if (!sc->gen->dmic_node)
		return ((has_wov && acp_get_dsd_int(h, "AcpDmicConnected",
		    &val) == 0 && val == 1) || acp6x_dmi_match());
	if (ACPI_FAILURE(AcpiWalkNamespace(ACPI_TYPE_DEVICE, h, 1,
	    acp_find_dmic_node, NULL, NULL, &dmic)) || dmic == NULL)
		return (false);
	return (acp_get_dsd_int(dmic, "acp-audio-device-type", &val) == 0 &&
	    val == ACP_DMIC_DEV);
}

static const struct pci_device_table acp_ids[] = {
	{ PCI_DEV(0x1022, 0x15e2),
	  PCI_DESCR("AMD Audio Coprocessor") },
};

static const struct acp_gen *
acp_lookup(device_t dev)
{
	if (pci_match_device(dev, acp_ids, nitems(acp_ids)) == NULL)
		return (NULL);
	/* Not in acp_ids[]: pci(4) gives devmatch(8) no revid to match. */
	switch (pci_get_revid(dev)) {
	case 0x60:
	case 0x6f:
		return (&acp6x_gen);
	case 0x63:
		return (&acp63_gen);
	case 0x70:
	case 0x71:
	case 0x72:
		return (&acp70_gen);
	default:
		return (NULL);
	}
}

static int
acp_probe(device_t dev)
{
	const struct acp_gen *gen;

	if ((gen = acp_lookup(dev)) == NULL)
		return (ENXIO);
	device_set_desc(dev, gen->desc);
	return (BUS_PROBE_DEFAULT);
}


static void
acp_release(struct acp_softc *sc)
{
	if (sc->ih != NULL)
		bus_teardown_intr(sc->dev, sc->irq, sc->ih);
	if (sc->irq != NULL)
		bus_release_resource(sc->dev, SYS_RES_IRQ, sc->irqid, sc->irq);
	if (sc->irqid != 0)
		pci_release_msi(sc->dev);
	if (sc->io != NULL)
		bus_release_resource(sc->dev, SYS_RES_MEMORY, sc->ioid, sc->io);
}

static int
acp_attach(device_t dev)
{
	struct acp_softc *sc = device_get_softc(dev);
	int msic;

	sc->dev = dev;
	sc->gen = acp_lookup(dev);
	pci_enable_busmaster(dev);

	sc->ioid = PCIR_BAR(0);
	sc->io = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->ioid,
	    RF_ACTIVE);
	if (sc->io == NULL) {
		device_printf(dev, "cannot map registers\n");
		return (ENXIO);
	}
	/* The highest access is the last page table entry of the ring. */
	if (rman_get_size(sc->io) < ACP_SCRATCH_REG_0 +
	    ACP_PDM_BUFSZ / PAGE_SIZE * 8) {
		device_printf(dev, "register window too small\n");
		goto bad;
	}
	if (acp_init(sc) != 0)
		goto bad;
	if (!acp_has_dmic(sc)) {
		device_printf(dev, "no digital microphone (pin config %#x)\n",
		    acp_read_4(sc, ACP_PIN_CONFIG));
		goto bad_hw;
	}

	msic = 1;
	if (pci_alloc_msi(dev, &msic) == 0)
		sc->irqid = 1;
	sc->irq = bus_alloc_resource_any(dev, SYS_RES_IRQ, &sc->irqid,
	    RF_ACTIVE | (sc->irqid == 0 ? RF_SHAREABLE : 0));
	if (sc->irq == NULL || bus_setup_intr(dev, sc->irq,
	    INTR_MPSAFE | INTR_TYPE_AV, NULL, acp_intr, sc, &sc->ih) != 0) {
		device_printf(dev, "cannot set up interrupt\n");
		goto bad_hw;
	}

	sc->pdm.io = sc->io;
	sc->pdm.dev = device_add_child(dev, "pcm", DEVICE_UNIT_ANY);
	if (sc->pdm.dev == NULL) {
		device_printf(dev, "cannot add the pcm device\n");
		goto bad_hw;
	}
	device_set_ivars(sc->pdm.dev, &sc->pdm);
	bus_attach_children(dev);
	return (0);

bad_hw:
	acp_deinit(sc);
bad:
	acp_release(sc);
	return (ENXIO);
}

static int
acp_detach(device_t dev)
{
	struct acp_softc *sc = device_get_softc(dev);
	int error;

	/* acp-pdm.c frees its channel on detach: no interrupt after it. */
	if (sc->ih != NULL) {
		bus_teardown_intr(dev, sc->irq, sc->ih);
		sc->ih = NULL;
	}
	sc->pdm.intr_gone = true;
	if ((error = bus_generic_detach(dev)) != 0)
		return (error);
	acp_deinit(sc);
	acp_release(sc);
	return (0);
}

static int
acp_suspend(device_t dev)
{
	struct acp_softc *sc = device_get_softc(dev);
	int error;

	if ((error = bus_generic_suspend(dev)) != 0)
		return (error);
	acp_deinit(sc);
	return (0);
}

static int
acp_resume(device_t dev)
{
	struct acp_softc *sc = device_get_softc(dev);
	int error;

	if ((error = acp_init(sc)) != 0)
		return (error);
	return (bus_generic_resume(dev));
}

/*
 * pci(4) gives an IOMMU tag only to its own children: the pcm child's DMA
 * must use the ACP's tag.
 */
static bus_dma_tag_t
acp_get_dma_tag(device_t dev, device_t child)
{
	return (bus_get_dma_tag(dev));
}

static device_method_t acp_methods[] = {
	DEVMETHOD(device_probe,		acp_probe),
	DEVMETHOD(device_attach,	acp_attach),
	DEVMETHOD(device_detach,	acp_detach),
	DEVMETHOD(device_suspend,	acp_suspend),
	DEVMETHOD(device_resume,	acp_resume),
	DEVMETHOD(bus_get_dma_tag,	acp_get_dma_tag),
	DEVMETHOD_END
};

static driver_t acp_driver = {
	"acp",
	acp_methods,
	sizeof(struct acp_softc),
};

/*
 * Registered last, so kldunload removes it first: acp_pdm_detach() refuses
 * until acp_detach() has torn down the interrupt.
 */
DRIVER_MODULE_ORDERED(snd_acp, pci, acp_driver, NULL, NULL, SI_ORDER_ANY);
PCI_PNP_INFO(acp_ids);
MODULE_DEPEND(snd_acp, sound, 1, 1, 1);
MODULE_DEPEND(snd_acp, acpi, 1, 1, 1);
MODULE_VERSION(snd_acp, 1);
