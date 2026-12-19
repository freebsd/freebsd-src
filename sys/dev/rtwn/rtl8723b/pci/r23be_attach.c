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

#include <dev/rtwn/if_rtwnreg.h>
#include <dev/rtwn/if_rtwnvar.h>
#include <dev/rtwn/if_rtwn_fw.h>
#include <dev/rtwn/if_rtwn_nop.h>

#include <dev/rtwn/pci/rtwn_pci_var.h>

#include <dev/rtwn/rtl8188e/r88e.h>

#include <dev/rtwn/rtl8192c/r92c.h>
#include <dev/rtwn/rtl8192c/r92c_reg.h>
#include <dev/rtwn/rtl8192c/pci/r92ce.h>

#include <dev/rtwn/rtl8192e/r92e.h>
#include <dev/rtwn/rtl8192e/r92e_var.h>

#include <dev/rtwn/rtl8188e/pci/r88ee.h>

#include <dev/rtwn/rtl8812a/r12a.h>
#include <dev/rtwn/rtl8812a/r12a_tx_desc.h>

#include <dev/rtwn/rtl8821a/r21a.h>
#include <dev/rtwn/rtl8821a/r21a_reg.h>

#include <dev/rtwn/rtl8723b/r23b.h>
#include <dev/rtwn/rtl8723b/r23b_var.h>
#include <dev/rtwn/rtl8723b/r23b_priv.h>
#include <dev/rtwn/rtl8723b/pci/r23be.h>
#include <dev/rtwn/rtl8723b/pci/r23be_tx_desc.h>

void	r23be_attach(struct rtwn_pci_softc *);

static void
r23be_attach_private(struct rtwn_softc *sc)
{
	struct r23b_softc *rs;
	struct sysctl_ctx_list *ctx = device_get_sysctl_ctx(sc->sc_dev);
	struct sysctl_oid *tree = device_get_sysctl_tree(sc->sc_dev);

	sc->sc_priv = rs = malloc(sizeof(struct r23b_softc),
	    M_RTWN_PRIV, M_WAITOK | M_ZERO);

	rs->ant_sel = 0;
	SYSCTL_ADD_INT(ctx, SYSCTL_CHILDREN(tree), OID_AUTO,
		"ant_sel", CTLFLAG_RDTUN, &rs->ant_sel, rs->ant_sel,
		"Antenna port (0 - efuse, 1 - aux, 2 - main)");
}

static void
r23be_detach_private(struct rtwn_softc *sc)
{
	struct r23b_softc *rs = sc->sc_priv;

	free(rs, M_RTWN_PRIV);
}

void
r23be_attach(struct rtwn_pci_softc *pc)
{
	struct rtwn_softc *sc = &pc->pc_sc;

	/* PCIe part. */
	pc->pc_setup_tx_desc		= r23be_setup_tx_desc;
	pc->pc_tx_postsetup		= r23be_tx_postsetup;
	pc->pc_copy_tx_desc		= r23be_copy_tx_desc;
	pc->pc_enable_intr		= r23be_enable_intr;
	pc->pc_get_intr_status		= r23be_get_intr_status;

	pc->pc_qmap			= 0xf5b1;
	pc->tcr				= 0x03008200;

	/* Common part. */
	sc->sc_flags			= RTWN_FLAG_EXT_HDR;

	sc->sc_start_xfers		= r23be_start_xfers;
	sc->sc_set_chan			= r92e_set_chan;
	sc->sc_fill_tx_desc		= r23be_fill_tx_desc;
	sc->sc_fill_tx_desc_raw		= r23be_fill_tx_desc_raw;
	sc->sc_fill_tx_desc_null	= r23be_fill_tx_desc_null;
	sc->sc_dump_tx_desc		= r23be_dump_tx_desc;
	sc->sc_tx_radiotap_flags	= r12a_tx_radiotap_flags;
	sc->sc_rx_radiotap_flags	= r12a_rx_radiotap_flags;
	sc->sc_get_rx_stats		= r23be_get_rx_stats;
	sc->sc_get_rssi_cck		= r23b_get_rssi_cck;
	sc->sc_get_rssi_ofdm		= r88e_get_rssi_ofdm;
	sc->sc_classify_intr		= r23be_classify_intr;
	sc->sc_handle_tx_report		= r12a_ratectl_tx_complete;
	sc->sc_handle_tx_report2	= r88e_ratectl_tx_complete_periodic;
	sc->sc_handle_c2h_report	= rtwn_nop_softc_uint8_int;
	sc->sc_check_frame		= rtwn_nop_int_softc_mbuf;
	sc->sc_rf_read			= r92e_rf_read;
	sc->sc_rf_write			= r23b_rf_write;
	sc->sc_check_condition		= r92c_check_condition;
	sc->sc_efuse_postread		= rtwn_nop_softc;
	sc->sc_efuse_preread		= r23b_efuse_preread;

	sc->sc_parse_rom		= r23be_parse_rom;
	sc->sc_set_led			= r23b_set_led;
	sc->sc_power_on			= r23be_power_on;
	sc->sc_power_off		= r23be_power_off;
#ifndef RTWN_WITHOUT_UCODE
	sc->sc_fw_reset			= r23b_fw_reset;
	sc->sc_fw_download_enable	= r23b_fw_download_enable;
	sc->sc_fw_write_finish		= rtwn_nop_int_softc;
#endif
	sc->sc_llt_init			= r92c_llt_init;
	sc->sc_enable_mac_txrx		= rtwn_nop_softc;
	sc->sc_set_page_size		= r23be_set_page_size;
	sc->sc_lc_calib			= r23b_lc_calib;
	sc->sc_iq_calib			= r23b_iq_calib;
	sc->sc_read_chipid_vendor	= rtwn_nop_softc_uint32;
	sc->sc_adj_devcaps		= rtwn_nop_softc;
	sc->sc_vap_preattach		= rtwn_nop_softc_vap;
	sc->sc_postattach		= rtwn_nop_softc;
	sc->sc_detach_private		= r23be_detach_private;
#ifndef RTWN_WITHOUT_UCODE
	sc->sc_set_media_status		= r12a_set_media_status;
	sc->sc_set_rsvd_page		= r88e_set_rsvd_page;
	sc->sc_set_pwrmode		= r12a_set_pwrmode;
	sc->sc_set_rssi			= rtwn_nop_softc; /* XXX TODO */
#else
	sc->sc_set_media_status		= rtwn_nop_softc_int;
#endif
	sc->sc_beacon_init		= r23be_beacon_init;
	sc->sc_beacon_enable		= r92c_beacon_enable;
	sc->sc_sta_beacon_enable	= r12a_sta_beacon_enable;
	sc->sc_beacon_set_rate		= r12a_beacon_set_rate;
	sc->sc_beacon_select		= rtwn_nop_softc_int;
	sc->sc_temp_measure		= r23b_temp_measure;
	sc->sc_temp_read		= r88e_temp_read;
	sc->sc_init_tx_agg		= rtwn_nop_softc;
	sc->sc_init_rx_agg		= rtwn_nop_softc;
	sc->sc_init_beacon_timer	= r92c_init_beacon_timer;
	sc->sc_init_ampdu		= r23be_init_ampdu;
	sc->sc_init_intr		= r23be_init_intr;
	sc->sc_init_edca		= r92c_init_edca;
	sc->sc_init_bb			= r23be_init_bb;
	sc->sc_init_rf			= r23b_init_rf;
	sc->sc_init_antsel		= r23b_init_antsel;
	sc->sc_post_init		= r23be_post_init;
	sc->sc_set_qmap			= r92ce_set_qmap;
	sc->sc_init_bcnq1_boundary	= rtwn_nop_int_softc;
	sc->sc_set_tx_power		= r92e_set_tx_power;

	sc->mac_prog			= &rtl8723b_mac[0];
	sc->mac_size			= nitems(rtl8723b_mac);
	sc->bb_prog			= &rtl8723b_bb[0];
	sc->bb_size			= nitems(rtl8723b_bb);
	sc->agc_prog			= &rtl8723b_agc[0];
	sc->agc_size			= nitems(rtl8723b_agc);
	sc->rf_prog			= &rtl8723b_rf[0];

	sc->name			= "RTL8723BE";
	sc->fwname			= "rtwn-rtl8723befw";
	sc->fwsig			= 0x530;
	sc->fw_start_addr		= R92C_FW_START_ADDR;

	sc->page_count			= R23BE_TX_PAGE_COUNT;
	sc->pktbuf_count		= R92C_TXPKTBUF_COUNT;
	sc->ackto			= 0x40;

	sc->npubqpages			= R23BE_PUBQ_NPAGES;
	sc->nhqpages			= R23BE_HPQ_NPAGES;
	sc->nlqpages			= R23BE_LPQ_NPAGES;
	sc->nnqpages			= R23BE_NPQ_NPAGES;

	sc->page_size			= R92C_TX_PAGE_SIZE;
	sc->txdesc_len			= sizeof(struct r23be_tx_desc);
	sc->efuse_maxlen		= R23B_EFUSE_MAX_LEN;
	sc->efuse_maplen		= R23B_EFUSE_MAP_LEN;
	sc->rx_dma_size			= R92C_RX_DMA_BUFFER_SIZE;

	sc->macid_limit			= R88E_MACID_MAX + 1;
	sc->macid_rpt2_max_num		= 2;
	sc->cam_entry_limit		= R92C_CAM_ENTRY_COUNT;
	sc->fwsize_limit		= R12A_MAX_FW_SIZE;
	sc->temp_delta			= R23B_CALIB_THRESHOLD;

	sc->bcn_status_reg[0]		= R92C_TDECTRL;
	sc->bcn_status_reg[1]		= R92C_TDECTRL;
	sc->rcr				= 0;

	sc->ntxchains			= 1;
	sc->nrxchains			= 1;

	r23be_attach_private(sc);
}
