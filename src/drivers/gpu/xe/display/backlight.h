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

/* Withdraws the light and turns it on again; nothing may use it any more. */
void
drv_xe_backlight_fini(
	struct xe_device *device);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Finds the VBT in an 8 KiB OpRegion at physical address asls: its
 * physical address and size (the raw VBT the version 2 OpRegion names, or
 * the copy in mailbox 4, *in_mailbox nonzero).  Returns 0, or EINVAL.
 */
int
drv_xe_vbt_locate(
	const uint8_t *opregion,
	size_t size,
	uint64_t asls,
	uint64_t *address,
	uint32_t *vbt_size,
	int *in_mailbox);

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

/*
 * Builds an AUX request's bytes: the native write (write nonzero) or read
 * of count bytes at a DPCD address, then the data to write.  Returns the
 * request's length.
 */
unsigned
drv_xe_aux_request(
	uint8_t *message,
	int write,
	uint32_t address,
	const uint8_t *data,
	unsigned count);

/* Packs up to four bytes into an AUX data register, the first in the high byte. */
uint32_t
drv_xe_aux_pack(
	const uint8_t *bytes,
	unsigned count);

/* Unpacks an AUX data register into up to four bytes. */
void
drv_xe_aux_unpack(
	uint32_t word,
	uint8_t *bytes,
	unsigned count);

/* Reports the AUX control and data registers of a DDI port's channel on display 20 (0 for a port without one). */
uint32_t
drv_xe_aux_control(
	unsigned port);

#endif /* DRIVERS_GPU_XE_DISPLAY_BACKLIGHT_H */
