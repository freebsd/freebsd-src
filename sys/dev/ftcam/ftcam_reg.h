/*
 * Copyright (c) 2026 Abdelkader Boudih <seuros@FreeBSD.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

/*
 * Register level behavior derived from the Linux facetimehd driver,
 * github.com/patjak/facetimehd.
 */

#ifndef _DEV_FTCAM_FTCAM_REG_H_
#define _DEV_FTCAM_FTCAM_REG_H_

#define	FTCAM_BAR_S2_IO		PCIR_BAR(0)
#define	FTCAM_BAR_S2_MEM	PCIR_BAR(2)
#define	FTCAM_BAR_ISP_IO	PCIR_BAR(4)

/* S2 PCIe core: two indirect SerDes address/data pairs */
#define	S2_PCIE_CTL		0xd000
#define	S2_PCIE_CTL_SERDES	(1 << 4)
#define	S2_SERDES0_ADDR		0xd120
#define	S2_SERDES0_DATA		0xd124
#define	S2_SERDES1_ADDR		0xd128
#define	S2_SERDES1_DATA		0xd12c
#define	S2_SERDES_L1_PLL_DOWN	0x00ac5800
#define	S2_PCIE_D104		0xd104
#define	S2_PCIE_D104_VAL	0xc
#define	S2_PCIE_D108		0xd108
#define	S2_PCIE_D108_VAL	0x8

#define	S2_DDR_PAD_CFG(n)	(0x1100 + (n) * 4)
#define	S2_DDR_PAD_CFG_COUNT	8
#define	S2_DDR_PAD_CFG_VAL	0x203

/* CMU: S2 main PLL */
#define	S2_PLL_REFCLK		0x0004
#define	S2_PLL_REFCLK_25MHZ	(1 << 3)
#define	S2_PLL_CMU_STATUS	0x000c
#define	S2_PLL_CMU_LOCKED	(1 << 15)
#define	S2_PLL_CTRL_14		0x0014
#define	S2_PLL_CTRL_20		0x0020
#define	S2_PLL_CTRL_24		0x0024
#define	S2_PLL_CTRL_2C		0x002c
#define	S2_BLOCK_RESET		0x009c
#define	S2_BLOCK_RESET_DDR	(3 << 8)
#define	S2_BLOCK_RESET_DDR_PHY	(1 << 10)
#define	S2_BLOCK_RESET_ALL	0xfffff
#define	S2_PLL_STATUS_A8	0x00a8
#define	S2_PLL_BYPASS		(1 << 0)
#define	S2_PLL_A8_DDR		0x281
#define	S2_PLL_CTRL_100		0x0100
#define	S2_PLL_CTRL_510		0x0510

/* DDR3 controller */
#define	S2_DDR_CSR_RESET		0x2004
#define	S2_DDR_CSR_ENABLE		0x2008
#define	S2_DDR_CSR_DRAM_INIT_CMD	0x2014
#define	S2_DDR_CMD_INIT			0x0000ab0a
#define	S2_DDR_CMD_MR2			0x02000802
#define	S2_DDR_CMD_MR3			0x00000003
#define	S2_DDR_CMD_MR1			0x00000001
#define	S2_DDR_CMD_MR0_450		0x17003000
#define	S2_DDR_CMD_MR0			0x17002000
#define	S2_DDR_CMD_REFRESH		0x00020000
#define	S2_DDR_CSR_DRAM_INIT_RESULT	0x2018
#define	S2_DDR_INIT_BUSY		(1 << 0)
#define	S2_DDR_TIMING0			0x20a0
#define	S2_DDR_TIMING0_VAL		0x10737545
#define	S2_DDR_TIMING1			0x20a4
#define	S2_DDR_TIMING1_VAL		0x12643173
#define	S2_DDR_TIMING2			0x20a8
#define	S2_DDR_TIMING2_VAL		0x0000ff3f
#define	S2_DDR_TIMING4			0x20b0
#define	S2_DDR_TIMING4_MODEL2		0x042500c2
#define	S2_DDR_TIMING4_VAL		0x046a00c2
#define	S2_DDR_HW_FREQ_CHANGE		0x20f8
#define	S2_DDR_HW_FREQ_CHANGE_OFF	0x3f4
#define	S2_DDR_CTL_CFG			0x2118
#define	S2_DDR_CTL_CFG_VAL		0x101f
#define	S2_DDR3CTL_PHY_STATUS		0x241c
#define	S2_DDR3CTL_PHY_PWRUP_RSB	(1 << 10)
#define	S2_DDR3CTL_PLL_CTL		0x2424
#define	S2_DDR3CTL_PLL_CTL_VAL		0x4
#define	S2_DDR3CTL_PLL_CFG		0x2430
#define	S2_DDR3CTL_PLL_CFG_VAL		0x01f37201
#define	S2_DDR3CTL_PLL_CFG_OUT_EN	(1 << 2)
#define	S2_DDR3CTL_PLL_DIV		0x2434
#define	S2_DDR3CTL_PLL_DIV_VAL		0x40
#define	S2_DDR3CTL_PLL_FRAC		0x2438
#define	S2_DDR3CTL_PLL_FRAC_VAL		0x10000000
#define	S2_DDR3CTL_PLL_STATUS		0x2444
#define	S2_DDR3CTL_PLL_LOCK		(1 << 13)

/* DDR40 PHY address/control block */
#define	S2_PHY_BASE			0x2800
#define	S2_PHY_REG_BUSY			(1u << 31)
#define	S2_PHY_PLL_STATUS		0x2810
#define	S2_PHY_PLL_LOCKED		(1 << 0)
#define	S2_PHY_PLL_CONFIG		0x2814
#define	S2_PHY_PLL_CONFIG_VAL		0x10
#define	S2_PHY_PLL_CONFIG_RESET		(1 << 1)
#define	S2_PHY_PLL_DIVIDERS		0x281c
#define	S2_PHY_PLL_DIVIDERS_VAL		0xc10
#define	S2_PHY_PLL_DIVIDERS_MASK	0x000038ff
#define	S2_PHY_PLL_DIVIDERS_LOW		0x2040
#define	S2_PHY_PLL_DIVIDERS_HIGH	0x0810
#define	S2_PHY_AUX_CTL			0x2820
#define	S2_PHY_AUX_CTL_VAL		0x1c0
#define	S2_PHY_VDL_OVR_CLK		0x2830
#define	S2_PHY_VDL_OVR_ADDR		0x2834
#define	S2_PHY_VDL_OVR_EN		(1 << 16)
#define	S2_PHY_VDL_OVR_BOTH		(1 << 8)
#define	S2_VDL_STEP_MASK		0x3f
#define	S2_PHY_ZQ_PVT_COMP_CTL		0x283c
#define	S2_PHY_ZQ_PVT_COMP_CTL_VAL	0xc0fff
#define	S2_PHY_DRV_PAD_CTL		0x2840
#define	S2_PHY_VDL_CALIBRATE		0x2848
#define	S2_PHY_VDL_CALIB_NORMAL		0x103
#define	S2_PHY_VDL_CALIB_STEPS		0x200
#define	S2_PHY_VDL_CALIB_STATUS		0x284c
#define	S2_PHY_VDL_CALIB_IDLE		(1 << 0)
#define	S2_PHY_VDL_CALIB_LOCK		(1 << 1)
#define	S2_PHY_VDL_CALIB_TOTAL(r)	(((r) >> 2) & 0x3ff)
#define	S2_PHY_VDL_DQ_STATUS		0x2850
#define	S2_PHY_VDL_DQ_STEP(r)		(((r) >> 20) & 0x3f)
#define	S2_PHY_VDL_ADDR_STATUS		0x2854
#define	S2_PHY_VDL_ADDR_OVR		(1 << 1)
#define	S2_PHY_VDL_ADDR_STEP(r)		(((r) >> 8) & 0x3f)
#define	S2_PHY_VTT_CTL			0x285c
#define	S2_PHY_VTT_CTL_ON		0x4
#define	S2_PHY_VTT_CONNECTIONS		0x2864
#define	S2_PHY_VTT_CONNECTIONS_VAL	0x01cf7fff
#define	S2_PHY_VTT_OVERRIDE		0x2868
#define	S2_PHY_VTT_OVERRIDE_VAL		0x00077fff
#define	S2_PHY_STRAP_CONTROL		0x28b0
#define	S2_PHY_STRAP_MODEL4		0x02159518
#define	S2_PHY_STRAP_VAL		0x02155558
#define	S2_PHY_STRAP_VALID		0x02159559
#define	S2_PHY_STRAP_CONTROL2		0x28b4
#define	S2_PHY_STRAP2_450		0x108307
#define	S2_PHY_STRAP2_VAL		0x108286
#define	S2_PHY_STRAP_STATUS		0x28b8
#define	S2_PHY_STRAPS_VALID		(1 << 0)

/* DDR40 PHY word lane, 16 bits as two byte lanes */
#define	S2_WL_LANE(l)			(0x2a00 + (l) * 0xa0)
#define	S2_WL_LANES			2
#define	S2_WL_BITS			8
#define	S2_WL_VDL_RD_EN_CS		0x2a00
#define	S2_WL_VDL_RD_DQS_P(l)		(S2_WL_LANE(l) + 0x08)
#define	S2_WL_VDL_RD_DQS_N(l)		(S2_WL_LANE(l) + 0x0c)
#define	S2_WL_VDL_WR_DQ(l, b)		(S2_WL_LANE(l) + 0x10 + (b) * 4)
#define	S2_WL_VDL_WR_DM(l)		(S2_WL_LANE(l) + 0x30)
#define	S2_WL_VDL_RD_DQ_P(l, b)		(S2_WL_LANE(l) + 0x34 + (b) * 8)
#define	S2_WL_VDL_RD_DQ_N(l, b)		(S2_WL_LANE(l) + 0x38 + (b) * 8)
#define	S2_WL_VDL_RD_EN_BYTE(l)		(S2_WL_LANE(l) + 0x74)
#define	S2_WL_VDL_OVR			(3 << 16)
#define	S2_WL_VDL_STEPS			64
#define	S2_WL_RD_DATA_DLY		0x2b60
#define	S2_WL_RD_DATA_DLY_MAX		7
#define	S2_WL_READ_CTL			0x2b64
#define	S2_WL_READ_CTL_VAL		6
#define	S2_WL_READ_FIFO_STATUS		0x2b90
#define	S2_WL_READ_FIFO_BYTE0		0x0f
#define	S2_WL_READ_FIFO_BYTE1		0xf0
#define	S2_WL_READ_FIFO_CLEAR		0x2b94
#define	S2_WL_IDLE_PAD_CTL		0x2ba0
#define	S2_WL_IDLE_PAD_IDDQ		0x00f00000
#define	S2_WL_DRV_PAD_CTL		0x2ba4
#define	S2_WL_CLK_PAD_DISABLE		0x2ba8
#define	S2_WL_WR_PREAMBLE_MODE		0x2bac
#define	S2_WL_WR_PREAMBLE_VAL		3

/* DDR address map */
#define	S2_DDR_MAP_CTL			0x3200
#define	S2_DDR_MAP_CTL_VAL		0x1040
#define	S2_DDR_MAP_BASE			0x3204
#define	S2_DDR_MAP_MASK			0x3208
#define	S2_DDR_MAP_MASK_256M		0x0fffffff
#define	S2_DDR_MAP_MASK_512M		0x1fffffff

#define	S2_IOMMU_BASE		0x9000
#define	S2_IOMMU_SLOTS		4096
#define	S2_IOMMU_PAGE_SHIFT	12

/* ISP registers, BAR 4 */
#define	ISP_CPU_CTL		0x40004
#define	ISP_CPU_HALT		0
#define	ISP_CPU_RUN		1
#define	ISP_CPU_BOOT		0x40008
#define	ISP_CPU_BOOT_DDR	0x80000000
#define	ISP_IRQ_STATUS		0x41000
#define	ISP_IRQ_ENABLE		0x41004
#define	ISP_IRQ_EN_ALL		0xf8
#define	ISP_DOORBELL		0x41020
#define	ISP_DOORBELL_BOOT	0x10
#define	ISP_DOORBELL_SRC(s)	((s) < 3 ? 0x10u << (s) : 0x80u)
#define	ISP_ERR_STATUS0		0x42000
#define	ISP_ERR_STATUS1		0x42008
#define	ISP_ERR_BIT		0x2
#define	ISP_IRQ_ERR		0x8
#define	ISP_IRQ_CLEAR		0x41024
#define	ISP_IRQ_CLEAR_ALL	0xffffffff
#define	ISP_IRQ_CHAN_MASK	0xf0
#define	ISP_IRQ_CHAN(src)	(0x10u << (src))
#define	ISP_DMA_CTL_FIRST	0xc0000
#define	ISP_DMA_CTL_LAST	0xc0024
#define	ISP_DMA_MASK0		0xc0008
#define	ISP_DMA_MASK1		0xc000c
#define	ISP_DMA_MASK2		0xc0010
#define	ISP_DMA_IRQ_EN0		0xc1004
#define	ISP_DMA_IRQ_CLR0	0xc100c
#define	ISP_DMA_IRQ_EN1		0xc1014
#define	ISP_DMA_IRQ_CLR1	0xc101c
#define	ISP_DMA_IRQ_CLR2	0xc1024

/* Boot mailbox: each register's role changes through the handshake. */
#define	ISP_MBOX_CHANNELS	0xc3000
#define	ISP_MBOX_QUEUE		0xc3004
#define	ISP_MBOX_FW_SIZE	0xc3008
#define	ISP_MBOX_HEAP		0xc300c
#define	ISP_MBOX_HEAP_ADDR	0xc3010
#define	ISP_MBOX_HEAP_SIZE	0xc3014
#define	ISP_MBOX_PLATFORM	0xc3018
#define	ISP_MBOX_BOOT_ARGS	0xc301c
#define	ISP_BOOT_MAGIC		0x08042006
#define	ISP_POWERDOWN_MAGIC	0xf7fbdff9
#define	ISP_HEAP_MIN		0x1000
#define	ISP_HEAP_MAX		0x400000

/* Vendor interrupt mask/ack in PCI config space */
#define	FTCAM_PCIR_INTR_ACK	0x90
#define	FTCAM_PCIR_INTR_MASK	0x94
#define	FTCAM_PCI_INTR		0x200
#define	FTCAM_PCI_FLUSH		0x12345678

/* Frame buffers */
#define	S2_IOMMU_DEVADDR	0xc0000000
#define	FTCAM_BUF_LIST		1
#define	FTCAM_BUF_POOL		2
#define	FTCAM_BUF_H2T_ARG	0x30000000
#define	FTCAM_BUF_T2H_ACK	0x80000000
#define	FTCAM_BUF_T2H_ECHO	0x10000000

/* Sensors, named after their set-file */
#define	FTCAM_SENSOR_9112	0x8830
#define	FTCAM_SENSOR_8221	0x0164
#define	FTCAM_SENSOR_1222	0x0190
#define	FTCAM_SENSOR_157X	0x0248
#define	FTCAM_SENSOR_17XX	0x9770
#define	FTCAM_SENSOR_167X	0x9774

#define	FTCAM_CMPE_ON		1
#define	FTCAM_CMPE_OFF		0
#define	FTCAM_CMPE_ON_SETTLE_MS	20
#define	FTCAM_CMPE_OFF_SETTLE_MS	250
#define	FTCAM_LINK_UP_TIMEOUT_MS	500
#define	FTCAM_WAKE_OFF_DELAY_S	5
#define	FTCAM_PLATFORM_DEFAULT	0x0e
#define	FTCAM_PLATFORM_MBP11_45	0x1a

/* S2 memory layout */
#define	FTCAM_MEM_FW_SIZE	0x800000
#define	FTCAM_MEM_TOTAL		0x10000000

/* IPC ring entries */
#define	RING_ENTRY_SIZE		64
#define	RING_ADDRESS_FLAGS	0
#define	RING_REQUEST_SIZE	4
#define	RING_RESPONSE_SIZE	8
#define	RING_TYPE_H2T		0
#define	RING_TYPE_UNI		2

#define	CISP_CMD_START				0x0000
#define	CISP_CMD_STOP				0x0001
#define	CISP_CMD_CONFIG_GET			0x0003
#define	CISP_CMD_PRINT_ENABLE			0x0004
#define	CISP_CMD_POWER_DOWN			0x000a
#define	CISP_CMD_CH_START			0x0100
#define	CISP_CMD_CH_STOP			0x0101
#define	CISP_CMD_CH_BUFFER_RETURN		0x0104
#define	CISP_CMD_CH_CAMERA_CONFIG_GET		0x0106
#define	CISP_CMD_CH_CAMERA_CONFIG_SELECT	0x0107
#define	CISP_CMD_CH_INFO_GET			0x010d
#define	CISP_CMD_CH_BUFFER_RECYCLE_MODE_SET	0x010e
#define	CISP_CMD_CH_BUFFER_RECYCLE_START	0x010f
#define	CISP_CMD_CH_SET_FILE_LOAD		0x0111
#define	CISP_CMD_CH_SIF_PIXEL_FORMAT_SET	0x0115
#define	CISP_CMD_CH_CAMERA_ERR_HANDLE_CONFIG	0x0124
#define	CISP_CMD_CH_AE_FRAME_RATE_MAX_SET	0x0208
#define	CISP_CMD_CH_AE_FRAME_RATE_MIN_SET	0x020a
#define	CISP_CMD_CH_AE_SPEED_SET		0x0218
#define	CISP_CMD_CH_AE_STABILITY_SET		0x021a
#define	CISP_CMD_CH_AE_STABILITY_TO_STABLE_SET	0x0229
#define	CISP_CMD_CH_AE_BIAS_EXPOSURE_SET	0x0204
#define	CISP_CMD_CH_AWB_START			0x0300
#define	CISP_CMD_CH_AWB_STOP			0x0301
#define	CISP_CMD_CH_CROP_SET			0x0801
#define	CISP_CMD_CH_SHARPNESS_SET		0x0a09
#define	CISP_CMD_CH_NOISE_REDUCTION_SET		0x0a0b
#define	CISP_CMD_CH_KNOB_MANUAL_CONTROL_ENABLE	0x0a13
#define	CISP_CMD_CH_OUTPUT_CONFIG_SET		0x0b01
#define	CISP_CMD_CH_SCALER_BRIGHTNESS_SET	0x0b02
#define	CISP_CMD_CH_SCALER_CONTRAST_SET		0x0b03
#define	CISP_CMD_CH_SCALER_SATURATION_SET	0x0b04
#define	CISP_CMD_CH_SCALER_HUE_SET		0x0b05
#define	CISP_CMD_CH_DRC_START			0x0c00
#define	CISP_CMD_CH_FACE_DETECTION_START	0x0d00
#define	CISP_CMD_CH_FACE_DETECTION_STOP		0x0d01
#define	CISP_CMD_CH_FACE_DETECTION_DISABLE	0x0d04
#define	CISP_CMD_CH_FACE_DETECTION_ENABLE	0x0d05
#define	CISP_CMD_APPLE_CH_STREAMING_MODE_SET	0x8106
#define	CISP_CMD_APPLE_CH_AE_METERING_MODE_SET	0x8206
#define	CISP_CMD_APPLE_CH_TEMPORAL_FILTER_START	0xc100
#define	CISP_CMD_APPLE_CH_TEMPORAL_FILTER_STOP	0xc101
#define	CISP_CMD_APPLE_CH_MOTION_HISTORY_START	0xc102
#define	CISP_CMD_APPLE_CH_MOTION_HISTORY_STOP	0xc103
#define	CISP_CMD_APPLE_CH_TEMPORAL_FILTER_ENABLE	0xc113
#define	CISP_CMD_APPLE_CH_TEMPORAL_FILTER_DISABLE	0xc114
#define	CISP_CMD_APPLE_CH_TONE_CURVE_ADAPTATION_START	0xc300

#define	FTCAM_KNOB_NOISE_REDUCTION	0
#define	FTCAM_KNOB_SHARPNESS		2

#define	FTCAM_BIAS_STEP_MEV	50
#define	FTCAM_BIAS_MAX_MEV	3000

#define	FTCAM_PIXFMT_NV12	0
#define	FTCAM_PIXFMT_YUYV	1
#define	FTCAM_PIXFMT_UYVY	2
#define	FTCAM_STRIDE_ALIGN	32

struct isp_channel_info {
	char		name[64];
	uint32_t	type;
	uint32_t	source;
	uint32_t	size;
	uint32_t	offset;
};

struct isp_fw_args {
	uint32_t	unknown;
	uint32_t	fw_arg;
	uint32_t	full_stats_mode;
};

struct isp_cmd_hdr {
	uint32_t	unknown0;
	uint16_t	opcode;
	uint16_t	status;
} __packed;

struct isp_cmd_set_loadfile {
	uint32_t	unknown;
	uint32_t	addr;
	uint32_t	length;
} __packed;

struct isp_cmd_channel_info {
	uint32_t	field_0;
	uint32_t	field_4;
	uint32_t	field_8;
	uint32_t	field_c;
	uint16_t	sensorid0;
	uint16_t	field_12;
	uint32_t	field_14;
	uint16_t	sensorid1;
	uint16_t	field_1a;
	uint32_t	field_1c;
	uint32_t	field_20;
	uint8_t		unknown[52];
	uint32_t	sensor_count;
	uint8_t		unknown2[40];
	uint8_t		sensor_serial[8];
	uint8_t		module_serial[18];
} __packed;

struct isp_cmd_channel_camera_config {
	uint32_t	unknown;
	uint32_t	channel;
	uint8_t		data[88];
};

struct isp_cmd_channel_crop {
	uint32_t	channel;
	uint32_t	x;
	uint32_t	y;
	uint32_t	width;
	uint32_t	height;
};

struct isp_cmd_channel_output_config {
	uint32_t	channel;
	uint32_t	width;
	uint32_t	height;
	uint32_t	range;
	uint32_t	format;
	uint32_t	stride0;
	uint32_t	stride1;
	uint32_t	misc;
};

#define	FTCAM_OUTPUT_MISC	0x7ff

struct isp_cmd_channel_u32 {
	uint32_t	channel;
	uint32_t	value;
};

struct isp_cmd_channel_u16 {
	uint32_t	channel;
	uint16_t	value;
	uint16_t	value2;
};

struct isp_cmd_channel_bias {
	uint32_t	channel;
	uint16_t	gain;
	uint16_t	pad;
	uint32_t	pad2;
};

struct isp_cmd_channel_u8x2 {
	uint32_t	channel;
	uint8_t		param1;
	uint8_t		param2;
	uint8_t		unknown0;
	uint8_t		unknown1;
};

struct dma_descriptor {
	uint32_t	addr0;
	uint32_t	addr1;
	uint32_t	addr2;
	uint32_t	field_c;
	uint32_t	field_10;
	uint32_t	field_14;
	uint32_t	count;
	uint32_t	pool;
	uint64_t	tag;
} __packed;

struct dma_descriptor_list {
	uint32_t		type;
	uint32_t		count;
	struct dma_descriptor	desc[4];
	uint8_t			unknown[216];
} __packed;

_Static_assert(sizeof(struct dma_descriptor_list) == 0x180,
    "dma descriptor list size");

#endif /* _DEV_FTCAM_FTCAM_REG_H_ */
