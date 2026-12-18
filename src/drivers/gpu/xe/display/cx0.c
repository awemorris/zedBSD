/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The C10 and C20 PHYs of displays 14 and 20 (see cx0.h).
 *
 * On display 20 every port's PHY registers sit in the PICA, one 0x200
 * block per port: the Type-C ports first, then A and B after them.  On
 * display 14 ports A and B keep their registers apart, at 0x64000 and
 * 0x64100.  A block holds the port's buffer controls, its AUX channel, the message
 * bus of each PHY lane, the message bus timers and the clock control.
 *
 * A message bus transaction waits for the lane's bus to be idle, writes
 * the command (read, or write committed or not, with the address and the
 * data), and for a read or a committed write waits for the PHY's answer;
 * the answer's ready flag is cleared, and the bus is reset after every
 * transaction so it is in a known state for the next.  A transaction
 * that fails is tried three times.
 *
 * The PLL settings come from the tables of cx0-tables.h, except a C20
 * HDMI clock, which is worked out.  The spread spectrum of the C10 tables
 * is not used.
 */

#include "cx0.h"
#include "cx0-tables.h"
#include "dp.h"
#include "ports.h"
#include "power-well.h"
#include "../platform.h"
#include <kern/kcrt.h>

#include <kern/clock.h>
#include <kern/klog.h>
#include <kern/sched.h>

#include <uapi/errno.h>

/*
 * A port's register block in the PICA on display 20: the Type-C ports
 * keep their DDI index, A and B come after TC4, and the blocks are 0x200
 * apart from TC1's at 0x16f200.  Within a block: the three buffer
 * controls, each PHY lane's message bus control and status, the message
 * bus timers and the clock control.  The DDI clock frequency register is
 * in the DDI's own block, 0x100 apart.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h (__xe2lpd_port_idx(),
 * _XELPDP_PORT_BUF_CTL1_LN0_USBC1, _XELPDP_PORT_BUF_CTL1_LN0_USBC2,
 * _XELPDP_PORT_BUF_CTL2(), _XELPDP_PORT_BUF_CTL3(),
 * _XELPDP_PORT_M2P_MSGBUS_CTL_LN0_USBC1, _XELPDP_PORT_P2M_MSGBUS_STATUS(),
 * _XELPDP_PORT_MSGBUS_TIMER_LN0_USBC1, _XELPDP_PORT_CLOCK_CTL_USBC1,
 * _DDI_CLK_VALFREQ_A, _DDI_CLK_VALFREQ_B).
 */
#define XE_CX0_BLOCK_TC1		0x16f200U
#define XE_CX0_BLOCK_STRIDE		0x200U
#define XE_CX0_INDEX_A			7U
#define XE_CX0_BUF_CTL1			0x00U
#define XE_CX0_BUF_CTL2			0x04U
#define XE_CX0_BUF_CTL3			0x08U
#define XE_CX0_M2P			0x40U
#define XE_CX0_P2M			0x48U
#define XE_CX0_TIMER			0x58U
#define XE_CX0_CLOCK			0x60U
#define XE_CX0_VALFREQ			0x64030U
#define XE_CX0_VALFREQ_STRIDE		0x100U

/*
 * Ports A and B's register blocks on a display with XE_DISPLAY_LEGACY_AB
 * (display 14): 0x100 apart from 0x64000, each with the three buffer
 * controls, the message bus control, status and timer, and the clock
 * control at offsets of their own.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h
 * lines 35 to 190 (_XELPDP_PORT_BUF_CTL1_LN0_A, _XELPDP_PORT_M2P_MSGBUS_CTL_LN0_A,
 * _XELPDP_PORT_MSGBUS_TIMER_LN0_A, _XELPDP_PORT_CLOCK_CTL_A and their B
 * counterparts).
 */
#define XE_CX0_LEGACY_A			0x64000U
#define XE_CX0_LEGACY_STRIDE		0x100U
#define XE_CX0_LEGACY_BUF_CTL1		0x04U
#define XE_CX0_LEGACY_BUF_CTL2		0x08U
#define XE_CX0_LEGACY_BUF_CTL3		0x0cU
#define XE_CX0_LEGACY_M2P		0x40U
#define XE_CX0_LEGACY_P2M		0x48U
#define XE_CX0_LEGACY_TIMER		0xd8U
#define XE_CX0_LEGACY_CLOCK		0xe0U

/*
 * The message bus: the command's pending flag, type (1 write
 * uncommitted, 2 write committed, 3 read in bits 30:27), data (bits
 * 23:16), reset and address (bits 11:0); the answer's ready flag, type
 * (4 read acknowledged, 5 write acknowledged), data and error; the
 * timer's timed-out flag and its value 0xa000 in bits 23:0.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h
 * (XELPDP_PORT_M2P_TRANSACTION_PENDING, XELPDP_PORT_M2P_COMMAND_TYPE_MASK,
 * XELPDP_PORT_M2P_COMMAND_WRITE_UNCOMMITTED,
 * XELPDP_PORT_M2P_COMMAND_WRITE_COMMITTED, XELPDP_PORT_M2P_COMMAND_READ,
 * XELPDP_PORT_M2P_DATA_MASK, XELPDP_PORT_M2P_TRANSACTION_RESET,
 * XELPDP_PORT_M2P_ADDRESS_MASK, XELPDP_PORT_P2M_RESPONSE_READY,
 * XELPDP_PORT_P2M_COMMAND_TYPE_MASK, XELPDP_PORT_P2M_COMMAND_READ_ACK,
 * XELPDP_PORT_P2M_COMMAND_WRITE_ACK, XELPDP_PORT_P2M_DATA_MASK,
 * XELPDP_PORT_P2M_ERROR_SET, XELPDP_PORT_MSGBUS_TIMER_TIMED_OUT,
 * XELPDP_PORT_MSGBUS_TIMER_VAL_MASK, XELPDP_PORT_MSGBUS_TIMER_VAL).
 */
#define XE_CX0_M2P_PENDING		0x80000000U
#define XE_CX0_M2P_WRITE		0x08000000U
#define XE_CX0_M2P_WRITE_COMMITTED	0x10000000U
#define XE_CX0_M2P_READ			0x18000000U
#define XE_CX0_M2P_DATA_SHIFT		16U
#define XE_CX0_M2P_RESET		0x00008000U
#define XE_CX0_M2P_ADDRESS_MASK		0x00000fffU
#define XE_CX0_P2M_READY		0x80000000U
#define XE_CX0_P2M_TYPE_MASK		0x78000000U
#define XE_CX0_P2M_TYPE_SHIFT		27U
#define XE_CX0_P2M_READ_ACK		4U
#define XE_CX0_P2M_WRITE_ACK		5U
#define XE_CX0_P2M_DATA_SHIFT		16U
#define XE_CX0_P2M_ERROR		0x00008000U
#define XE_CX0_TIMER_MASK		0x00ffffffU
#define XE_CX0_TIMER_VALUE		0x0000a000U

/*
 * The buffer controls: the PHY ready after the SoC reset and the lane
 * reversal in the first; each PHY lane's pipe reset, current status,
 * power-down update and new power-down state, and the ready state, in
 * the second; the PLL lane staggering and the active state in the third;
 * the power-down states (P0 active, P2 ready and reset, P2PG and P4PG
 * disabled).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h
 * (XELPDP_PORT_BUF_SOC_PHY_READY, XELPDP_PORT_REVERSAL,
 * XELPDP_LANE_PIPE_RESET(), XELPDP_LANE_PHY_CURRENT_STATUS(),
 * XELPDP_LANE_POWERDOWN_UPDATE(), XELPDP_LANE_POWERDOWN_NEW_STATE(),
 * XELPDP_POWER_STATE_READY_MASK, XELPDP_PLL_LANE_STAGGERING_DELAY_MASK,
 * XELPDP_POWER_STATE_ACTIVE_MASK, CX0_P0_STATE_ACTIVE,
 * CX0_P2_STATE_READY, CX0_P2_STATE_RESET, CX0_P2PG_STATE_DISABLE,
 * CX0_P4PG_STATE_DISABLE).
 */
#define XE_CX0_SOC_READY		0x01000000U
#define XE_CX0_REVERSAL			0x00010000U
#define XE_CX0_PIPE_RESET_LANE0		0x80000000U
#define XE_CX0_PIPE_RESET_LANE1		0x40000000U
#define XE_CX0_STATUS_LANE0		0x20000000U
#define XE_CX0_STATUS_LANE1		0x10000000U
#define XE_CX0_UPDATE_LANE0		0x02000000U
#define XE_CX0_UPDATE_LANE1		0x01000000U
#define XE_CX0_NEW_STATE_LANE0_SHIFT	20U
#define XE_CX0_NEW_STATE_LANE1_SHIFT	16U
#define XE_CX0_NEW_STATE_MASK		0xfU
#define XE_CX0_READY_STATE_MASK		0x000000f0U
#define XE_CX0_READY_STATE_SHIFT	4U
#define XE_CX0_STAGGER_MASK		0x0000ff00U
#define XE_CX0_ACTIVE_STATE_MASK	0x0000000fU
#define XE_CX0_STATE_ACTIVE		0x0U
#define XE_CX0_STATE_READY		0x2U
#define XE_CX0_STATE_RESET		0x2U
#define XE_CX0_STATE_P2PG_OFF		0x9U
#define XE_CX0_STATE_P4PG_OFF		0xcU

/*
 * The clock control: each PHY lane's PLL request and acknowledgment and
 * reference clock request and acknowledgment (four bits a lane from bit
 * 31 down), the DDI clock selection (bits 15:12, 8 the PHY's maximum
 * PCLK), the forward clock ungate, the lane 1 clock selection and the two
 * PLLs' spread spectrum.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h
 * (XELPDP_LANE_PCLK_PLL_REQUEST(), XELPDP_LANE_PCLK_PLL_ACK(),
 * XELPDP_LANE_PCLK_REFCLK_REQUEST(), XELPDP_LANE_PCLK_REFCLK_ACK(),
 * _XELPDP_DDI_CLOCK_SELECT_MASK, XELPDP_DDI_CLOCK_SELECT_MAXPCLK,
 * XELPDP_FORWARD_CLOCK_UNGATE, XELPDP_LANE1_PHY_CLOCK_SELECT,
 * XELPDP_SSC_ENABLE_PLLA, XELPDP_SSC_ENABLE_PLLB).
 */
#define XE_CX0_PLL_REQUEST_LANE0	0x80000000U
#define XE_CX0_PLL_ACK_LANE0		0x40000000U
#define XE_CX0_REFCLK_REQUEST_LANE0	0x20000000U
#define XE_CX0_REFCLK_ACK_LANE0		0x10000000U
#define XE_CX0_LANE_CLOCK_SHIFT		4U
#define XE_CX0_CLOCK_SELECT_MASK	0x0000f000U
#define XE_CX0_CLOCK_SELECT_MAXPCLK	0x00008000U
#define XE_CX0_FORWARD_UNGATE		0x00000400U
#define XE_CX0_LANE1_CLOCK		0x00000100U
#define XE_CX0_SSC_PLLA			0x00000002U
#define XE_CX0_SSC_PLLB			0x00000001U
#define XE_CX0_UHBR10_KHZ		1000000U
#define XE_CX0_UHBR20_KHZ		2000000U

/*
 * The waits, in microseconds: the message bus (its slow wait, 1 ms), the
 * PLL's lock and unlock, the PHY ready after the SoC reset, the lanes'
 * reset start, a power-down update, the reset end (15 ms) and the
 * reference clock.
 *
 * Values referenced: Linux 7.2
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h lines 77 to 84
 * (XELPDP_MSGBUS_TIMEOUT_MS, XELPDP_PCLK_PLL_ENABLE_TIMEOUT_US,
 * XELPDP_PCLK_PLL_DISABLE_TIMEOUT_US, XELPDP_PORT_BUF_SOC_READY_TIMEOUT_US,
 * XELPDP_PORT_RESET_START_TIMEOUT_US,
 * XELPDP_PORT_POWERDOWN_UPDATE_TIMEOUT_MS, XELPDP_PORT_RESET_END_TIMEOUT_MS,
 * XELPDP_REFCLK_ENABLE_TIMEOUT_US).
 */
#define XE_CX0_BUS_US			1000U
#define XE_CX0_PLL_ON_US		3200U
#define XE_CX0_PLL_OFF_US		20U
#define XE_CX0_SOC_READY_US		100U
#define XE_CX0_RESET_START_US		10U
#define XE_CX0_UPDATE_US		2000U
#define XE_CX0_RESET_END_US		15000U
#define XE_CX0_REFCLK_US		10U

/* How often a message bus transaction is tried. */
#define XE_CX0_BUS_TRIES		3U

/*
 * The PHY registers of the C10: the PLL, common and transmitter vendor
 * registers, the vendor control (message bus access, master lane, update
 * configuration), the custom width (8/10 bits 0), the overrides' enable
 * (transmitters 1 and 2), the per-transmitter swing and emphasis
 * overrides (0x10 apart, a 6-bit level each), the common register 3's TX
 * voltage boost (bits 7:5) and the transmitter register 1's termination
 * (bits 7:5).  Of the PIPE registers: a transmitter's control 2 with its
 * disable (bit 6).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h (PHY_C10_VDR_PLL(),
 * PHY_C10_VDR_CMN(), PHY_C10_VDR_TX(), PHY_C10_VDR_CONTROL(),
 * C10_VDR_CTRL_MSGBUS_ACCESS, C10_VDR_CTRL_MASTER_LANE,
 * C10_VDR_CTRL_UPDATE_CFG, PHY_C10_VDR_CUSTOM_WIDTH,
 * C10_VDR_CUSTOM_WIDTH_MASK, PHY_C10_VDR_OVRD, PHY_C10_VDR_OVRD_TX1,
 * PHY_C10_VDR_OVRD_TX2, PHY_C10_VDR_PRE_OVRD_TX1, C10_PHY_OVRD_LEVEL_MASK,
 * PHY_CX0_VDROVRD_CTL(), C10_CMN3_TXVBOOST_MASK, C10_TX1_TERMCTL_MASK,
 * PHY_CX0_TX_CONTROL(), CONTROL2_DISABLE_SINGLE_TX).
 */
#define XE_C10_PLL			0xc00U
#define XE_C10_CMN			0xc20U
#define XE_C10_TX			0xc30U
#define XE_C10_CONTROL			0xc70U
#define XE_C10_CONTROL_BUS		0x04U
#define XE_C10_CONTROL_MASTER		0x02U
#define XE_C10_CONTROL_UPDATE		0x01U
#define XE_CX0_CUSTOM_WIDTH		0xd02U
#define XE_CX0_CUSTOM_WIDTH_MASK	0x03U
#define XE_CX0_OVERRIDE			0xd71U
#define XE_CX0_OVERRIDE_TX1		0x01U
#define XE_CX0_OVERRIDE_TX2		0x04U
#define XE_CX0_LEVEL_OVERRIDE		0xd80U
#define XE_CX0_LEVEL_STRIDE		0x10U
#define XE_CX0_LEVEL_MASK		0x3fU
#define XE_C10_BOOST_MASK		0xe0U
#define XE_C10_TERM_MASK		0xe0U
#define XE_C10_FIELD_SHIFT		5U
#define XE_CX0_TX_CONTROL		0x400U
#define XE_CX0_TX_CONTROL_STRIDE	0x200U
#define XE_CX0_TX_DISABLE		0x40U

/*
 * The PHY registers of the C20: the SRAM's write and read address and
 * data (low and high bytes), the custom SerDes rate (the context in bit
 * 0, the DisplayPort rate in bits 4:1, DisplayPort in bit 6, HDMI FRL in
 * bit 7) and the HDMI rate; the SRAM addresses of the transmitter,
 * common, MPLLA and MPLLB configurations of contexts A and B (a word's
 * index subtracted); the MPLLB selection (bit 7 of the first transmitter
 * word); the lane 0 MPLLB calibration banks a legacy port clears on a
 * protocol switch.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h (PHY_C20_WR_ADDRESS_L,
 * PHY_C20_WR_ADDRESS_H, PHY_C20_WR_DATA_L, PHY_C20_WR_DATA_H,
 * PHY_C20_RD_ADDRESS_L, PHY_C20_RD_ADDRESS_H, PHY_C20_RD_DATA_L,
 * PHY_C20_RD_DATA_H, PHY_C20_VDR_CUSTOM_SERDES_RATE, PHY_C20_VDR_HDMI_RATE,
 * PHY_C20_CONTEXT_TOGGLE, PHY_C20_CUSTOM_SERDES_MASK, _MTL_C20_A_TX_CNTX_CFG,
 * _MTL_C20_B_TX_CNTX_CFG, _MTL_C20_A_CMN_CNTX_CFG, _MTL_C20_B_CMN_CNTX_CFG,
 * _MTL_C20_A_MPLLA_CFG, _MTL_C20_B_MPLLA_CFG, _MTL_C20_A_MPLLB_CFG,
 * _MTL_C20_B_MPLLB_CFG, C20_PHY_USE_MPLLB,
 * RAWLANEAONX_DIG_TX_MPLLB_CAL_DONE_BANK()) and intel_cx0_phy.c
 * (intel_c20_pll_program(): bit 6 for DisplayPort, bit 7 for FRL).
 */
#define XE_C20_WRITE_ADDRESS_L		0xc02U
#define XE_C20_WRITE_ADDRESS_H		0xc03U
#define XE_C20_WRITE_DATA_L		0xc04U
#define XE_C20_WRITE_DATA_H		0xc05U
#define XE_C20_READ_ADDRESS_L		0xc06U
#define XE_C20_READ_ADDRESS_H		0xc07U
#define XE_C20_READ_DATA_L		0xc08U
#define XE_C20_READ_DATA_H		0xc09U
#define XE_C20_SERDES			0xd00U
#define XE_C20_SERDES_CONTEXT		0x01U
#define XE_C20_SERDES_RATE_MASK		0x1eU
#define XE_C20_SERDES_RATE_SHIFT	1U
#define XE_C20_SERDES_DP		0x40U
#define XE_C20_SERDES_FRL		0x80U
#define XE_C20_HDMI_RATE		0xd01U
#define XE_C20_A_TX			0xcf2eU
#define XE_C20_B_TX			0xcf2aU
#define XE_C20_A_CMN			0xcdaaU
#define XE_C20_B_CMN			0xcda5U
#define XE_C20_A_MPLLA			0xccf0U
#define XE_C20_B_MPLLA			0xcce5U
#define XE_C20_A_MPLLB			0xcb5aU
#define XE_C20_B_MPLLB			0xcb4eU
#define XE_C20_USE_MPLLB		0x0080U
#define XE_C20_CAL_DONE_BANK		0x303dU
#define XE_C20_CAL_BANKS		4U
#define XE_C20_MPLLA_WORDS		10U
#define XE_C20_MPLLB_WORDS		11U

/*
 * The C20 DisplayPort SerDes rate codes: RBR 0, HBR 1, HBR2 2, HBR3 3.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_c20_get_dp_rate()).
 */
#define XE_C20_RATE_RBR			0U
#define XE_C20_RATE_HBR			1U
#define XE_C20_RATE_HBR2		2U
#define XE_C20_RATE_HBR3		3U

/*
 * The C20 HDMI TMDS settings worked out for a clock: the reference clock,
 * the bounds of the transmitter clock divider and the VCO shift, the VCO
 * bands, the fractional denominator; the fields of the MPLLB words (the
 * transmitter clock divider in bits 15:13, the multiplier in bits 11:0,
 * the calibration DAC code 31 in bits 14:10, the word clock divider bit
 * 8, the divider multiplier in bits 7:0, the VCO band in bits 15:14, the
 * charge pump's proportional 20 in bits 13:7 and integral 6 in bits 6:0,
 * V2I 2 in bits 15:14, the gain-scaled proportional 30 and integral 28,
 * the fractional enable bit 13, up spread bit 9, the HDMI divider 1 in
 * bits 2:0); the transmitter words (display 20's TX_MISC 5, DCC range 8,
 * DCC bypass, termination 4; drv_xe_c20_hdmi_tx1() has the display's).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy_regs.h (REFCLK_38_4_MHZ,
 * CLOCK_4999MHZ, CLOCK_9999MHZ, DATARATE_3000000000, DATARATE_3500000000,
 * DATARATE_4000000000, MPLL_FRACN_DEN, C20_MPLLB_TX_CLK_DIV_MASK,
 * C20_MULTIPLIER_MASK, CAL_DAC_CODE_MASK, CAL_DAC_CODE_31, WORD_CLK_DIV,
 * MPLL_DIV_MULTIPLIER_MASK, MPLLB_ANA_FREQ_VCO_MASK, CP_PROP_MASK,
 * CP_PROP_20, CP_INT_MASK, CP_INT_6, V2I_MASK, V2I_2, CP_PROP_GS_MASK,
 * CP_PROP_GS_30, CP_INT_GS_MASK, CP_INT_GS_28, C20_MPLLB_FRACEN,
 * SSC_UP_SPREAD, HDMI_DIV_MASK, HDMI_DIV_1, C20_PHY_TX_MISC_MASK,
 * C20_PHY_TX_DCC_CAL_RANGE_MASK, C20_PHY_TX_DCC_BYPASS,
 * C20_PHY_TX_TERM_CTL_MASK) and intel_cx0_phy.c
 * (intel_c20_compute_hdmi_tmds_pll(), intel_c20_hdmi_tmds_tx_cgf_1()).
 */
#define XE_C20_REFCLK_HZ		38400000ULL
#define XE_C20_CLOCK_4999_HZ		4999999999ULL
#define XE_C20_CLOCK_9999_HZ		9999999999ULL
#define XE_C20_VCO_3000			3000000000ULL
#define XE_C20_VCO_3500			3500000000ULL
#define XE_C20_VCO_4000			4000000000ULL
#define XE_C20_FRACN_DEN		0xffffU
#define XE_C20_TX_CLK_DIV_SHIFT		13U
#define XE_C20_MULTIPLIER_MASK		0x0fffU
#define XE_C20_CAL_DAC_31		(31U << 10)
#define XE_C20_WORD_CLK_DIV		0x0100U
#define XE_C20_DIV_MULTIPLIER_MASK	0x00ffU
#define XE_C20_VCO_SHIFT		14U
#define XE_C20_CP_PROP_20		(20U << 7)
#define XE_C20_CP_INT_6			6U
#define XE_C20_V2I_2			(2U << 14)
#define XE_C20_CP_PROP_GS_30		(30U << 7)
#define XE_C20_CP_INT_GS_28		28U
#define XE_C20_FRACEN			0x2000U
#define XE_C20_UP_SPREAD		0x0200U
#define XE_C20_HDMI_DIV_1		1U
#define XE_C20_HDMI_TX0			0xbe88U
#define XE_C20_HDMI_TX1_DISPLAY20	(5U | (8U << 8) | 0x1000U | (4U << 13))
#define XE_C20_HDMI_TX1_MISC7		7U
#define XE_C20_HDMI_TX1_MISC3		3U
#define XE_C20_HDMI_TX1_FIXED		((8U << 8) | 0x1000U | (2U << 13))
#define XE_C20_HDMI_CMN0		0x0500U
#define XE_C20_HDMI_CMN1		0x0005U
#define XE_C20_HDMI_MIN_KHZ		25175U
#define XE_C20_HDMI_MAX_KHZ		600000U

/*
 * The transmitters' swing and emphasis: for each of the ten DisplayPort
 * training levels (the swing and pre-emphasis pairs 0/0, 0/1, 0/2, 0/3,
 * 1/0, 1/1, 1/2, 2/0, 2/1, 3/0), the swing, pre-cursor and post-cursor of
 * the C10 and of the C20, and the C20's five HDMI entries.  HDMI takes
 * the C10 table's last entry, the C20 HDMI table's first.  The C10's TX
 * voltage boost and termination: 5 and 5 for DisplayPort at HBR2 and
 * HBR3, 4 and 2 below, 5 and 6 for HDMI.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi_buf_trans.c (_mtl_c10_trans_dp14,
 * mtl_c10_trans_dp14.hdmi_default_entry, _mtl_c20_trans_dp14,
 * _mtl_c20_trans_hdmi, mtl_c20_trans_hdmi.hdmi_default_entry),
 * intel_ddi_buf_trans.h (struct dg2_snps_phy_buf_trans), intel_ddi.c
 * (index_to_dp_signal_levels) and intel_cx0_phy.c
 * (intel_c10_get_tx_vboost_lvl(), intel_c10_get_tx_term_ctl()).
 */
#define XE_CX0_LEVELS			10U
#define XE_CX0_HDMI_LEVELS		5U
#define XE_C10_HDMI_LEVEL		9U
#define XE_C20_HDMI_LEVEL		0U

/* One entry of a swing and emphasis table: the swing, the pre-cursor and the post-cursor. */
struct xe_cx0_level {
	uint8_t swing;
	uint8_t pre_cursor;
	uint8_t post_cursor;
};

/*
 * The C10's swing and emphasis, in the training levels' order (HDMI
 * takes the last entry).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi_buf_trans.c (_mtl_c10_trans_dp14).
 */
static const struct xe_cx0_level xe_c10_dp_levels[XE_CX0_LEVELS] = {
	{ 26U, 0U, 0U }, { 33U, 0U, 6U }, { 38U, 0U, 11U }, { 43U, 0U, 19U }, { 39U, 0U, 0U },
	{ 45U, 0U, 7U }, { 46U, 0U, 13U }, { 46U, 0U, 0U }, { 55U, 0U, 7U }, { 62U, 0U, 0U }
};

/*
 * The C20's DisplayPort swing and emphasis, in the training levels'
 * order.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi_buf_trans.c (_mtl_c20_trans_dp14).
 */
static const struct xe_cx0_level xe_c20_dp_levels[XE_CX0_LEVELS] = {
	{ 20U, 0U, 0U }, { 24U, 0U, 4U }, { 30U, 0U, 9U }, { 34U, 0U, 14U }, { 29U, 0U, 0U },
	{ 34U, 0U, 5U }, { 38U, 0U, 10U }, { 36U, 0U, 0U }, { 40U, 0U, 6U }, { 48U, 0U, 0U }
};

/*
 * The C20's HDMI swing and emphasis (HDMI takes the first entry).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi_buf_trans.c (_mtl_c20_trans_hdmi).
 */
static const struct xe_cx0_level xe_c20_hdmi_levels[XE_CX0_HDMI_LEVELS] = {
	{ 48U, 0U, 0U }, { 38U, 4U, 6U }, { 36U, 4U, 8U }, { 34U, 4U, 10U }, { 32U, 4U, 12U }
};

static uint32_t xe_cx0_reg(const struct xe_cx0 *phy, unsigned which, unsigned lane);
static void xe_cx0_bus_timer(struct xe_cx0 *phy);
static void xe_cx0_bus_reset(struct xe_cx0 *phy, unsigned lane);
static int xe_cx0_wait_ack(struct xe_cx0 *phy, unsigned lane, unsigned type, uint32_t *answer);
static int xe_cx0_read_once(struct xe_cx0 *phy, unsigned lane, uint16_t address, uint8_t *value);
static int xe_cx0_write_once(struct xe_cx0 *phy, unsigned lane, uint16_t address, uint8_t value, int committed);
static int xe_c20_sram_write(struct xe_cx0 *phy, uint16_t address, uint16_t value);
static void xe_cx0_clock_mux(struct xe_cx0 *phy, unsigned ssc, uint32_t port_clock_khz);
static void xe_cx0_lane_reset(struct xe_cx0 *phy);
static void xe_cx0_powerdown(struct xe_cx0 *phy, unsigned lanes, unsigned state);
static int xe_c10_program(struct xe_cx0 *phy, const struct xe_c10_pll *pll);
static int xe_c20_program(struct xe_cx0 *phy, const struct xe_cx0_pll *pll);
static int xe_cx0_program_lanes(struct xe_cx0 *phy, unsigned lanes);
static uint32_t xe_cx0_lanes_bits(unsigned lanes, uint32_t lane0_bit, unsigned shift);
static unsigned xe_cx0_log2(uint64_t value);

/*
 * Prepares a port's PHY.
 */
int
drv_xe_cx0_init(
	struct xe_cx0 *phy,
	struct xe_de *de,
	unsigned ddi,
	unsigned owned,
	unsigned reversal)
{
	uint32_t base;
	unsigned which;

	/* A DDI the display lacks. */
	base = drv_xe_cx0_base(drv_xe_de_traits(de), ddi);
	if (base == 0U)
		return EINVAL;

	/* Succeeded: the PHY, a C10 on A and B. */
	kern_memset(phy, 0, sizeof(*phy));
	phy->de = de;
	phy->ddi = ddi;
	phy->base = base;
	for (which = 0U; which < XE_CX0_REGISTERS; which++)
		phy->regs[which] = drv_xe_cx0_register(drv_xe_de_traits(de), ddi, which);
	if (ddi == XE_PORT_A || ddi == XE_PORT_B)
		phy->c10 = 1U;
	phy->owned = owned & XE_CX0_BOTH_LANES;
	if (phy->owned == 0U)
		phy->owned = XE_CX0_BOTH_LANES;
	phy->reversal = reversal;
	return 0;
}

/*
 * Reads one byte of a PHY register, tried three times.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (__intel_cx0_read()).
 */
int
drv_xe_cx0_read(
	struct xe_cx0 *phy,
	unsigned lane,
	uint16_t address,
	uint8_t *value)
{
	unsigned tries;
	int error;

	/* Each try. */
	error = EIO;
	for (tries = 0U; tries < XE_CX0_BUS_TRIES; tries++) {
		error = xe_cx0_read_once(phy, lane, address, value);
		if (error == 0)
			break;
	}
	if (error != 0) {
		phy->bus_errors++;
		kern_logf("xe: phy: DDI %u lane %u: reading 0x%03x failed: %d\n", phy->ddi, lane, (unsigned)address, error);
		return error;
	}

	/* Succeeded: the byte. */
	return 0;
}

/*
 * Writes one byte on every lane of a mask, each tried three times.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_cx0_write(),
 * __intel_cx0_write()).
 */
int
drv_xe_cx0_write(
	struct xe_cx0 *phy,
	unsigned lanes,
	uint16_t address,
	uint8_t value,
	int committed)
{
	unsigned lane;
	unsigned tries;
	int first;
	int error;

	/* Each lane of the mask. */
	first = 0;
	for (lane = 0U; lane < 2U; lane++) {
		if ((lanes & (1U << lane)) == 0U)
			continue;
		error = EIO;
		for (tries = 0U; tries < XE_CX0_BUS_TRIES; tries++) {
			error = xe_cx0_write_once(phy, lane, address, value, committed);
			if (error == 0)
				break;
		}
		if (error != 0) {
			phy->bus_errors++;
			kern_logf("xe: phy: DDI %u lane %u: writing 0x%03x failed: %d\n", phy->ddi, lane, (unsigned)address, error);
			if (first == 0)
				first = error;
		}
	}
	if (first != 0)
		return first;

	/* Succeeded: the byte is written. */
	return 0;
}

/*
 * Clears and sets bits of a PHY register on every lane of a mask.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_cx0_rmw(),
 * __intel_cx0_rmw()).
 */
int
drv_xe_cx0_rmw(
	struct xe_cx0 *phy,
	unsigned lanes,
	uint16_t address,
	uint8_t clear,
	uint8_t set,
	int committed)
{
	uint8_t old;
	uint8_t value;
	unsigned lane;
	int error;

	/* Each lane of the mask: read, change, write when it changed. */
	for (lane = 0U; lane < 2U; lane++) {
		if ((lanes & (1U << lane)) == 0U)
			continue;
		error = drv_xe_cx0_read(phy, lane, address, &old);
		if (error != 0)
			return error;
		value = (uint8_t)((old & (uint8_t)~clear) | set);
		if (value == old)
			continue;
		error = drv_xe_cx0_write(phy, 1U << lane, address, value, committed);
		if (error != 0)
			return error;
	}

	/* Succeeded: the bits are as asked. */
	return 0;
}

/*
 * Enables the PHY's PLL for a link.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (__intel_cx0pll_enable(),
 * intel_cx0_phy_transaction_begin(): the message bus timer).
 */
int
drv_xe_cx0_enable(
	struct xe_cx0 *phy,
	const struct xe_cx0_pll *pll,
	unsigned lanes)
{
	uint32_t request;
	uint32_t last;
	unsigned maxpclk;
	int error;

	/* The message bus timer, for the reads and writes that follow. */
	xe_cx0_bus_timer(phy);

	/* 1. The port's clock muxes and gating, the spread spectrum the PLL's settings say. */
	xe_cx0_clock_mux(phy, pll->ssc, pll->clock_khz);

	/* 2. The lanes out of reset. */
	xe_cx0_lane_reset(phy);

	/* 3. Both lanes ready. */
	xe_cx0_powerdown(phy, XE_CX0_BOTH_LANES, XE_CX0_STATE_READY);

	/* 5. The PLL. */
	if (phy->c10) {
		error = xe_c10_program(phy, &pll->c10_pll);
	} else {
		error = xe_c20_program(phy, pll);
	}
	if (error != 0)
		return error;

	/* 6. The transmitters the link uses on, the others off. */
	error = xe_cx0_program_lanes(phy, lanes);
	if (error != 0)
		return error;

	/* 8. The DDI clock's frequency. */
	drv_xe_de_write(phy->de, XE_CX0_VALFREQ + phy->ddi * XE_CX0_VALFREQ_STRIDE, pll->clock_khz);

	/* 9 and 10. The PLL asked for on the lane that makes the port clock, and its lock waited for. */
	maxpclk = XE_CX0_LANE0;
	if (phy->reversal)
		maxpclk = XE_CX0_LANE1;
	request = xe_cx0_lanes_bits(maxpclk, XE_CX0_PLL_REQUEST_LANE0, XE_CX0_LANE_CLOCK_SHIFT);
	(void)drv_xe_de_rmw(phy->de,
	    xe_cx0_reg(phy, XE_CX0_REGISTER_CLOCK, 0U),
	    xe_cx0_lanes_bits(XE_CX0_BOTH_LANES, XE_CX0_PLL_REQUEST_LANE0, XE_CX0_LANE_CLOCK_SHIFT),
	    request);
	error = drv_xe_de_wait(phy->de,
	    xe_cx0_reg(phy, XE_CX0_REGISTER_CLOCK, 0U),
	    xe_cx0_lanes_bits(XE_CX0_BOTH_LANES, XE_CX0_PLL_ACK_LANE0, XE_CX0_LANE_CLOCK_SHIFT),
	    xe_cx0_lanes_bits(maxpclk, XE_CX0_PLL_ACK_LANE0, XE_CX0_LANE_CLOCK_SHIFT),
	    XE_CX0_PLL_ON_US,
	    &last);
	if (error != 0) {
		kern_logf("xe: phy: DDI %u: the PLL did not lock at %u kHz (clock control 0x%08x)\n", phy->ddi, (unsigned)pll->clock_khz, (unsigned)last);
		return ETIMEDOUT;
	}

	/* 12. A C10 PHY driving HDMI: the lanes' power-down toggled P0, then P2, against their skew. */
	if (phy->c10 && pll->signal == XE_CX0_HDMI) {
		xe_cx0_powerdown(phy, XE_CX0_BOTH_LANES, XE_CX0_STATE_ACTIVE);
		xe_cx0_powerdown(phy, XE_CX0_BOTH_LANES, XE_CX0_STATE_READY);
	}

	/* Succeeded: the port clock runs. */
	return 0;
}

/*
 * Disables the PHY's PLL.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_cx0pll_disable(),
 * cx0_power_control_disable_val()).
 */
void
drv_xe_cx0_disable(
	struct xe_cx0 *phy)
{
	uint32_t clock;
	uint32_t acks;
	uint32_t last;
	unsigned state;
	int error;

	/* The timer, for the bus waits of the power-down. */
	xe_cx0_bus_timer(phy);

	/* 1. The lanes' power off: P2PG on a C10, P4PG on a C20. */
	state = XE_CX0_STATE_P4PG_OFF;
	if (phy->c10)
		state = XE_CX0_STATE_P2PG_OFF;
	xe_cx0_powerdown(phy, XE_CX0_BOTH_LANES, state);

	/* 3. The PLL and reference clock requests off, 4. the frequency 0, 5. the acknowledgments gone. */
	clock = xe_cx0_reg(phy, XE_CX0_REGISTER_CLOCK, 0U);
	(void)drv_xe_de_rmw(phy->de,
	    clock,
	    xe_cx0_lanes_bits(XE_CX0_BOTH_LANES, XE_CX0_PLL_REQUEST_LANE0, XE_CX0_LANE_CLOCK_SHIFT) |
	    xe_cx0_lanes_bits(XE_CX0_BOTH_LANES, XE_CX0_REFCLK_REQUEST_LANE0, XE_CX0_LANE_CLOCK_SHIFT),
	    0U);
	drv_xe_de_write(phy->de, XE_CX0_VALFREQ + phy->ddi * XE_CX0_VALFREQ_STRIDE, 0U);
	acks = xe_cx0_lanes_bits(XE_CX0_BOTH_LANES, XE_CX0_PLL_ACK_LANE0, XE_CX0_LANE_CLOCK_SHIFT) |
		xe_cx0_lanes_bits(XE_CX0_BOTH_LANES, XE_CX0_REFCLK_ACK_LANE0, XE_CX0_LANE_CLOCK_SHIFT);
	error = drv_xe_de_wait(phy->de, clock, acks, 0U, XE_CX0_PLL_OFF_US, &last);
	if (error != 0)
		kern_logf("xe: phy: DDI %u: the PLL did not unlock (clock control 0x%08x)\n", phy->ddi, (unsigned)last);

	/* 7. The clock deselected and gated. */
	(void)drv_xe_de_rmw(phy->de, clock, XE_CX0_CLOCK_SELECT_MASK, 0U);
	(void)drv_xe_de_rmw(phy->de, clock, XE_CX0_FORWARD_UNGATE, 0U);
}

/*
 * Sets the transmitters' swing and emphasis.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_cx0_phy_set_signal_levels()) and intel_ddi.c
 * (intel_ddi_level(), intel_ddi_hdmi_level()).
 */
int
drv_xe_cx0_levels(
	struct xe_cx0 *phy,
	const struct xe_cx0_pll *pll,
	const uint8_t *lane_set,
	unsigned lanes)
{
	const struct xe_cx0_level *entry;
	unsigned boost;
	unsigned term;
	unsigned logical;
	unsigned lane;
	unsigned tx;
	unsigned mask;
	int error;

	/* The message bus timer, for the reads and writes that follow. */
	xe_cx0_bus_timer(phy);

	/* The C10's voltage boost and termination. */
	if (phy->c10) {
		boost = 5U;
		term = 6U;
		if (pll->signal == XE_CX0_DP) {
			boost = 4U;
			term = 2U;
			if (pll->clock_khz == 540000U || pll->clock_khz == 810000U) {
				boost = 5U;
				term = 5U;
			}
		}
		error = drv_xe_cx0_rmw(phy, phy->owned, XE_C10_CONTROL, 0U, XE_C10_CONTROL_BUS, 1);
		if (error == 0)
			error = drv_xe_cx0_rmw(phy, phy->owned, (uint16_t)(XE_C10_CMN + 3U), XE_C10_BOOST_MASK, (uint8_t)(boost << XE_C10_FIELD_SHIFT), 0);
		if (error == 0)
			error = drv_xe_cx0_rmw(phy, phy->owned, (uint16_t)(XE_C10_TX + 1U), XE_C10_TERM_MASK, (uint8_t)(term << XE_C10_FIELD_SHIFT), 1);
		if (error != 0)
			return error;
	}

	/* Each lane's entry, on the PHY lane and transmitter that carries it. */
	for (logical = 0U; logical < lanes && logical < XE_DP_LANES_MAX; logical++) {
		if (pll->signal == XE_CX0_HDMI) {
			entry = &xe_c20_hdmi_levels[XE_C20_HDMI_LEVEL];
			if (phy->c10)
				entry = &xe_c10_dp_levels[XE_C10_HDMI_LEVEL];
		} else if (phy->c10) {
			entry = &xe_c10_dp_levels[drv_xe_cx0_level_index(lane_set[logical])];
		} else {
			entry = &xe_c20_dp_levels[drv_xe_cx0_level_index(lane_set[logical])];
		}
		lane = logical / 2U;
		tx = logical % 2U;
		mask = 1U << lane;
		if ((phy->owned & mask) == 0U)
			continue;
		error = drv_xe_cx0_rmw(phy, mask, (uint16_t)(XE_CX0_LEVEL_OVERRIDE + (lane ^ tx) * XE_CX0_LEVEL_STRIDE + 0U), XE_CX0_LEVEL_MASK, entry->pre_cursor, 1);
		if (error == 0)
			error = drv_xe_cx0_rmw(phy, mask, (uint16_t)(XE_CX0_LEVEL_OVERRIDE + (lane ^ tx) * XE_CX0_LEVEL_STRIDE + 1U), XE_CX0_LEVEL_MASK, entry->swing, 1);
		if (error == 0)
			error = drv_xe_cx0_rmw(phy, mask, (uint16_t)(XE_CX0_LEVEL_OVERRIDE + (lane ^ tx) * XE_CX0_LEVEL_STRIDE + 2U), XE_CX0_LEVEL_MASK, entry->post_cursor, 1);
		if (error != 0)
			return error;
	}

	/* The overrides enabled, and on a C10 the configuration taken. */
	error = drv_xe_cx0_rmw(phy, phy->owned, XE_CX0_OVERRIDE, 0U, XE_CX0_OVERRIDE_TX1 | XE_CX0_OVERRIDE_TX2, 1);
	if (error == 0 && phy->c10)
		error = drv_xe_cx0_rmw(phy, phy->owned, XE_C10_CONTROL, 0U, XE_C10_CONTROL_UPDATE, 1);
	if (error != 0)
		return error;

	/* Succeeded: the transmitters are set. */
	return 0;
}

/*
 * Finds a PLL's settings for a port clock.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_c10pll_calc_state(),
 * intel_c10pll_calc_state_from_table(), intel_c10pll_update_pll(),
 * intel_c20pll_calc_state()).
 */
int
drv_xe_cx0_pll_find(
	unsigned c10,
	unsigned signal,
	uint32_t clock_khz,
	struct xe_cx0_pll *pll)
{
	const struct xe_c10_pll *table;
	unsigned count;
	unsigned index;
	unsigned reg;
	int error;

	kern_memset(pll, 0, sizeof(*pll));
	pll->c10 = c10;
	pll->signal = signal;
	pll->clock_khz = clock_khz;

	/* A C20 HDMI clock is worked out. */
	if (!c10 && signal == XE_CX0_HDMI) {
		error = drv_xe_c20_hdmi_pll(clock_khz, &pll->c20_pll);
		if (error != 0)
			return error;
		return 0;
	}

	/* A C20 DisplayPort rate from its table. */
	if (!c10) {
		for (index = 0U; index < sizeof(xe_c20_dp_plls) / sizeof(xe_c20_dp_plls[0]); index++) {
			if (xe_c20_dp_plls[index].clock_khz != clock_khz)
				continue;
			pll->c20_pll = xe_c20_dp_plls[index];
			return 0;
		}
		return EINVAL;
	}

	/* A C10 clock from the signal's table. */
	table = xe_c10_dp_plls;
	count = sizeof(xe_c10_dp_plls) / sizeof(xe_c10_dp_plls[0]);
	if (signal == XE_CX0_HDMI) {
		table = xe_c10_hdmi_plls;
		count = sizeof(xe_c10_hdmi_plls) / sizeof(xe_c10_hdmi_plls[0]);
	}
	for (index = 0U; index < count; index++) {
		if (table[index].clock_khz != clock_khz)
			continue;

		/* Without spread spectrum, PLL registers 4 to 8 are zero. */
		pll->c10_pll = table[index];
		for (reg = 4U; reg < 9U; reg++)
			pll->c10_pll.pll[reg] = 0U;
		return 0;
	}

	/* A clock the C10 tables do not have. */
	return EINVAL;
}

/*
 * Works out the C20 HDMI TMDS settings: the transmitter clock divider and
 * VCO shift that put the VCO in range, the multiplier and its fraction of
 * the reference, the divider multiplier, the VCO band.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_c20_compute_hdmi_tmds_pll()).
 */
int
drv_xe_c20_hdmi_pll(
	uint32_t clock_khz,
	struct xe_c20_pll *pll)
{
	uint64_t datarate;
	uint64_t vco;
	uint64_t multiplier;
	uint64_t div_multiplier;
	unsigned tx_clk_div;
	unsigned vco_shift;
	unsigned band;

	/* TMDS clocks the C20 makes. */
	if (clock_khz < XE_C20_HDMI_MIN_KHZ || clock_khz > XE_C20_HDMI_MAX_KHZ)
		return EINVAL;

	/* The bit rate, the dividers that put the VCO in range, and the VCO. */
	datarate = (uint64_t)clock_khz * 1000U * 10U;
	tx_clk_div = xe_cx0_log2(XE_C20_CLOCK_9999_HZ / datarate);
	vco_shift = xe_cx0_log2((XE_C20_CLOCK_4999_HZ * 256U) / datarate);
	vco = (datarate << vco_shift) >> 8;

	/* The multiplier with its 32-bit fraction of the reference, and the divider multiplier. */
	multiplier = (vco << 28) / (XE_C20_REFCLK_HZ >> 4);
	div_multiplier = (vco * 16U + (datarate >> 1)) / datarate;
	if (div_multiplier > 255U)
		div_multiplier = 255U;

	/* The VCO's band. */
	band = 0U;
	if (vco <= XE_C20_VCO_3000) {
		band = 3U;
	} else if (vco <= XE_C20_VCO_3500) {
		band = 2U;
	} else if (vco <= XE_C20_VCO_4000) {
		band = 1U;
	}

	/* Succeeded: the words. */
	kern_memset(pll, 0, sizeof(*pll));
	pll->clock_khz = clock_khz;
	pll->tx[0] = XE_C20_HDMI_TX0;
	pll->tx[1] = drv_xe_c20_hdmi_tx1(0U);
	pll->cmn[0] = XE_C20_HDMI_CMN0;
	pll->cmn[1] = XE_C20_HDMI_CMN1;
	pll->mpll[0] = (uint16_t)((tx_clk_div << XE_C20_TX_CLK_DIV_SHIFT) | ((2U * (unsigned)(multiplier >> 32)) & XE_C20_MULTIPLIER_MASK));
	pll->mpll[1] = (uint16_t)(XE_C20_CAL_DAC_31 | XE_C20_WORD_CLK_DIV | ((unsigned)div_multiplier & XE_C20_DIV_MULTIPLIER_MASK));
	pll->mpll[2] = (uint16_t)((band << XE_C20_VCO_SHIFT) | XE_C20_CP_PROP_20 | XE_C20_CP_INT_6);
	pll->mpll[3] = (uint16_t)(XE_C20_V2I_2 | XE_C20_CP_PROP_GS_30 | XE_C20_CP_INT_GS_28);
	pll->mpll[6] = XE_C20_FRACEN | XE_C20_UP_SPREAD;
	pll->mpll[7] = XE_C20_FRACN_DEN;
	pll->mpll[8] = (uint16_t)((multiplier >> 16) & 0xffffU);
	pll->mpll[9] = (uint16_t)(multiplier & 0xffffU);
	pll->mpll[10] = XE_C20_HDMI_DIV_1;
	return 0;
}

/*
 * Reports the C20 transmitter word 1 of an HDMI link: the miscellaneous
 * control in bits 7:0 (5 on display 20, 7 on display 14, 3 on its
 * U-series parts), DCC range 8 in bits 11:8, DCC bypass bit 12, and the
 * termination in bits 15:13 (4 on display 20, 2 on display 14).
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * lines 2352 to 2373 (intel_c20_hdmi_tmds_tx_cgf_1()) and
 * intel_cx0_phy_regs.h lines 342 to 349.
 */
uint16_t
drv_xe_c20_hdmi_tx1(
	uint32_t traits)
{
	uint32_t misc;

	/* Display 20's. */
	if ((traits & XE_DISPLAY_C20_HDMI_TERM2) == 0U)
		return (uint16_t)XE_C20_HDMI_TX1_DISPLAY20;

	/* Display 14's: control 7, or 3 on its U-series parts. */
	misc = XE_C20_HDMI_TX1_MISC7;
	if ((traits & XE_DISPLAY_C20_HDMI_MISC3) != 0U)
		misc = XE_C20_HDMI_TX1_MISC3;

	/* Succeeded: the word. */
	return (uint16_t)(misc | XE_C20_HDMI_TX1_FIXED);
}

/* Reports a port's register block in the PICA. */
uint32_t
drv_xe_cx0_base(
	uint32_t traits,
	unsigned ddi)
{
	unsigned index;

	/* Ports A and B of a display with their own registers: 0x100 apart. */
	if ((traits & XE_DISPLAY_LEGACY_AB) != 0U && (ddi == XE_PORT_A || ddi == XE_PORT_B))
		return XE_CX0_LEGACY_A + ddi * XE_CX0_LEGACY_STRIDE;

	/* The Type-C ports keep their DDI index, A and B follow TC4. */
	if (ddi >= XE_PORT_TC1 && ddi <= XE_PORT_TC4) {
		index = ddi;
	} else if (ddi == XE_PORT_A || ddi == XE_PORT_B) {
		index = XE_CX0_INDEX_A + ddi;
	} else {
		return 0U;
	}

	/* Succeeded: the block. */
	return XE_CX0_BLOCK_TC1 + (index - XE_PORT_TC1) * XE_CX0_BLOCK_STRIDE;
}

/* Reports the offset of one of a port's registers in the PICA. */
uint32_t
drv_xe_cx0_register(
	uint32_t traits,
	unsigned ddi,
	unsigned which)
{
	uint32_t base;
	int legacy;

	/* A DDI without a block has no registers. */
	base = drv_xe_cx0_base(traits, ddi);
	if (base == 0U)
		return 0U;

	/* Ports A and B of a display with their own registers keep them at other offsets. */
	legacy = (traits & XE_DISPLAY_LEGACY_AB) != 0U && (ddi == XE_PORT_A || ddi == XE_PORT_B);
	if (legacy) {
		switch (which) {
		case XE_CX0_REGISTER_BUF_CTL1:
			return base + XE_CX0_LEGACY_BUF_CTL1;
		case XE_CX0_REGISTER_BUF_CTL2:
			return base + XE_CX0_LEGACY_BUF_CTL2;
		case XE_CX0_REGISTER_BUF_CTL3:
			return base + XE_CX0_LEGACY_BUF_CTL3;
		case XE_CX0_REGISTER_CLOCK:
			return base + XE_CX0_LEGACY_CLOCK;
		case XE_CX0_REGISTER_M2P:
			return base + XE_CX0_LEGACY_M2P;
		case XE_CX0_REGISTER_P2M:
			return base + XE_CX0_LEGACY_P2M;
		case XE_CX0_REGISTER_TIMER:
			return base + XE_CX0_LEGACY_TIMER;
		default:
			return 0U;
		}
	}

	/* Succeeded or not: the register's place in the block. */
	switch (which) {
	case XE_CX0_REGISTER_BUF_CTL1:
		return base + XE_CX0_BUF_CTL1;
	case XE_CX0_REGISTER_BUF_CTL2:
		return base + XE_CX0_BUF_CTL2;
	case XE_CX0_REGISTER_BUF_CTL3:
		return base + XE_CX0_BUF_CTL3;
	case XE_CX0_REGISTER_CLOCK:
		return base + XE_CX0_CLOCK;
	case XE_CX0_REGISTER_M2P:
		return base + XE_CX0_M2P;
	case XE_CX0_REGISTER_P2M:
		return base + XE_CX0_P2M;
	case XE_CX0_REGISTER_TIMER:
		return base + XE_CX0_TIMER;
	default:
		return 0U;
	}
}

/*
 * Reports the table entry of a training setting: swing 0 takes entries 0
 * to 3 by pre-emphasis, swing 1 entries 4 to 6, swing 2 entries 7 and 8,
 * swing 3 entry 9.  A pair past the table (training never asks for one)
 * takes entry 0.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (translate_signal_level(),
 * index_to_dp_signal_levels).
 */
unsigned
drv_xe_cx0_level_index(
	uint8_t lane_set)
{
	static const uint8_t first[4] = { 0U, 4U, 7U, 9U };
	static const uint8_t count[4] = { 4U, 3U, 2U, 1U };
	unsigned swing;
	unsigned preemph;

	/* The pair. */
	swing = lane_set & XE_DP_SWING_MASK;
	preemph = (lane_set & XE_DP_PREEMPH_MASK) >> XE_DP_PREEMPH_SHIFT;
	if (preemph >= count[swing])
		return 0U;

	/* Succeeded: the entry. */
	return first[swing] + preemph;
}

/*
 * Reports the transmitters a link leaves off: those past its lanes, from
 * the top, or from the bottom when the lanes are reversed; one lane in
 * DisplayPort alternate mode uses the first transmitter.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_cx0_program_phy_lane()).
 */
unsigned
drv_xe_cx0_disabled_tx(
	unsigned lanes,
	unsigned reversal,
	unsigned dp_alt)
{
	unsigned disabled;

	/* The transmitters past the link's lanes. */
	if (reversal) {
		disabled = 0x0fU >> lanes;
	} else {
		disabled = (0x0fU << lanes) & 0x0fU;
	}

	/* One lane in alternate mode: the first transmitter, the second off. */
	if (dp_alt && lanes == 1U)
		disabled = (disabled & ~0x03U) | 0x01U;

	/* Succeeded: the transmitters off. */
	return disabled;
}

/*
 * Reports a register of the port's block: one per port, or per PHY lane
 * (four bytes apart) for the message bus registers.
 */
static uint32_t
xe_cx0_reg(
	const struct xe_cx0 *phy,
	unsigned which,
	unsigned lane)
{
	/* Succeeded: the register. */
	return phy->regs[which] + lane * 4U;
}

/*
 * Programs both lanes' message bus timers, so a transaction the PHY does
 * not answer ends with a timeout.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_cx0_program_msgbus_timer()).
 */
static void
xe_cx0_bus_timer(
	struct xe_cx0 *phy)
{
	unsigned lane;

	/* Each lane's timer. */
	for (lane = 0U; lane < 2U; lane++)
		(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_TIMER, lane), XE_CX0_TIMER_MASK, XE_CX0_TIMER_VALUE);
}

/*
 * Resets a lane's message bus and clears its answer.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_cx0_bus_reset(),
 * intel_clear_response_ready_flag()).
 */
static void
xe_cx0_bus_reset(
	struct xe_cx0 *phy,
	unsigned lane)
{
	uint32_t last;
	int error;

	/* The reset, until the bus is idle. */
	drv_xe_de_write(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_M2P, lane), XE_CX0_M2P_RESET);
	error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_M2P, lane), XE_CX0_M2P_RESET, 0U, XE_CX0_BUS_US, &last);
	if (error != 0) {
		kern_logf("xe: phy: DDI %u lane %u: the message bus does not come out of reset\n", phy->ddi, lane);
		return;
	}

	/* The answer's flags cleared (written back as ones). */
	(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_P2M, lane), 0U, XE_CX0_P2M_READY | XE_CX0_P2M_ERROR);
}

/*
 * Waits for the PHY's answer to a command: ready, of the expected type,
 * without error.  A failure resets the bus.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_cx0_wait_for_ack()).
 */
static int
xe_cx0_wait_ack(
	struct xe_cx0 *phy,
	unsigned lane,
	unsigned type,
	uint32_t *answer)
{
	int error;

	/* The answer, ready. */
	error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_P2M, lane), XE_CX0_P2M_READY, XE_CX0_P2M_READY, XE_CX0_BUS_US, answer);
	if (error != 0) {
		xe_cx0_bus_reset(phy, lane);
		return ETIMEDOUT;
	}

	/* An error, or an answer to something else. */
	if ((*answer & XE_CX0_P2M_ERROR) != 0U || ((*answer & XE_CX0_P2M_TYPE_MASK) >> XE_CX0_P2M_TYPE_SHIFT) != type) {
		xe_cx0_bus_reset(phy, lane);
		return EIO;
	}

	/* Succeeded: the answer. */
	return 0;
}

/*
 * Reads one byte once: the bus idle, the read command, the answer, the
 * answer's flag cleared and the bus reset.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (__intel_cx0_read_once()).
 */
static int
xe_cx0_read_once(
	struct xe_cx0 *phy,
	unsigned lane,
	uint16_t address,
	uint8_t *value)
{
	uint32_t answer;
	uint32_t last;
	int error;

	/* The bus idle. */
	error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_M2P, lane), XE_CX0_M2P_PENDING, 0U, XE_CX0_BUS_US, &last);
	if (error != 0) {
		xe_cx0_bus_reset(phy, lane);
		return ETIMEDOUT;
	}

	/* The read and its answer. */
	drv_xe_de_write(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_M2P, lane), XE_CX0_M2P_PENDING | XE_CX0_M2P_READ | (address & XE_CX0_M2P_ADDRESS_MASK));
	error = xe_cx0_wait_ack(phy, lane, XE_CX0_P2M_READ_ACK, &answer);
	if (error != 0)
		return error;

	/* The answer taken, and the bus reset to a known state (display 20 needs it). */
	(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_P2M, lane), 0U, XE_CX0_P2M_READY | XE_CX0_P2M_ERROR);
	xe_cx0_bus_reset(phy, lane);

	/* Succeeded: the byte. */
	*value = (uint8_t)(answer >> XE_CX0_P2M_DATA_SHIFT);
	return 0;
}

/*
 * Writes one byte once: the bus idle, the write command, the command
 * taken, the answer of a committed write (or no error of an uncommitted
 * one), the flag cleared and the bus reset.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (__intel_cx0_write_once()).
 */
static int
xe_cx0_write_once(
	struct xe_cx0 *phy,
	unsigned lane,
	uint16_t address,
	uint8_t value,
	int committed)
{
	uint32_t command;
	uint32_t answer;
	uint32_t last;
	int error;

	/* The bus idle. */
	error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_M2P, lane), XE_CX0_M2P_PENDING, 0U, XE_CX0_BUS_US, &last);
	if (error != 0) {
		xe_cx0_bus_reset(phy, lane);
		return ETIMEDOUT;
	}

	/* The write, until the bus took it. */
	command = XE_CX0_M2P_WRITE;
	if (committed)
		command = XE_CX0_M2P_WRITE_COMMITTED;
	drv_xe_de_write(phy->de,
	    xe_cx0_reg(phy, XE_CX0_REGISTER_M2P, lane),
	    XE_CX0_M2P_PENDING | command | ((uint32_t)value << XE_CX0_M2P_DATA_SHIFT) | (address & XE_CX0_M2P_ADDRESS_MASK));
	error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_M2P, lane), XE_CX0_M2P_PENDING, 0U, XE_CX0_BUS_US, &last);
	if (error != 0) {
		xe_cx0_bus_reset(phy, lane);
		return ETIMEDOUT;
	}

	/* A committed write's answer, or an uncommitted one's error. */
	if (committed) {
		error = xe_cx0_wait_ack(phy, lane, XE_CX0_P2M_WRITE_ACK, &answer);
		if (error != 0)
			return error;
	} else if ((drv_xe_de_read(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_P2M, lane)) & XE_CX0_P2M_ERROR) != 0U) {
		xe_cx0_bus_reset(phy, lane);
		return EIO;
	}

	/* The flag cleared, and the bus reset to a known state. */
	(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_P2M, lane), 0U, XE_CX0_P2M_READY | XE_CX0_P2M_ERROR);
	xe_cx0_bus_reset(phy, lane);

	/* Succeeded: the byte is written. */
	return 0;
}

/*
 * Writes one word of the C20's SRAM through lane 0: the address, then
 * the data, the last byte committed.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_c20_sram_write()).
 */
static int
xe_c20_sram_write(
	struct xe_cx0 *phy,
	uint16_t address,
	uint16_t value)
{
	int error;

	/* The address, high byte first, then the data. */
	error = drv_xe_cx0_write(phy, XE_CX0_LANE0, XE_C20_WRITE_ADDRESS_H, (uint8_t)(address >> 8), 0);
	if (error == 0)
		error = drv_xe_cx0_write(phy, XE_CX0_LANE0, XE_C20_WRITE_ADDRESS_L, (uint8_t)address, 0);
	if (error == 0)
		error = drv_xe_cx0_write(phy, XE_CX0_LANE0, XE_C20_WRITE_DATA_H, (uint8_t)(value >> 8), 0);
	if (error == 0)
		error = drv_xe_cx0_write(phy, XE_CX0_LANE0, XE_C20_WRITE_DATA_L, (uint8_t)value, 1);
	if (error != 0)
		return error;

	/* Succeeded: the word is written. */
	return 0;
}

/*
 * Sets the port's clock muxes: the lane reversal, the forward clock
 * ungated, the PHY's maximum PCLK as the DDI clock, and the spread
 * spectrum of the PLL the link uses when ssc is nonzero (the second PLL,
 * the first for the 10 and 20 Gbps rates).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_program_port_clock_ctl()).
 */
static void
xe_cx0_clock_mux(
	struct xe_cx0 *phy,
	unsigned ssc,
	uint32_t port_clock_khz)
{
	uint32_t value;

	/* The reversal in the buffer control. */
	value = 0U;
	if (phy->reversal)
		value = XE_CX0_REVERSAL;
	(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL1, 0U), XE_CX0_REVERSAL, value);

	/* The muxes. */
	value = XE_CX0_FORWARD_UNGATE | XE_CX0_CLOCK_SELECT_MAXPCLK;
	if (phy->reversal)
		value |= XE_CX0_LANE1_CLOCK;

	/* The spread spectrum of the PLL the rate uses. */
	if (ssc != 0U) {
		if (port_clock_khz == XE_CX0_UHBR10_KHZ || port_clock_khz == XE_CX0_UHBR20_KHZ) {
			value |= XE_CX0_SSC_PLLA;
		} else {
			value |= XE_CX0_SSC_PLLB;
		}
	}
	(void)drv_xe_de_rmw(phy->de,
	    xe_cx0_reg(phy, XE_CX0_REGISTER_CLOCK, 0U),
	    XE_CX0_LANE1_CLOCK | XE_CX0_FORWARD_UNGATE | XE_CX0_CLOCK_SELECT_MASK | XE_CX0_SSC_PLLA | XE_CX0_SSC_PLLB,
	    value);
}

/*
 * Takes the lanes out of reset: the PHY ready after the SoC reset, the
 * owned lanes' pipes reset, the reference clock on the lane that makes
 * the port clock, the lanes in the reset power state, the ready and
 * active states set, the pipes out of reset.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_cx0_phy_lane_reset(),
 * intel_cx0_setup_powerdown()).
 */
static void
xe_cx0_lane_reset(
	struct xe_cx0 *phy)
{
	uint32_t reset;
	uint32_t status;
	uint32_t last;
	unsigned lane;
	int error;

	/* The owned lanes' pipe resets and their status bits; the lane that makes the clock. */
	reset = XE_CX0_PIPE_RESET_LANE0;
	status = XE_CX0_STATUS_LANE0;
	if (phy->owned == XE_CX0_BOTH_LANES) {
		reset |= XE_CX0_PIPE_RESET_LANE1;
		status |= XE_CX0_STATUS_LANE1;
	}
	lane = XE_CX0_LANE0;
	if (phy->reversal)
		lane = XE_CX0_LANE1;

	/* The PHY ready after the SoC's reset. */
	error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL1, 0U), XE_CX0_SOC_READY, XE_CX0_SOC_READY, XE_CX0_SOC_READY_US, &last);
	if (error != 0)
		kern_logf("xe: phy: DDI %u: the PHY is not ready after the SoC reset (0x%08x)\n", phy->ddi, (unsigned)last);

	/* The pipes in reset. */
	(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL2, 0U), reset, reset);
	error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL2, 0U), status, status, XE_CX0_RESET_START_US, &last);
	if (error != 0)
		kern_logf("xe: phy: DDI %u: the lanes did not enter reset (0x%08x)\n", phy->ddi, (unsigned)last);

	/* The reference clock on the clock's lane. */
	(void)drv_xe_de_rmw(phy->de,
	    xe_cx0_reg(phy, XE_CX0_REGISTER_CLOCK, 0U),
	    xe_cx0_lanes_bits(phy->owned, XE_CX0_REFCLK_REQUEST_LANE0, XE_CX0_LANE_CLOCK_SHIFT),
	    xe_cx0_lanes_bits(lane, XE_CX0_REFCLK_REQUEST_LANE0, XE_CX0_LANE_CLOCK_SHIFT));
	error = drv_xe_de_wait(phy->de,
	    xe_cx0_reg(phy, XE_CX0_REGISTER_CLOCK, 0U),
	    xe_cx0_lanes_bits(phy->owned, XE_CX0_REFCLK_ACK_LANE0, XE_CX0_LANE_CLOCK_SHIFT),
	    xe_cx0_lanes_bits(lane, XE_CX0_REFCLK_ACK_LANE0, XE_CX0_LANE_CLOCK_SHIFT),
	    XE_CX0_REFCLK_US,
	    &last);
	if (error != 0)
		kern_logf("xe: phy: DDI %u: the reference clock did not come (0x%08x)\n", phy->ddi, (unsigned)last);

	/* The reset power state, then the ready and active states. */
	xe_cx0_powerdown(phy, XE_CX0_BOTH_LANES, XE_CX0_STATE_RESET);
	(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL2, 0U), XE_CX0_READY_STATE_MASK, XE_CX0_STATE_READY << XE_CX0_READY_STATE_SHIFT);
	(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL3, 0U), XE_CX0_ACTIVE_STATE_MASK | XE_CX0_STAGGER_MASK, XE_CX0_STATE_ACTIVE);

	/* The pipes out of reset. */
	(void)drv_xe_de_rmw(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL2, 0U), reset, 0U);
	error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL2, 0U), status, 0U, XE_CX0_RESET_END_US, &last);
	if (error != 0)
		kern_logf("xe: phy: DDI %u: the lanes did not leave reset (0x%08x)\n", phy->ddi, (unsigned)last);
}

/*
 * Moves lanes to a power-down state: the new state written, the lanes'
 * buses idle, the update asked for and waited for.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_cx0_powerdown_change_sequence()).
 */
static void
xe_cx0_powerdown(
	struct xe_cx0 *phy,
	unsigned lanes,
	unsigned state)
{
	uint32_t control;
	uint32_t states;
	uint32_t updates;
	uint32_t last;
	unsigned lane;
	int error;

	/* The new state of the lanes, the others' cleared. */
	control = xe_cx0_reg(phy, XE_CX0_REGISTER_BUF_CTL2, 0U);
	states = 0U;
	if ((lanes & XE_CX0_LANE0) != 0U)
		states |= (state & XE_CX0_NEW_STATE_MASK) << XE_CX0_NEW_STATE_LANE0_SHIFT;
	if ((lanes & XE_CX0_LANE1) != 0U)
		states |= (state & XE_CX0_NEW_STATE_MASK) << XE_CX0_NEW_STATE_LANE1_SHIFT;
	(void)drv_xe_de_rmw(phy->de,
	    control,
	    (XE_CX0_NEW_STATE_MASK << XE_CX0_NEW_STATE_LANE0_SHIFT) | (XE_CX0_NEW_STATE_MASK << XE_CX0_NEW_STATE_LANE1_SHIFT),
	    states);

	/* Each lane's bus idle. */
	for (lane = 0U; lane < 2U; lane++) {
		if ((lanes & (1U << lane)) == 0U)
			continue;
		error = drv_xe_de_wait(phy->de, xe_cx0_reg(phy, XE_CX0_REGISTER_M2P, lane), XE_CX0_M2P_PENDING, 0U, XE_CX0_BUS_US, &last);
		if (error != 0)
			xe_cx0_bus_reset(phy, lane);
	}

	/* The update, until the PHY took it. */
	updates = 0U;
	if ((lanes & XE_CX0_LANE0) != 0U)
		updates |= XE_CX0_UPDATE_LANE0;
	if ((lanes & XE_CX0_LANE1) != 0U)
		updates |= XE_CX0_UPDATE_LANE1;
	(void)drv_xe_de_rmw(phy->de, control, XE_CX0_UPDATE_LANE0 | XE_CX0_UPDATE_LANE1, updates);
	error = drv_xe_de_wait(phy->de, control, updates, 0U, XE_CX0_UPDATE_US, &last);
	if (error != 0)
		kern_logf("xe: phy: DDI %u: the power state %u was not taken (0x%08x)\n", phy->ddi, state, (unsigned)last);
}

/*
 * Writes a C10 PLL: the message bus access on both lanes, the PLL
 * registers on lane 0 (every fourth committed), the common and
 * transmitter registers, the 8/10-bit width on both lanes, and lane 0 as
 * master with the configuration taken.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_c10_pll_program()).
 */
static int
xe_c10_program(
	struct xe_cx0 *phy,
	const struct xe_c10_pll *pll)
{
	unsigned index;
	int error;

	/* The vendor registers reachable over the bus. */
	error = drv_xe_cx0_rmw(phy, XE_CX0_BOTH_LANES, XE_C10_CONTROL, 0U, XE_C10_CONTROL_BUS, 1);
	if (error != 0)
		return error;

	/* The PLL on the master lane, every fourth write committed. */
	for (index = 0U; index < 20U; index++) {
		error = drv_xe_cx0_write(phy, XE_CX0_LANE0, (uint16_t)(XE_C10_PLL + index), pll->pll[index], (index % 4U) == 0U);
		if (error != 0)
			return error;
	}
	error = drv_xe_cx0_write(phy, XE_CX0_LANE0, XE_C10_CMN, pll->cmn, 1);
	if (error == 0)
		error = drv_xe_cx0_write(phy, XE_CX0_LANE0, XE_C10_TX, pll->tx, 1);

	/* The 8/10-bit width, and the configuration taken from the master lane. */
	if (error == 0)
		error = drv_xe_cx0_rmw(phy, XE_CX0_BOTH_LANES, XE_CX0_CUSTOM_WIDTH, XE_CX0_CUSTOM_WIDTH_MASK, 0U, 1);
	if (error == 0)
		error = drv_xe_cx0_rmw(phy, XE_CX0_LANE0, XE_C10_CONTROL, 0U, XE_C10_CONTROL_MASTER | XE_C10_CONTROL_UPDATE, 1);
	if (error != 0)
		return error;

	/* Succeeded: the PLL is written. */
	return 0;
}

/*
 * Writes a C20 PLL into the context that does not run, then switches to
 * it: the calibration banks cleared on a legacy port (a protocol switch),
 * the transmitter, common and MPLL words, the width, the DisplayPort
 * rate or the HDMI rate, the context toggled.  TMDS is never FRL here.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c (intel_c20_pll_program(),
 * intel_c20_get_dp_rate(), intel_c20_get_hdmi_rate(),
 * intel_get_c20_custom_width()).
 */
static int
xe_c20_program(
	struct xe_cx0 *phy,
	const struct xe_cx0_pll *pll)
{
	const struct xe_c20_pll *state;
	uint16_t tx_base;
	uint16_t cmn_base;
	uint16_t mpll_base;
	uint8_t serdes;
	unsigned words;
	unsigned rate;
	unsigned index;
	uint16_t word;
	int context;
	int error;

	state = &pll->c20_pll;

	/* 1. The context that runs now. */
	error = drv_xe_cx0_read(phy, 0U, XE_C20_SERDES, &serdes);
	if (error != 0)
		return error;
	context = (serdes & XE_C20_SERDES_CONTEXT) != 0U;

	/* 2. A legacy port's calibration banks cleared, and 4 ms for it. */
	if (phy->legacy) {
		for (index = 0U; index < XE_C20_CAL_BANKS; index++) {
			error = xe_c20_sram_write(phy, (uint16_t)(XE_C20_CAL_DONE_BANK + index), 0U);
			if (error != 0)
				return error;
		}
		sched_sleep(clock_ticks() + kern_ms_to_ticks(4U));
	}

	/* 3. The other context's words: A when B runs, B when A runs. */
	tx_base = XE_C20_A_TX;
	cmn_base = XE_C20_A_CMN;
	mpll_base = XE_C20_A_MPLLA;
	words = XE_C20_MPLLA_WORDS;
	if ((state->tx[0] & XE_C20_USE_MPLLB) != 0U) {
		mpll_base = XE_C20_A_MPLLB;
		words = XE_C20_MPLLB_WORDS;
	}
	if (!context) {
		tx_base = XE_C20_B_TX;
		cmn_base = XE_C20_B_CMN;
		mpll_base = XE_C20_B_MPLLA;
		if ((state->tx[0] & XE_C20_USE_MPLLB) != 0U)
			mpll_base = XE_C20_B_MPLLB;
	}
	for (index = 0U; index < 3U && error == 0; index++) {
		word = state->tx[index];

		/* An HDMI link's transmitter word 1 is the display's. */
		if (pll->signal == XE_CX0_HDMI && index == 1U)
			word = drv_xe_c20_hdmi_tx1(drv_xe_de_traits(phy->de));
		error = xe_c20_sram_write(phy, (uint16_t)(tx_base - index), word);
	}
	for (index = 0U; index < 4U && error == 0; index++)
		error = xe_c20_sram_write(phy, (uint16_t)(cmn_base - index), state->cmn[index]);
	for (index = 0U; index < words && error == 0; index++)
		error = xe_c20_sram_write(phy, (uint16_t)(mpll_base - index), state->mpll[index]);
	if (error != 0)
		return error;

	/* 4. The custom width: 8b/10b and TMDS are 0. */
	error = drv_xe_cx0_rmw(phy, phy->owned, XE_CX0_CUSTOM_WIDTH, XE_CX0_CUSTOM_WIDTH_MASK, 0U, 1);
	if (error != 0)
		return error;

	/* 5. DisplayPort's rate, or 6. HDMI's TMDS rate (0). */
	if (pll->signal == XE_CX0_DP) {
		rate = XE_C20_RATE_RBR;
		if (pll->clock_khz == 270000U) {
			rate = XE_C20_RATE_HBR;
		} else if (pll->clock_khz == 540000U) {
			rate = XE_C20_RATE_HBR2;
		} else if (pll->clock_khz == 810000U) {
			rate = XE_C20_RATE_HBR3;
		}
		error = drv_xe_cx0_rmw(phy,
		    phy->owned,
		    XE_C20_SERDES,
		    XE_C20_SERDES_DP | XE_C20_SERDES_RATE_MASK,
		    (uint8_t)(XE_C20_SERDES_DP | ((rate << XE_C20_SERDES_RATE_SHIFT) & XE_C20_SERDES_RATE_MASK)),
		    1);
	} else {
		error = drv_xe_cx0_rmw(phy, phy->owned, XE_C20_SERDES, XE_C20_SERDES_FRL | XE_C20_SERDES_RATE_MASK, 0U, 1);
		if (error == 0)
			error = drv_xe_cx0_write(phy, XE_CX0_BOTH_LANES, XE_C20_HDMI_RATE, 0U, 1);
	}
	if (error != 0)
		return error;

	/* 7. The context toggled to load the words written. */
	error = drv_xe_cx0_rmw(phy, phy->owned, XE_C20_SERDES, XE_C20_SERDES_CONTEXT, context ? 0U : XE_C20_SERDES_CONTEXT, 1);
	if (error != 0)
		return error;

	/* Succeeded: the PLL is written. */
	return 0;
}

/*
 * Enables the transmitters the link uses and disables the others, on the
 * owned PHY lanes (on a C10 with the vendor registers reachable and the
 * configuration taken after).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_cx0_program_phy_lane()).
 */
static int
xe_cx0_program_lanes(
	struct xe_cx0 *phy,
	unsigned lanes)
{
	unsigned disabled;
	unsigned index;
	unsigned tx;
	unsigned mask;
	int error;

	/* The C10's vendor registers reachable. */
	error = 0;
	if (phy->c10)
		error = drv_xe_cx0_rmw(phy, phy->owned, XE_C10_CONTROL, 0U, XE_C10_CONTROL_BUS, 1);
	if (error != 0)
		return error;

	/* Each of the four transmitters, two per PHY lane. */
	disabled = drv_xe_cx0_disabled_tx(lanes, phy->reversal, phy->dp_alt);
	for (index = 0U; index < 4U; index++) {
		tx = index % 2U + 1U;
		mask = XE_CX0_LANE0;
		if (index >= 2U)
			mask = XE_CX0_LANE1;
		if ((phy->owned & mask) == 0U)
			continue;
		error = drv_xe_cx0_rmw(phy,
		    mask,
		    (uint16_t)(XE_CX0_TX_CONTROL + (tx - 1U) * XE_CX0_TX_CONTROL_STRIDE + 2U),
		    XE_CX0_TX_DISABLE,
		    (disabled & (1U << index)) != 0U ? XE_CX0_TX_DISABLE : 0U,
		    1);
		if (error != 0)
			return error;
	}

	/* The C10 takes the configuration. */
	if (phy->c10)
		error = drv_xe_cx0_rmw(phy, phy->owned, XE_C10_CONTROL, 0U, XE_C10_CONTROL_UPDATE, 1);
	if (error != 0)
		return error;

	/* Succeeded: the transmitters are set. */
	return 0;
}

/* Reports the bits of lane 0's one, shifted for lane 1, of a lane mask. */
static uint32_t
xe_cx0_lanes_bits(
	unsigned lanes,
	uint32_t lane0_bit,
	unsigned shift)
{
	uint32_t bits;

	/* Lane 0's bit, and lane 1's below it. */
	bits = 0U;
	if ((lanes & XE_CX0_LANE0) != 0U)
		bits |= lane0_bit;
	if ((lanes & XE_CX0_LANE1) != 0U)
		bits |= lane0_bit >> shift;

	/* Succeeded: the bits. */
	return bits;
}

/* Reports the base 2 logarithm of a value, rounded down (0 for 0). */
static unsigned
xe_cx0_log2(
	uint64_t value)
{
	unsigned bits;

	/* Shifts down until one bit is left. */
	bits = 0U;
	while (value > 1U) {
		value >>= 1;
		bits++;
	}

	/* Succeeded: the logarithm. */
	return bits;
}

/*
 * Reads a C10 PHY's PLL as it runs.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_c10pll_readout_hw_state()).
 */
int
drv_xe_cx0_c10_readout(
	struct xe_cx0 *phy,
	struct xe_c10_pll *pll)
{
	unsigned index;
	int error;

	/* The result starts empty; the clock is the caller's. */
	kern_memset(pll, 0, sizeof(*pll));

	/* The vendor registers reachable over the bus, on lane 0 only. */
	error = drv_xe_cx0_rmw(phy, XE_CX0_LANE0, XE_C10_CONTROL, 0U, XE_C10_CONTROL_BUS, 1);
	if (error != 0)
		return error;

	/* The twenty PLL registers, from lane 0 whatever the lane reversal. */
	for (index = 0U; index < 20U; index++) {
		error = drv_xe_cx0_read(phy, 0U, (uint16_t)(XE_C10_PLL + index), &pll->pll[index]);
		if (error != 0)
			return error;
	}

	/* The common and transmitter registers. */
	error = drv_xe_cx0_read(phy, 0U, XE_C10_CMN, &pll->cmn);
	if (error != 0)
		return error;
	error = drv_xe_cx0_read(phy, 0U, XE_C10_TX, &pll->tx);
	if (error != 0)
		return error;

	/* Succeeded: the PLL's settings. */
	return 0;
}
