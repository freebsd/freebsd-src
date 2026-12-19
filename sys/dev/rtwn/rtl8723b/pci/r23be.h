/*
 * Copyright (c) 2026 Mir Saheb Ali <mirsahebali@pm.me>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef RTL8723BE_H
#define RTL8723BE_H

#include <dev/rtwn/rtl8723b/r23b.h>

/*
 * Global definitions
 */
#define R23BE_TX_PAGE_COUNT	244
#define R23BE_PUBQ_NPAGES	228
#define R23BE_HPQ_NPAGES	8
#define R23BE_LPQ_NPAGES	8
#define R23BE_NPQ_NPAGES	0

/*
 * Function declarations.
 */

/* r23be_init.c */
int	r23be_power_on(struct rtwn_softc *);
void	r23be_power_off(struct rtwn_softc *);
int	r23be_classify_intr(struct rtwn_softc *, void *, int);
void	r23be_init_bb(struct rtwn_softc *);
void	r23be_init_ampdu(struct rtwn_softc *);
void	r23be_post_init(struct rtwn_softc *);
int	r23be_set_page_size(struct rtwn_softc *);

/* r23be_rom.c */
void	r23be_parse_rom(struct rtwn_softc *, uint8_t *);

/* r23be_rx.c */
void	r23be_start_xfers(struct rtwn_softc *);
void	r23be_enable_intr(struct rtwn_pci_softc *);
void	r23be_init_intr(struct rtwn_softc *);
void	r23be_get_rx_stats(struct rtwn_softc *, struct ieee80211_rx_stats *,
    const void *, const void *);
int	r23be_get_intr_status(struct rtwn_pci_softc *, int *);

/* r23be_tx.c */
void	r23be_setup_tx_desc(struct rtwn_pci_softc *, void *, uint32_t);
void	r23be_tx_postsetup(struct rtwn_pci_softc *,
    void *, bus_dma_segment_t[]);
void	r23be_beacon_init(struct rtwn_softc *, void *, int);
void	r23be_copy_tx_desc(void *, const void *);
void	r23be_fill_tx_desc(struct rtwn_softc *, struct ieee80211_node *,
    struct mbuf *, void *, uint8_t, bool, int);
void	r23be_fill_tx_desc_raw(struct rtwn_softc *, struct ieee80211_node *,
    struct mbuf *, void *, const struct ieee80211_bpf_params *);
void	r23be_fill_tx_desc_null(struct rtwn_softc *, void *, int, int, int);
void	r23be_dump_tx_desc(struct rtwn_softc *, const void *);

#endif /* RTL8723BE_H */
