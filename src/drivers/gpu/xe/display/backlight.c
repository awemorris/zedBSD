/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The light of the panel the firmware lit (see backlight.h).
 *
 * At the binding of the boot framebuffer display the OpRegion the
 * firmware names in PCI configuration (ASLS) is mapped and its VBT read:
 * the LFP options name the panel's entry, and the LFP backlight block
 * says whether that panel has a PWM light and, from BDB 191, which method
 * and controller drive it.  The display's method drives the south display
 * PWM: the firmware's period, polarity and enable are kept, and only the
 * duty moves, between the VBT's least brightness and the period.  The
 * VESA eDP AUX method asks the panel over the AUX channel of the port the
 * firmware's transcoder drives: a panel that can take its brightness over
 * AUX is put in that mode (and its light enabled over AUX when it can be),
 * and the brightness registers (one or two bytes) move.  The brightness
 * the firmware left is read first and never changed by the driver itself.
 *
 * An AUX request writes its bytes into the channel's data registers (the
 * first byte in a register's high byte), then the control with the
 * request's size, which starts it; the control is read every millisecond
 * until the channel is no longer busy.  A timeout or a damaged reply is
 * tried again up to five times, a deferral up to 32 times, a millisecond
 * apart.  The channel's power request is kept set in every control word.
 *
 * The light's operations take the light's mutex; the class calls them one
 * at a time, and the display's power request comes from the lease holder.
 *
 * XXX: the VBT's panel type 0xff (match the panel's PnP ID) and the Intel
 * HDR AUX interface are not read; such a panel takes entry 0, or offers no
 * light.
 */

#include "backlight.h"
#include "aux.h"
#include "de-regs.h"
#include "ports.h"
#include "power-well.h"
#include "vbt.h"
#include "../xe.h"
#include <kern/kcrt.h>

#include <drivers/pci/pci.h>
#include <kern/backlight.h>
#include <kern/clock.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/pmem.h>
#include <kern/sched.h>

#include <uapi/backlight.h>
#include <uapi/errno.h>

/*
 * The VBT's LFP options' panel type and the LFP backlight block: the
 * entry size, the entries (flags with the type in bits 1:0 (2: PWM) and
 * the polarity in bit 2, the frequency, the least brightness
 * before BDB 234), the control methods (type in bits 3:0, controller in
 * bits 7:4, from BDB 191) and the least brightness words (from BDB 234,
 * 16-bit precision said from BDB 236).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h (BDB_LFP_OPTIONS,
 * BDB_LFP_BACKLIGHT, struct bdb_lfp_options, struct bdb_lfp_backlight,
 * struct lfp_backlight_data_entry, struct lfp_backlight_control_method,
 * BDB_BACKLIGHT_TYPE_PWM) and intel_bios.c (parse_lfp_backlight()).
 */
#define XE_BDB_LFP_OPTIONS		40U
#define XE_BDB_LFP_BACKLIGHT		43U
#define XE_BDB_PANELS			16U
#define XE_BL_ENTRY_SIZE		0U
#define XE_BL_ENTRIES			1U
#define XE_BL_ENTRY_BYTES		6U
#define XE_BL_TYPE_MASK			0x03U
#define XE_BL_TYPE_PWM			2U
#define XE_BL_ACTIVE_LOW		0x04U
#define XE_BL_OLD_MIN			3U
#define XE_BL_CONTROL			113U
#define XE_BL_MIN_LEVELS		193U
#define XE_BL_LEVEL_STRIDE		4U
#define XE_BL_PRECISION			257U
#define XE_BDB_CONTROL_METHODS		191U
#define XE_BDB_MIN_WORDS		234U
#define XE_BDB_PRECISION		236U

/*
 * The south display PWM of a controller (the second 0x100 further): its
 * control (enable bit 31, polarity bit 29), its period and its duty.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_backlight_regs.h (_BXT_BLC_PWM_CTL1,
 * _BXT_BLC_PWM_FREQ1, _BXT_BLC_PWM_DUTY1, _BXT_BLC_PWM_CTL2,
 * BXT_BLC_PWM_ENABLE).
 */
#define XE_PWM_CONTROL			0xc8250U
#define XE_PWM_PERIOD			0xc8254U
#define XE_PWM_DUTY			0xc8258U
#define XE_PWM_CONTROLLER_STRIDE	0x100U
#define XE_PWM_ENABLE			0x80000000U

/*
 * The panel's eDP brightness registers: the general capability (light
 * enable over AUX in bit 2), the adjustment capability (brightness over
 * AUX in bit 1, two bytes in bit 2), the display control (light enable in
 * bit 0), the mode (bits 1:0, 2 for brightness over AUX) and the
 * brightness's high and low bytes.
 *
 * Values referenced: VESA Embedded DisplayPort 1.4b (DPCD 0x701
 * EDP_GENERAL_CAPABILITY_1, 0x702 EDP_BACKLIGHT_ADJUSTMENT_CAPABILITY,
 * 0x720 EDP_DISPLAY_CONTROL, 0x721 EDP_BACKLIGHT_MODE_SET, 0x722 and
 * 0x723 EDP_BACKLIGHT_BRIGHTNESS), as Linux v6.8.12
 * include/drm/display/drm_dp.h names them (DP_EDP_GENERAL_CAP_1,
 * DP_EDP_BACKLIGHT_AUX_ENABLE_CAP, DP_EDP_BACKLIGHT_ADJUSTMENT_CAP,
 * DP_EDP_BACKLIGHT_BRIGHTNESS_AUX_SET_CAP,
 * DP_EDP_BACKLIGHT_BRIGHTNESS_BYTE_COUNT, DP_EDP_DISPLAY_CONTROL_REGISTER,
 * DP_EDP_BACKLIGHT_ENABLE, DP_EDP_BACKLIGHT_MODE_SET_REGISTER,
 * DP_EDP_BACKLIGHT_CONTROL_MODE_DPCD, DP_EDP_BACKLIGHT_BRIGHTNESS_MSB).
 */
#define XE_DPCD_EDP_REVISION		0x700U
#define XE_DPCD_GENERAL_CAP		0x701U
#define XE_DPCD_GENERAL_AUX_ENABLE	0x04U
#define XE_DPCD_ADJUST_CAP		0x702U
#define XE_DPCD_ADJUST_AUX_SET		0x02U
#define XE_DPCD_ADJUST_TWO_BYTES	0x04U
#define XE_DPCD_CONTROL			0x720U
#define XE_DPCD_CONTROL_LIGHT		0x01U
#define XE_DPCD_MODE			0x721U
#define XE_DPCD_MODE_MASK		0x03U
#define XE_DPCD_MODE_AUX		0x02U
#define XE_DPCD_BRIGHTNESS		0x722U

/*
 * The first of the four bytes of an Intel panel's backlight capabilities
 * that the driver only reads and reports (Linux's INTEL_EDP_HDR_TCON_CAP0,
 * which its Intel HDR backlight path reads from the panel's controller).
 */
#define XE_DPCD_TCON_CAP		0x340U

/* How many bytes of each capability block the report reads. */
#define XE_DPCD_REPORT_BYTES		4U

/* The range of a backlight device's brightness: a percentage. */
#define XE_LIGHT_PERCENT_MAX		100U

/* The 8-bit scale the VBT's least brightness is kept on. */
#define XE_LIGHT_SCALE			255U

/*
 * The panel's light of one device: how it is driven, the PWM's controller
 * offset, period and least duty, or the AUX channel's control and the
 * panel's brightness range; the brightness asked for, whether the display
 * turned the light off, and the published device.
 */
struct xe_backlight {
	struct xe_device *device;
	struct xe_de de;
	struct mutex lock;
	int kind;
	uint32_t pwm_at;
	uint32_t period;
	uint32_t min_duty;
	struct xe_aux aux;
	int two_bytes;
	int aux_enable;
	uint32_t aux_max;
	uint32_t min_level;
	uint32_t percent;
	int off;
	struct kern_backlight *published;
};

static int xe_backlight_get(void *context, uint32_t *percent);
static int xe_backlight_set(void *context, uint32_t percent);
static int xe_backlight_read_vbt(struct xe_device *device, struct xe_vbt_light *light);
static int xe_backlight_pwm_start(struct xe_backlight *backlight, const struct xe_vbt_light *light);
static int xe_backlight_aux_start(struct xe_backlight *backlight, const struct xe_vbt_light *light, unsigned port);
static int xe_backlight_channel(unsigned port, unsigned *channel);
static void xe_backlight_report_dpcd(struct xe_device *device, unsigned pipe);
static int xe_backlight_level(struct xe_backlight *backlight, uint32_t percent);
static int xe_backlight_read_level(struct xe_backlight *backlight, uint32_t *percent);
static uint32_t xe_le16(const uint8_t *bytes);

/* The provider's operations. */
static const struct kern_backlight_ops xe_backlight_ops = {
	.get = xe_backlight_get,
	.set = xe_backlight_set
};

/*
 * Finds and offers the panel's light.
 */
int
drv_xe_backlight_init(
	struct xe_device *device,
	unsigned pipe)
{
	struct xe_backlight *backlight;
	struct xe_vbt_light light;
	uint32_t ddi;
	unsigned port;
	int error;

	/* A light offered already is the answer. */
	if (device->backlight != NULL)
		return 0;

	/* What the panel says about its light, once, before the method is chosen. */
	xe_backlight_report_dpcd(device, pipe);

	/* The VBT's description of the panel's light. */
	error = xe_backlight_read_vbt(device, &light);
	if (error != 0)
		return ENOENT;
	if (!light.present) {
		kern_logf("xe: backlight: the VBT names no PWM light for panel %u; no backlight device\n", light.panel_type);
		return ENOENT;
	}

	/* Allocates the light. */
	backlight = kern_calloc(1U, sizeof(*backlight));
	if (backlight == NULL)
		return ENOMEM;
	backlight->device = device;
	drv_xe_de_init(&backlight->de, &device->gts[XE_GT_PRIMARY].mmio, device->display->wake_lock);
	(void)mutex_init(&backlight->lock, LOCK_RANK_DEVICE, "xe backlight");
	backlight->percent = XE_LIGHT_PERCENT_MAX;

	/* The port the pipe's transcoder drives (bits 30:27 hold the port plus one). */
	ddi = drv_xe_de_read(&backlight->de, XE_DE_DDI_FUNCTION + pipe * XE_DE_PLANE_PIPE_STRIDE);
	port = ((ddi >> 27) & 0x0fU) - 1U;

	/* The method the VBT names. */
	if (light.method == XE_VBT_METHOD_DISPLAY) {
		error = xe_backlight_pwm_start(backlight, &light);
	} else if (light.method == XE_VBT_METHOD_VESA_AUX) {
		error = xe_backlight_aux_start(backlight, &light, port);
	} else {
		kern_logf("xe: backlight: control method %u of panel %u is not driven; no backlight device\n", light.method, light.panel_type);
		error = ENOTSUP;
	}
	if (error != 0) {
		kern_free(backlight);
		return error;
	}

	/* The brightness the firmware left. */
	error = xe_backlight_read_level(backlight, &backlight->percent);
	if (error != 0) {
		kern_free(backlight);
		return EIO;
	}

	/* Publishes the backlight device; the light is the device's from here on. */
	device->backlight = backlight;
	error = kern_backlight_register("xe", BACKLIGHT_TYPE_PANEL, &xe_backlight_ops, backlight, &backlight->published);
	if (error != 0) {
		backlight->published = NULL;
		kern_logf("xe: backlight: the device could not be registered: %d; the display still turns the light off and on\n", error);
	}

	kern_logf("xe: backlight: panel %u, %s, brightness %u%%\n",
	    light.panel_type,
	    (backlight->kind == XE_LIGHT_PWM) ? "the display's PWM" : "the panel's AUX brightness",
	    (unsigned)backlight->percent);

	/* Succeeded: the light is offered. */
	return 0;
}

/*
 * Reports nonzero when the panel's light is offered.
 */
int
drv_xe_backlight_ready(
	const struct xe_device *device)
{
	/* Without a light, no. */
	if (device->backlight == NULL)
		return 0;

	/* Succeeded: the light is there. */
	return 1;
}

/*
 * Reports nonzero while the display turned the light off.
 */
int
drv_xe_backlight_off(
	const struct xe_device *device)
{
	/* Without a light nothing is off. */
	if (device->backlight == NULL)
		return 0;

	/* Succeeded: whether it is off. */
	return device->backlight->off;
}

/*
 * Turns the light on or off: off is no brightness at all (the PWM's duty
 * 0, or the panel's light disabled over AUX and its brightness 0); on is
 * the brightness asked for last.
 */
int
drv_xe_backlight_power(
	struct xe_device *device,
	int on)
{
	struct xe_backlight *backlight;
	uint8_t control;
	uint8_t zero[2];
	int error;

	backlight = device->backlight;

	/* Without the light the display has no power control. */
	if (backlight == NULL)
		return EOPNOTSUPP;

	/* The change under the light's mutex. */
	mutex_lock(&backlight->lock);

	error = 0;
	if (!on && !backlight->off) {
		/* Off: no duty, or the panel's light disabled. */
		if (backlight->kind == XE_LIGHT_PWM) {
			drv_xe_de_write(&backlight->de, XE_PWM_DUTY + backlight->pwm_at, 0U);
		} else {
			control = 0U;
			if (backlight->aux_enable)
				error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_CONTROL, &control, 1U);
			zero[0] = 0U;
			zero[1] = 0U;
			if (error == 0)
				error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_BRIGHTNESS, zero, backlight->two_bytes ? 2U : 1U);
		}
		if (error == 0)
			backlight->off = 1;
	} else if (on && backlight->off) {
		/* On: the panel's light enabled again, then the brightness asked for. */
		control = XE_DPCD_CONTROL_LIGHT;
		if (backlight->kind == XE_LIGHT_AUX && backlight->aux_enable)
			error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_CONTROL, &control, 1U);
		if (error == 0)
			error = xe_backlight_level(backlight, backlight->percent);
		if (error == 0)
			backlight->off = 0;
	}

	mutex_unlock(&backlight->lock);

	/* Reports a light that did not answer. */
	if (error != 0)
		return EIO;

	/* Succeeded: the light is as asked. */
	return 0;
}

/*
 * Withdraws the light and turns it on again.
 */
void
drv_xe_backlight_fini(
	struct xe_device *device)
{
	struct xe_backlight *backlight;

	/* Without a light nothing is withdrawn. */
	backlight = device->backlight;
	if (backlight == NULL)
		return;

	/* No class request runs after the withdrawal; the light is left on. */
	if (backlight->published != NULL)
		kern_backlight_unregister(backlight->published);
	(void)drv_xe_backlight_power(device, 1);

	/* Forgets the light. */
	device->backlight = NULL;
	kern_free(backlight);
}


/*
 * Reads the panel's light from a VBT.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_bios.c (parse_panel_options(),
 * parse_lfp_backlight()).
 */
int
drv_xe_vbt_light(
	const uint8_t *vbt,
	size_t size,
	struct xe_vbt_light *light)
{
	const uint8_t *options;
	const uint8_t *block;
	uint32_t options_size;
	uint32_t block_size;
	uint32_t version;
	uint32_t entry;
	uint32_t flags;
	uint32_t control;
	uint32_t minimum;
	int error;

	kern_memset(light, 0, sizeof(*light));

	/* The panel's entry from the LFP options; a type past the entries (0xff: by the PnP ID) takes entry 0. */
	error = drv_xe_vbt_block(vbt, size, XE_BDB_LFP_OPTIONS, &options, &options_size, &version);
	if (error != 0 || options_size < 1U)
		return EINVAL;
	light->panel_type = options[0];
	if (light->panel_type >= XE_BDB_PANELS)
		light->panel_type = 0U;

	/* The LFP backlight block, with entries of the size the driver reads. */
	error = drv_xe_vbt_block(vbt, size, XE_BDB_LFP_BACKLIGHT, &block, &block_size, &version);
	if (error != 0 || block_size < XE_BL_ENTRIES + XE_BDB_PANELS * XE_BL_ENTRY_BYTES)
		return EINVAL;
	if (block[XE_BL_ENTRY_SIZE] != XE_BL_ENTRY_BYTES)
		return EINVAL;

	/* Only a PWM light is present. */
	entry = XE_BL_ENTRIES + light->panel_type * XE_BL_ENTRY_BYTES;
	flags = block[entry];
	if ((flags & XE_BL_TYPE_MASK) != XE_BL_TYPE_PWM)
		return 0;
	light->present = 1;
	if ((flags & XE_BL_ACTIVE_LOW) != 0U)
		light->active_low = 1;

	/* The display's PWM on controller 0, unless the control method says otherwise. */
	light->method = XE_VBT_METHOD_DISPLAY;
	if (version >= XE_BDB_CONTROL_METHODS && block_size > XE_BL_CONTROL + light->panel_type) {
		control = block[XE_BL_CONTROL + light->panel_type];
		light->method = control & 0x0fU;
		light->controller = (control >> 4) & 0x0fU;
	}

	/* The least brightness: a byte before BDB 234, a word after (on a 16-bit scale when the VBT says so from BDB 236). */
	minimum = block[entry + XE_BL_OLD_MIN];
	if (version >= XE_BDB_MIN_WORDS && block_size >= XE_BL_MIN_LEVELS + (light->panel_type + 1U) * XE_BL_LEVEL_STRIDE) {
		minimum = xe_le16(block + XE_BL_MIN_LEVELS + light->panel_type * XE_BL_LEVEL_STRIDE);
		if (version >= XE_BDB_PRECISION && block_size > XE_BL_PRECISION + light->panel_type && block[XE_BL_PRECISION + light->panel_type] == 16U)
			minimum = minimum / 256U;
	}
	if (minimum > XE_LIGHT_SCALE)
		minimum = XE_LIGHT_SCALE;
	light->min_brightness = minimum;

	/* Succeeded: the panel's light. */
	return 0;
}

/*
 * Reports the PWM duty for a percentage: the least duty at 0 %, the
 * period at 100 %.
 */
uint32_t
drv_xe_light_duty(
	uint32_t percent,
	uint32_t min_duty,
	uint32_t period)
{
	/* A percentage past 100 is 100. */
	if (percent > XE_LIGHT_PERCENT_MAX)
		percent = XE_LIGHT_PERCENT_MAX;
	if (min_duty > period)
		min_duty = period;

	/* Succeeded: the duty between the least and the period. */
	return min_duty + (uint32_t)(((uint64_t)(period - min_duty) * percent + XE_LIGHT_PERCENT_MAX / 2U) / XE_LIGHT_PERCENT_MAX);
}

/*
 * Reports the percentage a duty gives, rounded to the nearest; a duty at
 * or below the least is 0 %.
 */
uint32_t
drv_xe_light_percent(
	uint32_t duty,
	uint32_t min_duty,
	uint32_t period)
{
	/* No range, or a duty at the floor. */
	if (period <= min_duty || duty <= min_duty)
		return 0U;
	if (duty >= period)
		return XE_LIGHT_PERCENT_MAX;

	/* Succeeded: the share of the range. */
	return (uint32_t)(((uint64_t)(duty - min_duty) * XE_LIGHT_PERCENT_MAX + (period - min_duty) / 2U) / (period - min_duty));
}

/* Reads the brightness for the class: the provider's get. */
static int
xe_backlight_get(
	void *context,
	uint32_t *percent)
{
	struct xe_backlight *backlight;

	backlight = context;

	/* The brightness asked for last, which the light shows while it is on. */
	mutex_lock(&backlight->lock);

	*percent = backlight->percent;

	mutex_unlock(&backlight->lock);

	/* Succeeded: the brightness. */
	return 0;
}

/* Sets the brightness for the class: the provider's set; a light the display turned off keeps it for later. */
static int
xe_backlight_set(
	void *context,
	uint32_t percent)
{
	struct xe_backlight *backlight;
	int error;

	backlight = context;
	if (percent > XE_LIGHT_PERCENT_MAX)
		percent = XE_LIGHT_PERCENT_MAX;

	/* The brightness, shown at once unless the light is off. */
	mutex_lock(&backlight->lock);

	backlight->percent = percent;
	error = 0;
	if (!backlight->off)
		error = xe_backlight_level(backlight, percent);

	mutex_unlock(&backlight->lock);

	/* Reports a light that did not answer. */
	if (error != 0)
		return EIO;

	/* Succeeded: the brightness is set. */
	return 0;
}


/*
 * Reads the panel's light from the firmware's VBT.  Returns 0 with the
 * light, or ENOENT (logged).
 */
static int
xe_backlight_read_vbt(
	struct xe_device *device,
	struct xe_vbt_light *light)
{
	uint8_t *vbt;
	uint32_t size;
	int error;

	/* The firmware's VBT, copied. */
	error = drv_xe_vbt_read(device, &vbt, &size);
	if (error != 0) {
		kern_logf("xe: backlight: no VBT; no backlight device\n");
		return ENOENT;
	}

	/* The panel's light. */
	error = drv_xe_vbt_light(vbt, size, light);
	kern_free(vbt);
	if (error != 0) {
		kern_logf("xe: backlight: the VBT does not check or lacks the panel's blocks; no backlight device\n");
		return ENOENT;
	}

	/* Succeeded: the light as the VBT says. */
	return 0;
}

/*
 * Takes the display's PWM: its controller must run with a period; the
 * least duty is the VBT's least brightness of the period.
 */
static int
xe_backlight_pwm_start(
	struct xe_backlight *backlight,
	const struct xe_vbt_light *light)
{
	uint32_t control;

	/* The controller the VBT names, which must run. */
	backlight->kind = XE_LIGHT_PWM;
	backlight->pwm_at = (light->controller & 1U) * XE_PWM_CONTROLLER_STRIDE;
	control = drv_xe_de_read(&backlight->de, XE_PWM_CONTROL + backlight->pwm_at);
	backlight->period = drv_xe_de_read(&backlight->de, XE_PWM_PERIOD + backlight->pwm_at);
	if ((control & XE_PWM_ENABLE) == 0U || backlight->period == 0U) {
		kern_logf("xe: backlight: PWM controller %u does not run (control 0x%08x, period %u); no backlight device\n",
		    light->controller,
		    (unsigned)control,
		    (unsigned)backlight->period);
		return EIO;
	}

	/* Succeeded: the least duty is the VBT's share of the period. */
	backlight->min_duty = (uint32_t)(((uint64_t)backlight->period * light->min_brightness) / XE_LIGHT_SCALE);
	return 0;
}

/*
 * Finds the AUX channel of a port: A and B have theirs after the Type-C
 * ones.  Returns 0, or ENOTSUP for a port without one.
 */
static int
xe_backlight_channel(
	unsigned port,
	unsigned *channel)
{
	if (port == XE_PORT_A) {
		*channel = XE_AUX_A;
	} else if (port == XE_PORT_B) {
		*channel = XE_AUX_B;
	} else if (port >= XE_PORT_TC1 && port <= XE_PORT_TC4) {
		*channel = XE_AUX_USBC1 + (port - XE_PORT_TC1);
	} else {
		return ENOTSUP;
	}

	/* Succeeded: the port has a channel. */
	return 0;
}

/*
 * Reads and logs the panel's eDP capability bytes (0x700 to 0x703) and its
 * Intel capability bytes (0x340 to 0x343), one line each, to show which
 * brightness interface the panel offers.  Changes nothing: a port without
 * an AUX channel or a panel that does not answer only gets its error logged.
 */
static void
xe_backlight_report_dpcd(
	struct xe_device *device,
	unsigned pipe)
{
	struct xe_de de;
	struct xe_aux aux;
	uint8_t edp[XE_DPCD_REPORT_BYTES];
	uint8_t intel[XE_DPCD_REPORT_BYTES];
	uint32_t ddi;
	unsigned port;
	unsigned channel;
	int edp_error;
	int intel_error;

	/* The port the pipe's transcoder drives (bits 30:27 hold the port plus one). */
	drv_xe_de_init(&de, &device->gts[XE_GT_PRIMARY].mmio, device->display->wake_lock);
	ddi = drv_xe_de_read(&de, XE_DE_DDI_FUNCTION + pipe * XE_DE_PLANE_PIPE_STRIDE);
	port = ((ddi >> 27) & 0x0fU) - 1U;
	if (xe_backlight_channel(port, &channel) != 0)
		return;
	if (drv_xe_aux_init(&aux, &de, channel) != 0)
		return;

	/* The panel's bytes; the channel's power is left asked for, as the AUX brightness start leaves it. */
	drv_xe_aux_power(&aux, 1);
	edp_error = drv_xe_aux_dpcd(&aux, 0, XE_DPCD_EDP_REVISION, edp, XE_DPCD_REPORT_BYTES);
	intel_error = drv_xe_aux_dpcd(&aux, 0, XE_DPCD_TCON_CAP, intel, XE_DPCD_REPORT_BYTES);

	if (edp_error == 0) {
		kern_logf("xe: backlight: port %c eDP DPCD 0x700: %02x %02x %02x %02x\n",
		    'A' + (int)port, (unsigned)edp[0], (unsigned)edp[1], (unsigned)edp[2], (unsigned)edp[3]);
	} else {
		kern_logf("xe: backlight: port %c eDP DPCD 0x700 not read: %d\n", 'A' + (int)port, edp_error);
	}
	if (intel_error == 0) {
		kern_logf("xe: backlight: port %c Intel DPCD 0x340: %02x %02x %02x %02x\n",
		    'A' + (int)port, (unsigned)intel[0], (unsigned)intel[1], (unsigned)intel[2], (unsigned)intel[3]);
	} else {
		kern_logf("xe: backlight: port %c Intel DPCD 0x340 not read: %d\n", 'A' + (int)port, intel_error);
	}
}

/*
 * Takes the panel's AUX brightness: the channel of the port, powered; the
 * panel must take its brightness over AUX; it is put in that mode, and its
 * light enabled over AUX when it can be.
 */
static int
xe_backlight_aux_start(
	struct xe_backlight *backlight,
	const struct xe_vbt_light *light,
	unsigned port)
{
	uint8_t caps[2];
	uint8_t byte;
	unsigned channel;
	int error;

	UNUSED_PARAMETER(light);

	/* The port's channel. */
	backlight->kind = XE_LIGHT_AUX;
	if (xe_backlight_channel(port, &channel) != 0)
		return ENOTSUP;
	error = drv_xe_aux_init(&backlight->aux, &backlight->de, channel);
	if (error != 0)
		return ENOTSUP;

	/* The channel's power. */
	drv_xe_aux_power(&backlight->aux, 1);

	/* The panel's capabilities: brightness over AUX, one or two bytes, the light enabled over AUX. */
	error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_GENERAL_CAP, caps, 2U);
	if (error != 0) {
		kern_logf("xe: backlight: the panel on port %c does not answer over AUX: %d; no backlight device\n", 'A' + (int)port, error);
		return EIO;
	}
	if ((caps[1] & XE_DPCD_ADJUST_AUX_SET) == 0U) {
		kern_logf("xe: backlight: the panel cannot take its brightness over AUX (0x%02x 0x%02x); no backlight device\n", (unsigned)caps[0], (unsigned)caps[1]);
		return ENOTSUP;
	}
	if ((caps[1] & XE_DPCD_ADJUST_TWO_BYTES) != 0U)
		backlight->two_bytes = 1;
	if ((caps[0] & XE_DPCD_GENERAL_AUX_ENABLE) != 0U)
		backlight->aux_enable = 1;
	backlight->aux_max = 0xffU;
	if (backlight->two_bytes)
		backlight->aux_max = 0xffffU;
	backlight->min_level = (uint32_t)(((uint64_t)backlight->aux_max * light->min_brightness) / XE_LIGHT_SCALE);

	/* Brightness over AUX, keeping the mode register's other bits. */
	error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_MODE, &byte, 1U);
	if (error == 0 && (byte & XE_DPCD_MODE_MASK) != XE_DPCD_MODE_AUX) {
		byte = (uint8_t)((byte & ~XE_DPCD_MODE_MASK) | XE_DPCD_MODE_AUX);
		error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_MODE, &byte, 1U);
	}

	/* The panel's light on over AUX when it can be. */
	if (error == 0 && backlight->aux_enable) {
		byte = XE_DPCD_CONTROL_LIGHT;
		error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_CONTROL, &byte, 1U);
	}
	if (error != 0) {
		kern_logf("xe: backlight: the panel's AUX brightness mode could not be set: %d; no backlight device\n", error);
		return EIO;
	}

	/* Succeeded: the panel takes its brightness over AUX. */
	return 0;
}

/* Shows a brightness: the PWM's duty, or the panel's brightness register.  0, or the AUX error. */
static int
xe_backlight_level(
	struct xe_backlight *backlight,
	uint32_t percent)
{
	uint8_t bytes[2];
	uint32_t level;
	int error;

	/* The PWM: the duty. */
	if (backlight->kind == XE_LIGHT_PWM) {
		drv_xe_de_write(&backlight->de, XE_PWM_DUTY + backlight->pwm_at, drv_xe_light_duty(percent, backlight->min_duty, backlight->period));
		return 0;
	}

	/* The panel: its brightness, high byte first. */
	level = drv_xe_light_duty(percent, backlight->min_level, backlight->aux_max);
	bytes[0] = (uint8_t)level;
	bytes[1] = 0U;
	if (backlight->two_bytes) {
		bytes[0] = (uint8_t)(level >> 8);
		bytes[1] = (uint8_t)level;
	}
	error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_BRIGHTNESS, bytes, backlight->two_bytes ? 2U : 1U);
	if (error != 0)
		return error;

	/* Succeeded: the panel shows the brightness. */
	return 0;
}

/* Reads the brightness the light shows now as a percentage.  0, or the AUX error. */
static int
xe_backlight_read_level(
	struct xe_backlight *backlight,
	uint32_t *percent)
{
	uint8_t bytes[2];
	uint32_t level;
	uint32_t duty;
	int error;

	/* The PWM: the duty. */
	if (backlight->kind == XE_LIGHT_PWM) {
		duty = drv_xe_de_read(&backlight->de, XE_PWM_DUTY + backlight->pwm_at);
		*percent = drv_xe_light_percent(duty, backlight->min_duty, backlight->period);
		return 0;
	}

	/* The panel: its brightness register. */
	bytes[0] = 0U;
	bytes[1] = 0U;
	error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_BRIGHTNESS, bytes, backlight->two_bytes ? 2U : 1U);
	if (error != 0)
		return error;
	level = bytes[0];
	if (backlight->two_bytes)
		level = ((uint32_t)bytes[0] << 8) | bytes[1];

	/* Succeeded: the share of the panel's range. */
	*percent = drv_xe_light_percent(level, backlight->min_level, backlight->aux_max);
	return 0;
}

/* Reads a little-endian 16-bit value. */
static uint32_t
xe_le16(
	const uint8_t *bytes)
{
	/* Succeeded: the value. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
}
