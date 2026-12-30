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
 * and the brightness registers (one or two bytes) move.  The Intel AUX
 * method asks a panel that carries Intel's brightness interface: the panel
 * is told the source's OUI, given the luminance range its nits scale spans
 * (from its EDID's HDR static metadata when it has one), put in the mode
 * that takes its brightness in nits over AUX, and the nits move.  The
 * brightness the firmware left is read first and never changed by the
 * driver itself.
 *
 * The method is chosen from what the eDP panel answers, before the VBT's
 * method: Intel's interface when the panel offers it (and is an eDP 1.4b
 * or older panel), else the VESA interface when the VBT names it, the
 * panel is eDP 1.5 or newer, or the display's PWM does not run; else the
 * VBT's PWM.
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
 * XXX: the VBT's panel type 0xff (match the panel's PnP ID) is not read;
 * such a panel takes entry 0, or offers no light.  Intel's interface is
 * used only when the panel takes its SDR brightness over AUX too.
 */

#include "backlight.h"
#include "dp-aux.h"
#include "de-regs.h"
#include "native.h"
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
 * The sink's DPCD bytes a refresh change depends on: the downstream port
 * count (bit 6 says the sink ignores the stream's timing parameters) and
 * the downspread control.
 *
 * Values referenced: Linux 6.18.67 include/drm/display/drm_dp.h
 * (DP_DOWN_STREAM_PORT_COUNT, DP_MSA_TIMING_PAR_IGNORED, DP_DOWNSPREAD_CTRL).
 */
#define XE_DPCD_PORT_COUNT		0x007U
#define XE_DPCD_DOWNSPREAD		0x107U

/*
 * The first of the four bytes of an Intel panel's backlight capabilities
 * that the driver only reads and reports (Linux's INTEL_EDP_HDR_TCON_CAP0,
 * which its Intel HDR backlight path reads from the panel's controller).
 */
#define XE_DPCD_TCON_CAP		0x340U

/*
 * Intel's brightness interface: the eDP versions that bound its use
 * (1.4b is the newest that takes it, 1.5 the first that takes the VESA
 * interface in its place), the capability bits it needs (the nits scale
 * in the second byte, SDR brightness over AUX in the third), the source
 * OUI the panel must be told, the control byte (bit 4 takes the brightness
 * over AUX in nits, bit 7 lets the source's own colorimetry packet stand),
 * the panel's luminance range (minimum and maximum, two bytes each) and
 * the brightness (two bytes of nits, then the frame delay and the steps
 * per frame, which are 0 for an immediate change).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_backlight.c
 * (INTEL_EDP_HDR_TCON_CAP1, INTEL_EDP_HDR_TCON_BRIGHTNESS_NITS_CAP,
 * INTEL_EDP_HDR_TCON_CAP2, INTEL_EDP_SDR_TCON_BRIGHTNESS_AUX_CAP,
 * INTEL_EDP_HDR_GETSET_CTRL_PARAMS, INTEL_EDP_HDR_TCON_BRIGHTNESS_AUX_ENABLE,
 * INTEL_EDP_HDR_TCON_SDP_OVERRIDE_AUX,
 * INTEL_EDP_HDR_PANEL_LUMINANCE_OVERRIDE, INTEL_EDP_BRIGHTNESS_NITS_LSB,
 * the 512 nits range of intel_dp_aux_hdr_setup_backlight()),
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_init_source_oui(): the
 * OUI 00 aa 01 at DP_SOURCE_OUI) and the eDP versions DP_EDP_14b and
 * DP_EDP_15 of Linux 7.1 include/drm/display/drm_dp.h.
 */
#define XE_DPCD_EDP_14B			0x05U
#define XE_DPCD_EDP_15			0x06U
#define XE_DPCD_SOURCE_OUI		0x300U
#define XE_DPCD_TCON_CAP1_NITS		0x10U
#define XE_DPCD_TCON_CAP2_SDR_AUX	0x01U
#define XE_DPCD_TCON_CONTROL		0x344U
#define XE_DPCD_TCON_CONTROL_AUX	0x10U
#define XE_DPCD_TCON_CONTROL_SDP	0x80U
#define XE_DPCD_TCON_LUMINANCE		0x34aU
#define XE_DPCD_TCON_NITS		0x354U
#define XE_TCON_BYTES			4U
#define XE_INTEL_OUI_WAIT_MS		30U
#define XE_INTEL_NITS_MAX		512U

/*
 * The panel's maximum luminance and its encoding in the EDID's HDR static
 * metadata: the CTA-861 extension block's tag and the extended data block
 * that holds it, where the data blocks lie in the extension (from byte 4
 * to the byte the third byte names), the bytes of the static metadata
 * (the extension tag, the EOTFs, the metadata types, the maximum
 * luminance, the maximum frame-average luminance and the minimum
 * luminance, a coded byte each), and the 32 values of 50 * 2^(n/32) the
 * code's low five bits give.
 *
 * Values referenced: Linux 7.1 drivers/gpu/drm/drm_edid.c
 * (CTA_EXT_DB_HDR_STATIC_METADATA, drm_parse_hdr_metadata_block(),
 * drm_calculate_luminance_range(): pre_computed_values).
 */
#define XE_EDID_BLOCK_BYTES		128U
#define XE_EDID_EXTENSION_COUNT		126U
#define XE_EDID_BLOCKS_MAX		4U
#define XE_EDID_CTA_TAG			0x02U
#define XE_EDID_CTA_DATA_START		4U
#define XE_CTA_BLOCK_EXTENDED		7U
#define XE_CTA_EXTENDED_HDR_STATIC	6U
#define XE_CTA_HDR_MIN_LENGTH		6U
#define XE_CTA_HDR_TYPE1		0x01U

/*
 * The EDID base block's fixed parts: the 8-byte header, the version byte,
 * and the maximum image size in centimetres (width, then height; 0 is
 * unknown or an aspect ratio).
 *
 * Values referenced: VESA E-EDID Release A Revision 2 (EDID 1.4) section 3.
 */
#define XE_EDID_HEADER_BYTES		8U
#define XE_EDID_VERSION_BYTE		18U
#define XE_EDID_VERSION			1U
#define XE_EDID_WIDTH_CM_BYTE		21U
#define XE_EDID_HEIGHT_CM_BYTE		22U
#define XE_EDID_MM_PER_CM		10U
static const uint8_t xe_luminance_steps[32] = {
	50, 51, 52, 53, 55, 56, 57, 58, 59, 61, 62, 63, 65, 66, 68, 69,
	71, 72, 74, 75, 77, 79, 81, 82, 84, 86, 88, 90, 92, 94, 96, 98
};

/* How many bytes of each capability block the report reads. */
#define XE_DPCD_REPORT_BYTES		4U

/* What the panel's eDP and Intel capability bytes said, and whether they were read. */
struct xe_dpcd_probe {
	int edp_read;
	int intel_read;
	uint8_t edp[XE_DPCD_REPORT_BYTES];
	uint8_t intel[XE_DPCD_REPORT_BYTES];
};

/* The range of a backlight device's brightness: a percentage. */
#define XE_LIGHT_PERCENT_MAX		100U

/* The 8-bit scale the VBT's least brightness is kept on. */
#define XE_LIGHT_SCALE			255U

/*
 * The panel's light of one device: how it is driven, the PWM's controller
 * offset, period and least duty, or the AUX channel's control and the
 * panel's brightness range; the brightness asked for, whether the display
 * turned the light off, the panel power sequencer the VBT names, and the
 * published device.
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
	uint32_t nits_min;
	uint32_t nits_max;
	uint32_t percent;
	int off;
	int controller;
	struct kern_backlight *published;
};

static int xe_backlight_get(void *context, uint32_t *percent);
static int xe_backlight_set(void *context, uint32_t percent);
static int xe_backlight_read_vbt(struct xe_device *device, struct xe_vbt_light *light);
static int xe_backlight_pwm_start(struct xe_backlight *backlight, const struct xe_vbt_light *light);
static int xe_backlight_aux_start(struct xe_backlight *backlight, const struct xe_vbt_light *light, unsigned port);
static int xe_backlight_intel_start(struct xe_backlight *backlight, unsigned port);
static int xe_backlight_intel_usable(const struct xe_dpcd_probe *probe);
static int xe_backlight_vesa_wanted(struct xe_backlight *backlight, const struct xe_vbt_light *light, const struct xe_dpcd_probe *probe);
static int xe_backlight_source_oui(struct xe_backlight *backlight);
static void xe_backlight_luminance(struct xe_backlight *backlight);
static int xe_backlight_nits_read(struct xe_backlight *backlight, uint32_t *nits);
static int xe_backlight_nits_write(struct xe_backlight *backlight, uint32_t nits);
static int xe_backlight_channel(unsigned port, unsigned *channel);
static void xe_backlight_report_dpcd(struct xe_device *device, unsigned pipe, struct xe_dpcd_probe *probe);
static int xe_backlight_level(struct xe_backlight *backlight, uint32_t percent);
static int xe_backlight_read_level(struct xe_backlight *backlight, uint32_t *percent);
static void xe_backlight_dark_locked(struct xe_backlight *backlight);
static int xe_backlight_light_locked(struct xe_backlight *backlight);
static int xe_backlight_hardware_off(struct xe_backlight *backlight);
static int xe_backlight_hardware_on(struct xe_backlight *backlight, int cold);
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
	struct xe_dpcd_probe probe;
	uint32_t ddi;
	unsigned port;
	int tried_vesa;
	int error;

	/* A light offered already is the answer. */
	if (device->backlight != NULL)
		return 0;

	/* What the panel says about its light, once, before the method is chosen. */
	xe_backlight_report_dpcd(device, pipe, &probe);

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
	drv_xe_de_init(&backlight->de, &device->gts[XE_GT_PRIMARY].mmio, &device->de_power);
	drv_xe_de_gate_set(&backlight->de, &device->display_gate);
	(void)mutex_init(&backlight->lock, LOCK_RANK_DEVICE, "xe backlight");
	backlight->percent = XE_LIGHT_PERCENT_MAX;
	backlight->controller = (int)(light.controller & 1U);

	/* The port the pipe's transcoder drives (bits 30:27 hold the port plus one). */
	ddi = drv_xe_de_read(&backlight->de, XE_DE_DDI_FUNCTION + pipe * XE_DE_PLANE_PIPE_STRIDE);
	port = ((ddi >> 27) & 0x0fU) - 1U;

	/*
	 * The panel's AUX interfaces come before the VBT's method, Intel's
	 * first, as Linux orders them.  Linux tries the VESA interface only
	 * when the VBT names it or the panel is eDP 1.5 or newer; this driver
	 * also tries it when the display's PWM does not run, as a panel that
	 * takes its brightness over AUX is then the only light there is.
	 */
	error = ENOTSUP;
	tried_vesa = 0;
	if (xe_backlight_intel_usable(&probe))
		error = xe_backlight_intel_start(backlight, port);
	if (error != 0 && xe_backlight_vesa_wanted(backlight, &light, &probe)) {
		tried_vesa = 1;
		error = xe_backlight_aux_start(backlight, &light, port);
	}

	/* Without an AUX interface, the method the VBT names. */
	if (error != 0) {
		if (light.method == XE_VBT_METHOD_DISPLAY) {
			error = xe_backlight_pwm_start(backlight, &light);
		} else if (light.method == XE_VBT_METHOD_VESA_AUX) {
			if (!tried_vesa)
				error = xe_backlight_aux_start(backlight, &light, port);
		} else {
			kern_logf("xe: backlight: control method %u of panel %u is not driven; no backlight device\n", light.method, light.panel_type);
			error = ENOTSUP;
		}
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

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: backlight: panel %u, %s, brightness %u%%\n",
			light.panel_type,
			(backlight->kind == XE_LIGHT_PWM) ? "the display's PWM" :
			(backlight->kind == XE_LIGHT_INTEL) ? "the panel's Intel AUX brightness" : "the panel's AUX brightness",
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
	int error;

	backlight = device->backlight;

	/* Without the light the display has no power control. */
	if (backlight == NULL)
		return EOPNOTSUPP;

	/* The change under the light's mutex. */
	mutex_lock(&backlight->lock);

	/* A sleep or a power off holds the light: the request is the panel's power's to follow, and nothing is written. */
	if (drv_xe_display_held(device, XE_HOLD_LIGHT)) {
		mutex_unlock(&backlight->lock);
		return 0;
	}

	error = 0;
	if (!on && !backlight->off) {
		/* Off: no duty, or the panel's light disabled. */
		error = xe_backlight_hardware_off(backlight);
		if (error == 0)
			backlight->off = 1;
	} else if (on && backlight->off) {
		/* On: the panel's light enabled again, then the brightness asked for. */
		error = xe_backlight_hardware_on(backlight, 0);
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

/*
 * Reads the panel's physical size from its EDID's base block: the
 * maximum image size in centimetres (bytes 21 and 22) times 10.  The
 * block must be whole, start with the EDID header, sum to 0 modulo 256 and
 * be version 1; a zero size byte (unknown, or an aspect ratio) gives no
 * size.  The centimetres are rounded values, so the size is within about
 * 5 mm.  Returns 0 with the size, or ENOENT (both sizes 0).
 *
 * Values referenced: VESA E-EDID Release A Revision 2 (EDID 1.4) section
 * 3.6.2.
 */
int
drv_xe_edid_size_mm(
	const uint8_t *edid,
	size_t length,
	uint32_t *width_mm,
	uint32_t *height_mm)
{
	static const uint8_t header[XE_EDID_HEADER_BYTES] = { 0x00U, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0x00U };
	uint32_t sum;
	unsigned index;

	/* Nothing is known until the block checks. */
	*width_mm = 0U;
	*height_mm = 0U;

	/* A whole base block. */
	if (length < XE_EDID_BLOCK_BYTES)
		return ENOENT;

	/* The header. */
	for (index = 0U; index < XE_EDID_HEADER_BYTES; index++) {
		if (edid[index] != header[index])
			return ENOENT;
	}

	/* The block's bytes sum to 0 modulo 256. */
	sum = 0U;
	for (index = 0U; index < XE_EDID_BLOCK_BYTES; index++)
		sum += edid[index];
	if ((sum & 0xffU) != 0U)
		return ENOENT;

	/* Version 1 (1.3 and 1.4 lay the size out alike). */
	if (edid[XE_EDID_VERSION_BYTE] != XE_EDID_VERSION)
		return ENOENT;

	/* A zero is unknown, or an aspect ratio in place of a size. */
	if (edid[XE_EDID_WIDTH_CM_BYTE] == 0U)
		return ENOENT;
	if (edid[XE_EDID_HEIGHT_CM_BYTE] == 0U)
		return ENOENT;

	/* Succeeded: the size in millimetres. */
	*width_mm = (uint32_t)edid[XE_EDID_WIDTH_CM_BYTE] * XE_EDID_MM_PER_CM;
	*height_mm = (uint32_t)edid[XE_EDID_HEIGHT_CM_BYTE] * XE_EDID_MM_PER_CM;
	return 0;
}

/*
 * Reads the physical size of the panel the firmware's pipe shows: its
 * EDID's base block over the AUX channel of the port the pipe's transcoder
 * drives.  The channel's power is left asked for, as the report of the
 * panel's capability bytes leaves it.  Returns 0 with the size, ENOTSUP
 * for a port without a channel, the AUX error, or ENOENT for an EDID that
 * gives no size.
 */
int
drv_xe_panel_size_mm(
	struct xe_device *device,
	unsigned pipe,
	uint32_t *width_mm,
	uint32_t *height_mm)
{
	struct xe_de de;
	struct xe_aux aux;
	uint8_t block[XE_EDID_BLOCK_BYTES];
	uint32_t ddi;
	unsigned port;
	unsigned channel;
	int error;

	/* Nothing is known yet. */
	*width_mm = 0U;
	*height_mm = 0U;

	/* The port the pipe's transcoder drives (bits 30:27 hold the port plus one). */
	drv_xe_de_init(&de, &device->gts[XE_GT_PRIMARY].mmio, &device->de_power);
	drv_xe_de_gate_set(&de, &device->display_gate);
	ddi = drv_xe_de_read(&de, XE_DE_DDI_FUNCTION + pipe * XE_DE_PLANE_PIPE_STRIDE);
	port = ((ddi >> 27) & 0x0fU) - 1U;
	error = xe_backlight_channel(port, &channel);
	if (error != 0)
		return error;
	error = drv_xe_aux_init(&aux, &de, channel);
	if (error != 0)
		return error;

	/* The base block over the channel. */
	drv_xe_aux_power(&aux, 1);
	error = drv_xe_aux_edid_block(&aux, 0U, block);
	if (error != 0)
		return error;

	/* Succeeded or not, by the block's own size bytes. */
	return drv_xe_edid_size_mm(block, XE_EDID_BLOCK_BYTES, width_mm, height_mm);
}

/*
 * Reads what the panel says of itself over the AUX channel of the port the
 * pipe's transcoder drives: its EDID block by block (the base block, then
 * the extensions it counts, three at most) and the DPCD bytes
 * DOWN_STREAM_PORT_COUNT (0x007) and DOWNSPREAD_CTRL (0x107).  The
 * channel's power is asked for and left asked for.  A failed block ends the
 * EDID there; a failed DPCD byte is in dpcd_error.
 *
 * Values referenced: Linux 6.18.67 include/drm/display/drm_dp.h
 * (DP_DOWN_STREAM_PORT_COUNT, DP_DOWNSPREAD_CTRL).
 */
int
drv_xe_panel_sink(
	struct xe_device *device,
	unsigned pipe,
	struct xe_panel_sink *sink)
{
	struct xe_de de;
	struct xe_aux aux;
	uint32_t ddi;
	unsigned port;
	unsigned channel;
	unsigned extensions;
	unsigned block;
	int error;

	/* Nothing is known yet. */
	kern_memset(sink, 0, sizeof(*sink));

	/* The port the pipe's transcoder drives (bits 30:27 hold the port plus one), as the panel's size is read. */
	drv_xe_de_init(&de, &device->gts[XE_GT_PRIMARY].mmio, &device->de_power);
	drv_xe_de_gate_set(&de, &device->display_gate);
	ddi = drv_xe_de_read(&de, XE_DE_DDI_FUNCTION + pipe * XE_DE_PLANE_PIPE_STRIDE);
	port = ((ddi >> 27) & 0x0fU) - 1U;
	error = xe_backlight_channel(port, &channel);
	if (error == 0)
		error = drv_xe_aux_init(&aux, &de, channel);
	if (error != 0) {
		sink->edid_error = error;
		sink->dpcd_error = error;
		return error;
	}
	drv_xe_aux_power(&aux, 1);

	/* The base block; a failure leaves no EDID. */
	error = drv_xe_aux_edid_block(&aux, 0U, sink->edid);
	if (error != 0) {
		sink->edid_error = error;
	} else {
		sink->edid_length = XE_EDID_BLOCK_BYTES;

		/* The extensions the base block counts, as many as there is room for, until one fails. */
		extensions = sink->edid[XE_EDID_EXTENSION_COUNT];
		if (extensions > XE_EDID_BLOCKS_MAX - 1U)
			extensions = XE_EDID_BLOCKS_MAX - 1U;
		for (block = 1U; block <= extensions; block++) {
			error = drv_xe_aux_edid_block(&aux, block, sink->edid + block * XE_EDID_BLOCK_BYTES);
			if (error != 0) {
				sink->edid_error = error;
				break;
			}
			sink->edid_length += XE_EDID_BLOCK_BYTES;
		}
	}

	/* The DPCD bytes, one each; the first that fails is the error and the other is not read. */
	sink->dpcd_error = drv_xe_aux_dpcd(&aux, 0, XE_DPCD_PORT_COUNT, &sink->port_count, 1U);
	if (sink->dpcd_error == 0)
		sink->dpcd_error = drv_xe_aux_dpcd(&aux, 0, XE_DPCD_DOWNSPREAD, &sink->downspread, 1U);

	/* Succeeded: what could be read is in the sink. */
	return 0;
}

/*
 * Reads the luminance range from an EDID's HDR static metadata: the CTA
 * extension block's data blocks are walked for the extended block of the
 * static metadata, which must name metadata type 1 and carry the minimum
 * luminance byte.  The maximum is 50 * 2^(code / 32) nits of the maximum
 * frame-average luminance byte (as Linux takes it) and the minimum a
 * share of it by the minimum luminance byte.  Returns 0 with the range,
 * or ENOENT when the EDID has no such block.
 *
 * Procedure referenced: Linux 7.1 drivers/gpu/drm/drm_edid.c
 * (drm_parse_hdr_metadata_block(), drm_calculate_luminance_range()).
 */
int
drv_xe_edid_luminance(
	const uint8_t *edid,
	size_t length,
	uint32_t *min_nits,
	uint32_t *max_nits)
{
	const uint8_t *extension;
	const uint8_t *data;
	unsigned block;
	unsigned end;
	unsigned at;
	unsigned size;
	uint32_t average;
	uint32_t darkest;
	uint32_t maximum;
	uint32_t share;

	/* Each extension block of the CTA kind. */
	for (block = 1U; (block + 1U) * XE_EDID_BLOCK_BYTES <= length; block++) {
		extension = edid + block * XE_EDID_BLOCK_BYTES;
		if (extension[0] != XE_EDID_CTA_TAG)
			continue;

		/* Its data blocks lie from byte 4 to the byte the third byte names. */
		end = extension[2];
		if (end > XE_EDID_BLOCK_BYTES - 1U)
			end = XE_EDID_BLOCK_BYTES - 1U;
		for (at = XE_EDID_CTA_DATA_START; at < end; at += 1U + size) {
			data = extension + at;
			size = data[0] & 0x1fU;
			if (at + 1U + size > end)
				break;

			/* The extended block of the HDR static metadata. */
			if ((data[0] >> 5) != XE_CTA_BLOCK_EXTENDED || size < 1U || data[1] != XE_CTA_EXTENDED_HDR_STATIC)
				continue;

			/* Metadata type 1 and the block's six bytes (through the minimum luminance) must be there. */
			if (size < XE_CTA_HDR_MIN_LENGTH || (data[3] & XE_CTA_HDR_TYPE1) == 0U)
				return ENOENT;

			/* The maximum from 50 * 2^(code / 32), the minimum from the minimum byte's share. */
			average = data[5];
			darkest = data[6];
			maximum = (1U << (average >> 5)) * xe_luminance_steps[average & 0x1fU];
			share = (darkest + 127U) / 255U;
			*max_nits = maximum;
			*min_nits = maximum * ((share * share + 50U) / 100U);

			/* Succeeded: the panel's range. */
			return 0;
		}
	}

	/* No HDR static metadata. */
	return ENOENT;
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
	if (!backlight->off && !drv_xe_display_held(backlight->device, XE_HOLD_LIGHT))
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
 * brightness interface the panel offers, and keeps them for the choice of
 * the interface.  Changes nothing on the panel: a port without an AUX
 * channel or a panel that does not answer only gets its error logged, and
 * its bytes are marked not read.
 */
static void
xe_backlight_report_dpcd(
	struct xe_device *device,
	unsigned pipe,
	struct xe_dpcd_probe *probe)
{
	struct xe_de de;
	struct xe_aux aux;
	uint8_t *edp;
	uint8_t *intel;
	uint32_t ddi;
	unsigned port;
	unsigned channel;
	int edp_error;
	int intel_error;

	/* Nothing read yet. */
	kern_memset(probe, 0, sizeof(*probe));
	edp = probe->edp;
	intel = probe->intel;

	/* The port the pipe's transcoder drives (bits 30:27 hold the port plus one). */
	drv_xe_de_init(&de, &device->gts[XE_GT_PRIMARY].mmio, &device->de_power);
	drv_xe_de_gate_set(&de, &device->display_gate);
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

	probe->edp_read = (edp_error == 0);
	probe->intel_read = (intel_error == 0);
	if (edp_error == 0) {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: backlight: port %c eDP DPCD 0x700: %02x %02x %02x %02x\n",
				'A' + (int)port, (unsigned)edp[0], (unsigned)edp[1], (unsigned)edp[2], (unsigned)edp[3]);
	} else {
		kern_logf("xe: backlight: port %c eDP DPCD 0x700 not read: %d\n", 'A' + (int)port, edp_error);
	}
	if (intel_error == 0) {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: backlight: port %c Intel DPCD 0x340: %02x %02x %02x %02x\n",
				'A' + (int)port, (unsigned)intel[0], (unsigned)intel[1], (unsigned)intel[2], (unsigned)intel[3]);
	} else {
		kern_logf("xe: backlight: port %c Intel DPCD 0x340 not read: %d\n", 'A' + (int)port, intel_error);
	}
}

/*
 * Reports nonzero when the panel offers Intel's brightness interface: an
 * eDP 1.4b or older panel (a newer one is for the VESA interface) whose
 * Intel capability block names version 1 or later, brightness in nits and
 * SDR brightness over AUX.  A panel whose SDR brightness is the display's
 * PWM is left to the PWM, as the interface's own PWM half is not driven.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_backlight.c
 * (intel_dp_aux_supports_hdr_backlight(), intel_dp_aux_init_backlight_funcs()).
 */
static int
xe_backlight_intel_usable(
	const struct xe_dpcd_probe *probe)
{
	/* Both blocks must have been read. */
	if (!probe->edp_read || !probe->intel_read)
		return 0;

	/* A newer eDP panel takes the VESA interface. */
	if (probe->edp[0] > XE_DPCD_EDP_14B)
		return 0;

	/* Intel's version, the nits scale and SDR brightness over AUX. */
	if (probe->intel[0] < 1U)
		return 0;
	if ((probe->intel[1] & XE_DPCD_TCON_CAP1_NITS) == 0U)
		return 0;
	if ((probe->intel[2] & XE_DPCD_TCON_CAP2_SDR_AUX) == 0U)
		return 0;

	/* Succeeded: Intel's interface is the panel's. */
	return 1;
}

/*
 * Reports nonzero when the VESA interface is to be tried: the VBT names
 * it, the panel is eDP 1.5 or newer, or the display's PWM does not run
 * (Linux does not try it for a VBT that names the display's PWM on an eDP
 * 1.4b panel, but then the PWM is the light; here there is none without it).
 */
static int
xe_backlight_vesa_wanted(
	struct xe_backlight *backlight,
	const struct xe_vbt_light *light,
	const struct xe_dpcd_probe *probe)
{
	uint32_t control;
	uint32_t period;
	uint32_t at;

	/* The VBT names it. */
	if (light->method == XE_VBT_METHOD_VESA_AUX)
		return 1;

	/* The panel is eDP 1.5 or newer. */
	if (probe->edp_read && probe->edp[0] >= XE_DPCD_EDP_15)
		return 1;

	/* The display's PWM controller the VBT names does not run, and the panel answers. */
	at = (light->controller & 1U) * XE_PWM_CONTROLLER_STRIDE;
	control = drv_xe_de_read(&backlight->de, XE_PWM_CONTROL + at);
	period = drv_xe_de_read(&backlight->de, XE_PWM_PERIOD + at);
	if (probe->edp_read && ((control & XE_PWM_ENABLE) == 0U || period == 0U))
		return 1;

	/* Succeeded: the VESA interface is not needed. */
	return 0;
}

/*
 * Tells the panel the source's OUI, unless it holds it already (so that
 * what the panel keeps for the OUI is not cleared), and waits for the
 * panel to take it up, as the panel's capabilities and brightness
 * registers answer only after that.  Returns 0 or the AUX error.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_init_source_oui(),
 * intel_dp_wait_source_oui()).
 */
static int
xe_backlight_source_oui(
	struct xe_backlight *backlight)
{
	static const uint8_t wanted[3] = { 0x00U, 0xaaU, 0x01U };
	uint8_t current[3];
	unsigned index;
	int same;
	int error;

	/* The OUI the panel holds. */
	error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_SOURCE_OUI, current, 3U);
	same = (error == 0);
	for (index = 0U; same && index < 3U; index++) {
		if (current[index] != wanted[index])
			same = 0;
	}

	/* The OUI is written, and the panel given time, when it differs. */
	if (!same) {
		current[0] = wanted[0];
		current[1] = wanted[1];
		current[2] = wanted[2];
		error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_SOURCE_OUI, current, 3U);
		if (error != 0)
			return error;
		sched_sleep(clock_ticks() + kern_ms_to_ticks(XE_INTEL_OUI_WAIT_MS));
	}

	/* Succeeded: the panel holds the OUI. */
	return 0;
}

/*
 * Finds the luminance range the panel's nits scale spans, from its EDID's
 * HDR static metadata when it has one, else 0 to 512 nits, and tells the
 * panel (the range it overrides its own with).  A panel that does not
 * take the range is still driven in nits against it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_backlight.c
 * (intel_dp_aux_hdr_setup_backlight(),
 * intel_dp_aux_write_panel_luminance_override()).
 */
static void
xe_backlight_luminance(
	struct xe_backlight *backlight)
{
	uint8_t edid[XE_EDID_BLOCKS_MAX * XE_EDID_BLOCK_BYTES];
	uint8_t range[XE_TCON_BYTES];
	unsigned extensions;
	unsigned length;
	unsigned block;
	int from_edid;
	int error;

	/* The EDID's blocks over the AUX channel: the base block, then its extensions. */
	backlight->nits_min = 0U;
	backlight->nits_max = XE_INTEL_NITS_MAX;
	from_edid = 0;
	length = 0U;
	error = drv_xe_aux_edid_block(&backlight->aux, 0U, edid);
	if (error == 0) {
		length = XE_EDID_BLOCK_BYTES;
		extensions = edid[XE_EDID_EXTENSION_COUNT];
		if (extensions > XE_EDID_BLOCKS_MAX - 1U)
			extensions = XE_EDID_BLOCKS_MAX - 1U;
		for (block = 1U; block <= extensions; block++) {
			if (drv_xe_aux_edid_block(&backlight->aux, block, edid + block * XE_EDID_BLOCK_BYTES) != 0)
				break;
			length += XE_EDID_BLOCK_BYTES;
		}

		/* The range the HDR static metadata gives, if there is one. */
		if (drv_xe_edid_luminance(edid, length, &backlight->nits_min, &backlight->nits_max) == 0) {
			from_edid = 1;
		} else {
			backlight->nits_min = 0U;
			backlight->nits_max = XE_INTEL_NITS_MAX;
		}
	}

	/* An EDID that was not read is for everyone; the range only for a reader of the diagnostics. */
	if (length == 0U) {
		kern_logf("xe: backlight: Intel AUX interface, %u..%u nits (%s)\n",
		    (unsigned)backlight->nits_min,
		    (unsigned)backlight->nits_max,
		    from_edid ? "the EDID's HDR static metadata" : (length != 0U) ? "the EDID has none" : "the EDID was not read");
	} else {
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: backlight: Intel AUX interface, %u..%u nits (%s)\n",
				(unsigned)backlight->nits_min,
				(unsigned)backlight->nits_max,
				from_edid ? "the EDID's HDR static metadata" : (length != 0U) ? "the EDID has none" : "the EDID was not read");
	}

	/* The panel's range: minimum then maximum, two bytes each, low byte first. */
	range[0] = (uint8_t)backlight->nits_min;
	range[1] = (uint8_t)(backlight->nits_min >> 8);
	range[2] = (uint8_t)backlight->nits_max;
	range[3] = (uint8_t)(backlight->nits_max >> 8);
	(void)drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_TCON_LUMINANCE, range, XE_TCON_BYTES);
}

/* Reads the panel's brightness in nits.  Returns 0 or the AUX error. */
static int
xe_backlight_nits_read(
	struct xe_backlight *backlight,
	uint32_t *nits)
{
	uint8_t bytes[2];
	int error;

	/* Low byte first. */
	error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_TCON_NITS, bytes, 2U);
	if (error != 0)
		return error;
	*nits = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);

	/* Succeeded: the nits. */
	return 0;
}

/* Sets the panel's brightness in nits, taking effect at once.  Returns 0 or the AUX error. */
static int
xe_backlight_nits_write(
	struct xe_backlight *backlight,
	uint32_t nits)
{
	uint8_t bytes[XE_TCON_BYTES];

	/* The nits low byte first, then no frame delay and no steps per frame. */
	bytes[0] = (uint8_t)nits;
	bytes[1] = (uint8_t)(nits >> 8);
	bytes[2] = 0U;
	bytes[3] = 0U;

	/* Succeeded when the panel took the four bytes. */
	return drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_TCON_NITS, bytes, XE_TCON_BYTES);
}

/*
 * Takes Intel's brightness interface: the channel of the port, powered;
 * the panel told the source's OUI and its luminance range; the brightness
 * it shows kept (or the brightest when the brightness was not on the AUX
 * channel yet), and its brightness put on the AUX channel in nits.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_backlight.c
 * (intel_dp_aux_hdr_setup_backlight(), intel_dp_aux_hdr_get_backlight(),
 * intel_dp_aux_hdr_enable_backlight()).
 */
static int
xe_backlight_intel_start(
	struct xe_backlight *backlight,
	unsigned port)
{
	uint8_t control;
	uint8_t wanted;
	uint32_t nits;
	unsigned channel;
	int error;

	/* The port's channel. */
	backlight->kind = XE_LIGHT_INTEL;
	if (xe_backlight_channel(port, &channel) != 0)
		return ENOTSUP;
	error = drv_xe_aux_init(&backlight->aux, &backlight->de, channel);
	if (error != 0)
		return ENOTSUP;

	/* The channel's power, the OUI and the luminance range. */
	drv_xe_aux_power(&backlight->aux, 1);
	error = xe_backlight_source_oui(backlight);
	if (error != 0) {
		kern_logf("xe: backlight: the panel on port %c did not take the source OUI: %d\n", 'A' + (int)port, error);
		return EIO;
	}
	xe_backlight_luminance(backlight);

	/* The brightness the panel shows: in nits when they are on the AUX channel already, else the brightest. */
	error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_TCON_CONTROL, &control, 1U);
	if (error != 0) {
		kern_logf("xe: backlight: the panel's brightness control was not read: %d\n", error);
		return EIO;
	}
	nits = backlight->nits_max;
	if ((control & XE_DPCD_TCON_CONTROL_AUX) != 0U) {
		error = xe_backlight_nits_read(backlight, &nits);
		if (error != 0) {
			kern_logf("xe: backlight: the panel's brightness was not read: %d\n", error);
			return EIO;
		}
	}

	/* The brightness on the AUX channel, then taken from it: the source's own colorimetry packet is not sent. */
	error = xe_backlight_nits_write(backlight, nits);
	wanted = (uint8_t)((control | XE_DPCD_TCON_CONTROL_AUX) & ~XE_DPCD_TCON_CONTROL_SDP);
	if (error == 0 && wanted != control)
		error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_TCON_CONTROL, &wanted, 1U);
	if (error != 0) {
		kern_logf("xe: backlight: the panel's AUX brightness could not be set: %d\n", error);
		return EIO;
	}

	/* Succeeded: the panel takes its brightness in nits over AUX. */
	return 0;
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

	/* Intel's interface: the nits between the panel's range. */
	if (backlight->kind == XE_LIGHT_INTEL)
		return xe_backlight_nits_write(backlight, drv_xe_light_duty(percent, backlight->nits_min, backlight->nits_max));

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

	/* Intel's interface: the nits when they are on the AUX channel, else the brightest. */
	if (backlight->kind == XE_LIGHT_INTEL) {
		bytes[0] = 0U;
		error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_TCON_CONTROL, bytes, 1U);
		if (error != 0)
			return error;
		if ((bytes[0] & XE_DPCD_TCON_CONTROL_AUX) == 0U) {
			*percent = XE_LIGHT_PERCENT_MAX;
			return 0;
		}
		error = xe_backlight_nits_read(backlight, &level);
		if (error != 0)
			return error;
		*percent = drv_xe_light_percent(level, backlight->nits_min, backlight->nits_max);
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

/*
 * ==== The sleep and the panel's power (backlight.h) ====
 */

/*
 * Turns the light off in the hardware: no duty, or the panel's light
 * disabled and its brightness 0.  Returns 0, or the AUX error.
 */
static int
xe_backlight_hardware_off(
	struct xe_backlight *backlight)
{
	uint8_t control;
	uint8_t zero[2];
	int error;

	error = 0;
	if (backlight->kind == XE_LIGHT_PWM) {
		drv_xe_de_write(&backlight->de, XE_PWM_DUTY + backlight->pwm_at, 0U);
	} else if (backlight->kind == XE_LIGHT_INTEL) {
		/* Intel's interface has no way to switch the light: the least nits is as dark as it goes. */
		error = xe_backlight_level(backlight, 0U);
	} else {
		control = 0U;
		if (backlight->aux_enable)
			error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_CONTROL, &control, 1U);
		zero[0] = 0U;
		zero[1] = 0U;
		if (error == 0)
			error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_BRIGHTNESS, zero, backlight->two_bytes ? 2U : 1U);
	}

	/* Succeeded or the AUX error. */
	return error;
}

/*
 * Turns the light on in the hardware at the brightness asked for.  After
 * the panel's power was cycled (cold) the panel's brightness mode is set
 * again first: Intel's TCON control takes the brightness over AUX, the
 * VESA interface its mode register.  Returns 0, or the AUX error.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_backlight.c
 * (intel_dp_aux_hdr_enable_backlight(), intel_dp_aux_vesa_enable_backlight()).
 */
static int
xe_backlight_hardware_on(
	struct xe_backlight *backlight,
	int cold)
{
	uint8_t control;
	uint8_t wanted;
	uint8_t mode;
	int error;

	error = 0;

	/* Intel's interface: the control read, the brightness in nits, then the control with the AUX bit and without the SDP bit. */
	if (backlight->kind == XE_LIGHT_INTEL && cold) {
		error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_TCON_CONTROL, &control, 1U);
		if (error != 0)
			return error;
		wanted = (uint8_t)((control | XE_DPCD_TCON_CONTROL_AUX) & ~XE_DPCD_TCON_CONTROL_SDP);
		error = xe_backlight_level(backlight, backlight->percent);
		if (error == 0 && wanted != control)
			error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_TCON_CONTROL, &wanted, 1U);
		return error;
	}

	/* The VESA interface: its mode register, then the light enabled, then the brightness. */
	if (backlight->kind == XE_LIGHT_AUX) {
		if (cold) {
			error = drv_xe_aux_dpcd(&backlight->aux, 0, XE_DPCD_MODE, &mode, 1U);
			if (error == 0 && (mode & XE_DPCD_MODE_MASK) != XE_DPCD_MODE_AUX) {
				mode = (uint8_t)((mode & ~XE_DPCD_MODE_MASK) | XE_DPCD_MODE_AUX);
				error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_MODE, &mode, 1U);
			}
			if (error != 0)
				return error;
		}
		control = XE_DPCD_CONTROL_LIGHT;
		if (backlight->aux_enable)
			error = drv_xe_aux_dpcd(&backlight->aux, 1, XE_DPCD_CONTROL, &control, 1U);
		if (error != 0)
			return error;
	}

	/* The brightness asked for last. */
	return xe_backlight_level(backlight, backlight->percent);
}

/*
 * Turns the light off for the panel's cold power off.  The caller holds
 * the backlight's mutex.  The power off hold is set first so no request
 * of the light is written after this; the BLC enable is cleared and T9
 * waited for before the brightness goes, as Linux orders the light.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_edp_backlight_off():
 * intel_pps_backlight_off(), then intel_backlight_disable()).
 */
static void
xe_backlight_dark_locked(
	struct xe_backlight *backlight)
{
	struct xe_device *device;
	int error;

	device = backlight->device;

	/* The light is held dark from here on, then the BLC enable and T9. */
	drv_xe_native_dark_light(device, 1);
	drv_xe_native_pps_light(device, 0);

	/* The brightness 0, and the panel's control. */
	error = xe_backlight_hardware_off(backlight);
	if (error != 0)
		kern_logf("xe: backlight: the light did not turn off over AUX: %d\n", error);
	backlight->off = 1;
}

/*
 * Turns the light on after the panel's cold power on.  The caller holds
 * the backlight's mutex.  Returns 0, or the AUX error of the light's
 * writes (the hold ends either way: the panel is lit).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_edp_backlight_on():
 * intel_backlight_enable(), then intel_pps_backlight_on()) and
 * intel_dp_aux_backlight.c (intel_dp_aux_hdr_enable_backlight():
 * intel_dp_wait_source_oui() first).
 */
static int
xe_backlight_light_locked(
	struct xe_backlight *backlight)
{
	struct xe_device *device;
	int error;

	device = backlight->device;

	/* A panel without power has nothing to light, and stays held dark. */
	if (!drv_xe_native_lit(device))
		return 0;

	/* Intel's brightness interface waits for the panel to take the source OUI before its control is written. */
	if (backlight->kind == XE_LIGHT_INTEL)
		drv_xe_native_oui_wait(device);

	/* The control and the brightness, then the BLC enable after T8. */
	error = xe_backlight_hardware_on(backlight, 1);
	if (error != 0)
		kern_logf("xe: backlight: the light did not turn on over AUX: %d\n", error);
	drv_xe_native_pps_light(device, 1);

	/* The light is no longer held dark. */
	backlight->off = 0;
	drv_xe_native_dark_light(device, 0);

	return error;
}

/* Holds the light for a system sleep. */
void
drv_xe_backlight_sleep(
	struct xe_device *device)
{
	struct xe_backlight *backlight;

	/* Without the light nothing is held. */
	backlight = device->backlight;
	if (backlight == NULL)
		return;

	/* The hold, set under the mutex: a request that began before it has finished. */
	mutex_lock(&backlight->lock);

	(void)__atomic_fetch_or(&device->display_quiesced, XE_HOLD_LIGHT, __ATOMIC_SEQ_CST);

	mutex_unlock(&backlight->lock);
}

/* Ends the light's hold after a system sleep. */
void
drv_xe_backlight_wake(
	struct xe_device *device)
{
	struct xe_backlight *backlight;

	/* Without the light nothing is held. */
	backlight = device->backlight;
	if (backlight == NULL)
		return;

	mutex_lock(&backlight->lock);

	/* A lit panel gets its light back; one that is not stays dark with the power off hold set, whatever the wanted power. */
	if (drv_xe_native_lit(device)) {
		(void)xe_backlight_light_locked(backlight);
	} else {
		drv_xe_native_dark_light(device, 1);
		backlight->off = 1;
	}

	/* The sleep's hold ends after what was recorded is written. */
	(void)__atomic_fetch_and(&device->display_quiesced, ~(unsigned)XE_HOLD_LIGHT, __ATOMIC_SEQ_CST);

	mutex_unlock(&backlight->lock);
}

/* Turns the light off for the panel's cold power off. */
void
drv_xe_backlight_dark(
	struct xe_device *device)
{
	struct xe_backlight *backlight;

	/* Without the light nothing is turned off. */
	backlight = device->backlight;
	if (backlight == NULL)
		return;

	mutex_lock(&backlight->lock);

	xe_backlight_dark_locked(backlight);

	mutex_unlock(&backlight->lock);
}

/* Turns the light on after the panel's cold power on. */
void
drv_xe_backlight_light(
	struct xe_device *device)
{
	struct xe_backlight *backlight;

	/* Without the light nothing is turned on. */
	backlight = device->backlight;
	if (backlight == NULL)
		return;

	mutex_lock(&backlight->lock);

	(void)xe_backlight_light_locked(backlight);

	mutex_unlock(&backlight->lock);
}

/* Reports the panel power sequencer the VBT names for the light. */
int
drv_xe_backlight_controller(
	const struct xe_device *device)
{
	/* Without the light the VBT names none. */
	if (device->backlight == NULL)
		return -1;

	/* Succeeded: a value set at the start. */
	return device->backlight->controller;
}
