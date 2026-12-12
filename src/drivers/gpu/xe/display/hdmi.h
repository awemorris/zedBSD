/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HDMI and DVI over TMDS (hdmi.c).
 *
 * What an HDMI output needs beyond its PHY and transcoder: the highest
 * TMDS clock the source drives, the sink's status and control channel
 * (SCDC) for the clocks above 340 MHz, where HDMI 2.0 scrambles the
 * signal and divides the TMDS clock by four (the bit clock ratio 1/40),
 * and the AVI InfoFrame that tells an HDMI sink the picture's format.  A
 * DVI sink gets neither.
 *
 * The AVI InfoFrame says RGB with no video format code, so the sink takes
 * the full quantization range the pipe sends.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_HDMI_H
#define DRIVERS_GPU_XE_DISPLAY_HDMI_H

#include <stdint.h>

struct xe_de;
struct xe_port;

/* The TMDS clock above which HDMI 2.0 scrambles, in kHz. */
#define XE_HDMI_SCRAMBLE_KHZ		340000U

/* The bytes of the AVI InfoFrame as the transcoder's data registers take it. */
#define XE_HDMI_DIP_BYTES		32U

/*
 * ==== The sink and the transcoder ====
 */

/*
 * Sets the sink's TMDS configuration over its SCDC on a DDC pin:
 * scrambling and the 1/40 bit clock ratio (high nonzero) or neither.
 * Returns 0, or the transfer's error.
 */
int
drv_xe_hdmi_scdc_set(
	struct xe_de *de,
	unsigned pin,
	int high);

/* Reads whether the sink sees the scrambled signal.  Returns 0 with *scrambled, or the transfer's error. */
int
drv_xe_hdmi_scdc_status(
	struct xe_de *de,
	unsigned pin,
	int *scrambled);

/* Sends the AVI InfoFrame on a transcoder's data island (enable nonzero) or stops it. */
void
drv_xe_hdmi_avi(
	struct xe_de *de,
	unsigned transcoder,
	int enable);

/*
 * ==== The arithmetic (host-tested) ====
 */

/* Reports the highest TMDS clock the source drives on a port, in kHz: 600 MHz, or the VBT's lower limit. */
uint32_t
drv_xe_hdmi_source_khz(
	const struct xe_port *port);

/* Reports nonzero when a TMDS clock in kHz needs scrambling and the 1/40 ratio. */
int
drv_xe_hdmi_scrambles(
	uint32_t tmds_khz);

/*
 * Builds the AVI InfoFrame as the data registers take it: the three
 * header bytes, an unused byte, the checksum and the data bytes.
 */
void
drv_xe_hdmi_avi_bytes(
	uint8_t *bytes);

#endif /* DRIVERS_GPU_XE_DISPLAY_HDMI_H */
