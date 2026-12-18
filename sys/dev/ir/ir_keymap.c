/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <sys/param.h>
#include <sys/systm.h>

#include <dev/evdev/input-event-codes.h>
#include <dev/ir/ir.h>

#define	MCE(c)	(0x800f0400 | (c))

static const struct ir_keymap_entry ir_keys_rc6_mce[] = {
	{ MCE(0x00), KEY_NUMERIC_0 },	{ MCE(0x01), KEY_NUMERIC_1 },
	{ MCE(0x02), KEY_NUMERIC_2 },	{ MCE(0x03), KEY_NUMERIC_3 },
	{ MCE(0x04), KEY_NUMERIC_4 },	{ MCE(0x05), KEY_NUMERIC_5 },
	{ MCE(0x06), KEY_NUMERIC_6 },	{ MCE(0x07), KEY_NUMERIC_7 },
	{ MCE(0x08), KEY_NUMERIC_8 },	{ MCE(0x09), KEY_NUMERIC_9 },
	{ MCE(0x0a), KEY_DELETE },	{ MCE(0x0b), KEY_ENTER },
	{ MCE(0x0c), KEY_SLEEP },	{ MCE(0x0d), KEY_MEDIA },
	{ MCE(0x0e), KEY_MUTE },	{ MCE(0x0f), KEY_INFO },
	{ MCE(0x10), KEY_VOLUMEUP },	{ MCE(0x11), KEY_VOLUMEDOWN },
	{ MCE(0x12), KEY_CHANNELUP },	{ MCE(0x13), KEY_CHANNELDOWN },
	{ MCE(0x14), KEY_FASTFORWARD },	{ MCE(0x15), KEY_REWIND },
	{ MCE(0x16), KEY_PLAY },	{ MCE(0x17), KEY_RECORD },
	{ MCE(0x18), KEY_PAUSE },	{ MCE(0x19), KEY_STOP },
	{ MCE(0x1a), KEY_NEXT },	{ MCE(0x1b), KEY_PREVIOUS },
	{ MCE(0x1c), KEY_NUMERIC_POUND }, { MCE(0x1d), KEY_NUMERIC_STAR },
	{ MCE(0x1e), KEY_UP },		{ MCE(0x1f), KEY_DOWN },
	{ MCE(0x20), KEY_LEFT },	{ MCE(0x21), KEY_RIGHT },
	{ MCE(0x22), KEY_OK },		{ MCE(0x23), KEY_EXIT },
	{ MCE(0x24), KEY_DVD },		{ MCE(0x25), KEY_TUNER },
	{ MCE(0x26), KEY_EPG },		{ MCE(0x27), KEY_ZOOM },
};

const struct ir_keymap ir_keymap_rc6_mce = {
	.name = "rc6_mce", .proto = RC_PROTO_RC6_MCE, .keys = ir_keys_rc6_mce,
	.nkeys = nitems(ir_keys_rc6_mce)
};

#define	NEC(a, c)	((a) << 8 | (c))

static const struct ir_keymap_entry ir_keys_nec[] = {
	{ NEC(0x80, 0xe1), KEY_VOLUMEUP },
	{ NEC(0x80, 0xe9), KEY_VOLUMEDOWN },
	{ NEC(0x80, 0xed), KEY_CHANNELUP },
	{ NEC(0x80, 0xf3), KEY_CHANNELDOWN },
	{ NEC(0x80, 0xf5), KEY_PLAYPAUSE },
	{ NEC(0x80, 0xf9), KEY_POWER },
	{ NEC(0x80, 0xfb), KEY_MUTE },
	{ NEC(0x80, 0xfe), KEY_OK },
};

const struct ir_keymap ir_keymap_nec = {
	.name = "nec", .proto = RC_PROTO_NEC, .keys = ir_keys_nec,
	.nkeys = nitems(ir_keys_nec)
};
