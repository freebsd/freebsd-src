/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 */

/*
 * Apple IR receiver.  The receiver decodes in hardware and reports
 * five-byte HID packets:
 *   Apple Remote key down:   0x25 0x87 0xee <remote id> <key code>
 *   Apple Remote repeat:     0x26 0x87 0xee <remote id> <key code>
 *   Apple Remote battery:    0x25 0x87 0xe0 <remote id> 0x00
 *   other NEC remotes:       0x26 0x7f 0x80 <code> <~code>
 * The key index is (key code >> 1) & 0xf; bit 6 marks the first half of
 * a two-packet command whose index is taken from that first packet.
 */

#include "opt_hid.h"

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/callout.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/sysctl.h>

#define	HID_DEBUG_VAR	appleir_debug
#include <dev/evdev/input.h>
#include <dev/hid/hid.h>
#include <dev/hid/hidbus.h>
#include <dev/ir/ir.h>
#include "usbdevs.h"

#ifdef HID_DEBUG
static int appleir_debug = 0;

static SYSCTL_NODE(_hw_hid, OID_AUTO, appleir, CTLFLAG_RW, 0,
    "Apple IR Remote Control");
SYSCTL_INT(_hw_hid_appleir, OID_AUTO, debug, CTLFLAG_RWTUN,
    &appleir_debug, 0, "Debug level");
#endif

#define	APPLEIR_REPORT_LEN	5
#define	APPLEIR_KEY_INDEX(c)	(((c) >> 1) & 0x0f)
#define	APPLEIR_TWO_PKT_FLAG	0x40
#define	APPLEIR_TWOPKT_MS	250

#define	APPLEIR_PKT_KEYDOWN	0x25
#define	APPLEIR_PKT_REPEAT	0x26

#define	APPLEIR_SIG_HI		0x87
#define	APPLEIR_SIG_KEYLO	0xee
#define	APPLEIR_SIG_BATTLO	0xe0
#define	APPLEIR_SCAN_APPLE	0x87ee00

#define	APPLEIR_NEC_HI		0x7f
#define	APPLEIR_NEC_LO		0x80

#define	APPLE(i)	(APPLEIR_SCAN_APPLE | (i))

static const struct ir_keymap_entry appleir_keys[] = {
	{ APPLE(0x01), KEY_MENU },	{ APPLE(0x02), KEY_PLAYPAUSE },
	{ APPLE(0x03), KEY_FORWARD },	{ APPLE(0x04), KEY_BACK },
	{ APPLE(0x05), KEY_VOLUMEUP },	{ APPLE(0x06), KEY_VOLUMEDOWN },
	{ APPLE(0x0e), KEY_ENTER },	{ APPLE(0x0f), KEY_PLAYPAUSE },
};

static const struct ir_keymap appleir_keymap = {
	.parent = &ir_keymap_nec, .name = "apple", .proto = RC_PROTO_NECX,
	.keys = appleir_keys, .nkeys = nitems(appleir_keys)
};

struct appleir_softc {
	device_t		sc_dev;
	struct mtx		sc_mtx;
	struct callout		sc_twoco;
	struct ir_dev		*sc_ir;
	int			sc_prev_key_idx;
	bool			sc_toggle;
	bool			sc_batt_warned;
};

static void
appleir_twopacket_timeout(void *arg)
{
	struct appleir_softc *sc = arg;

	sc->sc_prev_key_idx = 0;
}

static void
appleir_intr(void *context, void *data, hid_size_t len)
{
	struct appleir_softc *sc = context;
	const uint8_t *r = data;
	int idx = -1;

	if (len != APPLEIR_REPORT_LEN) {
		DPRINTFN(1, "bad report len: %zu\n", (size_t)len);
		return;
	}

	mtx_lock(&sc->sc_mtx);
	if (r[0] == APPLEIR_PKT_KEYDOWN && r[1] == APPLEIR_SIG_HI &&
	    r[2] == APPLEIR_SIG_BATTLO) {
		if (!sc->sc_batt_warned)
			device_printf(sc->sc_dev,
			    "remote battery may be low\n");
		sc->sc_batt_warned = true;
	} else if (r[0] == APPLEIR_PKT_KEYDOWN && r[1] == APPLEIR_SIG_HI &&
	    r[2] == APPLEIR_SIG_KEYLO) {
		if (sc->sc_prev_key_idx > 0) {
			idx = sc->sc_prev_key_idx;
			sc->sc_prev_key_idx = 0;
			callout_stop(&sc->sc_twoco);
		} else if ((r[4] & APPLEIR_TWO_PKT_FLAG) != 0) {
			sc->sc_prev_key_idx = APPLEIR_KEY_INDEX(r[4]);
			callout_reset_sbt(&sc->sc_twoco,
			    APPLEIR_TWOPKT_MS * SBT_1MS, 0,
			    appleir_twopacket_timeout, sc, 0);
		} else
			idx = APPLEIR_KEY_INDEX(r[4]);
		if (idx >= 0)
			sc->sc_toggle = !sc->sc_toggle;
	} else if (r[0] == APPLEIR_PKT_REPEAT && r[1] == APPLEIR_SIG_HI &&
	    r[2] == APPLEIR_SIG_KEYLO) {
		if (sc->sc_prev_key_idx == 0 &&
		    (r[4] & APPLEIR_TWO_PKT_FLAG) == 0)
			idx = APPLEIR_KEY_INDEX(r[4]);
	} else if (r[0] == APPLEIR_PKT_REPEAT && r[1] == APPLEIR_NEC_HI &&
	    r[2] == APPLEIR_NEC_LO) {
		sc->sc_prev_key_idx = 0;
		callout_stop(&sc->sc_twoco);
		mtx_unlock(&sc->sc_mtx);
		if ((uint8_t)(r[3] + r[4]) == 0xff)
			ir_scancode(sc->sc_ir, RC_PROTO_NEC,
			    APPLEIR_NEC_LO << 8 | r[3], false);
		else
			DPRINTFN(1, "NEC: bad checksum %02x+%02x\n", r[3],
			    r[4]);
		return;
	} else
		DPRINTFN(1, "unknown report: %02x %02x %02x\n", r[0], r[1],
		    r[2]);
	mtx_unlock(&sc->sc_mtx);

	if (idx >= 0)
		ir_scancode(sc->sc_ir, RC_PROTO_NECX, APPLE(idx),
		    sc->sc_toggle);
}

static const struct hid_device_id appleir_devs[] = {
	{ HID_BVP(BUS_USB, USB_VENDOR_APPLE, 0x8240) },
	{ HID_BVP(BUS_USB, USB_VENDOR_APPLE, 0x8241) },
	{ HID_BVP(BUS_USB, USB_VENDOR_APPLE, 0x8242) },
	{ HID_BVP(BUS_USB, USB_VENDOR_APPLE, 0x8243) },
	{ HID_BVP(BUS_USB, USB_VENDOR_APPLE, 0x1440) },
};

static int
appleir_probe(device_t dev)
{
	int error;

	error = HIDBUS_LOOKUP_DRIVER_INFO(dev, appleir_devs);
	if (error != 0)
		return (error);
	if (hidbus_get_index(dev) != 0)
		return (ENXIO);
	hidbus_set_desc(dev, "Apple IR Receiver");
	return (BUS_PROBE_DEFAULT);
}

static int
appleir_attach(device_t dev)
{
	struct appleir_softc *sc = device_get_softc(dev);
	const struct hid_device_info *hw = hid_get_device_info(dev);
	int error;

	sc->sc_dev = dev;
	mtx_init(&sc->sc_mtx, "appleir", NULL, MTX_DEF);
	callout_init_mtx(&sc->sc_twoco, &sc->sc_mtx, 0);

	error = ir_register(dev, &(struct ir_info) { .keymap = &appleir_keymap,
	    .caps = IR_CAP_SCANCODE, .bustype = hw->idBus,
	    .vendor = hw->idVendor, .product = hw->idProduct }, &sc->sc_ir);
	if (error != 0) {
		device_printf(dev, "cannot register with ir(4): %d\n", error);
		goto fail;
	}

	hidbus_set_intr(dev, appleir_intr, sc);
	error = hid_intr_start(dev);
	if (error != 0) {
		device_printf(dev, "hid_intr_start failed: %d\n", error);
		ir_unregister(sc->sc_ir);
		goto fail;
	}
	return (0);

fail:
	callout_drain(&sc->sc_twoco);
	mtx_destroy(&sc->sc_mtx);
	return (error);
}

static int
appleir_detach(device_t dev)
{
	struct appleir_softc *sc = device_get_softc(dev);
	int error;

	error = hid_intr_stop(dev);
	if (error != 0) {
		device_printf(dev, "hid_intr_stop failed: %d\n", error);
		return (error);
	}
	callout_drain(&sc->sc_twoco);
	ir_unregister(sc->sc_ir);
	mtx_destroy(&sc->sc_mtx);
	return (0);
}

static device_method_t appleir_methods[] = {
	DEVMETHOD(device_probe,		appleir_probe),
	DEVMETHOD(device_attach,	appleir_attach),
	DEVMETHOD(device_detach,	appleir_detach),
	DEVMETHOD_END
};

static driver_t appleir_driver = {
	"appleir",
	appleir_methods,
	sizeof(struct appleir_softc)
};

DRIVER_MODULE(appleir, hidbus, appleir_driver, NULL, NULL);
MODULE_DEPEND(appleir, hid, 1, 1, 1);
MODULE_DEPEND(appleir, hidbus, 1, 1, 1);
MODULE_DEPEND(appleir, ir, 1, 1, 1);
MODULE_VERSION(appleir, 1);
HID_PNP_INFO(appleir_devs);
