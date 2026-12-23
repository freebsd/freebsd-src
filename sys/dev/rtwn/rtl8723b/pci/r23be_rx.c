/*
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

#include <dev/rtwn/pci/rtwn_pci_var.h>

#include <dev/rtwn/rtl8188e/r88e_rx_desc.h>
#include <dev/rtwn/rtl8188e/pci/r88ee.h>
#include <dev/rtwn/rtl8188e/pci/r88ee_reg.h>

#include <dev/rtwn/rtl8812a/r12a.h>

#include <dev/rtwn/rtl8723b/pci/r23be.h>

#define	R23BE_INT_ENABLE (R88E_HIMR_PSTIMEOUT | R88E_HIMR_C2HCMD |	\
	R88E_HIMR_HIGHDOK | R88E_HIMR_MGNTDOK |	R88E_HIMR_BKDOK |	\
	R88E_HIMR_BEDOK | R88E_HIMR_VIDOK | R88E_HIMR_VODOK |	\
	R88E_HIMR_RDU | R88E_HIMR_ROK)

#define	R23BE_INT_ENABLE_EX	R88E_HIMRE_RXFOVW

void
r23be_start_xfers(struct rtwn_softc *sc)
{
	/* Clear pending interrupts. */
	rtwn_write_4(sc, R88E_HISR, 0xffffffff);
	rtwn_write_4(sc, R88E_HISRE, 0xffffffff);
	/* Clears the bit on W1C status register */
	rtwn_setbits_4(sc, R92C_HSISR, 0, 0);

	/* No HSISR Handler, keep host system sources marked. */
	rtwn_write_4(sc, R92C_HSIMR, 0);

	/* Enable interrupts. */
	rtwn_write_4(sc, R88E_HIMR, R23BE_INT_ENABLE);
	rtwn_write_4(sc, R88E_HIMRE, R23BE_INT_ENABLE_EX);
}

void
r23be_enable_intr(struct rtwn_pci_softc *pc)
{
	struct rtwn_softc *sc = &pc->pc_sc;

	/* Enable interrupts */
	rtwn_write_4(sc, R88E_HIMR, R23BE_INT_ENABLE);
	rtwn_write_4(sc, R88E_HIMRE, R23BE_INT_ENABLE_EX);
}

int
r23be_get_intr_status(struct rtwn_pci_softc *pc, int *rings)
{
	struct rtwn_softc *sc = &pc->pc_sc;
	uint32_t status, status_ex;
	int ret;

	*rings = 0;
	status = rtwn_read_4(sc, R88E_HISR);
	status_ex = rtwn_read_4(sc, R88E_HISRE);
	RTWN_DPRINTF(sc, RTWN_DEBUG_INTR, "%s: HISR %08X, HISRE %08X\n",
	    __func__, status, status_ex);
	if ((status == 0 || status == 0xffffffff) &&
	    (status_ex == 0 || status_ex == 0xffffffff))
		return (0);

	/* Ignore interrupt sources that were not enabled */
	status &= R23BE_INT_ENABLE;
	status_ex &= R23BE_INT_ENABLE_EX;

	if (status == 0 && status_ex == 0)
		return (0);

	/* Disable interrupts */
	rtwn_write_4(sc, R88E_HIMR, 0);
	rtwn_write_4(sc, R88E_HIMRE, 0);

	/* Ack interrupts */
	rtwn_write_4(sc, R88E_HISR, status);
	rtwn_write_4(sc, R88E_HISRE, status_ex);

	if (status & R88E_HIMR_HIGHDOK)
		*rings |= (1 << RTWN_PCI_HIGH_QUEUE);
	if (status & R88E_HIMR_MGNTDOK)
		*rings |= (1 << RTWN_PCI_MGNT_QUEUE);
	if (status & R88E_HIMR_BKDOK)
		*rings |= (1 << RTWN_PCI_BK_QUEUE);
	if (status & R88E_HIMR_BEDOK)
		*rings |= (1 << RTWN_PCI_BE_QUEUE);
	if (status & R88E_HIMR_VIDOK)
		*rings |= (1 << RTWN_PCI_VI_QUEUE);
	if (status & R88E_HIMR_VODOK)
		*rings |= (1 << RTWN_PCI_VO_QUEUE);

	ret = 0;
	if (status_ex & R88E_HIMRE_RXERR)
		ret |= RTWN_PCI_INTR_RX_ERROR;
	if (status_ex & R88E_HIMRE_RXFOVW)
		ret |= RTWN_PCI_INTR_RX_OVERFLOW;
	if (status & R88E_HIMR_RDU)
		ret |= RTWN_PCI_INTR_RX_DESC_UNAVAIL;
	if (status & R88E_HIMR_ROK)
		ret |= RTWN_PCI_INTR_RX_DONE;
	if (status_ex & R88E_HIMRE_TXERR)
		ret |= RTWN_PCI_INTR_TX_ERROR;
	if (status_ex & R88E_HIMRE_TXFOVW)
		ret |= RTWN_PCI_INTR_TX_OVERFLOW;
	/* 8723BE uses C2HCMD to map _INTR_TX_REPORT */
	if (status & (R88E_HIMR_TXRPT | R88E_HIMR_C2HCMD))
		ret |= RTWN_PCI_INTR_TX_REPORT;
	if (status & R88E_HIMR_PSTIMEOUT)
		ret |= RTWN_PCI_INTR_PS_TIMEOUT;

	return (ret);
}

void
r23be_init_intr(struct rtwn_softc *sc)
{
	rtwn_write_4(sc, R88E_HIMR, 0);
	rtwn_write_4(sc, R88E_HIMRE, 0);
}

void
r23be_get_rx_stats(struct rtwn_softc *sc, struct ieee80211_rx_stats *rxs,
    const void *desc, const void *physt_ptr)
{
	const struct r88e_rx_phystat *physt = physt_ptr;

	/* First 40bytes layout are similar to 8812A. */
	r12a_get_rx_stats(sc, rxs, desc, physt_ptr);

	/*
	 * Force 2.4ghz types.
	 * this is basically override for r12a's is5ghz guess magic.
	 */
	if (rxs->c_pktflags & IEEE80211_RX_F_CCK)
		rxs->c_phytype = IEEE80211_RX_FP_11B;
	else if (rxs->c_pktflags & IEEE80211_RX_F_OFDM)
		rxs->c_phytype = IEEE80211_RX_FP_11G;
	else if (rxs->c_pktflags & IEEE80211_RX_F_HT)
		rxs->c_phytype = IEEE80211_RX_FP_11NG;

	if (!sc->sc_ht40) {	/* XXX center channel */
		rxs->r_flags |= IEEE80211_R_IEEE | IEEE80211_R_FREQ;
		rxs->r_flags |= IEEE80211_R_BAND;
		rxs->c_ieee = physt->chan;
		rxs->c_freq = ieee80211_ieee2mhz(rxs->c_ieee,
		    IEEE80211_CHAN_2GHZ);
		rxs->c_band = IEEE80211_CHAN_2GHZ;
	}
}

#undef R23BE_INT_ENABLE
#undef R23BE_INT_ENABLE_EX
