/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _DEV_IR_IR_H_
#define	_DEV_IR_IR_H_

#include <sys/types.h>
#include <sys/irio.h>

#define	IR_CAP_RAW		0x1
#define	IR_CAP_SCANCODE		0x2

struct ir_dev;

struct ir_keymap_entry {
	uint64_t	scancode;
	uint16_t	key;
};

struct ir_keymap {
	const struct ir_keymap		*parent;
	const char			*name;
	enum rc_proto			proto;
	const struct ir_keymap_entry	*keys;
	int				nkeys;
};

struct ir_info {
	const struct ir_keymap	*keymap;
	uint32_t	caps;
	uint32_t	resolution_us;
	uint16_t	bustype;
	uint16_t	vendor;
	uint16_t	product;
};

int	ir_register(device_t, const struct ir_info *, struct ir_dev **);
void	ir_unregister(struct ir_dev *);
void	ir_raw(struct ir_dev *, bool, uint32_t);
void	ir_raw_end(struct ir_dev *);
void	ir_scancode(struct ir_dev *, enum rc_proto, uint64_t, bool);
void	ir_repeat(struct ir_dev *);

extern const struct ir_keymap ir_keymap_nec;
extern const struct ir_keymap ir_keymap_rc6_mce;

#endif /* _DEV_IR_IR_H_ */
