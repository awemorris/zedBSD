/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The C10 and C20 PHYs of displays 14 and 20 (cx0.c).
 *
 * Every DDI of the displays drives its lanes through a PHY of its own:
 * ports A and B through a C10 PHY, the Type-C ports through a C20 PHY.
 * A PHY has two lanes, each with two transmitters, so four in all.  Its
 * PLL makes the port clock; the driver programs it through the PHY's
 * registers, which are not in the display's register block but behind a
 * message bus: a write or read of one byte at a 12-bit PHY address,
 * through the port's message bus registers, one per PHY lane.  The C20
 * keeps its PLL settings in an SRAM reached through further PHY
 * registers, in two contexts of which one runs while the other is
 * written.
 *
 * Enabling a PHY sets the port's clock muxes, takes the lanes out of
 * reset, writes the PLL and the lanes the link uses, and asks the PLL for
 * the port clock.  The transmitters' swing and emphasis come from tables
 * per PHY and signal; DisplayPort link training moves among the entries.
 *
 * The message bus may not be used while a DC state could power the PHY
 * down: the caller holds the DC states off around every use.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_CX0_H
#define DRIVERS_GPU_XE_DISPLAY_CX0_H

#include <stdint.h>

struct xe_de;

/* The PHY lanes a port's display side owns (a mask): lane 0, lane 1, both. */
#define XE_CX0_LANE0			1U
#define XE_CX0_LANE1			2U
#define XE_CX0_BOTH_LANES		3U

/* The signals a PHY carries. */
#define XE_CX0_DP			0U
#define XE_CX0_HDMI			1U

/*
 * A C10 PLL's settings: its port clock in kHz, the transmitter and
 * common registers, and the twenty PLL registers.
 */
struct xe_c10_pll {
	uint32_t clock_khz;
	uint8_t tx;
	uint8_t cmn;
	uint8_t pll[20];
};

/*
 * A C20 PLL's settings: its port clock in kHz, the transmitter, common
 * and MPLL configuration words of its SRAM context (MPLLB, eleven words,
 * when the transmitter configuration says so, else MPLLA, ten).
 */
struct xe_c20_pll {
	uint32_t clock_khz;
	uint16_t tx[3];
	uint16_t cmn[4];
	uint16_t mpll[11];
};

/*
 * A PHY's PLL settings for one link: C10 or C20, and whether the port's
 * clock is spread (ssc nonzero: the enable sets the port clock control's
 * spread spectrum bit of the PLL the link uses; drv_xe_cx0_pll_find()
 * leaves it 0, the panel's cold light sets what the takeover read).
 */
struct xe_cx0_pll {
	unsigned c10;
	unsigned signal;
	uint32_t clock_khz;
	unsigned ssc;
	struct xe_c10_pll c10_pll;
	struct xe_c20_pll c20_pll;
};

/*
 * The registers of a port's block drv_xe_cx0_register() reports: the three
 * buffer controls, the clock control, and lane 0's message bus control,
 * status and timer (lane 1's are four bytes further).
 */
#define XE_CX0_REGISTER_BUF_CTL1	0U
#define XE_CX0_REGISTER_BUF_CTL2	1U
#define XE_CX0_REGISTER_BUF_CTL3	2U
#define XE_CX0_REGISTER_CLOCK		3U
#define XE_CX0_REGISTER_M2P		4U
#define XE_CX0_REGISTER_P2M		5U
#define XE_CX0_REGISTER_TIMER		6U
#define XE_CX0_REGISTERS		7U

/*
 * One port's PHY: the display's registers, the DDI, the port's register
 * block in the PICA, the kind of PHY, the lanes the display owns and
 * whether the lanes are wired reversed; the caller also says whether the
 * port is a Type-C port's fixed connector (legacy, its C20 calibration is
 * redone on a protocol switch) or in DisplayPort alternate mode.  Kept by
 * the port's output; bus_errors counts the transactions that failed.
 */
struct xe_cx0 {
	struct xe_de *de;
	unsigned ddi;
	uint32_t base;
	/* The PHY's registers (XE_CX0_REGISTER_*, lane 0's for the message bus), from drv_xe_cx0_register() at the init. */
	uint32_t regs[XE_CX0_REGISTERS];
	unsigned c10;
	unsigned owned;
	unsigned reversal;
	unsigned legacy;
	unsigned dp_alt;
	unsigned bus_errors;
};

/*
 * ==== The PHY ====
 */

/*
 * Prepares a port's PHY: the DDI (ports.h), which PHY lanes the display
 * owns (a Type-C port in DisplayPort alternate mode with pin assignment D
 * owns only lane 0) and the lane reversal.  Returns 0, or EINVAL for a
 * DDI the display lacks.
 */
int
drv_xe_cx0_init(
	struct xe_cx0 *phy,
	struct xe_de *de,
	unsigned ddi,
	unsigned owned,
	unsigned reversal);

/*
 * Reads one byte of a PHY lane's register (lane 0 or 1).  Returns 0 with
 * the byte, ETIMEDOUT or EIO when the bus does not answer three times.
 */
int
drv_xe_cx0_read(
	struct xe_cx0 *phy,
	unsigned lane,
	uint16_t address,
	uint8_t *value);

/*
 * Writes one byte to a PHY register on every lane of a mask, committed
 * (acknowledged by the PHY) or not.  Returns 0, or the first lane's
 * error.
 */
int
drv_xe_cx0_write(
	struct xe_cx0 *phy,
	unsigned lanes,
	uint16_t address,
	uint8_t value,
	int committed);

/* Clears and sets bits of a PHY register on every lane of a mask (no write when nothing changes). */
int
drv_xe_cx0_rmw(
	struct xe_cx0 *phy,
	unsigned lanes,
	uint16_t address,
	uint8_t clear,
	uint8_t set,
	int committed);

/*
 * Enables the PHY's PLL for a link: the port's clock muxes, the lanes out
 * of reset, the PLL written, the lanes the link uses enabled, the port
 * clock asked for.  Returns 0, or ETIMEDOUT when the PLL does not lock
 * (logged), or a bus error.
 */
int
drv_xe_cx0_enable(
	struct xe_cx0 *phy,
	const struct xe_cx0_pll *pll,
	unsigned lanes);

/* Disables the PHY's PLL and gates the port clock. */
void
drv_xe_cx0_disable(
	struct xe_cx0 *phy);

/*
 * Sets the transmitters' swing and emphasis: for DisplayPort each lane's
 * from its training setting (dp.h), for HDMI the table's default.
 * Returns 0 or a bus error.
 */
int
drv_xe_cx0_levels(
	struct xe_cx0 *phy,
	const struct xe_cx0_pll *pll,
	const uint8_t *lane_set,
	unsigned lanes);

/*
 * Reads a C10 PHY's PLL as it runs (the takeover keeps it for the panel's
 * cold light): the message bus access of lane 0 asked for in its
 * VDR_CONTROL (a read-modify-write), then the twenty PLL bytes, the
 * transmitter and the common byte read from lane 0 whatever the lane
 * reversal.  Writes nothing else.  pll->clock_khz is left 0.
 *
 * Input: phy made by drv_xe_cx0_init() for a C10 port; pll not NULL.
 *
 * Returns 0, or the message bus's error (pll is then partly written and
 * must not be used).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_cx0_phy.c
 * (intel_c10pll_readout_hw_state()).
 */
int
drv_xe_cx0_c10_readout(
	struct xe_cx0 *phy,
	struct xe_c10_pll *pll);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Finds a PLL's settings for a port clock: the C10 tables for a C10 PHY
 * (DisplayPort's four rates, HDMI's listed clocks), the C20 DisplayPort
 * tables, or for C20 HDMI the settings worked out for any TMDS clock from
 * 25.175 to 600 MHz.  Returns 0, or EINVAL for a clock the PHY cannot make.
 */
int
drv_xe_cx0_pll_find(
	unsigned c10,
	unsigned signal,
	uint32_t clock_khz,
	struct xe_cx0_pll *pll);

/* Works out the C20 settings for an HDMI TMDS clock in kHz.  Returns 0, or EINVAL outside 25175 to 600000. */
int
drv_xe_c20_hdmi_pll(
	uint32_t clock_khz,
	struct xe_c20_pll *pll);

/*
 * Reports the C20 transmitter word 1 of an HDMI TMDS link on a display of
 * the given traits: termination 4 and miscellaneous control 5 on display
 * 20, termination 2 and control 7 on display 14, control 3 on its
 * U-series parts.  drv_xe_c20_hdmi_pll() fills display 20's; the PHY's
 * programming writes the display's.
 */
uint16_t
drv_xe_c20_hdmi_tx1(
	uint32_t traits);

/*
 * Reports the start of a port's register block (0 for a DDI the display
 * lacks).  On a display with XE_DISPLAY_LEGACY_AB the blocks of ports A
 * and B are laid out apart from the Type-C ports' and their first buffer
 * control is not at the start: take a register's offset from
 * drv_xe_cx0_register().
 */
uint32_t
drv_xe_cx0_base(
	uint32_t traits,
	unsigned ddi);

/*
 * Reports the offset of one of a port's registers (XE_CX0_REGISTER_*; 0
 * for a DDI the display lacks or a register it has not), on a display of
 * the given traits.  The takeover reads the firmware's words from these.
 */
uint32_t
drv_xe_cx0_register(
	uint32_t traits,
	unsigned ddi,
	unsigned which);

/*
 * Reports the entry of a swing and emphasis table for a DisplayPort
 * training setting (swing and pre-emphasis levels), as the ten-entry
 * tables order them.
 */
unsigned
drv_xe_cx0_level_index(
	uint8_t lane_set);

/*
 * Reports the transmitters a link leaves off (bit i for transmitter i,
 * two per PHY lane): the ones past the link's lanes, counted from the
 * other end when the lanes are reversed.
 */
unsigned
drv_xe_cx0_disabled_tx(
	unsigned lanes,
	unsigned reversal,
	unsigned dp_alt);

#endif /* DRIVERS_GPU_XE_DISPLAY_CX0_H */
