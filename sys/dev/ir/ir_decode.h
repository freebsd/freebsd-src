/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef _DEV_IR_IR_DECODE_H_
#define	_DEV_IR_IR_DECODE_H_

#include <sys/types.h>
#include <sys/irio.h>

#define	IR_FRAME_MAX	256

struct ir_sample {
	uint32_t	us;
	bool		pulse;
};

struct ir_result {
	enum rc_proto	proto;
	uint64_t	scancode;
	bool		toggle;
	bool		repeat;
};

bool	ir_decode(const struct ir_sample *, int, struct ir_result *);

#endif /* _DEV_IR_IR_DECODE_H_ */
