/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The light of the panel the firmware lit (backlight.c).
 *
 * The VBT the firmware keeps in its OpRegion says how the panel's light
 * is driven: by the display's PWM (one of two south display controllers)
 * or by the panel itself over the eDP AUX channel (the VESA brightness
 * registers of its DPCD).  The driver keeps the firmware's PWM period,
 * polarity and enable, and the panel's mode the firmware set, and changes
 * the brightness only: the kernel's backlight class publishes it as a
 * backlight device, and the display's power request (GPU_DISPLAY_POWER)
 * turns the light off and on.  A light the VBT puts elsewhere, or one the
 * driver cannot reach, is not offered.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_BACKLIGHT_H
#define DRIVERS_GPU_XE_DISPLAY_BACKLIGHT_H

#include <stddef.h>
#include <stdint.h>

struct xe_device;

/* How the panel's light is driven. */
#define XE_LIGHT_NONE			0
#define XE_LIGHT_PWM			1
#define XE_LIGHT_AUX			2
#define XE_LIGHT_INTEL			3

/*
 * The VBT's description of the panel's light: whether it names a PWM
 * light at all, the panel's entry, the control method (2: the display's
 * PWM, 5: the VESA eDP AUX interface), the controller, the polarity and
 * the least brightness on an 8-bit scale.
 */
struct xe_vbt_light {
	int present;
	unsigned panel_type;
	unsigned method;
	unsigned controller;
	int active_low;
	uint32_t min_brightness;
};

/* The control methods of the VBT's backlight block that the driver drives. */
#define XE_VBT_METHOD_DISPLAY		2U
#define XE_VBT_METHOD_VESA_AUX		5U

/*
 * ==== The device (bootfb.c calls these) ====
 */

/*
 * Finds and offers the light of the panel the firmware's pipe shows,
 * through the DDI port that pipe's transcoder drives.  Returns 0 with the light
 * published, or the reason it is not (logged): ENOENT without a VBT or a
 * light it names, ENOTSUP for a method the driver does not drive, EIO for
 * a light that does not answer.
 */
int
drv_xe_backlight_init(
	struct xe_device *device,
	unsigned pipe);

/* Reports nonzero when the panel's light is offered. */
int
drv_xe_backlight_ready(
	const struct xe_device *device);

/* Reports nonzero while the light was turned off by the display's power request. */
int
drv_xe_backlight_off(
	const struct xe_device *device);

/* Turns the light on (nonzero) or off.  Returns 0, EOPNOTSUPP without the light, or EIO. */
int
drv_xe_backlight_power(
	struct xe_device *device,
	int on);

/*
 * Reads the physical size of the panel the firmware's pipe shows from its
 * EDID over the eDP AUX channel of the port that pipe's transcoder drives.
 * Returns 0 with the size in millimetres, or the reason it is not known
 * (ENOENT, or the AUX channel's error).
 */
int
drv_xe_panel_size_mm(
	struct xe_device *device,
	unsigned pipe,
	uint32_t *width_mm,
	uint32_t *height_mm);

/* Withdraws the light and turns it on again; nothing may use it any more. */
void
drv_xe_backlight_fini(
	struct xe_device *device);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Reads the panel's light from a VBT: the panel type from the LFP options,
 * then its entry of the LFP backlight block.  Returns 0 (present zero
 * when the panel's light is not a PWM light), or EINVAL for a VBT that
 * does not check or lacks the blocks.
 */
int
drv_xe_vbt_light(
	const uint8_t *vbt,
	size_t size,
	struct xe_vbt_light *light);

/*
 * Reads the luminance range in nits from an EDID's HDR static metadata
 * (the base block and its extensions, length bytes in all).  Returns 0
 * with the range, or ENOENT when the EDID has none.
 */
int
drv_xe_edid_luminance(
	const uint8_t *edid,
	size_t length,
	uint32_t *min_nits,
	uint32_t *max_nits);

/*
 * Reads the panel's physical size in millimetres from its EDID's base
 * block (the maximum image size in centimetres, bytes 21 and 22, times
 * 10).  Returns 0 with the size, or ENOENT for a block that does not check
 * or gives no size (a zero byte: unknown, or an aspect ratio).
 */
int
drv_xe_edid_size_mm(
	const uint8_t *edid,
	size_t length,
	uint32_t *width_mm,
	uint32_t *height_mm);

/* Reports the PWM duty for a percentage between the least duty and the period. */
uint32_t
drv_xe_light_duty(
	uint32_t percent,
	uint32_t min_duty,
	uint32_t period);

/* Reports the percentage a duty gives between the least duty and the period, rounded to the nearest. */
uint32_t
drv_xe_light_percent(
	uint32_t duty,
	uint32_t min_duty,
	uint32_t period);

#endif /* DRIVERS_GPU_XE_DISPLAY_BACKLIGHT_H */
