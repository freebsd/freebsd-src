/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Register definitions for the Google Apex Edge TPU, derived from Google's
 * gasket/apex Linux driver (github.com/google/gasket-driver).
 */

#ifndef _DEV_APEX_APEXREG_H_
#define _DEV_APEX_APEXREG_H_

#define	APEX_VENDOR_ID			0x1ac1	/* Global Unichip Corp. */
#define	APEX_DEVICE_ID			0x089a

/* All CSRs live in BAR2, a 1 MB prefetchable window. */
#define	APEX_CSR_BAR			PCIR_BAR(2)
#define	APEX_CSR_SIZE			0x100000

#define	APEX_SCU_BASE			0x1a300
#define	APEX_SCU_0			(APEX_SCU_BASE + 0x0c)
#define	APEX_SCU_1			(APEX_SCU_BASE + 0x10)
#define	APEX_SCU_2			(APEX_SCU_BASE + 0x14)
#define	APEX_SCU_3			(APEX_SCU_BASE + 0x18)
#define	APEX_SCU_4			(APEX_SCU_BASE + 0x1c)
#define	APEX_SCU_5			(APEX_SCU_BASE + 0x20)
#define	APEX_GCB_CLOCK_GATE		(APEX_SCU_BASE + 0x14)
#define	APEX_AXI_QUIESCE		(APEX_SCU_BASE + 0x2c)

#define	APEX_SCU2_RST_GCB_SHIFT		2
#define	APEX_SCU2_GATED_GCB_SHIFT	18
#define	APEX_SCU3_FORCE_RAM_SD_SHIFT	14
#define	APEX_SCU3_RAM_SD_DONE		(1u << 6)
#define	APEX_SCU3_CUR_RST_GCB		0x10
#define	APEX_SCU3_PWR_STATE_OVR_SHIFT	26
#define	APEX_SCU3_PWR_STATE_OVR_WIDTH	2
#define	APEX_SCU3_CLK_DIV_SHIFT		28
#define	APEX_SCU3_CLK_DIV_WIDTH		4

/* Throttle steps: one clock divider setting above each trip point. */
#define	APEX_TRIP_POINT_COUNT		3
#define	APEX_AXI_QUIESCE_SHIFT		16
#define	APEX_AXI_QUIESCE_ENABLE		0x1
#define	APEX_AXI_QUIESCE_DISABLE	0x0
#define	APEX_BIT_WIDTH			1

/* Two bit fields written through the shifts above. */
#define	APEX_FIELD_WIDTH		2
#define	APEX_RST_GCB_ASSERT		0x1
#define	APEX_RST_GCB_RELEASE		0x2
#define	APEX_GATED_GCB_ON		0x1
#define	APEX_GATED_GCB_OFF		0x0
#define	APEX_RAM_SD_FORCE		0x3
#define	APEX_RAM_SD_RELEASE		0x0
#define	APEX_PWR_STATE_ALLOW_INACTIVE	0x2
#define	APEX_PWR_STATE_ALWAYS_ON	0x3

#define	APEX_OMC_TEMP_ENABLE_SHIFT	7
#define	APEX_OMC_TEMP_SENSOR_ENABLES	0x7	/* ENAD, ENVR, ENBG */
#define	APEX_OMC_TEMP_SENSOR_ENABLES_SHIFT 0
#define	APEX_OMC_TEMP_SENSOR_ENABLES_WIDTH 3
#define	APEX_OMC_TEMP_CTRL_ENABLE	0x1
#define	APEX_OMC_TEMP_CTRL_ENABLE_SHIFT	0
#define	APEX_OMC_TEMP_WARN_SHIFT	16
#define	APEX_OMC_TEMP_WARN_WIDTH	10
#define	APEX_OMC_TEMP_WARN_EN_SHIFT	31

#define	APEX_OMC0_D0			0x01a0d0
#define	APEX_OMC0_D4			0x01a0d4	/* hw temp warn 1 */
#define	APEX_OMC0_D8			0x01a0d8	/* hw temp warn 2 */
#define	APEX_OMC0_DC			0x01a0dc	/* temp ADC readout */
#define	APEX_EFUSE_DC			0x01a2dc
#define	APEX_EFUSE_E0			0x01a2e0
#define	APEX_EFUSE_E4			0x01a2e4
#define	APEX_EFUSE_E8			0x01a2e8

#define	APEX_TEMP_ADC_SHIFT		16
#define	APEX_TEMP_ADC_WIDTH		10

#define	APEX_KHIB_PAGE_TABLE_SIZE	0x46000
#define	APEX_KHIB_EXTENDED_TABLE	0x46008
#define	APEX_KHIB_TRANSLATION_ENABLE	0x46010
#define	APEX_KHIB_DMA_PAUSE		0x46050
#define	APEX_KHIB_DMA_PAUSE_MASK	0x46058
#define	APEX_KHIB_PAGE_TABLE_INIT	0x46078
#define	APEX_KHIB_MSIX_TABLE_INIT	0x46080
#define	APEX_KHIB_PAGE_TABLE		0x50000

#define	APEX_UHIB_DMA_PAUSE		0x486d8
#define	APEX_UHIB_DMA_PAUSED		0x486e0
#define	APEX_UHIB_ERROR_STATUS		0x486f0
#define	APEX_DMA_PAUSE_REQUEST		1

#define	APEX_SCALAR_CORE_ERROR_STATUS	0x041a0
#define	APEX_IDLEGEN_IDLEREGISTER	0x4a000
#define	APEX_IDLEGEN_ENABLE_SHIFT	32
#define	APEX_IDLEGEN_ENABLE_WIDTH	1
#define	APEX_IDLEGEN_DISABLE		0

#define	APEX_PAGE_TABLE_ENTRIES		8192
#define	APEX_EXTENDED_SHIFT		63

/* Interrupt indices, dense, in the order of the table in apex.c. */
#define	APEX_INTR_PACK_WIDTH		7

enum apex_interrupt {
	APEX_INTR_INSTR_QUEUE = 0,
	APEX_INTR_INPUT_ACTV_QUEUE,
	APEX_INTR_PARAM_QUEUE,
	APEX_INTR_OUTPUT_ACTV_QUEUE,
	APEX_INTR_SC_HOST_0,
	APEX_INTR_SC_HOST_1,
	APEX_INTR_SC_HOST_2,
	APEX_INTR_SC_HOST_3,
	APEX_INTR_TOP_LEVEL_0,
	APEX_INTR_TOP_LEVEL_1,
	APEX_INTR_TOP_LEVEL_2,
	APEX_INTR_TOP_LEVEL_3,
	APEX_INTR_FATAL_ERR,
	APEX_INTR_COUNT
};

/*
 * MSI-X table: BAR2 offset 0x46800, 16 bytes per entry with the vector
 * control word last.  Bit 0 of that word masks the vector.
 */
#define	APEX_MSIX_TABLE			0x46800
#define	APEX_MSIX_ENTRY_SIZE		16
#define	APEX_MSIX_VECTOR_CTRL		12

/*
 * Coherent buffer.  User space maps it at APEX_COHERENT_OFFSET, which names
 * the region rather than any device address.
 */
#define	APEX_COHERENT_OFFSET		0x1000000
#define	APEX_COHERENT_PAGES		16

#define	APEX_RESET_RETRY		120
#define	APEX_RESET_DELAY_MS		100

#endif /* _DEV_APEX_APEXREG_H_ */
