/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HDMI and DVI over TMDS (see hdmi.h).
 *
 * The SCDC's TMDS configuration register is read, its scrambling and bit
 * clock ratio bits changed, and written back, before the TMDS signal
 * starts; the source sets the same two in the transcoder's DDI function
 * (pipe.c).  The AVI InfoFrame goes out through the transcoder's video
 * data island: its enable is cleared, the data registers written (all
 * eight words, the unused ones zero, so the hardware's ECC is right), and
 * the enable set again.
 */

#include "hdmi.h"
#include "gmbus.h"
#include "ports.h"
#include "power-well.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/*
 * The SCDC's registers: the TMDS configuration (scrambling in bit 0, the
 * 1/40 bit clock ratio in bit 1) and the scrambler status (bit 0).
 *
 * Values referenced: HDMI 2.0 (the status and control data channel), as
 * Linux 6.12 include/drm/display/drm_scdc.h names them (SCDC_TMDS_CONFIG,
 * SCDC_SCRAMBLING_ENABLE, SCDC_TMDS_BIT_CLOCK_RATIO_BY_40,
 * SCDC_SCRAMBLER_STATUS, SCDC_SCRAMBLING_STATUS) and Linux 6.12.5
 * drivers/gpu/drm/display/drm_scdc_helper.c (SCDC_I2C_SLAVE_ADDRESS).
 */
#define XE_SCDC_TMDS_CONFIG		0x20U
#define XE_SCDC_SCRAMBLING		0x01U
#define XE_SCDC_RATIO_40		0x02U
#define XE_SCDC_SCRAMBLER_STATUS	0x21U
#define XE_SCDC_SCRAMBLED		0x01U

/*
 * The highest TMDS clock display 13 and later drives, in kHz.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_hdmi.c
 * (intel_hdmi_source_max_tmds_clock()).
 */
#define XE_HDMI_SOURCE_KHZ		600000U

/*
 * A transcoder's video data island: its control (the AVI enable, bit 12)
 * and the AVI data registers, the transcoders 4 KiB apart; the data's
 * layout (the header, an unused byte, then the checksum and the data
 * bytes).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_regs.h (_HSW_VIDEO_DIP_CTL_A,
 * _HSW_VIDEO_DIP_AVI_DATA_A, VIDEO_DIP_ENABLE_AVI_HSW, VIDEO_DIP_DATA_SIZE)
 * and intel_hdmi.c (intel_write_infoframe(): the hole at byte 3,
 * hsw_write_infoframe()).
 */
#define XE_DIP_CONTROL			0x60200U
#define XE_DIP_AVI_DATA			0x60220U
#define XE_DIP_TRANSCODER_STRIDE	0x1000U
#define XE_DIP_AVI_ENABLE		0x00001000U

/*
 * The AVI InfoFrame: type 0x82, version 2, 13 data bytes; data byte 1
 * says RGB (bits 6:5 zero) with the active format present (bit 4), data
 * byte 2 the active format the same as the picture (8), the rest zero (no
 * colorimetry, default quantization, no video format code).
 *
 * Values referenced: CTA-861-G (the AVI InfoFrame), as Linux v6.8.12
 * drivers/video/hdmi.c packs it (hdmi_avi_infoframe_pack_only():
 * HDMI_INFOFRAME_TYPE_AVI, HDMI_AVI_INFOFRAME_SIZE, the active format
 * present bit, HDMI_ACTIVE_ASPECT_PICTURE).
 */
#define XE_AVI_TYPE			0x82U
#define XE_AVI_VERSION			0x02U
#define XE_AVI_LENGTH			13U
#define XE_AVI_ACTIVE_PRESENT		0x10U
#define XE_AVI_ASPECT_PICTURE		0x08U

/*
 * Sets the sink's scrambling and bit clock ratio.
 *
 * Procedure referenced: Linux 6.12.5 drivers/gpu/drm/display/
 * drm_scdc_helper.c (drm_scdc_set_scrambling(),
 * drm_scdc_set_high_tmds_clock_ratio(): read, change, write) and Linux
 * 6.18.67 drivers/gpu/drm/i915/display/intel_hdmi.c
 * (intel_hdmi_handle_sink_scrambling()).
 */
int
drv_xe_hdmi_scdc_set(
	struct xe_de *de,
	unsigned pin,
	int high)
{
	uint8_t bytes[2];
	uint8_t config;
	int error;

	/* The configuration as the sink has it. */
	error = drv_xe_gmbus_read(de, pin, XE_GMBUS_NO_SEGMENT, XE_GMBUS_SCDC, XE_SCDC_TMDS_CONFIG, &config, 1U);
	if (error != 0)
		return error;

	/* Both bits as asked, written back at the offset. */
	config &= (uint8_t)~(XE_SCDC_SCRAMBLING | XE_SCDC_RATIO_40);
	if (high)
		config |= XE_SCDC_SCRAMBLING | XE_SCDC_RATIO_40;
	bytes[0] = XE_SCDC_TMDS_CONFIG;
	bytes[1] = config;
	error = drv_xe_gmbus_write(de, pin, XE_GMBUS_SCDC, bytes, 2U);
	if (error != 0)
		return error;

	/* Succeeded: the sink is set. */
	return 0;
}

/*
 * Reads the sink's scrambler status.
 */
int
drv_xe_hdmi_scdc_status(
	struct xe_de *de,
	unsigned pin,
	int *scrambled)
{
	uint8_t status;
	int error;

	/* The status byte. */
	error = drv_xe_gmbus_read(de, pin, XE_GMBUS_NO_SEGMENT, XE_GMBUS_SCDC, XE_SCDC_SCRAMBLER_STATUS, &status, 1U);
	if (error != 0)
		return error;

	/* Succeeded: whether the sink sees it scrambled. */
	*scrambled = (status & XE_SCDC_SCRAMBLED) != 0U;
	return 0;
}

/*
 * Sends or stops the AVI InfoFrame.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_hdmi.c (hsw_write_infoframe(),
 * hsw_set_infoframes()).
 */
void
drv_xe_hdmi_avi(
	struct xe_de *de,
	unsigned transcoder,
	int enable)
{
	uint8_t bytes[XE_HDMI_DIP_BYTES];
	uint32_t control;
	uint32_t data;
	uint32_t word;
	unsigned index;

	/* The frame off while its data changes. */
	control = XE_DIP_CONTROL + transcoder * XE_DIP_TRANSCODER_STRIDE;
	data = XE_DIP_AVI_DATA + transcoder * XE_DIP_TRANSCODER_STRIDE;
	(void)drv_xe_de_rmw(de, control, XE_DIP_AVI_ENABLE, 0U);
	if (!enable)
		return;

	/* Every data word, the first byte in the low byte. */
	drv_xe_hdmi_avi_bytes(bytes);
	for (index = 0U; index < XE_HDMI_DIP_BYTES; index += 4U) {
		word = (uint32_t)bytes[index] |
			((uint32_t)bytes[index + 1U] << 8) |
			((uint32_t)bytes[index + 2U] << 16) |
			((uint32_t)bytes[index + 3U] << 24);
		drv_xe_de_write(de, data + index, word);
	}

	/* The frame on. */
	(void)drv_xe_de_rmw(de, control, 0U, XE_DIP_AVI_ENABLE);
}

/* Reports the highest TMDS clock the source drives on a port. */
uint32_t
drv_xe_hdmi_source_khz(
	const struct xe_port *port)
{
	/* The VBT's lower limit, when it gives one. */
	if (port->max_tmds_khz != 0U && port->max_tmds_khz < XE_HDMI_SOURCE_KHZ)
		return port->max_tmds_khz;

	/* Succeeded: display 20's own. */
	return XE_HDMI_SOURCE_KHZ;
}

/* Reports nonzero when a TMDS clock needs scrambling. */
int
drv_xe_hdmi_scrambles(
	uint32_t tmds_khz)
{
	/* Above 340 MHz. */
	if (tmds_khz > XE_HDMI_SCRAMBLE_KHZ)
		return 1;

	/* At or below. */
	return 0;
}

/*
 * Builds the AVI InfoFrame: the header, the unused byte, the checksum
 * that makes all the frame's bytes sum to zero, the data bytes.
 */
void
drv_xe_hdmi_avi_bytes(
	uint8_t *bytes)
{
	unsigned sum;
	unsigned index;

	kern_memset(bytes, 0, XE_HDMI_DIP_BYTES);

	/* The header, and after the unused byte the data bytes from 5. */
	bytes[0] = XE_AVI_TYPE;
	bytes[1] = XE_AVI_VERSION;
	bytes[2] = XE_AVI_LENGTH;
	bytes[5] = XE_AVI_ACTIVE_PRESENT;
	bytes[6] = XE_AVI_ASPECT_PICTURE;

	/* The checksum over the header and the thirteen data bytes. */
	sum = (unsigned)bytes[0] + bytes[1] + bytes[2];
	for (index = 0U; index < XE_AVI_LENGTH; index++)
		sum += bytes[5U + index];
	bytes[4] = (uint8_t)(0x100U - (sum & 0xffU));
}
