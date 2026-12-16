/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A test of the register constants and the macros that compute an offset from
 * an index.
 *
 * Every expected number is worked out by hand from the layouts in the
 * comments of the header, never taken from the header itself: a stream
 * descriptor is 0x20 bytes from 0x80, a PDI map register is 4 bytes apart from
 * 0x16, a Cadence data port block is 0x80 bytes apart from 0x100 with the
 * second bank 0x18 bytes after the first, and so on.
 */

#include <stdint.h>
#include <stdio.h>

#include "ace-regs.h"
#include "check.h"
#include "fake-kern.h"

static void
test_stream_registers(void)
{
	/* Stream 0 starts at 0x80 and stream 4 at 0x80 + 4 * 0x20 = 0x100. */
	CHECK_EQ_U32(ACE_STREAM_REG(0, ACE_SD_CTL), 0x80);
	CHECK_EQ_U32(ACE_STREAM_REG(4, ACE_SD_CTL), 0x100);
	CHECK_EQ_U32(ACE_STREAM_REG(4, ACE_SD_STS), 0x103);
	CHECK_EQ_U32(ACE_STREAM_REG(4, ACE_SD_BDLPL), 0x118);
	CHECK_EQ_U32(ACE_STREAM_REG(4, ACE_SD_BDLPU), 0x11C);
	CHECK_EQ_U32(ACE_STREAM_REG(1, ACE_SD_CBL), 0xA8);
	CHECK_EQ_U32(ACE_STREAM_REG(1, ACE_SD_LVI), 0xAC);
	CHECK_EQ_U32(ACE_STREAM_REG(1, ACE_SD_FMT), 0xB2);

	/* The position of stream 0 is at 0x1084, stream 3 at 0x1084 + 0x60. */
	CHECK_EQ_U32(ACE_STREAM_DPIB(0), 0x1084);
	CHECK_EQ_U32(ACE_STREAM_DPIB(3), 0x10E4);

	/* The control byte: reset is bit 0, run is bit 1, the tag bits 23:20. */
	CHECK_EQ_U32(ACE_SD_CTL_SRST, 1);
	CHECK_EQ_U32(ACE_SD_CTL_RUN, 2);
	CHECK_EQ_U32(ACE_SD_CTL_TAG_MASK, 0xFU << ACE_SD_CTL_TAG_SHIFT);
	CHECK_EQ_U32(ACE_SD_CTL_TAG_SHIFT, 20);

	/* The status events are the three interrupt bits 4:2. */
	CHECK_EQ_U32(ACE_SD_STS_EVENTS,
		     ACE_SD_STS_BCIS | ACE_SD_STS_FIFOE | ACE_SD_STS_DESE);
	CHECK_EQ_U32(ACE_SD_STS_EVENTS, 0x1C);
}

static void
test_controller_fields(void)
{
	/* The capability register's three counts. */
	CHECK_EQ_U32(ACE_GCAP_BSS_MASK, 0x1FU << ACE_GCAP_BSS_SHIFT);
	CHECK_EQ_U32(ACE_GCAP_ISS_MASK, 0xFU << ACE_GCAP_ISS_SHIFT);
	CHECK_EQ_U32(ACE_GCAP_OSS_MASK, 0xFU << ACE_GCAP_OSS_SHIFT);
	CHECK_EQ_U32(ACE_GCAP_ISS_SHIFT, 8);
	CHECK_EQ_U32(ACE_GCAP_OSS_SHIFT, 12);
	CHECK_EQ_U32(ACE_GCAP_BSS_SHIFT, 3);

	/* The interrupt bits: stream bits 29:0, controller 30, global 31. */
	CHECK_EQ_U32(ACE_INT_STREAM_MASK, 0x3FFFFFFFU);
	CHECK_EQ_U32(ACE_INT_CIE, 1U << 30);
	CHECK_EQ_U32(ACE_INT_GIE, 1U << 31);
	CHECK_EQ_U32(ACE_INTSTS_CIS, 1U << 30);
	CHECK_EQ_U32(ACE_INTSTS_GIS, 1U << 31);

	/* The state-change mask is fifteen bits. */
	CHECK_EQ_U32(ACE_STATESTS_MASK, 0x7FFF);

	/* The clock-gating bit is bit 6 of the PCI register at 0x48. */
	CHECK_EQ_U32(ACE_PCI_CGCTL, 0x48);
	CHECK_EQ_U32(ACE_PCI_CGCTL_MISCBDCGE, 1U << 6);
	CHECK_EQ_U32(ACE_PCI_TCSEL, 0x44);
	CHECK_EQ_U32(ACE_PCI_TCSEL_MASK, 7);
}

static void
test_link_fields(void)
{
	/* The sublink-0 power bits of the link control register. */
	CHECK_EQ_U32(1U << ACE_LCTL_SPA_SHIFT, 0x00010000U);
	CHECK_EQ_U32(1U << ACE_LCTL_CPA_SHIFT, 0x00800000U);
	CHECK_EQ_U32(ACE_LCTL_INTEN, 0x20);
	CHECK_EQ_U32(ACE_LCTL_INTSTS, 0x80000000U);

	/* The link capability's flags and sublink count. */
	CHECK_EQ_U32(ACE_LCAP_ALT, 1U << 28);
	CHECK_EQ_U32(ACE_LCAP_INTC, 1U << 27);
	CHECK_EQ_U32(ACE_LCAP_SLCOUNT_MASK, 7U << ACE_LCAP_SLCOUNT_SHIFT);

	/* The extended-link pointer: identifier 31:24, pointer 19:0. */
	CHECK_EQ_U32(ACE_LEPTR_ID_MASK << ACE_LEPTR_ID_SHIFT, 0xFF000000U);
	CHECK_EQ_U32(ACE_LEPTR_PTR_MASK, 0xFFFFF);

	/* The synchronisation period for a 38.4 MHz clock is 38400 / 4 - 1. */
	CHECK_EQ_U32(38400U / 4U - 1U, 0x257F);
	CHECK(0x257FU <= ACE_LSYNC_SYNCPRD_MASK);
	CHECK_EQ_U32(ACE_LSYNC_SYNCPU, 1U << 20);

	/* The SoundWire link layout behind a pointer of 0x30000. */
	CHECK_EQ_U32(ACE_SDW_LEPTR_EXPECTED, 0x30000);
	CHECK_EQ_U32(ACE_SDW_LEPTR_EXPECTED + ACE_SDW_CDNS_OFFSET, 0x30100);
	CHECK_EQ_U32(ACE_SDW_LEPTR_EXPECTED + ACE_SDW_CDNS_OFFSET +
		     ACE_SDW_CDNS_IP_OFFSET, 0x34100);
	CHECK_EQ_U32(ACE_SDW_LEPTR_EXPECTED + ACE_SDW_VS_SHIM_OFFSET,
		     0x36000);
	CHECK_EQ_U32(ACE_SDW_INSTANCE_STRIDE, 0x8000);
}

static void
test_shim_fields(void)
{
	uint32_t value;

	/* The map register of PDI 2 is at 0x16 + 2 * 4 = 0x1E. */
	CHECK_EQ_U32(ACE_SHIM_PCMSYCM(0), 0x16);
	CHECK_EQ_U32(ACE_SHIM_PCMSYCM(2), 0x1E);
	CHECK_EQ_U32(ACE_SHIM_PCMSYCM(3), 0x22);
	CHECK_EQ_U32(ACE_SHIM_PCMSYCHC(3), 0x20);

	/*
	 * A playback map of two channels (lowest 0, highest 1) on tag 1 is
	 * 1 << 4 | 1 << 8 = 0x0110, and a capture map has bit 15 as well.
	 */
	value = (1U << ACE_PCMSYCM_HIGH_SHIFT) | (1U << ACE_PCMSYCM_TAG_SHIFT);
	CHECK_EQ_U32(value, 0x0110);
	CHECK_EQ_U32(value | ACE_PCMSYCM_CAPTURE, 0x8110);
	CHECK_EQ_U32(ACE_PCMSYCM_TAG_MASK, 0x3FU << ACE_PCMSYCM_TAG_SHIFT);

	/* The stream counts of the SHIM capability register. */
	CHECK_EQ_U32(ACE_SHIM_PCMSCAP_OSS_MASK,
		     0xFU << ACE_SHIM_PCMSCAP_OSS_SHIFT);
	CHECK_EQ_U32(ACE_SHIM_PCMSCAP_BSS_MASK,
		     0x1FU << ACE_SHIM_PCMSCAP_BSS_SHIFT);

	/*
	 * The activity-timing value of the X9: DACTQE (bit 0), DODS (bit 1),
	 * DOAIS of 3 (bits 4:3) and DOAISE (bit 5) make 0x003B.
	 */
	value = ACE_ACTMCTL_DACTQE | ACE_ACTMCTL_DODS |
		(3U << ACE_ACTMCTL_DOAIS_SHIFT) | ACE_ACTMCTL_DOAISE;
	CHECK_EQ_U32(value, 0x003B);
	CHECK_EQ_U32(ACE_ACTMCTL_DOAIS_MASK, 3U << ACE_ACTMCTL_DOAIS_SHIFT);
	CHECK_EQ_U32(ACE_ACTMCTL_CLDS_MASK, 0x1FU << ACE_ACTMCTL_CLDS_SHIFT);
	CHECK_EQ_U32(ACE_ACTMCTL_DODSE2_MASK,
		     3U << ACE_ACTMCTL_DODSE2_SHIFT);
	CHECK_EQ_U32(ACE_ACTMCTL_CLDE, 1U << 15);

	/* The clock source field sits in bits 29:27 of the control. */
	CHECK_EQ_U32(ACE_VS_LVSCTL_MLCS_MASK, 7U << ACE_VS_LVSCTL_MLCS_SHIFT);
}

static void
test_cadence_registers(void)
{
	/* A frame of 50 rows (index 1) and 8 columns (index 3). */
	CHECK_EQ_U32((1U << SDW_CDNS_FRAME_ROW_SHIFT) | 3U, 0x0B);
	CHECK_EQ_U32(SDW_CDNS_FRAME_ROW_MASK, 0x1FU << SDW_CDNS_FRAME_ROW_SHIFT);

	/* Port 2 starts at 0x100 + 2 * 0x80 = 0x200 in the first bank. */
	CHECK_EQ_U32(SDW_CDNS_B_DP_CONFIG(2, 0), 0x200);
	CHECK_EQ_U32(SDW_CDNS_B_DP_CH_EN(2, 0), 0x204);
	CHECK_EQ_U32(SDW_CDNS_B_DP_SAMPLE_CTRL(2, 0), 0x208);
	CHECK_EQ_U32(SDW_CDNS_B_DP_OFFSET_CTRL(2, 0), 0x20C);
	CHECK_EQ_U32(SDW_CDNS_B_DP_HCTRL(2, 0), 0x210);

	/* The second bank is 0x18 bytes after the first. */
	CHECK_EQ_U32(SDW_CDNS_B_DP_CONFIG(2, 1), 0x218);
	CHECK_EQ_U32(SDW_CDNS_B_DP_CH_EN(3, 1), 0x29C);
	CHECK_EQ_U32(SDW_CDNS_B_DP_HCTRL(2, 1), 0x228);

	/* The port control and the PDI configuration. */
	CHECK_EQ_U32(SDW_CDNS_B_PORTCTRL(2), 0x230);
	CHECK_EQ_U32(SDW_CDNS_B_PDI_CONFIG(0), 0x1100);
	CHECK_EQ_U32(SDW_CDNS_B_PDI_CONFIG(3), 0x1130);

	/* The command and response FIFO is eight words from 0x80. */
	CHECK_EQ_U32(SDW_CDNS_IP_FIFO(0), 0x80);
	CHECK_EQ_U32(SDW_CDNS_IP_FIFO(7), 0x9C);
	CHECK_EQ_U32(SDW_CDNS_FIFO_WORDS, 8);

	/* The data port fields. */
	CHECK_EQ_U32(SDW_CDNS_DP_CONFIG_WL_MASK,
		     0x1FU << SDW_CDNS_DP_CONFIG_WL_SHIFT);
	CHECK_EQ_U32(SDW_CDNS_DP_CONFIG_DAT_MASK,
		     3U << SDW_CDNS_DP_CONFIG_DAT_SHIFT);
	CHECK_EQ_U32(SDW_CDNS_DP_CONFIG_BGC_MASK,
		     3U << SDW_CDNS_DP_CONFIG_BGC_SHIFT);
	CHECK_EQ_U32(SDW_CDNS_DP_CONFIG_BPM, 1U << 18);
	CHECK_EQ_U32(SDW_CDNS_DP_HCTRL_START_MASK,
		     0xFU << SDW_CDNS_DP_HCTRL_START_SHIFT);
	CHECK_EQ_U32(SDW_CDNS_DP_OFFSET2_MASK,
		     0xFFU << SDW_CDNS_DP_OFFSET2_SHIFT);

	/* The two spaces are told apart: the IP space starts 0x4000 on. */
	CHECK_EQ_U32(SDW_CDNS_IP_BASE, 0x4000);
	CHECK_EQ_U32(SDW_CDNS_B_CONTROL, 0x04);
	CHECK_EQ_U32(SDW_CDNS_IP_CONTROL, 0x04);
	CHECK_EQ_U32(SDW_CDNS_B_CONFIG_UPDATE, 0x18);
	CHECK_EQ_U32(SDW_CDNS_B_FIFOSTAT, 0x7C);
	CHECK_EQ_U32(SDW_CDNS_B_FIFOLEVEL, 0x78);
	CHECK_EQ_U32(SDW_CDNS_B_STAT, 0x40);
	CHECK_EQ_U32(SDW_CDNS_B_INTSTAT, 0x44);
	CHECK_EQ_U32(SDW_CDNS_B_INTMASK, 0x48);
	CHECK_EQ_U32(SDW_CDNS_B_SLAVE_STAT, 0x50);

	/* The control bits are the ones that clear themselves. */
	CHECK_EQ_U32(SDW_CDNS_B_CONTROL_CMD_RST, 1U << 7);
	CHECK_EQ_U32(SDW_CDNS_B_CONTROL_SOFT_RST, 1U << 6);
	CHECK_EQ_U32(SDW_CDNS_B_CONTROL_HW_RST, 1U << 4);
	CHECK_EQ_U32(SDW_CDNS_B_CONTROL_CLK_STOP_CLR, 1U << 2);
	CHECK_EQ_U32(SDW_CDNS_IP_CONTROL_SW_RST, 1U << 5);
	CHECK_EQ_U32(SDW_CDNS_IP_CONTROL_CMD_ACCEPT, 1U << 1);
	CHECK_EQ_U32(SDW_CDNS_IP_CONTROL_BLOCK_WAKE, 1U << 0);
	CHECK_EQ_U32(SDW_CDNS_IP_CONFIG_MMASTER, 1U << 7);

	/* The interrupt bits the driver unmasks and the one it does not. */
	CHECK_EQ_U32(SDW_CDNS_INT_IRQ, 1U << 31);
	CHECK_EQ_U32(SDW_CDNS_INT_SLAVE_MASK, 0xFU << 12);
	CHECK_EQ_U32(SDW_CDNS_INT_RX_WL, 1U << 2);
	CHECK_EQ_U32(SDW_CDNS_STAT_ACTIVE_BANK, 1U << 20);
	CHECK_EQ_U32(SDW_CDNS_FIFOSTAT_AVAIL_MASK, 0x3F);
}

int
main(void)
{
	static void (*const cases[])(void) = {
		test_stream_registers,
		test_controller_fields,
		test_link_fields,
		test_shim_fields,
		test_cadence_registers
	};
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index]();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-regs: case %u failed\n", index);
			failed = 1;
		}
	}
	return failed;
}
