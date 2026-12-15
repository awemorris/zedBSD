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
 * ==== The sleep and the panel's power (the native display calls these) ====
 */

/*
 * Holds the light for a system sleep: under the backlight's mutex the
 * light's hold (XE_HOLD_LIGHT) is set, so a request of the sysctl or of
 * drv_xe_backlight_power() is recorded only.  The light is already off
 * (the panel's cold power off turned it off).  Without the light nothing
 * is done.  May sleep.
 */
void
drv_xe_backlight_sleep(
	struct xe_device *device);

/*
 * Ends the light's hold after a system sleep, under the backlight's mutex.
 * When the panel is lit (drv_xe_native_lit() 1) the light comes on as
 * drv_xe_backlight_light() lights it, at the recorded brightness, and the
 * power off hold of the light is cleared; when it is not (whatever the
 * panel's wanted power), the light stays off and the power off hold of
 * the light is set.  Then the sleep's hold is cleared.  Without the light
 * nothing is done.  May sleep.
 */
void
drv_xe_backlight_wake(
	struct xe_device *device);

/*
 * Turns the light off for the panel's cold power off, under the
 * backlight's mutex: the power off hold of the light set, the panel's
 * BLC enable cleared and T9 waited for (drv_xe_native_pps_light(device,
 * 0)), then the brightness 0 and the TCON control over AUX.  It writes the
 * hardware even while the sleep's hold is set.  The brightness asked is
 * kept.  Without the light nothing is done.  May sleep.
 */
void
drv_xe_backlight_dark(
	struct xe_device *device);

/*
 * Turns the light on after the panel's cold power on, under the
 * backlight's mutex: nothing when the panel is not lit
 * (drv_xe_native_lit() 0); else the source OUI's 30 ms waited for
 * (drv_xe_native_oui_wait()), the TCON control and the brightness over
 * AUX (the OUI is not checked again), the panel's BLC enable after T8
 * (drv_xe_native_pps_light(device, 1)), and the power off hold of the
 * light cleared.  The panel's power control is never written here.
 * Without the light nothing is done.  May sleep.
 *
 * Value referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_backlight.c (the source OUI's
 * wait before the Intel HDR TCON is written, 30 ms by default).
 */
void
drv_xe_backlight_light(
	struct xe_device *device);

/*
 * Reports the panel power sequencer the VBT names for the light's
 * controller (0 or 1), or -1 when the VBT names none or the light is not
 * offered.  Takes no lock (a value set at the start).
 */
int
drv_xe_backlight_controller(
	const struct xe_device *device);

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

/* The bytes of the panel's EDID read at most: the base block and three extensions. */
#define XE_PANEL_EDID_BYTES		(4U * 128U)

/*
 * What the panel's sink says over the eDP AUX channel: its EDID (the base
 * block and as many extensions as it counts, at most three), the bytes
 * read (0 when the base block failed) and the error of the first block
 * that failed (0 when none), and the DPCD's DOWN_STREAM_PORT_COUNT (0x007)
 * and DOWNSPREAD_CTRL (0x107) bytes with the error of their read (0 when
 * both were read).
 *
 * The caller owns it (about 530 bytes: a kernel caller allocates it);
 * drv_xe_panel_sink() fills all of it.
 */
struct xe_panel_sink {
	uint8_t edid[XE_PANEL_EDID_BYTES];
	uint32_t edid_length;
	int edid_error;
	uint8_t port_count;
	uint8_t downspread;
	int dpcd_error;
};

/*
 * Reads what the panel the firmware's pipe shows says of itself over the
 * eDP AUX channel of the port that pipe's transcoder drives (found as
 * drv_xe_panel_size_mm() finds it): the EDID's base block, then each
 * extension it counts (byte 126, at most three) until the first that
 * fails, then the DPCD bytes 0x007 and 0x107, one byte each.  The
 * channel's power is asked for first and left asked for.
 *
 * *sink is zeroed first.  When the port has no channel or the channel
 * cannot be set up, edid_length is 0 and edid_error and dpcd_error are
 * that error, which is returned.  Otherwise 0 is returned, and the reads'
 * errors (ENXIO, ETIMEDOUT, EIO from the AUX channel) are in the sink's
 * fields: edid_length 0 with edid_error when the base block failed, the
 * blocks before the failed one when an extension failed.
 *
 * Called only at the start, before the panel's light is taken, while
 * nothing else uses the channel.  May sleep.
 *
 * XXX: whether a refresh change also needs the sink told to ignore the
 * stream's timing parameters (DPCD 0x107 bit 7 set, the other bits kept,
 * read back) is not known; when it does, the function that sets it is
 * declared here, taking the light's lock while the light uses the channel.
 */
int
drv_xe_panel_sink(
	struct xe_device *device,
	unsigned pipe,
	struct xe_panel_sink *sink);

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
