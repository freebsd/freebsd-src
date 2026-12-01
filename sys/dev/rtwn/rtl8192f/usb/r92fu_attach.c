/*	$OpenBSD: if_urtwn.c,v 1.16 2011/02/10 17:26:40 jakemsr Exp $	*/

/*-
 * Copyright (c) 2010 Damien Bergamini <damien.bergamini@free.fr>
 * Copyright (c) 2014 Kevin Lo <kevlo@FreeBSD.org>
 * Copyright (c) 2015-2016 Andriy Voskoboinyk <avos@FreeBSD.org>
 * Copyright (c) 2026 Mir Saheb Ali <mirsahebali@pm.me>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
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

#include <net/if.h>
#include <net/ethernet.h>
#include <net/if_media.h>

#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_radiotap.h>

#include <dev/rtwn/if_rtwnreg.h>
#include <dev/rtwn/if_rtwnvar.h>
#include <dev/rtwn/if_rtwn_nop.h>

#include <dev/rtwn/usb/rtwn_usb_var.h>

#include <dev/rtwn/rtl8188e/r88e_rom_image.h>	/* for 'macaddr' field */
#include <dev/rtwn/rtl8188e/usb/r88eu.h>

#include <dev/rtwn/rtl8192c/r92c_reg.h>
#include <dev/rtwn/rtl8192c/usb/r92cu.h>

#include <dev/rtwn/rtl8192e/r92e.h>

#include <dev/rtwn/rtl8723b/r23b.h>

#include <dev/rtwn/rtl8812a/r12a.h>
#include <dev/rtwn/rtl8812a/r12a_reg.h>
#include <dev/rtwn/rtl8812a/usb/r12au.h>
#include <dev/rtwn/rtl8812a/usb/r12au_tx_desc.h>

#include <dev/rtwn/rtl8188f/r88f.h>

#include <dev/rtwn/rtl8192f/r92f.h>
#include <dev/rtwn/rtl8192f/r92f_priv.h>
#include <dev/rtwn/rtl8192f/r92f_var.h>
#include <dev/rtwn/rtl8192f/usb/r92fu.h>

void	r92fu_attach(struct rtwn_usb_softc *);

static void
r92fu_attach_private(struct rtwn_softc *sc)
{
	struct r92f_softc *rs;

	rs = malloc(sizeof(struct r92f_softc), M_RTWN_PRIV, M_WAITOK | M_ZERO);

	rs->super.rs_tx_setup_macid = r92f_tx_setup_macid;

	rs->super.rf_read_delay[0] = 10;
	rs->super.rf_read_delay[1] = 100;
	rs->super.rf_read_delay[2] = 10;

	sc->sc_priv = rs;
}

static void
r92fu_enable_mac_txrx(struct rtwn_softc *sc)
{
	rtwn_setbits_2(sc, R92C_AFE_XTAL_CTRL_EXT, 0, 0x8010);
	rtwn_setbits_4(sc, R92C_TXDMA_OFFSET_CHK, 0,
	    R92C_TXDMA_OFFSET_DROP_DATA_EN);
	rtwn_setbits_2(sc, R92C_CR, 0, R92C_CR_MACTXEN | R92C_CR_MACRXEN);
	rtwn_write_1(sc, R12A_EARLY_MODE_CONTROL, 0);
}

static void
r92fu_set_tx_desc_own(struct rtwn_tx_desc_common *txd)
{
	/* Noop. */
}

void
r92fu_attach(struct rtwn_usb_softc *uc)
{
	struct rtwn_softc *sc		= &uc->uc_sc;

	/* USB part. */
	uc->uc_align_rx			= r12au_align_rx;
	uc->uc_set_tx_desc_own		= r92fu_set_tx_desc_own;
	uc->uc_tx_checksum		= r92fu_tx_checksum;
	uc->tx_agg_desc_num		= 6;

	/* Common part. */
	sc->sc_flags			= RTWN_FLAG_EXT_HDR;

	sc->sc_set_chan			= r92f_set_chan;
	sc->sc_fill_tx_desc		= r92f_fill_tx_desc;
	sc->sc_fill_tx_desc_raw		= r92f_fill_tx_desc_raw;
	sc->sc_fill_tx_desc_null	= r92f_fill_tx_desc_null;
	sc->sc_dump_tx_desc		= r12au_dump_tx_desc;
	sc->sc_tx_radiotap_flags	= r12a_tx_radiotap_flags;
	sc->sc_rx_radiotap_flags	= r12a_rx_radiotap_flags;
	sc->sc_get_rx_stats		= r92f_get_rx_stats;
	sc->sc_get_rssi_cck		= r92f_get_rssi_cck;
	sc->sc_get_rssi_ofdm		= r92f_get_rssi_ofdm;
	sc->sc_classify_intr		= r12au_classify_intr;
	sc->sc_handle_tx_report		= r12a_ratectl_tx_complete;
	sc->sc_handle_tx_report2	= rtwn_nop_softc_uint8_int;
	sc->sc_handle_c2h_report	= r92e_handle_c2h_report;
	sc->sc_check_frame		= rtwn_nop_int_softc_mbuf;
	sc->sc_rf_read			= r92c_rf_read;
	sc->sc_rf_write			= r88e_rf_write;
	sc->sc_check_condition		= r92c_check_condition;
	sc->sc_efuse_postread		= rtwn_nop_softc;
	sc->sc_efuse_preread		= r88f_efuse_preread;
	sc->sc_parse_rom		= r92f_parse_rom;
	sc->sc_set_led			= r92f_set_led;
	sc->sc_power_on			= r92fu_power_on;
	sc->sc_power_off		= r92fu_power_off;
#ifndef RTWN_WITHOUT_UCODE
	sc->sc_fw_reset			= r92f_fw_reset;
	sc->sc_fw_download_enable	= r92f_fw_download_enable;
	sc->sc_fw_write_finish		= r92f_fw_write_finish;
#endif
	sc->sc_llt_init			= r92e_llt_init;
	sc->sc_enable_mac_txrx		= r92fu_enable_mac_txrx;
	sc->sc_set_page_size		= r88f_set_page_size;
	sc->sc_lc_calib			= r92f_lc_calib;
	sc->sc_iq_calib			= r92f_iq_calib;
	sc->sc_read_chipid_vendor	= rtwn_nop_softc_uint32;
	sc->sc_adj_devcaps		= rtwn_nop_softc;
	sc->sc_vap_preattach		= rtwn_nop_softc_vap;
	sc->sc_postattach		= rtwn_nop_softc;	/* XXX TODO? */
	sc->sc_detach_private		= r92c_detach_private;
#ifndef RTWN_WITHOUT_UCODE
	sc->sc_set_media_status		= r12a_set_media_status;
	sc->sc_set_rsvd_page		= r88e_set_rsvd_page;
	sc->sc_set_pwrmode		= r88e_set_pwrmode;
	sc->sc_set_rssi			= rtwn_nop_softc;	/* XXX TODO? */
#else
	sc->sc_set_media_status		= rtwn_nop_softc_int;
#endif
	sc->sc_beacon_init		= r92f_beacon_init;
	sc->sc_beacon_enable		= r92c_beacon_enable;
	sc->sc_sta_beacon_enable	= r92c_sta_beacon_enable;
	sc->sc_beacon_set_rate		= rtwn_nop_void_int;
	sc->sc_beacon_select		= rtwn_nop_softc_int;
	sc->sc_temp_measure		= r88e_temp_measure;
	sc->sc_temp_read		= r88e_temp_read;
	sc->sc_init_tx_agg		= r92fu_init_tx_agg;
	sc->sc_init_rx_agg		= r92fu_init_rx_agg;
	sc->sc_init_beacon_timer	= rtwn_nop_softc;
	sc->sc_init_ampdu		= r92fu_init_ampdu;
	sc->sc_init_intr		= rtwn_nop_softc;
	sc->sc_init_edca		= r92c_init_edca;
	sc->sc_init_bb			= r92f_init_bb;
	sc->sc_init_rf			= r92c_init_rf;
	sc->sc_init_antsel		= r92fu_init_antsel;
	sc->sc_post_init		= r92fu_post_init;
	sc->sc_set_qmap			= r92fu_set_qmap;
	sc->sc_init_bcnq1_boundary	= rtwn_nop_int_softc;
	sc->sc_set_tx_power		= r92f_set_tx_power;

	sc->mac_prog			= &rtl8192fu_mac[0];
	sc->mac_size			= nitems(rtl8192fu_mac);
	sc->bb_prog			= &rtl8192fu_bb[0];
	sc->bb_size			= nitems(rtl8192fu_bb);
	sc->agc_prog			= &rtl8192fu_agc[0];
	sc->agc_size			= nitems(rtl8192fu_agc);
	sc->rf_prog			= &rtl8192fu_rf[0];

	sc->name			= "RTL8192FU";
	sc->fwname			= "rtwn-rtl8192fufw";
	sc->fwsig			= 0x92f;
	sc->fw_start_addr		= R92F_FW_START_ADDR;

	sc->ackto			= 0x40;
	sc->npubqpages			= R92F_PUBQ_NPAGES;
	sc->nhqpages			= R92F_HQ_NPAGES;
	sc->nlqpages			= R92F_LQ_NPAGES;
	sc->nnqpages			= R92F_NQ_NPAGES;
	sc->page_size			= R92F_TX_PAGE_SIZE;

	sc->page_count			= R92F_TX_PAGE_COUNT;
	sc->pktbuf_count		= R92F_TXPKTBUF_COUNT;

	sc->txdesc_len			= sizeof(struct r12au_tx_desc);
	sc->efuse_maxlen		= R92F_EFUSE_MAP_LEN;
	sc->efuse_maplen		= R92F_EFUSE_MAP_LEN;
	sc->rx_dma_size			= R92F_RX_DMA_BUFFER_SIZE;

	sc->macid_limit			= R92F_MACID_MAX + 1;
	sc->macid_rpt2_max_num		= 2;
	sc->cam_entry_limit		= R92F_CAM_ENTRY_COUNT;
	sc->fwsize_limit		= R92F_MAX_FW_SIZE;
	sc->temp_delta			= R88E_CALIB_THRESHOLD;

	sc->bcn_status_reg[0]		= R92C_TDECTRL;
	sc->bcn_status_reg[1]		= R92C_TDECTRL;
	sc->rcr				= 0;

	sc->sc_ht40			= 1;

	sc->ntxchains			= 2;
	sc->nrxchains			= 2;

	r92fu_attach_private(sc);
}
