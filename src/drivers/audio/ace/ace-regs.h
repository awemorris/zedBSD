/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The register offsets and bit fields of the Intel ACE audio controller, of
 * its multiple-link capability, of the SoundWire link that hangs off it and
 * of the Cadence SoundWire manager inside that link.
 *
 * Every offset is counted from the start of the controller's first register
 * window unless a block says it is relative to another base.  A name that
 * ends in _SHIFT is a bit position, a name that ends in _MASK is the field
 * in place and a name that ends in _WIDTH is a field width in bits.  The
 * file holds constants only; it declares no function and no variable.
 */

#ifndef ACE_REGS_H
#define ACE_REGS_H

/*
 * The registers at the start of the controller's window.
 *
 * Values referenced: Linux 7.1 include/sound/hda_register.h (AZX_REG_GCAP,
 * AZX_GCAP_BSS, AZX_GCAP_ISS, AZX_GCAP_OSS, AZX_REG_GCTL, AZX_GCTL_RESET,
 * AZX_REG_WAKEEN, AZX_REG_STATESTS, AZX_REG_LLCH, AZX_REG_INTCTL,
 * AZX_REG_INTSTS, AZX_INT_CTRL_EN, AZX_INT_GLOBAL_EN, AZX_INT_ALL_STREAM).
 * The width of the status mask comes from the High Definition Audio
 * Specification 1.0a, where the state change status register has one bit
 * for each of fifteen codec addresses.
 */
#define ACE_REG_GCAP			0x00U
#define ACE_GCAP_BSS_SHIFT		3U
#define ACE_GCAP_BSS_MASK		0x00F8U
#define ACE_GCAP_ISS_SHIFT		8U
#define ACE_GCAP_ISS_MASK		0x0F00U
#define ACE_GCAP_OSS_SHIFT		12U
#define ACE_GCAP_OSS_MASK		0xF000U

/*
 * The most input streams, or output streams, the four-bit counts of the
 * capability register can express.
 */
enum ace_regs_limit {
	ACE_STREAMS_PER_DIRECTION_MAX = 15
};

#define ACE_REG_GCTL			0x08U
#define ACE_GCTL_CRST			0x00000001U

#define ACE_REG_WAKEEN			0x0CU
#define ACE_REG_STATESTS		0x0EU
#define ACE_STATESTS_MASK		0x7FFFU

#define ACE_REG_LLCH			0x14U

#define ACE_REG_INTCTL			0x20U
#define ACE_REG_INTSTS			0x24U
#define ACE_INT_STREAM_MASK		0x3FFFFFFFU
#define ACE_INT_CIE			0x40000000U
#define ACE_INT_GIE			0x80000000U
#define ACE_INTSTS_CIS			0x40000000U
#define ACE_INTSTS_GIS			0x80000000U

/*
 * The PCI configuration registers the controller needs beyond the standard
 * header.
 *
 * Values referenced: Linux 7.1 sound/hda/controllers/intel.c
 * (INTEL_HDA_CGCTL, INTEL_HDA_CGCTL_MISCBDCGE) and Linux 7.1
 * sound/soc/sof/intel/hda.c (the transfer class select update in
 * hda_dsp_probe).
 */
#define ACE_PCI_TCSEL			0x44U
#define ACE_PCI_TCSEL_MASK		0x07U
#define ACE_PCI_CGCTL			0x48U
#define ACE_PCI_CGCTL_MISCBDCGE		0x00000040U

/*
 * The header of a capability in the controller's list.
 *
 * Values referenced: Linux 7.1 include/sound/hda_register.h
 * (AZX_CAP_HDR_VER_OFF, AZX_CAP_HDR_ID_OFF, AZX_CAP_HDR_ID_MASK,
 * AZX_CAP_HDR_NXT_PTR_MASK, AZX_SPB_CAP_ID, AZX_GTS_CAP_ID, AZX_PP_CAP_ID,
 * AZX_ML_CAP_ID, AZX_DRSM_CAP_ID).
 */
#define ACE_CAP_VERSION_SHIFT		28U
#define ACE_CAP_ID_SHIFT		16U
#define ACE_CAP_ID_MASK			0x0FFFU
#define ACE_CAP_NEXT_MASK		0xFFFFU

#define ACE_CAP_ID_GTS			0x1U
#define ACE_CAP_ID_ML			0x2U
#define ACE_CAP_ID_PP			0x3U
#define ACE_CAP_ID_SPB			0x4U
#define ACE_CAP_ID_DRSM			0x5U

/*
 * The multiple-link capability: its header, the registers of one link and
 * the way the extended-link pointer is laid out.
 *
 * Values referenced: Linux 7.1 include/sound/hda_register.h (AZX_REG_ML_MLCH,
 * AZX_REG_ML_MLCD, AZX_ML_BASE, AZX_ML_INTERVAL, AZX_REG_ML_LCAP,
 * AZX_ML_HDA_LCAP_ALT, AZX_ML_HDA_LCAP_INTC, AZX_ML_HDA_LCAP_SLCOUNT,
 * AZX_REG_ML_LCTL, AZX_ML_LCTL_INTSTS, AZX_ML_LCTL_CPA, AZX_ML_LCTL_SPA,
 * AZX_ML_LCTL_INTEN, AZX_REG_ML_LOSIDV, AZX_REG_ML_LSDIID,
 * AZX_REG_ML_LSYNC, AZX_REG_ML_LSYNC_SYNCPU, AZX_REG_ML_LSYNC_SYNCPRD,
 * AZX_REG_ML_LEPTR, AZX_REG_ML_LEPTR_ID, AZX_REG_ML_LEPTR_ID_SDW,
 * AZX_REG_ML_LEPTR_ID_INTEL_SSP, AZX_REG_ML_LEPTR_ID_INTEL_DMIC,
 * AZX_REG_ML_LEPTR_ID_INTEL_UAOL, AZX_REG_ML_LEPTR_PTR).
 */
#define ACE_ML_REG_HEADER		0x00U
#define ACE_ML_REG_COUNT		0x04U
#define ACE_ML_LINK_BASE		0x40U
#define ACE_ML_LINK_STRIDE		0x40U

#define ACE_LINK_REG_LCAP		0x00U
#define ACE_LCAP_ALT			0x10000000U
#define ACE_LCAP_INTC			0x08000000U
#define ACE_LCAP_SLCOUNT_SHIFT		20U
#define ACE_LCAP_SLCOUNT_MASK		0x00700000U

#define ACE_LINK_REG_LCTL		0x04U
#define ACE_LCTL_INTSTS			0x80000000U
#define ACE_LCTL_CPA_SHIFT		23U
#define ACE_LCTL_SPA_SHIFT		16U
#define ACE_LCTL_INTEN			0x00000020U

#define ACE_LINK_REG_LOSIDV		0x08U
#define ACE_LINK_REG_LSDIID		0x0CU

#define ACE_LINK_REG_LSYNC		0x1CU
#define ACE_LSYNC_SYNCPU		0x00100000U
#define ACE_LSYNC_SYNCPRD_MASK		0x000FFFFFU

#define ACE_LINK_REG_LEPTR		0x20U
#define ACE_LEPTR_ID_SHIFT		24U
#define ACE_LEPTR_ID_MASK		0xFFU
#define ACE_LEPTR_PTR_MASK		0x000FFFFFU
#define ACE_LEPTR_ID_SDW		0x00U
#define ACE_LEPTR_ID_SSP		0xC0U
#define ACE_LEPTR_ID_DMIC		0xC1U
#define ACE_LEPTR_ID_UAOL		0xC2U

/*
 * The layout of a SoundWire link behind its extended-link pointer, and the
 * pointer value the driver is built for.
 *
 * Values referenced: Linux 7.1 include/linux/soundwire/sdw_intel.h
 * (SDW_LINK_BASE, SDW_SHIM2_GENERIC_BASE, SDW_IP_BASE, SDW_SHIM2_VS_BASE) and
 * Linux 7.1 sound/soc/sof/intel/hda-mlink.c (AZX_REG_SDW_INSTANCE_OFFSET,
 * AZX_REG_SDW_SHIM_OFFSET, AZX_REG_SDW_IP_OFFSET,
 * AZX_REG_SDW_VS_SHIM_OFFSET).
 */
#define ACE_SDW_LEPTR_EXPECTED		0x30000U
#define ACE_SDW_INSTANCE_STRIDE		0x8000U
#define ACE_SDW_SHIM_OFFSET		0x0000U
#define ACE_SDW_CDNS_OFFSET		0x0100U
#define ACE_SDW_CDNS_IP_OFFSET		0x4000U
#define ACE_SDW_VS_SHIM_OFFSET		0x6000U

/*
 * The registers of the SoundWire SHIM, which is generic to the link, and the
 * fields of its stream-to-PDI mapping.
 *
 * Values referenced: Linux 7.1 include/linux/soundwire/sdw_intel.h
 * (SDW_SHIM2_LECAP, SDW_SHIM2_PCMSCAP, SDW_SHIM2_PCMSCAP_ISS,
 * SDW_SHIM2_PCMSCAP_OSS, SDW_SHIM2_PCMSCAP_BSS, SDW_SHIM2_PCMSYCHC,
 * SDW_SHIM2_PCMSYCHM, SDW_SHIM2_PCMSYCHM_LCHAN, SDW_SHIM2_PCMSYCHM_HCHAN,
 * SDW_SHIM2_PCMSYCHM_STRM, SDW_SHIM2_PCMSYCHM_DIR).
 */
#define ACE_SHIM_REG_LECAP		0x00U
#define ACE_SHIM_REG_PCMSCAP		0x10U
#define ACE_SHIM_PCMSCAP_ISS_MASK	0x000FU
#define ACE_SHIM_PCMSCAP_OSS_SHIFT	4U
#define ACE_SHIM_PCMSCAP_OSS_MASK	0x00F0U
#define ACE_SHIM_PCMSCAP_BSS_SHIFT	8U
#define ACE_SHIM_PCMSCAP_BSS_MASK	0x1F00U

#define ACE_SHIM_PCMSYCHC(pdi)		(0x14U + 0x04U * (pdi))
#define ACE_SHIM_PCMSYCM(pdi)		(0x16U + 0x04U * (pdi))
#define ACE_PCMSYCM_LOW_SHIFT		0U
#define ACE_PCMSYCM_HIGH_SHIFT		4U
#define ACE_PCMSYCM_TAG_SHIFT		8U
#define ACE_PCMSYCM_TAG_MASK		0x3F00U
#define ACE_PCMSYCM_CAPTURE		0x8000U

/*
 * The registers of the vendor-specific SHIM, the clock source choice and the
 * activity-timing control with its fields.
 *
 * Values referenced: Linux 7.1 include/linux/soundwire/sdw_intel.h
 * (SDW_SHIM2_INTEL_VS_LVSCTL, SDW_SHIM2_INTEL_VS_LVSCTL_MLCS,
 * SDW_SHIM2_MLCS_XTAL_CLK, SDW_SHIM2_INTEL_VS_WAKEEN,
 * SDW_SHIM2_INTEL_VS_WAKESTS, SDW_SHIM2_INTEL_VS_IOCTL,
 * SDW_SHIM2_INTEL_VS_ACTMCTL, SDW_SHIM2_INTEL_VS_ACTMCTL_DACTQE,
 * SDW_SHIM2_INTEL_VS_ACTMCTL_DODS, SDW_SHIM2_INTEL_VS_ACTMCTL_DODSE,
 * SDW_SHIM2_INTEL_VS_ACTMCTL_DOAIS, SDW_SHIM2_INTEL_VS_ACTMCTL_DOAISE,
 * SDW_SHIM3_INTEL_VS_ACTMCTL_CLSS, SDW_SHIM3_INTEL_VS_ACTMCTL_CLDS,
 * SDW_SHIM3_INTEL_VS_ACTMCTL_DODSE2, SDW_SHIM3_INTEL_VS_ACTMCTL_DOAISE2,
 * SDW_SHIM3_INTEL_VS_ACTMCTL_CLDE).
 */
#define ACE_VS_REG_LVSCTL		0x04U
#define ACE_VS_LVSCTL_MLCS_SHIFT	27U
#define ACE_VS_LVSCTL_MLCS_MASK		0x38000000U
#define ACE_VS_MLCS_XTAL		0x0U

#define ACE_VS_REG_WAKEEN		0x08U
#define ACE_VS_REG_WAKESTS		0x0AU
#define ACE_VS_REG_IOCTL		0x0CU

#define ACE_VS_REG_ACTMCTL		0x0EU
#define ACE_ACTMCTL_DACTQE		0x0001U
#define ACE_ACTMCTL_DODS		0x0002U
#define ACE_ACTMCTL_DODSE		0x0004U
#define ACE_ACTMCTL_DOAIS_SHIFT		3U
#define ACE_ACTMCTL_DOAIS_MASK		0x0018U
#define ACE_ACTMCTL_DOAISE		0x0020U
#define ACE_ACTMCTL_CLSS		0x0040U
#define ACE_ACTMCTL_CLDS_SHIFT		7U
#define ACE_ACTMCTL_CLDS_MASK		0x0F80U
#define ACE_ACTMCTL_DODSE2_SHIFT	12U
#define ACE_ACTMCTL_DODSE2_MASK		0x3000U
#define ACE_ACTMCTL_DOAISE2		0x4000U
#define ACE_ACTMCTL_CLDE		0x8000U

/*
 * The stream descriptors: where the array starts, how far apart its
 * entries are, the registers in an entry, the fields of the control and
 * status registers, and the position register that sits in the
 * vendor-specific block.  The input streams come first in the array and the
 * output streams follow them, so the interrupt bit of a stream is its index
 * in the array.
 *
 * Values referenced: Linux 7.1 include/sound/hda_register.h
 * (AZX_REG_SD_CTL, AZX_REG_SD_STS, AZX_REG_SD_LPIB, AZX_REG_SD_CBL,
 * AZX_REG_SD_LVI, AZX_REG_SD_FIFOW, AZX_REG_SD_FIFOSIZE, AZX_REG_SD_FORMAT,
 * AZX_REG_SD_FIFOL, AZX_REG_SD_BDLPL, AZX_REG_SD_BDLPU, SD_CTL_STREAM_RESET,
 * SD_CTL_DMA_START, SD_CTL_STREAM_TAG_MASK, SD_CTL_STREAM_TAG_SHIFT,
 * SD_INT_DESC_ERR, SD_INT_FIFO_ERR, SD_INT_COMPLETE, SD_STS_FIFO_READY,
 * AZX_REG_VS_SDXDPIB_XBASE, AZX_REG_VS_SDXDPIB_XINTERVAL) and the
 * stream start 0x80 and stride 0x20 from the comment above the SDI0 enum
 * there.
 */
#define ACE_STREAM_BASE			0x80U
#define ACE_STREAM_STRIDE		0x20U
#define ACE_STREAM_REG(index, reg)					\
	(ACE_STREAM_BASE + ACE_STREAM_STRIDE * (index) + (reg))

#define ACE_SD_CTL			0x00U
#define ACE_SD_STS			0x03U
#define ACE_SD_LPIB			0x04U
#define ACE_SD_CBL			0x08U
#define ACE_SD_LVI			0x0CU
#define ACE_SD_FIFOW			0x0EU
#define ACE_SD_FIFOS			0x10U
#define ACE_SD_FMT			0x12U
#define ACE_SD_FIFOL			0x14U
#define ACE_SD_BDLPL			0x18U
#define ACE_SD_BDLPU			0x1CU

#define ACE_SD_CTL_SRST			0x00000001U
#define ACE_SD_CTL_RUN			0x00000002U
#define ACE_SD_CTL_TAG_SHIFT		20U
#define ACE_SD_CTL_TAG_MASK		0x00F00000U

#define ACE_SD_STS_BCIS			0x04U
#define ACE_SD_STS_FIFOE		0x08U
#define ACE_SD_STS_DESE			0x10U
#define ACE_SD_STS_FIFORDY		0x20U
#define ACE_SD_STS_EVENTS		0x1CU

#define ACE_STREAM_DPIB_BASE		0x1084U
#define ACE_STREAM_DPIB_STRIDE		0x20U
#define ACE_STREAM_DPIB(index)						\
	(ACE_STREAM_DPIB_BASE + ACE_STREAM_DPIB_STRIDE * (index))

/*
 * The registers of the Cadence manager that live in the base space, the
 * space that starts at the manager's window.  Their names begin
 * SDW_CDNS_B_; the registers of the other space begin SDW_CDNS_IP_.
 *
 * Values referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (CDNS_MCP_CONFIG, CDNS_MCP_CONFIG_BUS_REL, CDNS_MCP_CONTROL,
 * CDNS_MCP_CONTROL_CMD_RST, CDNS_MCP_CONTROL_SOFT_RST,
 * CDNS_MCP_CONTROL_HW_RST, CDNS_MCP_CONTROL_CLK_STOP_CLR,
 * CDNS_MCP_FRAME_SHAPE, CDNS_MCP_FRAME_SHAPE_INIT,
 * CDNS_MCP_FRAME_SHAPE_COL_MASK, CDNS_MCP_FRAME_SHAPE_ROW_MASK,
 * CDNS_MCP_CONFIG_UPDATE, CDNS_MCP_CONFIG_UPDATE_BIT, CDNS_MCP_SSP_CTRL0,
 * CDNS_MCP_SSP_CTRL1, CDNS_MCP_CLK_CTRL0, CDNS_MCP_CLK_CTRL1,
 * CDNS_MCP_CLK_MCLKD_MASK, CDNS_MCP_STAT, CDNS_MCP_STAT_ACTIVE_BANK,
 * CDNS_MCP_STAT_CLK_STOP, CDNS_MCP_INTSTAT, CDNS_MCP_INTMASK,
 * CDNS_MCP_INT_IRQ, CDNS_MCP_INT_SLAVE_MASK, CDNS_MCP_INT_DPINT,
 * CDNS_MCP_INT_CTRL_CLASH, CDNS_MCP_INT_DATA_CLASH, CDNS_MCP_INT_PARITY,
 * CDNS_MCP_INT_CMD_ERR, CDNS_MCP_INT_RX_WL, CDNS_MCP_SLAVE_STAT,
 * CDNS_MCP_SLAVE_STAT_MASK, CDNS_MCP_SLAVE_INTSTAT0,
 * CDNS_MCP_SLAVE_INTSTAT1, CDNS_MCP_SLAVE_INTSTAT_NPRESENT,
 * CDNS_MCP_SLAVE_INTSTAT_ATTACHED, CDNS_MCP_SLAVE_INTSTAT_ALERT,
 * CDNS_MCP_SLAVE_INTSTAT_RESERVED, CDNS_MCP_SLAVE_INTMASK0,
 * CDNS_MCP_SLAVE_INTMASK1, CDNS_MCP_FIFOLEVEL, CDNS_MCP_FIFOSTAT,
 * CDNS_MCP_RX_FIFO_AVAIL, CDNS_MCP_CMD_LEN).
 */
#define SDW_CDNS_B_CONFIG		0x00U
#define SDW_CDNS_B_CONFIG_BUS_REL	0x00000040U

#define SDW_CDNS_B_CONTROL		0x04U
#define SDW_CDNS_B_CONTROL_CMD_RST	0x00000080U
#define SDW_CDNS_B_CONTROL_SOFT_RST	0x00000040U
#define SDW_CDNS_B_CONTROL_HW_RST	0x00000010U
#define SDW_CDNS_B_CONTROL_CLK_STOP_CLR	0x00000004U

#define SDW_CDNS_B_FRAME_SHAPE		0x10U
#define SDW_CDNS_B_FRAME_SHAPE_INIT	0x14U
#define SDW_CDNS_FRAME_COL_MASK		0x07U
#define SDW_CDNS_FRAME_ROW_SHIFT	3U
#define SDW_CDNS_FRAME_ROW_MASK		0xF8U

#define SDW_CDNS_B_CONFIG_UPDATE	0x18U
#define SDW_CDNS_CONFIG_UPDATE_GO	0x00000001U

#define SDW_CDNS_B_SSP_CTRL0		0x20U
#define SDW_CDNS_B_SSP_CTRL1		0x28U
#define SDW_CDNS_B_CLK_CTRL0		0x30U
#define SDW_CDNS_B_CLK_CTRL1		0x38U
#define SDW_CDNS_CLK_MCLKD_MASK		0x000000FFU

#define SDW_CDNS_B_STAT			0x40U
#define SDW_CDNS_STAT_ACTIVE_BANK	0x00100000U
#define SDW_CDNS_STAT_CLK_STOP		0x00010000U

#define SDW_CDNS_B_INTSTAT		0x44U
#define SDW_CDNS_B_INTMASK		0x48U
#define SDW_CDNS_INT_IRQ		0x80000000U
#define SDW_CDNS_INT_SLAVE_MASK		0x0000F000U
#define SDW_CDNS_INT_DPINT		0x00000800U
#define SDW_CDNS_INT_CTRL_CLASH		0x00000400U
#define SDW_CDNS_INT_DATA_CLASH		0x00000200U
#define SDW_CDNS_INT_PARITY		0x00000100U
#define SDW_CDNS_INT_CMD_ERR		0x00000080U
#define SDW_CDNS_INT_RX_WL		0x00000004U

#define SDW_CDNS_B_SLAVE_STAT		0x50U
#define SDW_CDNS_SLAVE_STAT_MASK	0x3U
#define SDW_CDNS_B_SLAVE_INTSTAT0	0x54U
#define SDW_CDNS_B_SLAVE_INTSTAT1	0x58U
#define SDW_CDNS_B_SLAVE_INTMASK0	0x5CU
#define SDW_CDNS_B_SLAVE_INTMASK1	0x60U
#define SDW_CDNS_SLAVE_INT_NPRESENT	0x1U
#define SDW_CDNS_SLAVE_INT_ATTACHED	0x2U
#define SDW_CDNS_SLAVE_INT_ALERT	0x4U
#define SDW_CDNS_SLAVE_INT_RESERVED	0x8U
#define SDW_CDNS_SLAVE_INT_BITS		4U

#define SDW_CDNS_B_FIFOLEVEL		0x78U
#define SDW_CDNS_B_FIFOSTAT		0x7CU
#define SDW_CDNS_FIFOSTAT_AVAIL_MASK	0x0000003FU

/*
 * The data port registers of the Cadence manager in the base space: the
 * block of one port and, in it, the registers of each of the two banks, the
 * port control, the PDI configuration and the fields of each.
 *
 * Values referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (CDNS_DP_SIZE, CDNS_DPN_B0_CONFIG, CDNS_DPN_B0_CH_EN,
 * CDNS_DPN_B0_SAMPLE_CTRL, CDNS_DPN_B0_OFFSET_CTRL, CDNS_DPN_B0_HCTRL,
 * CDNS_DPN_B1_CONFIG, CDNS_DPN_B1_CH_EN, CDNS_DPN_B1_SAMPLE_CTRL,
 * CDNS_DPN_B1_OFFSET_CTRL, CDNS_DPN_B1_HCTRL, CDNS_DPN_CONFIG_BPM,
 * CDNS_DPN_CONFIG_BGC, CDNS_DPN_CONFIG_WL, CDNS_DPN_CONFIG_PORT_DAT,
 * CDNS_DPN_CONFIG_PORT_FLOW, CDNS_DPN_HCTRL_HSTOP, CDNS_DPN_HCTRL_HSTART,
 * CDNS_PORTCTRL, CDNS_PORTCTRL_DIRN, CDNS_PORTCTRL_BULK_ENABLE,
 * CDNS_PDI_CONFIG, CDNS_PDI_CONFIG_SOFT_RESET, CDNS_PDI_CONFIG_CHANNEL,
 * CDNS_PDI_CONFIG_PORT).
 */
#define SDW_CDNS_DP_STRIDE		0x80U
#define SDW_CDNS_B_DP_CONFIG(port, bank)				\
	(0x100U + 0x18U * (bank) + SDW_CDNS_DP_STRIDE * (port))
#define SDW_CDNS_B_DP_CH_EN(port, bank)					\
	(0x104U + 0x18U * (bank) + SDW_CDNS_DP_STRIDE * (port))
#define SDW_CDNS_B_DP_SAMPLE_CTRL(port, bank)				\
	(0x108U + 0x18U * (bank) + SDW_CDNS_DP_STRIDE * (port))
#define SDW_CDNS_B_DP_OFFSET_CTRL(port, bank)				\
	(0x10CU + 0x18U * (bank) + SDW_CDNS_DP_STRIDE * (port))
#define SDW_CDNS_B_DP_HCTRL(port, bank)					\
	(0x110U + 0x18U * (bank) + SDW_CDNS_DP_STRIDE * (port))

#define SDW_CDNS_DP_CONFIG_FLOW_MASK	0x00000003U
#define SDW_CDNS_DP_CONFIG_DAT_SHIFT	2U
#define SDW_CDNS_DP_CONFIG_DAT_MASK	0x0000000CU
#define SDW_CDNS_DP_CONFIG_WL_SHIFT	8U
#define SDW_CDNS_DP_CONFIG_WL_MASK	0x00001F00U
#define SDW_CDNS_DP_CONFIG_BGC_SHIFT	16U
#define SDW_CDNS_DP_CONFIG_BGC_MASK	0x00030000U
#define SDW_CDNS_DP_CONFIG_BPM		0x00040000U
#define SDW_CDNS_DP_SAMPLE_INTERVAL_MASK 0x0000FFFFU
#define SDW_CDNS_DP_OFFSET1_MASK	0x000000FFU
#define SDW_CDNS_DP_OFFSET2_SHIFT	8U
#define SDW_CDNS_DP_OFFSET2_MASK	0x0000FF00U
#define SDW_CDNS_DP_HCTRL_STOP_MASK	0x0000000FU
#define SDW_CDNS_DP_HCTRL_START_SHIFT	4U
#define SDW_CDNS_DP_HCTRL_START_MASK	0x000000F0U

#define SDW_CDNS_B_PORTCTRL(port)					\
	(0x130U + SDW_CDNS_DP_STRIDE * (port))
#define SDW_CDNS_PORTCTRL_DIRN		0x00000080U
#define SDW_CDNS_PORTCTRL_BULK		0x00010000U

#define SDW_CDNS_B_PDI_CONFIG(pdi)	(0x1100U + 0x10U * (pdi))
#define SDW_CDNS_PDI_SOFT_RESET		0x01000000U
#define SDW_CDNS_PDI_CHANNEL_SHIFT	8U
#define SDW_CDNS_PDI_CHANNEL_MASK	0x0000FF00U
#define SDW_CDNS_PDI_PORT_MASK		0x0000001FU

/*
 * The registers of the Cadence manager that live in the IP space, the space
 * that starts SDW_CDNS_IP_BASE bytes after the manager's window, and the
 * command and response FIFO that is in that space.  Their names begin
 * SDW_CDNS_IP_.
 *
 * Values referenced: Linux 7.1 drivers/soundwire/cadence_master.c
 * (CDNS_IP_MCP_CONFIG, CDNS_IP_MCP_CONFIG_MMASTER,
 * CDNS_IP_MCP_CONFIG_SNIFFER, CDNS_IP_MCP_CONFIG_CMD,
 * CDNS_IP_MCP_CONFIG_OP, CDNS_IP_MCP_CONTROL, CDNS_IP_MCP_CONTROL_SW_RST,
 * CDNS_IP_MCP_CONTROL_CMD_ACCEPT, CDNS_IP_MCP_CONTROL_BLOCK_WAKEUP,
 * CDNS_IP_MCP_CMDCTRL, CDNS_IP_MCP_CMD_BASE, CDNS_IP_MCP_RESP_BASE,
 * CDNS_MCP_CMD_LEN, CDNS_MCP_CMD_WORD_LEN) and Linux 7.1
 * drivers/soundwire/cadence_master.h (SDW_CADENCE_MCP_IP_OFFSET).
 */
#define SDW_CDNS_IP_BASE		0x4000U

#define SDW_CDNS_IP_CONFIG		0x00U
#define SDW_CDNS_IP_CONFIG_MMASTER	0x00000080U
#define SDW_CDNS_IP_CONFIG_SNIFFER	0x00000020U
#define SDW_CDNS_IP_CONFIG_CMD		0x00000008U
#define SDW_CDNS_IP_CONFIG_OP_MASK	0x00000007U

#define SDW_CDNS_IP_CONTROL		0x04U
#define SDW_CDNS_IP_CONTROL_SW_RST	0x00000020U
#define SDW_CDNS_IP_CONTROL_CMD_ACCEPT	0x00000002U
#define SDW_CDNS_IP_CONTROL_BLOCK_WAKE	0x00000001U

#define SDW_CDNS_IP_CMDCTRL		0x08U

#define SDW_CDNS_IP_FIFO(word)		(0x80U + 0x04U * (word))
#define SDW_CDNS_FIFO_WORDS		8U

/*
 * The registers of a SoundWire peripheral that the bus layer itself uses,
 * and the limits of the peripheral's address space.  Their names begin
 * SDW_PR_.
 *
 * Values referenced: Linux 7.1 include/linux/soundwire/sdw_registers.h
 * (SDW_SCP_INT1, SDW_SCP_INTMASK1, SDW_SCP_INT1_PARITY,
 * SDW_SCP_INT1_BUS_CLASH, SDW_SCP_INT1_IMPL_DEF, SDW_SCP_DEVNUMBER,
 * SDW_SCP_ADDRPAGE1, SDW_SCP_ADDRPAGE2, SDW_SCP_BUS_CLOCK_BASE,
 * SDW_SCP_BASE_CLOCK_19200000_HZ, SDW_SCP_BASE_CLOCK_24000000_HZ,
 * SDW_SCP_BASE_CLOCK_24576000_HZ, SDW_SCP_BASE_CLOCK_22579200_HZ,
 * SDW_SCP_BASE_CLOCK_32000000_HZ, SDW_SCP_DEVID_0, SDW_SCP_BUSCLOCK_SCALE_B0,
 * SDW_SCP_BUSCLOCK_SCALE_B1, SDW_REG_NO_PAGE, SDW_REG_MAX) and Linux 7.1
 * drivers/soundwire/bus.c (sdw_slave_get_scale_index).
 */
#define SDW_PR_INT1			0x40U
#define SDW_PR_INT1_PARITY		0x01U
#define SDW_PR_INT1_BUS_CLASH		0x02U
#define SDW_PR_INT1_IMPL_DEF		0x04U
#define SDW_PR_INTMASK1			0x41U
#define SDW_PR_DEVNUMBER		0x46U
#define SDW_PR_ADDRPAGE1		0x48U
#define SDW_PR_ADDRPAGE2		0x49U
#define SDW_PR_CLOCK_BASE		0x4DU
#define SDW_PR_CLOCK_BASE_19200K	0x01U
#define SDW_PR_CLOCK_BASE_24000K	0x02U
#define SDW_PR_CLOCK_BASE_24576K	0x03U
#define SDW_PR_CLOCK_BASE_22579K	0x04U
#define SDW_PR_CLOCK_BASE_32000K	0x05U
#define SDW_PR_DEVID_0			0x50U
#define SDW_PR_DEVID_BYTES		6U
#define SDW_PR_FRAMECTRL_B0		0x60U
#define SDW_PR_FRAMECTRL_B1		0x70U
#define SDW_PR_CLOCK_SCALE_B0		0x62U
#define SDW_PR_CLOCK_SCALE_B1		0x72U
#define SDW_PR_SCALE_INDEX_MAX		6U
#define SDW_PR_ADDRESS_UNPAGED_END	0x00008000U
#define SDW_PR_ADDRESS_END		0x48000000U

#endif
