/*
 * Copyright (c) 2026 Mir Saheb Ali <mirsahebali@pm.me>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef R23BE_TX_DESC_H
#define R23BE_TX_DESC_H

#include <dev/rtwn/rtl8812a/r12a_tx_desc.h>

struct r23be_tx_desc {
	uint16_t	pktlen;
	uint8_t		offset;
	uint8_t		flags0;

	uint32_t	txdw1;
	uint32_t	txdw2;
	uint32_t	txdw3;
	uint32_t	txdw4;
	uint32_t	txdw5;
	uint32_t	txdw6;

	uint16_t	txbufsize;
	uint16_t	flags7;

	uint32_t	txdw8;
	uint32_t	txdw9;

	/* PCIe DMA Address */
	uint32_t	txbufaddr;
	uint32_t	txbufaddr64;

	uint32_t	nextdescaddr;
	uint32_t	nextdescaddr64;

	uint32_t	reserved[2];
} __packed __attribute__((aligned(4)));

#endif /* R23BE_TX_DESC_H */
