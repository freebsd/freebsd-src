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
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/sx.h>
#include <sys/taskqueue.h>
#include <sys/vmem.h>

#include <machine/bus.h>
#include <machine/cpu.h>
#include <machine/resource.h>
#include <sys/rman.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include <dev/ftcam/ftcam_reg.h>
#include <dev/ftcam/ftcam_var.h>

static int
ftcam_poll(struct ftcam_softc *sc, bus_size_t reg, uint32_t mask, int tries,
    int us)
{

	for (int i = 0; i < tries; i++) {
		if ((s2_read(sc, reg) & mask) != 0)
			return (0);
		DELAY(us);
	}
	return (ETIMEDOUT);
}

static const struct {
	uint32_t	addr;
	uint32_t	data;
} ftcam_serdes[] = {
	{ 0x1f08, 0x80008610 },
	{ 0x1608, 0x8000fc00 },
	{ 0x1f08, 0x80008610 },
	{ 0x1708, 0x800005bf },
}, ftcam_serdes_mbp11_45[] = {
	{ 0x1f08, 0x80008610 },
	{ 0x1608, 0x80005c00 },
};

static int
ftcam_init_pcie_link(struct ftcam_softc *sc)
{
	uint32_t reg;

	reg = s2_read(sc, S2_PCIE_CTL);
	s2_write(sc, S2_PCIE_CTL, reg | S2_PCIE_CTL_SERDES);
	s2_write(sc, S2_SERDES0_ADDR, 0x1804);
	s2_write(sc, S2_SERDES0_DATA, S2_SERDES_L1_PLL_DOWN);
	s2_write(sc, S2_SERDES0_ADDR, 0x1804);

	reg = s2_read(sc, S2_SERDES0_DATA);
	if (reg != S2_SERDES_L1_PLL_DOWN) {
		device_printf(sc->dev, "S2 PCIe link init failed: %08x\n",
		    reg);
		return (EIO);
	}

	for (u_int i = 0; i < nitems(ftcam_serdes); i++) {
		s2_write(sc, S2_SERDES1_ADDR, ftcam_serdes[i].addr);
		s2_write(sc, S2_SERDES1_DATA, ftcam_serdes[i].data);
	}
	if (sc->platform != FTCAM_PLATFORM_MBP11_45)
		return (0);
	for (u_int i = 0; i < nitems(ftcam_serdes_mbp11_45); i++) {
		s2_write(sc, S2_SERDES1_ADDR, ftcam_serdes_mbp11_45[i].addr);
		s2_write(sc, S2_SERDES1_DATA, ftcam_serdes_mbp11_45[i].data);
	}
	return (0);
}

static const struct ftcam_pll_cfg {
	uint32_t	mhz;
	uint32_t	ctrl510_25;
	uint32_t	ctrl24_25;
	uint32_t	ctrl20_24;
	uint32_t	ctrl24_24;
} ftcam_pll[] = {
	{ 400, 0x00400078, 0x19280804, 0x03200000, 0x14280603 },
	{ 300, 0x00480078, 0x19280c06, 0x03200000, 0x14280804 },
	{ 200, 0x00400078, 0x19281008, 0x03200000, 0x14280c06 },
	{ 450, 0x0048007d, 0x19280904, 0x04b00000, 0x14280904 },
};

static int
ftcam_pll_init(struct ftcam_softc *sc)
{
	const struct ftcam_pll_cfg *p;
	uint32_t reg;
	u_int i;
	bool clk25;

	clk25 = (s2_read(sc, S2_PLL_REFCLK) & S2_PLL_REFCLK_25MHZ) != 0;

	for (i = 0; i < nitems(ftcam_pll) - 1; i++)
		if (ftcam_pll[i].mhz == sc->ddr_speed)
			break;
	p = &ftcam_pll[i];
	sc->ddr_speed = p->mhz;
	if (clk25)
		s2_write(sc, S2_PLL_CTRL_510, p->ctrl510_25);
	else
		s2_write(sc, S2_PLL_CTRL_20, p->ctrl20_24);
	s2_write(sc, S2_PLL_CTRL_24, clk25 ? p->ctrl24_25 : p->ctrl24_24);

	s2_write(sc, S2_PLL_CTRL_2C, 0x40);
	s2_write(sc, S2_PLL_CTRL_2C, 0x0);
	s2_write(sc, S2_PLL_CTRL_100, 0xbcbc1500);
	s2_write(sc, S2_PLL_CTRL_14, 0x0);
	DELAY(10000);
	s2_write(sc, S2_PLL_CTRL_14, 0x3);

	if (ftcam_poll(sc, S2_PLL_CMU_STATUS, S2_PLL_CMU_LOCKED, 10000, 10)) {
		device_printf(sc->dev, "S2 PLL failed to lock\n");
		return (EIO);
	}

	reg = s2_read(sc, S2_PLL_STATUS_A8);
	s2_write(sc, S2_PLL_STATUS_A8, reg | S2_PLL_BYPASS);
	DELAY(10000);
	return (0);
}

static int
ftcam_ddr_busy_wait(struct ftcam_softc *sc, int tries, int us)
{

	for (int i = 0; i < tries; i++) {
		if ((s2_read(sc, S2_DDR_CSR_DRAM_INIT_RESULT) &
		    S2_DDR_INIT_BUSY) == 0)
			return (0);
		DELAY(us);
	}
	device_printf(sc->dev, "DDR controller stuck busy\n");
	return (EBUSY);
}

static int
ftcam_ddr_rewrite_mode_regs(struct ftcam_softc *sc)
{
	const uint32_t seq[] = { S2_DDR_CMD_MR2, S2_DDR_CMD_MR3,
	    S2_DDR_CMD_MR1,
	    sc->ddr_speed == 450 ? S2_DDR_CMD_MR0_450 : S2_DDR_CMD_MR0 };
	int error;

	for (u_int i = 0; i < nitems(seq); i++) {
		s2_write(sc, S2_DDR_CSR_DRAM_INIT_CMD, seq[i]);
		if ((error = ftcam_ddr_busy_wait(sc, 500, 5)) != 0)
			return (error);
	}
	return (0);
}

static void
ftcam_phy_init(struct ftcam_softc *sc)
{
	uint32_t reg, steps, clk;

	reg = s2_read(sc, S2_PHY_PLL_DIVIDERS) & ~S2_PHY_PLL_DIVIDERS_MASK;
	s2_write(sc, S2_PHY_PLL_DIVIDERS, reg | (sc->ddr_speed < 250 ?
	    S2_PHY_PLL_DIVIDERS_LOW : S2_PHY_PLL_DIVIDERS_HIGH));
	reg = s2_read(sc, S2_PHY_PLL_CONFIG);
	s2_write(sc, S2_PHY_PLL_CONFIG, reg & ~S2_PHY_PLL_CONFIG_RESET);
	if (ftcam_poll(sc, S2_PHY_PLL_STATUS, S2_PHY_PLL_LOCKED, 100, 1))
		device_printf(sc->dev, "DDR PHY PLL failed to lock\n");

	s2_write(sc, S2_PHY_VDL_CALIBRATE, 0);
	s2_write(sc, S2_PHY_VDL_CALIBRATE, S2_PHY_VDL_CALIB_NORMAL);
	if (ftcam_poll(sc, S2_PHY_VDL_CALIB_STATUS, S2_PHY_VDL_CALIB_IDLE,
	    100, 1))
		device_printf(sc->dev, "DDR PHY VDL calibration failed\n");
	else if ((s2_read(sc, S2_PHY_VDL_CALIB_STATUS) &
	    S2_PHY_VDL_CALIB_LOCK) == 0)
		device_printf(sc->dev, "DDR PHY VDL did not lock\n");
	s2_write(sc, S2_PHY_VDL_CALIBRATE, 0);

	s2_write(sc, S2_PHY_VDL_CALIBRATE, 0);
	s2_write(sc, S2_PHY_VDL_CALIBRATE, S2_PHY_VDL_CALIB_STEPS);
	(void)ftcam_poll(sc, S2_PHY_VDL_CALIB_STATUS, S2_PHY_VDL_CALIB_IDLE,
	    1000, 1);
	reg = s2_read(sc, S2_PHY_VDL_CALIB_STATUS);
	if ((reg & (S2_PHY_VDL_CALIB_IDLE | S2_PHY_VDL_CALIB_LOCK)) ==
	    (S2_PHY_VDL_CALIB_IDLE | S2_PHY_VDL_CALIB_LOCK))
		steps = S2_PHY_VDL_CALIB_TOTAL(reg);
	else
		steps = 1000000 / sc->ddr_speed / 13;

	reg = s2_read(sc, S2_PHY_VDL_ADDR_STATUS);
	if ((reg & S2_PHY_VDL_ADDR_OVR) == 0) {
		s2_write(sc, S2_PHY_VDL_OVR_ADDR, S2_PHY_VDL_ADDR_STEP(reg) |
		    S2_PHY_VDL_OVR_EN | S2_PHY_VDL_OVR_BOTH);
		clk = (steps >> 4) * 3;
		s2_write(sc, S2_PHY_VDL_OVR_CLK, S2_PHY_VDL_OVR_EN |
		    (clk < 11 ? 0 : ((clk + 118) >> 1) & S2_VDL_STEP_MASK));
	}

	s2_write(sc, S2_PHY_VTT_CONNECTIONS, S2_PHY_VTT_CONNECTIONS_VAL);
	s2_write(sc, S2_PHY_VTT_OVERRIDE, S2_PHY_VTT_OVERRIDE_VAL);
	s2_write(sc, S2_PHY_VTT_CTL, S2_PHY_VTT_CTL_ON);

	s2_write(sc, S2_PHY_ZQ_PVT_COMP_CTL, S2_PHY_ZQ_PVT_COMP_CTL_VAL);
	s2_write(sc, S2_PHY_DRV_PAD_CTL, 2);
	s2_write(sc, S2_WL_DRV_PAD_CTL, 2);
	s2_write(sc, S2_WL_RD_DATA_DLY, sc->ddr_speed <= 400 ? 4 :
	    sc->ddr_speed <= 900 ? 5 : 6);
	s2_write(sc, S2_WL_READ_CTL, S2_WL_READ_CTL_VAL);
	s2_write(sc, S2_WL_WR_PREAMBLE_MODE, S2_WL_WR_PREAMBLE_VAL);
	reg = s2_read(sc, S2_WL_IDLE_PAD_CTL);
	s2_write(sc, S2_WL_IDLE_PAD_CTL, reg & ~S2_WL_IDLE_PAD_IDDQ);
	DELAY(500);
}

static int
ftcam_ddr_init(struct ftcam_softc *sc)
{
	uint32_t reg;
	int error;

	if ((pci_read_config(sc->dev, PCIR_COMMAND, 2) & (PCIM_CMD_PORTEN |
	    PCIM_CMD_MEMEN | PCIM_CMD_BUSMASTEREN)) == 0) {
		device_printf(sc->dev, "PCI command register is clear\n");
		return (EIO);
	}

	reg = s2_read(sc, S2_BLOCK_RESET);
	s2_write(sc, S2_BLOCK_RESET, reg & ~S2_BLOCK_RESET_DDR);
	s2_write(sc, S2_BLOCK_RESET, reg | S2_BLOCK_RESET_DDR);

	if ((error = ftcam_pll_init(sc)) != 0)
		return (error);

	s2_write(sc, S2_PLL_STATUS_A8, S2_PLL_A8_DDR);
	s2_write(sc, S2_BLOCK_RESET, S2_BLOCK_RESET_ALL);
	DELAY(10000);
	s2_write(sc, S2_BLOCK_RESET, S2_BLOCK_RESET_ALL &
	    ~S2_BLOCK_RESET_DDR_PHY);

	s2_write(sc, S2_WL_DRV_PAD_CTL, 2);
	s2_write(sc, S2_WL_CLK_PAD_DISABLE, 2);
	s2_write(sc, S2_DDR_HW_FREQ_CHANGE, S2_DDR_HW_FREQ_CHANGE_OFF);

	s2_write(sc, S2_DDR3CTL_PLL_DIV, S2_DDR3CTL_PLL_DIV_VAL);
	s2_write(sc, S2_DDR3CTL_PLL_FRAC, S2_DDR3CTL_PLL_FRAC_VAL);
	s2_write(sc, S2_DDR3CTL_PLL_CTL, S2_DDR3CTL_PLL_CTL_VAL);
	s2_write(sc, S2_DDR3CTL_PLL_CFG, S2_DDR3CTL_PLL_CFG_VAL);
	if (ftcam_poll(sc, S2_DDR3CTL_PLL_STATUS, S2_DDR3CTL_PLL_LOCK,
	    10000, 10)) {
		device_printf(sc->dev, "DDR controller PLL failed to lock\n");
		return (EIO);
	}
	s2_write(sc, S2_DDR3CTL_PLL_CFG, S2_DDR3CTL_PLL_CFG_VAL |
	    S2_DDR3CTL_PLL_CFG_OUT_EN);
	if (ftcam_poll(sc, S2_DDR3CTL_PHY_STATUS, S2_DDR3CTL_PHY_PWRUP_RSB,
	    10000, 10)) {
		device_printf(sc->dev, "DDR PHY failed to power up\n");
		return (EIO);
	}
	DELAY(10000);

	s2_write(sc, S2_PHY_PLL_DIVIDERS, S2_PHY_PLL_DIVIDERS_VAL);
	s2_write(sc, S2_PHY_PLL_CONFIG, S2_PHY_PLL_CONFIG_VAL);
	if (ftcam_poll(sc, S2_PHY_PLL_STATUS, S2_PHY_PLL_LOCKED, 10000, 10)) {
		device_printf(sc->dev, "DDR PHY PLL failed to lock\n");
		return (EIO);
	}

	s2_write(sc, S2_DDR_TIMING0, S2_DDR_TIMING0_VAL);
	s2_write(sc, S2_DDR_TIMING1, S2_DDR_TIMING1_VAL);
	s2_write(sc, S2_DDR_TIMING2, S2_DDR_TIMING2_VAL);
	s2_write(sc, S2_DDR_TIMING4, sc->ddr_model == 2 ?
	    S2_DDR_TIMING4_MODEL2 : S2_DDR_TIMING4_VAL);
	s2_write(sc, S2_DDR_CTL_CFG, S2_DDR_CTL_CFG_VAL);
	s2_write(sc, S2_PHY_AUX_CTL, S2_PHY_AUX_CTL_VAL);
	s2_write(sc, S2_PHY_STRAP_CONTROL, sc->ddr_model == 4 ?
	    S2_PHY_STRAP_MODEL4 : S2_PHY_STRAP_VAL);
	s2_write(sc, S2_PHY_STRAP_CONTROL2, sc->ddr_speed == 450 ?
	    S2_PHY_STRAP2_450 : S2_PHY_STRAP2_VAL);
	s2_write(sc, S2_PHY_STRAP_CONTROL, S2_PHY_STRAP_VALID);
	if (ftcam_poll(sc, S2_PHY_STRAP_STATUS, S2_PHY_STRAPS_VALID,
	    10000, 10)) {
		device_printf(sc->dev, "DDR straps never became valid\n");
		return (ENXIO);
	}

	ftcam_phy_init(sc);

	s2_write(sc, S2_DDR_CSR_RESET, 0);
	DELAY(10000);
	s2_write(sc, S2_DDR_CSR_DRAM_INIT_CMD, S2_DDR_CMD_INIT);
	if ((error = ftcam_ddr_busy_wait(sc, 10000, 10)) != 0)
		return (error);
	DELAY(10000);
	(void)s2_read(sc, S2_PHY_STRAP_STATUS);

	s2_write(sc, S2_DDR_MAP_BASE, 0);
	s2_write(sc, S2_DDR_MAP_MASK, sc->ddr_model == 2 ?
	    S2_DDR_MAP_MASK_256M : S2_DDR_MAP_MASK_512M);
	s2_write(sc, S2_DDR_MAP_CTL, S2_DDR_MAP_CTL_VAL);

	if ((error = ftcam_ddr_rewrite_mode_regs(sc)) != 0)
		return (error);

	s2_write(sc, S2_DDR_CSR_DRAM_INIT_CMD, S2_DDR_CMD_REFRESH);
	s2_write(sc, S2_DDR_CSR_ENABLE, 1);
	return (0);
}

#define	FTCAM_DDR_TEST_WORDS	128
#define	FTCAM_DDR_FAIL_ALL	0xffff
#define	FTCAM_DDR_PATTERN	0x11223344
#define	FTCAM_SHMOO_TRIES	1000
#define	FTCAM_RD_WINDOW		6
#define	FTCAM_WR_WINDOW		5

static uint32_t
ftcam_xorshift(uint32_t *s)
{
	uint32_t x = *s;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return (*s = x);
}

static uint32_t
ftcam_ddr_test(struct ftcam_softc *sc, bus_size_t off)
{
	uint32_t seed, s, bad = 0;

	seed = (uint32_t)get_cyclecount() | 1;
	s = seed;
	for (int i = 0; i < FTCAM_DDR_TEST_WORDS; i++) {
		mem_write(sc, off + i * 4, ftcam_xorshift(&s));
		ftcam_pci_post(sc);
	}
	s = seed;
	for (int i = 0; i < FTCAM_DDR_TEST_WORDS; i++)
		bad |= mem_read(sc, off + i * 4) ^ ftcam_xorshift(&s);
	return ((bad | bad >> 16) & FTCAM_DDR_FAIL_ALL);
}

static uint32_t
ftcam_fifo_test(struct ftcam_softc *sc)
{
	uint32_t st;

	(void)ftcam_ddr_test(sc, 0);
	st = s2_read(sc, S2_WL_READ_FIFO_STATUS);
	s2_write(sc, S2_WL_READ_FIFO_CLEAR, 1);
	return (st);
}

static void
ftcam_vdl(struct ftcam_softc *sc, bus_size_t reg, int step)
{

	s2_write(sc, reg, (step & S2_VDL_STEP_MASK) | S2_WL_VDL_OVR);
}

static void
ftcam_vdl_byte(struct ftcam_softc *sc, bus_size_t reg, int step)
{

	s2_write(sc, reg, (step & S2_VDL_STEP_MASK) | S2_WL_VDL_OVR |
	    S2_PHY_VDL_OVR_BOTH);
}

static void
ftcam_rd_en_set(struct ftcam_softc *sc, int common, int byte0, int byte1)
{

	ftcam_vdl(sc, S2_WL_VDL_RD_EN_CS, common);
	ftcam_vdl_byte(sc, S2_WL_VDL_RD_EN_BYTE(0), byte0);
	ftcam_vdl_byte(sc, S2_WL_VDL_RD_EN_BYTE(1), byte1);
}

static int
ftcam_shmoo_rd_data_dly(struct ftcam_softc *sc)
{
	uint32_t save[3], st;
	int common = 0, byte = 0, dly = 1, first0 = 0, first1 = 0, tries = 0;

	save[0] = s2_read(sc, S2_WL_VDL_RD_EN_CS);
	save[1] = s2_read(sc, S2_WL_VDL_RD_EN_BYTE(0));
	save[2] = s2_read(sc, S2_WL_VDL_RD_EN_BYTE(1));
	ftcam_rd_en_set(sc, 0, 0, 0);
	for (;;) {
		if (tries++ >= FTCAM_SHMOO_TRIES)
			return (ETIMEDOUT);
		s2_write(sc, S2_WL_RD_DATA_DLY, dly & S2_WL_RD_DATA_DLY_MAX);
		st = ftcam_fifo_test(sc);
		if ((st & S2_WL_READ_FIFO_BYTE0) == 0 && first0 == 0)
			first0 = dly;
		if ((st & S2_WL_READ_FIFO_BYTE1) == 0 && first1 == 0)
			first1 = dly;
		if (common < 57)
			common += 7;
		else
			byte += 7;
		if (byte > S2_VDL_STEP_MASK) {
			common = byte = 0;
			dly++;
		}
		ftcam_rd_en_set(sc, common, byte, byte);
		if (dly > S2_WL_RD_DATA_DLY_MAX) {
			first0 = first0 != 0 ? first0 : S2_WL_RD_DATA_DLY_MAX;
			first1 = first1 != 0 ? first1 : S2_WL_RD_DATA_DLY_MAX;
			break;
		}
		if (first0 != 0 && first1 != 0)
			break;
	}
	s2_write(sc, S2_WL_VDL_RD_EN_CS, save[0]);
	s2_write(sc, S2_WL_VDL_RD_EN_BYTE(0), save[1]);
	s2_write(sc, S2_WL_VDL_RD_EN_BYTE(1), save[2]);
	dly = MAX(first0, first1);
	sc->ddr_rd_dly = dly + 1 >= S2_WL_RD_DATA_DLY_MAX ?
	    S2_WL_RD_DATA_DLY_MAX : dly + 2;
	s2_write(sc, S2_WL_RD_DATA_DLY, sc->ddr_rd_dly);
	return (0);
}

static int
ftcam_shmoo_rd_en_byte(struct ftcam_softc *sc, int lane, int from,
    uint32_t fail)
{

	for (int v = from + 1; v <= S2_VDL_STEP_MASK; v++) {
		ftcam_vdl_byte(sc, S2_WL_VDL_RD_EN_BYTE(lane), v);
		if ((ftcam_fifo_test(sc) & fail) == 0)
			return (v);
	}
	return (-1);
}

static int
ftcam_shmoo_rd_en(struct ftcam_softc *sc)
{
	uint32_t st;
	int common = 0, byte[2] = { 0, 0 }, quarter, excess;

	quarter = S2_PHY_VDL_CALIB_TOTAL(s2_read(sc,
	    S2_PHY_VDL_CALIB_STATUS)) >> 2;
	ftcam_rd_en_set(sc, 0, 0, 0);
	(void)ftcam_fifo_test(sc);
	for (;;) {
		st = ftcam_fifo_test(sc);
		if ((st & S2_WL_READ_FIFO_BYTE0) == 0 ||
		    (st & S2_WL_READ_FIFO_BYTE1) == 0)
			break;
		if (common < S2_VDL_STEP_MASK) {
			ftcam_vdl(sc, S2_WL_VDL_RD_EN_CS, ++common);
			continue;
		}
		if (++byte[0] > S2_VDL_STEP_MASK)
			return (ETIMEDOUT);
		byte[1] = byte[0];
		ftcam_rd_en_set(sc, common, byte[0], byte[1]);
	}
	if ((st & S2_WL_READ_FIFO_BYTE1) != 0 &&
	    (byte[1] = ftcam_shmoo_rd_en_byte(sc, 1, byte[1],
	    S2_WL_READ_FIFO_BYTE1)) < 0)
		return (ETIMEDOUT);
	if ((st & S2_WL_READ_FIFO_BYTE0) != 0 &&
	    (byte[0] = ftcam_shmoo_rd_en_byte(sc, 0, byte[0],
	    S2_WL_READ_FIFO_BYTE0)) < 0)
		return (ETIMEDOUT);

	common += quarter;
	if (common > S2_VDL_STEP_MASK) {
		excess = common - S2_VDL_STEP_MASK;
		common = S2_VDL_STEP_MASK;
		for (int l = 0; l < S2_WL_LANES; l++)
			byte[l] = MIN(byte[l] + excess, S2_VDL_STEP_MASK);
	}
	ftcam_rd_en_set(sc, common, byte[0], byte[1]);
	return (0);
}

static int
ftcam_window(const uint32_t *mask, int bit, int width)
{
	int start = -1;

	for (int s = 0; s < S2_WL_VDL_STEPS; s++) {
		if ((mask[s] & (1u << bit)) == 0) {
			if (start < 0)
				start = s;
			continue;
		}
		if (start >= 0 && s - start >= width)
			return (start + (s - start) / 2);
		start = -1;
	}
	if (start >= 0 && S2_WL_VDL_STEPS - start >= width)
		return (start + (S2_WL_VDL_STEPS - 1 - start) / 2);
	return (-1);
}

static int
ftcam_shmoo_rd_dqs_coarse(struct ftcam_softc *sc)
{
	int dqs, re[S2_WL_LANES];

	for (int l = 0; l < S2_WL_LANES; l++) {
		re[l] = s2_read(sc, S2_WL_VDL_RD_EN_BYTE(l)) &
		    S2_VDL_STEP_MASK;
		for (int b = 0; b < S2_WL_BITS; b++) {
			ftcam_vdl(sc, S2_WL_VDL_RD_DQ_P(l, b), 0);
			ftcam_vdl(sc, S2_WL_VDL_RD_DQ_N(l, b), 0);
		}
	}
	dqs = S2_PHY_VDL_DQ_STEP(s2_read(sc, S2_PHY_VDL_DQ_STATUS));
	for (int tries = 0; tries < FTCAM_SHMOO_TRIES; tries++) {
		if (ftcam_ddr_test(sc, 0) == FTCAM_DDR_FAIL_ALL)
			return (0);
		dqs++;
		for (int l = 0; l < S2_WL_LANES; l++) {
			ftcam_vdl_byte(sc, S2_WL_VDL_RD_DQS_P(l), dqs);
			ftcam_vdl_byte(sc, S2_WL_VDL_RD_DQS_N(l), dqs);
		}
		for (int l = 0; l < S2_WL_LANES; l++)
			ftcam_vdl_byte(sc, S2_WL_VDL_RD_EN_BYTE(l), ++re[l]);
		if (dqs >= S2_VDL_STEP_MASK || re[0] >= S2_VDL_STEP_MASK ||
		    re[1] >= S2_VDL_STEP_MASK)
			return (0);
	}
	return (ETIMEDOUT);
}

#define	FTCAM_RD_P	0x1
#define	FTCAM_RD_N	0x2

static void
ftcam_rd_dq_set(struct ftcam_softc *sc, int lane, int bit, int which,
    int step)
{

	if (which & FTCAM_RD_P)
		ftcam_vdl(sc, S2_WL_VDL_RD_DQ_P(lane, bit), step);
	if (which & FTCAM_RD_N)
		ftcam_vdl(sc, S2_WL_VDL_RD_DQ_N(lane, bit), step);
}

static int
ftcam_shmoo_rd_dq(struct ftcam_softc *sc, int which)
{
	uint32_t mask[S2_WL_VDL_STEPS];
	int c;

	for (int s = 0; s < S2_WL_VDL_STEPS; s++) {
		for (int l = 0; l < S2_WL_LANES; l++)
			for (int b = 0; b < S2_WL_BITS; b++)
				ftcam_rd_dq_set(sc, l, b, which, s);
		mask[s] = ftcam_ddr_test(sc, 0);
	}
	for (int bit = 0; bit < S2_WL_LANES * S2_WL_BITS; bit++) {
		c = ftcam_window(mask, bit, FTCAM_RD_WINDOW);
		if (c < 1 || c >= S2_VDL_STEP_MASK) {
			device_printf(sc->dev, "DDR read DQ%d has no eye\n",
			    bit);
			return (EIO);
		}
		ftcam_rd_dq_set(sc, bit / S2_WL_BITS, bit % S2_WL_BITS, which,
		    c);
	}
	return (0);
}

static void
ftcam_shmoo_wr_dq(struct ftcam_softc *sc)
{
	uint32_t mask[S2_WL_VDL_STEPS], save[S2_WL_LANES][S2_WL_BITS];
	int c, sum;

	for (int l = 0; l < S2_WL_LANES; l++)
		for (int b = 0; b < S2_WL_BITS; b++)
			save[l][b] = s2_read(sc, S2_WL_VDL_WR_DQ(l, b));
	for (int s = 0; s < S2_WL_VDL_STEPS; s++) {
		for (int l = 0; l < S2_WL_LANES; l++)
			for (int b = 0; b < S2_WL_BITS; b++)
				ftcam_vdl(sc, S2_WL_VDL_WR_DQ(l, b), s);
		mask[s] = ftcam_ddr_test(sc, 0);
	}
	for (int l = 0; l < S2_WL_LANES; l++) {
		sum = 0;
		for (int b = 0; b < S2_WL_BITS; b++) {
			c = ftcam_window(mask, l * S2_WL_BITS + b,
			    FTCAM_WR_WINDOW);
			if (c < 0) {
				device_printf(sc->dev,
				    "DDR write DQ%d has no eye\n",
				    l * S2_WL_BITS + b);
				c = save[l][b] & S2_VDL_STEP_MASK;
			}
			ftcam_vdl(sc, S2_WL_VDL_WR_DQ(l, b), c);
			sum += c;
		}
		ftcam_vdl(sc, S2_WL_VDL_WR_DM(l), sum / S2_WL_BITS);
	}
}

static uint32_t
ftcam_addr_test(struct ftcam_softc *sc, int step)
{

	s2_write(sc, S2_WL_READ_FIFO_CLEAR, 1);
	s2_write(sc, S2_PHY_VDL_OVR_ADDR, step | S2_PHY_VDL_OVR_EN);
	return (ftcam_ddr_test(sc, 0) | ftcam_ddr_test(sc, 0x100000) |
	    ftcam_ddr_test(sc, 0x200000));
}

static int
ftcam_shmoo_addr(struct ftcam_softc *sc)
{
	uint32_t reg;
	int start, lo, hi = -1;

	reg = s2_read(sc, S2_PHY_VDL_OVR_ADDR);
	start = (reg & S2_PHY_VDL_OVR_EN) != 0 ? reg & S2_VDL_STEP_MASK :
	    S2_PHY_VDL_ADDR_STEP(s2_read(sc, S2_PHY_VDL_ADDR_STATUS));
	lo = start;
	for (int s = start - 1; s >= 0 && ftcam_addr_test(sc, s) == 0; s--)
		lo = s;
	s2_write(sc, S2_PHY_VDL_OVR_ADDR, start | S2_PHY_VDL_OVR_EN);
	(void)ftcam_ddr_rewrite_mode_regs(sc);
	for (int s = start; s <= S2_VDL_STEP_MASK &&
	    ftcam_addr_test(sc, s) == 0; s++)
		hi = s;
	s2_write(sc, S2_PHY_VDL_OVR_ADDR, start | S2_PHY_VDL_OVR_EN);
	(void)ftcam_ddr_rewrite_mode_regs(sc);
	if (hi <= lo) {
		s2_write(sc, S2_PHY_VDL_OVR_ADDR, 0);
		return (EIO);
	}
	sc->ddr_addr = lo + (hi - lo) / 2;
	s2_write(sc, S2_PHY_VDL_OVR_ADDR, sc->ddr_addr | S2_PHY_VDL_OVR_EN);
	return (ftcam_ddr_rewrite_mode_regs(sc));
}

static int
ftcam_shmoo(struct ftcam_softc *sc)
{
	int error;

	s2_write(sc, S2_PHY_VDL_CALIBRATE, 0);
	s2_write(sc, S2_PHY_VDL_CALIBRATE, S2_PHY_VDL_CALIB_STEPS);
	for (int i = 0; i < 51; i++)
		if (s2_read(sc, S2_PHY_VDL_CALIB_STATUS) &
		    S2_PHY_VDL_CALIB_IDLE)
			break;

	if ((error = ftcam_shmoo_rd_data_dly(sc)) != 0) {
		device_printf(sc->dev, "DDR read data delay shmoo failed\n");
		return (error);
	}
	if (ftcam_shmoo_rd_en(sc) != 0)
		device_printf(sc->dev, "DDR read enable shmoo timed out\n");
	if ((error = ftcam_shmoo_rd_dqs_coarse(sc)) != 0 ||
	    (error = ftcam_shmoo_rd_dq(sc, FTCAM_RD_P | FTCAM_RD_N)) != 0 ||
	    (error = ftcam_shmoo_rd_dq(sc, FTCAM_RD_P)) != 0 ||
	    (error = ftcam_shmoo_rd_dq(sc, FTCAM_RD_N)) != 0)
		return (error);
	ftcam_shmoo_wr_dq(sc);
	if ((error = ftcam_shmoo_addr(sc)) != 0) {
		device_printf(sc->dev, "DDR address shmoo failed\n");
		return (error);
	}
	s2_write(sc, S2_WL_READ_FIFO_CLEAR, 1);

	mem_write(sc, 0, FTCAM_DDR_PATTERN);
	ftcam_pci_post(sc);
	if (mem_read(sc, 0) != FTCAM_DDR_PATTERN)
		return (EIO);
	return (0);
}

#define	PHY_RAW(o)	{ (o), 0 }
#define	PHY_VDL(o)	{ (o), S2_WL_VDL_OVR }
#define	PHY_BYTE(o)	{ (o), S2_WL_VDL_OVR | S2_PHY_VDL_OVR_BOTH }
#define	PHY_VDL4(o)	PHY_VDL(o), PHY_VDL((o) + 0x4), PHY_VDL((o) + 0x8), \
			PHY_VDL((o) + 0xc)
#define	PHY_LANE(l)							\
	PHY_BYTE((l) + 0x08), PHY_BYTE((l) + 0x0c),			\
	PHY_VDL4((l) + 0x10), PHY_VDL4((l) + 0x20),			\
	PHY_RAW((l) + 0x30),						\
	PHY_VDL4((l) + 0x34), PHY_VDL4((l) + 0x44),			\
	PHY_VDL4((l) + 0x54), PHY_VDL4((l) + 0x64),			\
	PHY_BYTE((l) + 0x74)

static const struct ftcam_phy_reg {
	uint16_t	off;
	uint32_t	ovr;
} ftcam_phy_regs[FTCAM_PHY_REGS] = {
	PHY_RAW(0x000), PHY_RAW(0x004), PHY_RAW(0x010), PHY_RAW(0x014),
	PHY_RAW(0x018), PHY_RAW(0x01c), PHY_RAW(0x020), PHY_RAW(0x030),
	PHY_RAW(0x034), PHY_RAW(0x038), PHY_RAW(0x03c), PHY_RAW(0x040),
	PHY_RAW(0x044), PHY_RAW(0x048), PHY_RAW(0x05c), PHY_RAW(0x064),
	PHY_RAW(0x068), PHY_RAW(0x06c), PHY_RAW(0x070), PHY_RAW(0x074),
	PHY_RAW(0x078), PHY_RAW(0x07c), PHY_RAW(0x080), PHY_RAW(0x084),
	PHY_RAW(0x090), PHY_RAW(0x0a0), PHY_RAW(0x0a4), PHY_RAW(0x0b0),
	PHY_RAW(0x0b4), PHY_RAW(0x0b8), PHY_RAW(0x0bc), PHY_RAW(0x0c0),
	PHY_VDL(0x200), PHY_VDL(0x204), PHY_LANE(0x200),
	PHY_RAW(0x2a4), PHY_LANE(0x2a0),
	PHY_RAW(0x328), PHY_RAW(0x32c), PHY_RAW(0x330), PHY_RAW(0x334),
	PHY_RAW(0x338), PHY_RAW(0x33c), PHY_RAW(0x348), PHY_RAW(0x34c),
	PHY_RAW(0x350), PHY_RAW(0x354), PHY_RAW(0x358), PHY_RAW(0x35c),
	PHY_RAW(0x360), PHY_RAW(0x364), PHY_RAW(0x390), PHY_RAW(0x394),
	PHY_RAW(0x3a0), PHY_RAW(0x3a4), PHY_RAW(0x3a8), PHY_RAW(0x3ac),
};

static void
ftcam_phy_save(struct ftcam_softc *sc)
{

	for (u_int i = 0; i < nitems(ftcam_phy_regs); i++)
		sc->phy_cache[i] = s2_read(sc,
		    S2_PHY_BASE + ftcam_phy_regs[i].off);
}

static int
ftcam_phy_restore(struct ftcam_softc *sc)
{
	const struct ftcam_phy_reg *r;
	uint32_t v;
	int tries;

	for (u_int i = 0; i < nitems(ftcam_phy_regs); i++) {
		r = &ftcam_phy_regs[i];
		v = sc->phy_cache[i];
		if (r->ovr != 0)
			v = (v & S2_VDL_STEP_MASK) | r->ovr;
		s2_write(sc, S2_PHY_BASE + r->off, v);
		for (tries = 0; tries < 1000; tries++) {
			if ((s2_read(sc, S2_PHY_BASE + r->off) &
			    S2_PHY_REG_BUSY) == 0)
				break;
			DELAY(1);
		}
		if (tries == 1000)
			return (ETIMEDOUT);
	}
	return (0);
}

void
ftcam_irq_enable(struct ftcam_softc *sc)
{

	isp_write(sc, ISP_IRQ_ENABLE, ISP_IRQ_EN_ALL);
	pci_write_config(sc->dev, FTCAM_PCIR_INTR_MASK, FTCAM_PCI_INTR, 4);
}

void
ftcam_irq_disable(struct ftcam_softc *sc)
{

	isp_write(sc, ISP_IRQ_ENABLE, 0);
	pci_write_config(sc->dev, FTCAM_PCIR_INTR_MASK, 0, 4);
}

int
ftcam_hw_init(struct ftcam_softc *sc)
{
	uint32_t bad;
	int error;

	if ((error = ftcam_init_pcie_link(sc)) != 0)
		return (error);

	for (int i = 0; i < S2_DDR_PAD_CFG_COUNT; i++)
		s2_write(sc, S2_DDR_PAD_CFG(i), S2_DDR_PAD_CFG_VAL);

	if ((error = ftcam_ddr_init(sc)) != 0)
		return (error);
	if (sc->ddr_calibrated && (ftcam_phy_restore(sc) != 0 ||
	    ftcam_ddr_rewrite_mode_regs(sc) != 0 ||
	    ftcam_ddr_test(sc, 0) != 0)) {
		device_printf(sc->dev, "DDR calibration lost, redoing it\n");
		sc->ddr_calibrated = false;
		if ((error = ftcam_ddr_init(sc)) != 0)
			return (error);
	}
	if (!sc->ddr_calibrated) {
		if ((error = ftcam_shmoo(sc)) != 0)
			return (error);
		if ((bad = ftcam_ddr_test(sc, 0)) != 0) {
			device_printf(sc->dev, "DDR failing bits %04x\n",
			    bad);
			return (EIO);
		}
		ftcam_phy_save(sc);
		sc->ddr_calibrated = true;
	}

	s2_write(sc, S2_PCIE_D108, S2_PCIE_D108_VAL);
	s2_write(sc, S2_PCIE_D104, S2_PCIE_D104_VAL);
	isp_write(sc, ISP_CPU_CTL, ISP_CPU_HALT);

	if ((error = ftcam_isp_init(sc)) != 0)
		return (error);

	ftcam_irq_enable(sc);
	return (0);
}
