/*
 * Copyright (c) 2026 Ahmad Khalifa <vexeduxr@FreeBSD.org>
 * Copyright (c) 2026 Mir Saheb Ali <mirsahebali@pm.me>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/cdefs.h>
#include "opt_wlan.h"

#include <sys/param.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/mbuf.h>
#include <sys/kernel.h>
#include <sys/socket.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/queue.h>
#include <sys/taskqueue.h>
#include <sys/bus.h>
#include <sys/endian.h>
#include <sys/linker.h>

#include <machine/bus.h>
#include <machine/resource.h>
#include <sys/rman.h>

#include <net/if.h>
#include <net/ethernet.h>
#include <net/if_media.h>

#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_radiotap.h>

#include <dev/rtwn/if_rtwnvar.h>
#include <dev/rtwn/if_rtwn_debug.h>
#include <dev/rtwn/if_rtwnreg.h>

#include <dev/rtwn/pci/rtwn_pci_var.h>

#include <dev/rtwn/rtl8192c/r92c.h>
#include <dev/rtwn/rtl8192c/r92c_reg.h>
#include <dev/rtwn/rtl8192c/r92c_var.h>
#include <dev/rtwn/rtl8192c/r92c_rx_desc.h>

#include <dev/rtwn/rtl8192e/r92e_rom_defs.h>
#include <dev/rtwn/rtl8192e/r92e_var.h>

#include <dev/rtwn/rtl8188e/pci/r88ee.h>
#include <dev/rtwn/rtl8188e/pci/r88ee_reg.h>

#include <dev/rtwn/rtl8812a/r12a.h>
#include <dev/rtwn/rtl8812a/r12a_reg.h>
#include <dev/rtwn/rtl8812a/r12a_rx_desc.h>
#include <dev/rtwn/rtl8812a/r12a_fw_cmd.h>

#include <dev/rtwn/rtl8723b/r23b_reg.h>
#include <dev/rtwn/rtl8723b/r23b_var.h>
#include <dev/rtwn/rtl8723b/pci/r23be.h>
#include <dev/rtwn/rtl8723b/pci/r23be_reg.h>

#define R23BE_MAX_POLLING	5000

static bool
r23be_check_pci_dma_hang(struct rtwn_softc *sc)
{
	uint8_t tmp;

	/* Enable debug port. */
	tmp = rtwn_read_1(sc, R23BE_DBI_CTRL + 3);
	if (!(tmp & 0x4)) {
		rtwn_write_1(sc, R23BE_DBI_CTRL + 3, tmp | 0x4);
		rtwn_delay(sc, 100000); /* 100 ms */
	}

	/*
	 * Read 0x350 Bit[25] if BIT(0) : RX hang,
	 * Read 0x350 Bit[24] if BIT(1) : TX hang,
	 * i.e., 0x3 either hang
	 */
	tmp = rtwn_read_1(sc, R23BE_DBI_CTRL + 3);
	return ((tmp & 0x03) != 0);
}

static void
r23be_reset_pcie_interface_dma(struct rtwn_softc *sc, bool mac_power_on)
{
	uint8_t tmp;
	bool release_mac_rx_pause;
	uint8_t backup_pcie_dma_pause;

	RTWN_DPRINTF(sc, RTWN_DEBUG_RESET, "%s: reset pcie interface dma\n",
	    __func__);

	/* 1. Disable register write lock */
	rtwn_setbits_1(sc, R92C_RSV_CTRL, 0x3, 0);
	rtwn_setbits_1(sc, R23BE_PMC_DBG_CTRL2, 0, 0x4);

	/* 2. Check and pause TRX DMA */
	tmp = rtwn_read_1(sc, R23BE_RXDMA_CTRL);
	if (tmp & 0x4) {
		/* Already pause before the function for another purpose. */
		release_mac_rx_pause = false;
	} else {
		rtwn_write_1(sc, R23BE_RXDMA_CTRL, tmp | 0x4);
		release_mac_rx_pause = true;
	}

	backup_pcie_dma_pause = rtwn_read_1(sc, R92C_PCIE_CTRL_REG + 1);

	if (backup_pcie_dma_pause != 0xff)
		rtwn_write_1(sc, R92C_PCIE_CTRL_REG + 1, 0xff);

	if (mac_power_on) {
		/* 3. Reset TRX function */
		rtwn_write_1(sc, R92C_CR, 0);
	}

	/* 4. Reset PCIe DMA */
	rtwn_setbits_1(sc, R92C_SYS_FUNC_EN + 1, 0x1, 0);

	/* 5. Enable PCIe DMA */
	rtwn_setbits_1(sc, R92C_SYS_FUNC_EN + 1, 0, 0x1);

	if (mac_power_on) {
		/* 6. Enable TRX function */
		rtwn_write_1(sc, R92C_CR, 0xff);
	}

	/* 7. Restore PCIe autoload down bit */
	rtwn_setbits_1(sc, R23BE_MAC_PHY_CTRL_NORMAL + 2, 0, 0x2);

	/*
	 * In MAC power on state, BB and RF maybe in ON state,
	 * if we release TRx DMA here
	 * it will cause packets to be started to Tx/Rx,
	 * so we release Tx/Rx DMA later.
	 */
	if (!mac_power_on) {
		/* 8. Release TRX DMA */
		if (release_mac_rx_pause)
			rtwn_setbits_1(sc, R23BE_RXDMA_CTRL, 0x4, 0);

		rtwn_write_1(sc, R92C_PCIE_CTRL_REG + 1, backup_pcie_dma_pause);
	}

	/* 9. Lock system register */
	rtwn_setbits_1(sc, R23BE_PMC_DBG_CTRL2, 0x4, 0);
}

int
r23be_power_on(struct rtwn_softc *sc)
{
#define RTWN_CHK(res) do {	\
	if ((res) != 0)		\
		return (EIO);	\
} while (0)
	uint16_t reg16;
	int ntries;
	int cr; /* Check MAC enabled */

	cr = rtwn_read_1(sc, R92C_CR);

	if (r23be_check_pci_dma_hang(sc))
		r23be_reset_pcie_interface_dma(sc, cr != 0 && cr != 0xea);

	RTWN_CHK(rtwn_write_1(sc, R92C_RSV_CTRL, 0));

	/* Auto Power Down to CHIP-off State */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0x80, 0));

	/* Clear suspend enable and power down enable */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0x88, 0));

	/* Disable WL suspend */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0x18, 0));

	/* PCIe DMA start */
	RTWN_CHK(rtwn_write_1(sc, R92C_PCIE_CTRL_REG + 1, 0));

	/* Disable SW LPS and WLSUS_EN 0x04[11]=0 */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0x1c, 0));

	/* Disable PCIe suspend */
	RTWN_CHK(rtwn_setbits_1(sc, 0x75, 0, 0x1));

	/* Wait till power ready bit */
	for (ntries = 0; ntries < R23BE_MAX_POLLING; ntries++) {
		if (rtwn_read_4(sc, R92C_APS_FSMCO) & R92C_APS_FSMCO_SUS_HOST)
			break;
		rtwn_delay(sc, 10);
	}

	if (ntries == R23BE_MAX_POLLING) {
		device_printf(sc->sc_dev,
		    "%s: timeout waiting for chip power up\n", __func__);
		return (ETIMEDOUT);
	}

	/* Enable PCIe suspend */
	RTWN_CHK(rtwn_setbits_1(sc, 0x75, 0x1, 0));

	/* Release WLON reset */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO + 2, 0, 0x01));

	/* Disable HWPDN */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0x80, 0));

	/* Disable WL suspend */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0x18, 0));
	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0x1, 0x1));

	/* Polling until return 0 */
	for (ntries = 0; ntries < R23BE_MAX_POLLING; ntries++) {
		if (!(rtwn_read_1(sc, R92C_APS_FSMCO + 1) & 0x1))
			break;
		rtwn_delay(sc, 10);
	}

	if (ntries == R23BE_MAX_POLLING) {
		device_printf(sc->sc_dev,
		    "%s: timeout waiting for chip power up\n", __func__);
		return (ETIMEDOUT);
	}

	/* Enable WL control XTAL setting */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_AFE_MISC, 0, 0x40));

	/* Enable falling edge triggering interrupt */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_GPIO_INTM + 1, 0, 0x02));

	/* Enable GPIO9 interrupt mode */
	RTWN_CHK(rtwn_setbits_1(sc, 0x63, 0, 0x2));

	/* Enable GPIO9 input mode */
	RTWN_CHK(rtwn_setbits_1(sc, 0x62, 0x2, 0));

	/* Enable HSISR GPIO[C:0] interrupt */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_HSIMR, 0, 0x01));

	/* Enable HSISR GPIO9 interrupt */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_HSIMR + 2, 0, 0x02));

	/* For GPIO9 internal pull high setting */
	RTWN_CHK(rtwn_setbits_1(sc, 0x69, 0, 0x40));

	RTWN_CHK(rtwn_setbits_1(sc, R92C_MULTI_FUNC_CTRL, 0, 0x8));

	RTWN_CHK(rtwn_setbits_1(sc, R92C_APS_FSMCO, 0, 0x10));

	RTWN_CHK(rtwn_write_1(sc, R92C_CR, 0xff));
	rtwn_delay(sc, 2000);

	RTWN_CHK(rtwn_setbits_1(sc, R92C_HWSEQ_CTRL, 0, 0x7f));
	rtwn_delay(sc, 2000);

	if (rtwn_read_1(sc, R92C_SYS_CFG + 3) & 0x1)
		RTWN_CHK(rtwn_setbits_1(sc, R92C_LDO_SWR_CTRL, 0, 0x40));

	RTWN_CHK(rtwn_setbits_1(sc, R92C_SYS_CLKR, 0, 0x8));

	RTWN_CHK(rtwn_setbits_1(sc, R92C_GPIO_MUXCFG + 1, 0x10, 0));

	reg16 = 0x2ff;
	if (sc->sc_hwcrypto == RTWN_CRYPTO_SW)
		reg16 &= ~R92C_CR_ENSEC;
	RTWN_CHK(rtwn_write_2(sc, R92C_CR, reg16));

	RTWN_CHK(rtwn_write_4(sc, R88E_HISR, 0xffffffff));
	RTWN_CHK(rtwn_write_4(sc, R88E_HISRE, 0xffffffff));

	/* Enable FW Beamformer Interrupt */
	RTWN_CHK(rtwn_setbits_1(sc, R92C_FWIMR + 3, 0, 0x40));

	reg16 = rtwn_read_2(sc, R92C_TRXDMA_CTRL);
	RTWN_CHK(rtwn_write_2(sc, R92C_TRXDMA_CTRL, (reg16 & 0xf) | 0xf5b1));
	RTWN_CHK(rtwn_write_1(sc, R92C_FWHW_TXQ_CTRL + 1, 0x1f));

	RTWN_CHK(rtwn_setbits_1(sc, R92C_PCIE_CTRL_REG + 3, 0, 0x77));

	RTWN_CHK(rtwn_write_4(sc, R92C_INT_MIG, 0));
	RTWN_CHK(rtwn_write_4(sc, R92C_MCUTST_1, 0));

	RTWN_CHK(rtwn_write_1(sc, R23BE_SECONDARY_CCA_CTRL, 0x3));

	RTWN_CHK(rtwn_setbits_1(sc, R23BE_RXDMA_CTRL, 0x4, 0));

	RTWN_CHK(rtwn_setbits_1(sc, R92C_SYS_CFG, 0x80, 0));

	return (0);

#undef RTWN_CHK
}

void
r23be_power_off(struct rtwn_softc *sc)
{
	int i, ntries;

	/* Disable any kind of TX reports. */
	rtwn_setbits_1(sc, R88E_TX_RPT_CTRL,
	    R88E_TX_RPT1_ENA | R88E_TX_RPT2_ENA, 0);

	/* PCIe DMA stop */
	rtwn_write_1(sc, R92C_PCIE_CTRL_REG + 1, 0xff);

	rtwn_write_1(sc, R92C_TXPAUSE, 0xff);

	/* Should be zero if no packet is transmitting */
	for (i = 0; i < 4; i++) {
		for (ntries = 0; ntries < R23BE_MAX_POLLING; ntries++) {
			if (rtwn_read_1(sc, R88E_SCH_TXCMD + i) == 0)
				break;
		}
		if (ntries == R23BE_MAX_POLLING)
			device_printf(sc->sc_dev,
			    "%s: timeout waiting for TX queue %d to drain\n",
			    __func__, i);
	}

	/* CCK/OFDM are disabled, and clock are gated */
	rtwn_setbits_1(sc, R92C_SYS_FUNC_EN, R92C_SYS_FUNC_EN_BBRSTB, 0);
	rtwn_delay(sc, 1);
	/* Whole BB is reset */
	rtwn_setbits_1(sc, R92C_SYS_FUNC_EN, R92C_SYS_FUNC_EN_BB_GLB_RST, 0);

	/* Reset MAC TRX */
	rtwn_write_1(sc, R92C_CR, 0x03);
	/* Check if removed later */
	rtwn_setbits_1(sc, R92C_CR + 1, 0x02, 0);
	/* Respond TxOK to scheduler */
	rtwn_setbits_1(sc, R92C_DUAL_TSF_RST, 0, R92C_DUAL_TSF_RST_TXOK);

	/* Shutdown firmware download */
#ifndef RTWN_WITHOUT_UCODE
	if (rtwn_read_1(sc, R92C_MCUFWDL) & R92C_MCUFWDL_RAM_DL_SEL)
		r23b_fw_reset(sc, RTWN_FW_RESET_SHUTDOWN);
#endif

	/* Reset MCU */
	rtwn_setbits_1_shift(sc, R92C_SYS_FUNC_EN, R92C_SYS_FUNC_EN_CPUEN,
	    0, 1);

	/* reset MCU ready status */
	rtwn_write_1(sc, R92C_MCUFWDL, 0);

	/* Turn off RF */
	rtwn_write_1(sc, R92C_RF_CTRL, 0);

	rtwn_setbits_1(sc, R92C_LEDCFG3, 0x1, 0);

	/* Enable rising edge triggering interrupt */
	rtwn_setbits_1(sc, R92C_GPIO_INTM + 1, 0x2, 0);

	/* Turn off MAC */
	rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0, 0x2);

	for (ntries = 0; ntries < R23BE_MAX_POLLING; ntries++) {
		if (!(rtwn_read_1(sc, R92C_APS_FSMCO + 1) & 0x02))
			break;
		rtwn_delay(sc, 10);
	}
	if (ntries == R23BE_MAX_POLLING)
		device_printf(sc->sc_dev,
		    "%s: timeout waiting for MAC to power off\n", __func__);

	/* HW card disable configuration. */
	rtwn_setbits_1(sc, R92C_APS_FSMCO + 2, 0x1, 0);

	/* Enable HWPDN */
	rtwn_setbits_1(sc, R92C_APS_FSMCO + 1, 0, 0x80);

	/* Reset MCU IO Wrapper */
	rtwn_setbits_1(sc, R92C_RSV_CTRL + 1, 0x1, 0);
	rtwn_setbits_1(sc, R92C_RSV_CTRL + 1, 0, 0x1);

	/* Lock ISO/CLK/Power control register */
	rtwn_write_1(sc, R92C_RSV_CTRL, 0x0e);
}

/*
 * Copy of `r12au_classify_intr`
 */
int
r23be_classify_intr(struct rtwn_softc *sc, void *buf, int len)
{
	struct r92c_rx_stat *stat = buf;
	uint32_t rxdw2 = le32toh(stat->rxdw2);

	if (rxdw2 & R12A_RXDW2_RPT_C2H) {
		int pos = sizeof(struct r92c_rx_stat);
		/* Check if Rx descriptor + command id/sequence fits. */
		if (len < pos + 2)	/* unknown, skip */
			return (RTWN_RX_DATA);

		if (((uint8_t *)buf)[pos] == R12A_C2H_TX_REPORT)
			return (RTWN_RX_TX_REPORT);
		else
			return (RTWN_RX_OTHER);
	} else
		return (RTWN_RX_DATA);
}

void
r23be_init_bb(struct rtwn_softc *sc)
{
	struct r23b_softc *rs = sc->sc_priv;

	rtwn_setbits_2(sc, R92C_SYS_FUNC_EN, 0,
	    R92C_SYS_FUNC_EN_BBRSTB |
	    R92C_SYS_FUNC_EN_BB_GLB_RST |
	    R92C_SYS_FUNC_EN_DIO_RF);

	rtwn_setbits_4(sc, R92C_LEDCFG0, 0, 0x00800000);

	rtwn_write_4(sc, R23B_ANT_SEL,
	    rs->ant_main ? R23B_ANT_SEL_S1 : R23B_ANT_SEL_S0);

	r23b_init_bb_common(sc);
}

void
r23be_init_ampdu(struct rtwn_softc *sc)
{
	rtwn_write_4(sc, R92C_AGGLEN_LMT, 0x99997631);
	rtwn_write_1(sc, R92C_AGGR_BREAK_TIME, 0x16);

	rtwn_write_1(sc, R92C_FWHW_TXQ_CTRL + 1, 0x1f);
	rtwn_write_1(sc, R12A_AMPDU_MAX_TIME, 0x70);
	rtwn_write_4(sc, R92C_FAST_EDCA_CTRL, 0x03086666);
	rtwn_write_1(sc, R12A_HT_SINGLE_AMPDU, 0x80);
	rtwn_write_1(sc, R92C_RX_PKT_LIMIT, 0x20);
	rtwn_write_1(sc, R92C_MAX_AGGR_NUM, 0x1f);
}

void
r23be_post_init(struct rtwn_softc *sc)
{
	r23b_post_init(sc);

	/* Nav upper limit is set to 30 ms. */
	rtwn_write_1(sc, R92C_NAV_UPPER, (30000 + 127) / 128);

	/* Release Rx DMA */
	rtwn_setbits_1(sc, R23BE_RXDMA_CTRL, 0x04, 0);

	/* Release Tx/Rx PCIE DMA. */
	rtwn_write_1(sc, R92C_PCIE_CTRL_REG + 1, 0);
}

int
r23be_set_page_size(struct rtwn_softc *sc)
{
	/* Linux writes 0x31 for PCI in PBP */
	return (rtwn_write_1(sc, R92C_PBP,
	    SM(R92C_PBP_PSRX, R92C_PBP_128) |
	    SM(R92C_PBP_PSTX, R92C_PBP_512)));
}
