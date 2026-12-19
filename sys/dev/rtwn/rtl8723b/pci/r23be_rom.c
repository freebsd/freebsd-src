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

#include <dev/rtwn/pci/rtwn_pci_var.h>

#include <dev/rtwn/rtl8192e/r92e_var.h>

#include <dev/rtwn/rtl8723b/r23b.h>
#include <dev/rtwn/rtl8723b/r23b_var.h>
#include <dev/rtwn/rtl8723b/r23b_rom_image.h>
#include <dev/rtwn/rtl8723b/pci/r23be.h>

void
r23be_parse_rom(struct rtwn_softc *sc, uint8_t *buf)
{
	struct r23b_rom *rom = (struct r23b_rom *)buf;
	struct r23b_softc *rs = sc->sc_priv;

	switch (rs->ant_sel) {
	case 1:
		rs->ant_main = false;
		break;
	case 2:
		rs->ant_main = true;
		break;
	default:
		rs->ant_main = !(rom->rf_bt_opt & R23B_RF_BT_OPT_ANT_AUX);
		break;
	}

	if (bootverbose)
		device_printf(sc->sc_dev, "%s: antenna on %s port\n", __func__,
		    rs->ant_main ? "main (S1)" : "aux (S0)");

	r23b_parse_rom(sc, buf);
	IEEE80211_ADDR_COPY(sc->sc_ic.ic_macaddr, rom->pci.macaddr);
}
