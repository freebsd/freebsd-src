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

#include <dev/rtwn/if_rtwnreg.h>
#include <dev/rtwn/if_rtwnvar.h>
#include <dev/rtwn/if_rtwn_debug.h>

#include <dev/rtwn/pci/rtwn_pci_var.h>

#include <dev/rtwn/rtl8812a/r12a.h>
#include <dev/rtwn/rtl8812a/r12a_tx_desc.h>

#include <dev/rtwn/rtl8723b/pci/r23be.h>
#include <dev/rtwn/rtl8723b/pci/r23be_tx_desc.h>

void
r23be_setup_tx_desc(struct rtwn_pci_softc *pc, void *desc,
    uint32_t next_desc_addr)
{
	struct r23be_tx_desc *txd = desc;

	/* setup tx desc */
	txd->nextdescaddr = htole32(next_desc_addr);
	txd->nextdescaddr64 = 0;
}

void
r23be_tx_postsetup(struct rtwn_pci_softc *pc, void *desc,
    bus_dma_segment_t segs[])
{
	struct r23be_tx_desc *txd = desc;

	txd->txbufaddr = htole32(segs[0].ds_addr);
	txd->txbufaddr64 = 0;
	txd->txbufsize = txd->pktlen;

	/* 8723BE uses 40 bytes of TX wifi info */
	txd->offset = 40;

	bus_space_barrier(pc->pc_st, pc->pc_sh, 0, pc->pc_mapsize,
	    BUS_SPACE_BARRIER_WRITE);
}

void
r23be_copy_tx_desc(void *dest, const void *src)
{
	/* First 40 bytes are RTL8812A compatible */
	size_t len = sizeof(struct r12a_tx_desc);

	if (src != NULL)
		memcpy(dest, src, len);
	else
		memset(dest, 0, len);
}

void
r23be_dump_tx_desc(struct rtwn_softc *sc, const void *desc)
{
#ifdef RTWN_DEBUG
	const struct r23be_tx_desc *txd = desc;

	RTWN_DPRINTF(sc, RTWN_DEBUG_XMIT_DESC,
	    "%s: len %d, off %d, flags0 %02X, dw: 1 %08X, 2 %08X, 3 %04X, "
	    "4 %08X, 5 %08X, 6 %08X, size %04X, flags7 %04X, dw: 8 %08X, "
	    "9 %08X, addr: %08X (64: %08X), next: %08X (64: %08X), "
	    "rsvd: %08X %08X\n",
	    __func__, le16toh(txd->pktlen), txd->offset, txd->flags0,
	    le32toh(txd->txdw1), le32toh(txd->txdw2), le16toh(txd->txdw3),
	    le32toh(txd->txdw4), le32toh(txd->txdw5), le32toh(txd->txdw6),
	    le16toh(txd->txbufsize), le16toh(txd->flags7), le32toh(txd->txdw8),
	    le32toh(txd->txdw9), le32toh(txd->txbufaddr),
	    le32toh(txd->txbufaddr64), le32toh(txd->nextdescaddr),
	    le32toh(txd->nextdescaddr64), le32toh(txd->reserved[0]),
	    le32toh(txd->reserved[1]));
#endif
}

void
r23be_fill_tx_desc(struct rtwn_softc *sc, struct ieee80211_node *ni,
    struct mbuf *m, void *buf, uint8_t ridx, bool force_rate, int maxretry)
{
	struct r23be_tx_desc *txd = buf;

	r12a_fill_tx_desc(sc, ni, m, buf, ridx, force_rate, maxretry);

	/* 8723be doesn't have any MBSSID field on txdw6 */
	txd->txdw6 &= ~htole32(R21A_TXDW6_MBSSID_M);
}

void
r23be_fill_tx_desc_raw(struct rtwn_softc *sc, struct ieee80211_node *ni,
    struct mbuf *m, void *buf, const struct ieee80211_bpf_params *params)
{
	struct r23be_tx_desc *txd = buf;

	r12a_fill_tx_desc_raw(sc, ni, m, buf, params);

	/* 8723be doesn't have any MBSSID field on txdw6 */
	txd->txdw6 &= ~htole32(R21A_TXDW6_MBSSID_M);
}

void
r23be_fill_tx_desc_null(struct rtwn_softc *sc, void *buf, int is11b, int qos,
    int id)
{
	struct r23be_tx_desc *txd = buf;

	r12a_fill_tx_desc_null(sc, buf, is11b, qos, id);

	/* 8723be doesn't have any MBSSID field on txdw6 */
	txd->txdw6 &= ~htole32(R21A_TXDW6_MBSSID_M);
}

void
r23be_beacon_init(struct rtwn_softc *sc, void *buf, int id)
{
	struct r23be_tx_desc *txd = buf;

	r12a_beacon_init(sc, buf, id);

	/* 8723BE has no MBSSID field in txdw6 */
	txd->txdw6 &= ~htole32(R21A_TXDW6_MBSSID_M);

	/* 8723BE has one beacon queue / seqence counter */
	txd->txdw3 &= ~htole32(R12A_TXDW3_SEQ_SEL_M);
}
