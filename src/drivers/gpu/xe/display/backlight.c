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
#include "de-regs.h"
#include "power-well.h"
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
 * The OpRegion: where PCI configuration names it, its size, its
 * signature, its version and mailbox words, the ASLE mailbox's raw VBT
 * address and size, and the VBT copy in mailbox 4.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_opregion.c (ASLS, OPREGION_SIZE,
 * OPREGION_SIGNATURE, struct opregion_header, struct opregion_asle (rvda,
 * rvds), OPREGION_VBT_OFFSET, MBOX_ASLE, intel_opregion_setup(): the RVDA
 * an offset from the OpRegion from version 2.1).
 */
#define XE_OPREGION_ASLS		0xfcU
#define XE_OPREGION_BYTES		8192U
#define XE_OPREGION_SIGNATURE_BYTES	16U
#define XE_OPREGION_VERSION_MINOR	22U
#define XE_OPREGION_VERSION_MAJOR	23U
#define XE_OPREGION_MAILBOXES		0x58U
#define XE_OPREGION_MAILBOX_ASLE	0x4U
#define XE_OPREGION_RVDA		(0x300U + 186U)
#define XE_OPREGION_RVDS		(0x300U + 194U)
#define XE_OPREGION_VBT_OFFSET		0x400U
#define XE_OPREGION_VBT_BYTES		(6U * 1024U)

/* The largest raw VBT the driver reads. */
#define XE_VBT_MAX_BYTES		(64U * 1024U)

/*
 * The VBT: its header (signature, size, the BDB's offset), the BDB header
 * (signature, version, header size, size), a block's header (id and
 * size; the MIPI sequence block from version 3 keeps a 32-bit size after
 * its version byte), the LFP options' panel type and the LFP backlight
 * block: the entry size, the entries (flags with the type in bits 1:0
 * (2: PWM) and the polarity in bit 2, the frequency, the least brightness
 * before BDB 234), the control methods (type in bits 3:0, controller in
 * bits 7:4, from BDB 191) and the least brightness words (from BDB 234,
 * 16-bit precision said from BDB 236).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_vbt_defs.h (struct vbt_header,
 * struct bdb_header, BDB_LFP_OPTIONS, BDB_LFP_BACKLIGHT, BDB_MIPI_SEQUENCE,
 * struct bdb_lfp_options, struct bdb_lfp_backlight, struct
 * lfp_backlight_data_entry, struct lfp_backlight_control_method,
 * BDB_BACKLIGHT_TYPE_PWM) and intel_bios.c (_get_blocksize(),
 * parse_lfp_backlight()).
 */
#define XE_VBT_HEADER_BYTES		32U
#define XE_VBT_SIZE			24U
#define XE_VBT_BDB_OFFSET		28U
#define XE_BDB_HEADER_BYTES		22U
#define XE_BDB_VERSION			16U
#define XE_BDB_HEADER_SIZE		18U
#define XE_BDB_SIZE			20U
#define XE_BDB_BLOCK_HEADER		3U
#define XE_BDB_MIPI_SEQUENCE		53U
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
 * The AUX channels of display 20: ports A and B after the four Type-C
 * channels, 0x200 apart from USB-C 1's at 0x16f210, the data registers
 * after the control; the control's busy, done, timeout error, the longest
 * timeout, receive error, message size (bits 24:20), power request, and
 * the fast wake and ordinary sync pulse counts less one.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_regs.h
 * (__xe2lpd_aux_ch_idx(), _XELPDP_USBC1_AUX_CH_CTL,
 * _XELPDP_USBC2_AUX_CH_CTL, _XELPDP_USBC1_AUX_CH_DATA1,
 * DP_AUX_CH_CTL_SEND_BUSY, DP_AUX_CH_CTL_DONE,
 * DP_AUX_CH_CTL_TIME_OUT_ERROR, DP_AUX_CH_CTL_TIME_OUT_MAX,
 * DP_AUX_CH_CTL_RECEIVE_ERROR, DP_AUX_CH_CTL_MESSAGE_SIZE_MASK,
 * XELPDP_DP_AUX_CH_CTL_POWER_REQUEST, XELPDP_DP_AUX_CH_CTL_POWER_STATUS)
 * and intel_dp_aux.c (skl_get_aux_send_ctl(), intel_dp_aux_sync_len():
 * 32, intel_dp_aux_fw_sync_len(): 18).
 */
#define XE_AUX_USBC1			0x16f210U
#define XE_AUX_CHANNEL_STRIDE		0x200U
#define XE_AUX_PORT_A_INDEX		4U
#define XE_AUX_DATA			4U
#define XE_AUX_DATA_REGISTERS		5U
#define XE_AUX_BUSY			0x80000000U
#define XE_AUX_DONE			0x40000000U
#define XE_AUX_TIMEOUT			0x10000000U
#define XE_AUX_TIMEOUT_MAX		0x0c000000U
#define XE_AUX_RECEIVE_ERROR		0x02000000U
#define XE_AUX_SIZE_SHIFT		20U
#define XE_AUX_SIZE_MASK		0x01f00000U
#define XE_AUX_POWER_REQUEST		0x00080000U
#define XE_AUX_POWER_STATUS		0x00040000U
#define XE_AUX_FAST_SYNC		((18U - 1U) << 5)
#define XE_AUX_SYNC			(32U - 1U)

/*
 * An AUX request: native write 8 and read 9 in the high nibble of the
 * first byte, the reply's code in bits 5:4 (0 acknowledged, 2 deferred),
 * at most 16 bytes of data.
 *
 * Values referenced: VESA DisplayPort 1.4 (the AUX request transaction
 * syntax and the native reply codes), as Linux v6.8.12
 * include/drm/display/drm_dp.h names them (DP_AUX_NATIVE_WRITE,
 * DP_AUX_NATIVE_READ, DP_AUX_NATIVE_REPLY_ACK, DP_AUX_NATIVE_REPLY_DEFER).
 */
#define XE_AUX_NATIVE_WRITE		0x8U
#define XE_AUX_NATIVE_READ		0x9U
#define XE_AUX_REPLY_MASK		0x30U
#define XE_AUX_REPLY_ACK		0x00U
#define XE_AUX_REPLY_DEFER		0x20U
#define XE_AUX_MAX_DATA			16U
#define XE_AUX_HEADER			4U

/* How often an AUX request is tried, and how long the channel may stay busy, in milliseconds. */
#define XE_AUX_ERROR_TRIES		5U
#define XE_AUX_DEFER_TRIES		32U
#define XE_AUX_BUSY_MS			10U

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
	uint32_t aux_control;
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
static int xe_backlight_level(struct xe_backlight *backlight, uint32_t percent);
static int xe_backlight_read_level(struct xe_backlight *backlight, uint32_t *percent);
static int xe_aux_transfer(struct xe_backlight *backlight, int write, uint32_t address, uint8_t *data, unsigned count);
static int xe_aux_once(struct xe_backlight *backlight, const uint8_t *message, unsigned length, uint8_t *reply, unsigned *reply_length);
static uint32_t xe_le16(const uint8_t *bytes);
static uint32_t xe_le32(const uint8_t *bytes);
static int xe_vbt_block(const uint8_t *vbt, size_t size, unsigned id, const uint8_t **block, uint32_t *block_size, uint32_t *version);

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
				error = xe_aux_transfer(backlight, 1, XE_DPCD_CONTROL, &control, 1U);
			zero[0] = 0U;
			zero[1] = 0U;
			if (error == 0)
				error = xe_aux_transfer(backlight, 1, XE_DPCD_BRIGHTNESS, zero, backlight->two_bytes ? 2U : 1U);
		}
		if (error == 0)
			backlight->off = 1;
	} else if (on && backlight->off) {
		/* On: the panel's light enabled again, then the brightness asked for. */
		control = XE_DPCD_CONTROL_LIGHT;
		if (backlight->kind == XE_LIGHT_AUX && backlight->aux_enable)
			error = xe_aux_transfer(backlight, 1, XE_DPCD_CONTROL, &control, 1U);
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
 * Finds the VBT in an OpRegion: the raw VBT of a version 2 OpRegion with
 * the ASLE mailbox (an offset from the OpRegion from version 2.1, a
 * physical address before), else the copy in mailbox 4.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_opregion.c (intel_opregion_setup()).
 */
int
drv_xe_vbt_locate(
	const uint8_t *opregion,
	size_t size,
	uint64_t asls,
	uint64_t *address,
	uint32_t *vbt_size,
	int *in_mailbox)
{
	static const char signature[XE_OPREGION_SIGNATURE_BYTES] = {
		'I', 'n', 't', 'e', 'l', 'G', 'r', 'a', 'p', 'h', 'i', 'c', 's', 'M', 'e', 'm'
	};
	uint64_t rvda;
	uint32_t rvds;
	uint32_t mailboxes;
	unsigned index;

	/* A whole OpRegion with its signature. */
	if (size < XE_OPREGION_BYTES)
		return EINVAL;
	for (index = 0U; index < XE_OPREGION_SIGNATURE_BYTES; index++) {
		if (opregion[index] != (uint8_t)signature[index])
			return EINVAL;
	}

	/* The raw VBT a version 2 OpRegion with the ASLE mailbox names. */
	mailboxes = xe_le32(opregion + XE_OPREGION_MAILBOXES);
	rvda = (uint64_t)xe_le32(opregion + XE_OPREGION_RVDA) | ((uint64_t)xe_le32(opregion + XE_OPREGION_RVDA + 4U) << 32);
	rvds = xe_le32(opregion + XE_OPREGION_RVDS);
	if (opregion[XE_OPREGION_VERSION_MAJOR] >= 2U && (mailboxes & XE_OPREGION_MAILBOX_ASLE) != 0U && rvda != 0U && rvds != 0U) {
		/* From version 2.1 the address is an offset from the OpRegion. */
		if (opregion[XE_OPREGION_VERSION_MAJOR] > 2U || opregion[XE_OPREGION_VERSION_MINOR] >= 1U)
			rvda += asls;
		*address = rvda;
		*vbt_size = rvds;
		*in_mailbox = 0;
		return 0;
	}

	/* Succeeded: the copy in mailbox 4. */
	*address = asls + XE_OPREGION_VBT_OFFSET;
	*vbt_size = XE_OPREGION_VBT_BYTES;
	*in_mailbox = 1;
	return 0;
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
	error = xe_vbt_block(vbt, size, XE_BDB_LFP_OPTIONS, &options, &options_size, &version);
	if (error != 0 || options_size < 1U)
		return EINVAL;
	light->panel_type = options[0];
	if (light->panel_type >= XE_BDB_PANELS)
		light->panel_type = 0U;

	/* The LFP backlight block, with entries of the size the driver reads. */
	error = xe_vbt_block(vbt, size, XE_BDB_LFP_BACKLIGHT, &block, &block_size, &version);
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
 * Builds an AUX request: the request in the high nibble of the first
 * byte with the address's bits 19:16, its bits 15:8 and 7:0, the byte
 * count less one, then a write's data.
 */
unsigned
drv_xe_aux_request(
	uint8_t *message,
	int write,
	uint32_t address,
	const uint8_t *data,
	unsigned count)
{
	unsigned request;
	unsigned index;

	/* The header. */
	request = XE_AUX_NATIVE_READ;
	if (write)
		request = XE_AUX_NATIVE_WRITE;
	message[0] = (uint8_t)((request << 4) | ((address >> 16) & 0x0fU));
	message[1] = (uint8_t)(address >> 8);
	message[2] = (uint8_t)address;
	message[3] = (uint8_t)(count - 1U);

	/* A read carries no data. */
	if (!write)
		return XE_AUX_HEADER;

	/* A write's data after the header. */
	for (index = 0U; index < count; index++)
		message[XE_AUX_HEADER + index] = data[index];

	/* Succeeded: the header and the data. */
	return XE_AUX_HEADER + count;
}

/* Packs up to four bytes, the first in the high byte. */
uint32_t
drv_xe_aux_pack(
	const uint8_t *bytes,
	unsigned count)
{
	uint32_t word;
	unsigned index;

	/* Each byte from the high end down. */
	word = 0U;
	for (index = 0U; index < count && index < 4U; index++)
		word |= (uint32_t)bytes[index] << (24U - 8U * index);

	/* Succeeded: the register's word. */
	return word;
}

/* Unpacks up to four bytes, the first from the high byte. */
void
drv_xe_aux_unpack(
	uint32_t word,
	uint8_t *bytes,
	unsigned count)
{
	unsigned index;

	/* Each byte from the high end down. */
	for (index = 0U; index < count && index < 4U; index++)
		bytes[index] = (uint8_t)(word >> (24U - 8U * index));
}

/*
 * Reports a port's AUX control register on display 20: ports A (0) and B
 * (1) after the four Type-C channels, the Type-C ports' own (2 to 5).
 */
uint32_t
drv_xe_aux_control(
	unsigned port)
{
	unsigned index;

	/* Ports A and B are indexed after the Type-C channels. */
	if (port < 2U) {
		index = XE_AUX_PORT_A_INDEX + port;
	} else if (port < 6U) {
		index = port - 2U;
	} else {
		return 0U;
	}

	/* Succeeded: the channel's control. */
	return XE_AUX_USBC1 + index * XE_AUX_CHANNEL_STRIDE;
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
 * Reads the VBT: ASLS, the OpRegion mapped and copied, the VBT it names
 * mapped and read.  Returns 0 with the light, or ENOENT (logged).
 */
static int
xe_backlight_read_vbt(
	struct xe_device *device,
	struct xe_vbt_light *light)
{
	const volatile uint8_t *mapped;
	uint8_t *opregion;
	uint8_t *vbt;
	uint64_t address;
	uint32_t asls;
	uint32_t size;
	uint32_t index;
	void *mapping;
	int in_mailbox;
	int error;

	/* ASLS names the OpRegion; 0 is none. */
	asls = 0U;
	error = drv_pci_device_config_read32(device->pci, XE_OPREGION_ASLS, &asls);
	if (error != 0 || asls == 0U) {
		kern_logf("xe: backlight: no OpRegion (ASLS 0x%08x); no backlight device\n", (unsigned)asls);
		return ENOENT;
	}

	/* The OpRegion copied. */
	opregion = kern_calloc(1U, XE_OPREGION_BYTES);
	if (opregion == NULL)
		return ENOENT;
	mapping = NULL;
	error = kern_device_map(asls, XE_OPREGION_BYTES, KERN_DEVICE_UNCACHED | KERN_DEVICE_READONLY, &mapping);
	if (error != 0 || mapping == NULL) {
		kern_free(opregion);
		kern_logf("xe: backlight: the OpRegion at 0x%08x could not be mapped; no backlight device\n", (unsigned)asls);
		return ENOENT;
	}
	mapped = mapping;
	for (index = 0U; index < XE_OPREGION_BYTES; index++)
		opregion[index] = mapped[index];
	(void)kern_device_unmap(mapping, XE_OPREGION_BYTES);

	/* Where it keeps the VBT. */
	error = drv_xe_vbt_locate(opregion, XE_OPREGION_BYTES, asls, &address, &size, &in_mailbox);
	if (error != 0 || size > XE_VBT_MAX_BYTES) {
		kern_free(opregion);
		kern_logf("xe: backlight: the OpRegion holds no VBT; no backlight device\n");
		return ENOENT;
	}

	/* The VBT: the mailbox's copy from the OpRegion, or the raw one mapped and copied. */
	vbt = kern_calloc(1U, size);
	if (vbt == NULL) {
		kern_free(opregion);
		return ENOENT;
	}
	if (in_mailbox) {
		kern_memcpy(vbt, opregion + XE_OPREGION_VBT_OFFSET, size);
	} else {
		mapping = NULL;
		error = kern_device_map(address, size, KERN_DEVICE_UNCACHED | KERN_DEVICE_READONLY, &mapping);
		if (error != 0 || mapping == NULL) {
			kern_free(vbt);
			kern_free(opregion);
			kern_logf("xe: backlight: the VBT at 0x%llx could not be mapped; no backlight device\n", (unsigned long long)address);
			return ENOENT;
		}
		mapped = mapping;
		for (index = 0U; index < size; index++)
			vbt[index] = mapped[index];
		(void)kern_device_unmap(mapping, size);
	}
	kern_free(opregion);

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
	uint64_t deadline;
	uint64_t now;
	uint8_t caps[2];
	uint8_t byte;
	uint32_t control;
	int error;

	UNUSED_PARAMETER(light);

	/* The port's channel. */
	backlight->kind = XE_LIGHT_AUX;
	backlight->aux_control = drv_xe_aux_control(port);
	if (backlight->aux_control == 0U)
		return ENOTSUP;

	/* The channel's power, asked for and waited for. */
	control = drv_xe_de_read(&backlight->de, backlight->aux_control);
	if ((control & XE_AUX_POWER_REQUEST) == 0U)
		drv_xe_de_write(&backlight->de, backlight->aux_control, control | XE_AUX_POWER_REQUEST);
	deadline = sched_ticks() + kern_ms_to_ticks(XE_AUX_BUSY_MS);
	for (;;) {
		/* The power is on once its status says so. */
		control = drv_xe_de_read(&backlight->de, backlight->aux_control);
		if ((control & XE_AUX_POWER_STATUS) != 0U)
			break;

		/* The time ran out. */
		now = sched_ticks();
		if (now >= deadline) {
			kern_logf("xe: backlight: the AUX channel of port %c is not powered (0x%08x); no backlight device\n", 'A' + (int)port, (unsigned)control);
			return EIO;
		}

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(1U));
	}

	/* The panel's capabilities: brightness over AUX, one or two bytes, the light enabled over AUX. */
	error = xe_aux_transfer(backlight, 0, XE_DPCD_GENERAL_CAP, caps, 2U);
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
	error = xe_aux_transfer(backlight, 0, XE_DPCD_MODE, &byte, 1U);
	if (error == 0 && (byte & XE_DPCD_MODE_MASK) != XE_DPCD_MODE_AUX) {
		byte = (uint8_t)((byte & ~XE_DPCD_MODE_MASK) | XE_DPCD_MODE_AUX);
		error = xe_aux_transfer(backlight, 1, XE_DPCD_MODE, &byte, 1U);
	}

	/* The panel's light on over AUX when it can be. */
	if (error == 0 && backlight->aux_enable) {
		byte = XE_DPCD_CONTROL_LIGHT;
		error = xe_aux_transfer(backlight, 1, XE_DPCD_CONTROL, &byte, 1U);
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
	error = xe_aux_transfer(backlight, 1, XE_DPCD_BRIGHTNESS, bytes, backlight->two_bytes ? 2U : 1U);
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
	error = xe_aux_transfer(backlight, 0, XE_DPCD_BRIGHTNESS, bytes, backlight->two_bytes ? 2U : 1U);
	if (error != 0)
		return error;
	level = bytes[0];
	if (backlight->two_bytes)
		level = ((uint32_t)bytes[0] << 8) | bytes[1];

	/* Succeeded: the share of the panel's range. */
	*percent = drv_xe_light_percent(level, backlight->min_level, backlight->aux_max);
	return 0;
}

/*
 * Moves count bytes (at most 16) to or from a DPCD address over the AUX
 * channel, tried again after a timeout, a damaged reply or a deferral.
 * Returns 0, ETIMEDOUT, EIO for a refusal or a short reply.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux.c (intel_dp_aux_xfer(): five
 * tries for an error) and drivers/gpu/drm/display/drm_dp_helper.c
 * (drm_dp_dpcd_access(): 32 tries for a deferral).
 */
static int
xe_aux_transfer(
	struct xe_backlight *backlight,
	int write,
	uint32_t address,
	uint8_t *data,
	unsigned count)
{
	uint8_t message[XE_AUX_HEADER + XE_AUX_MAX_DATA];
	uint8_t reply[XE_AUX_DATA_REGISTERS * 4U];
	unsigned length;
	unsigned reply_length;
	unsigned errors;
	unsigned defers;
	unsigned index;
	int error;

	/* At most one message's data. */
	if (count == 0U || count > XE_AUX_MAX_DATA)
		return EINVAL;
	length = drv_xe_aux_request(message, write, address, data, count);

	/* Tries until the sink acknowledges or the tries run out. */
	errors = 0U;
	defers = 0U;
	for (;;) {
		error = xe_aux_once(backlight, message, length, reply, &reply_length);
		if (error == 0 && reply_length >= 1U && (reply[0] & XE_AUX_REPLY_MASK) == XE_AUX_REPLY_ACK)
			break;

		/* A deferral, or a channel error, is tried again a millisecond later. */
		if (error == 0 && reply_length >= 1U && (reply[0] & XE_AUX_REPLY_MASK) == XE_AUX_REPLY_DEFER) {
			defers++;
			if (defers >= XE_AUX_DEFER_TRIES)
				return ETIMEDOUT;
		} else if (error != 0) {
			errors++;
			if (errors >= XE_AUX_ERROR_TRIES)
				return error;
		} else {
			/* A refusal. */
			return EIO;
		}
		sched_sleep(sched_ticks() + kern_ms_to_ticks(1U));
	}

	/* A write is done; a read's data follows the reply's code. */
	if (write)
		return 0;
	if (reply_length < count + 1U)
		return EIO;
	for (index = 0U; index < count; index++)
		data[index] = reply[1U + index];

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Sends one AUX message and collects its reply.  Returns 0 with the
 * reply, ETIMEDOUT when the channel stays busy or the sink does not
 * answer, or EIO for a damaged reply.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux.c (intel_dp_aux_xfer(),
 * skl_get_aux_send_ctl(), intel_dp_aux_pack(), intel_dp_aux_unpack()).
 */
static int
xe_aux_once(
	struct xe_backlight *backlight,
	const uint8_t *message,
	unsigned length,
	uint8_t *reply,
	unsigned *reply_length)
{
	struct xe_de *de;
	uint64_t deadline;
	uint64_t now;
	uint32_t control;
	uint32_t status;
	unsigned index;
	unsigned chunk;

	de = &backlight->de;

	/* The message's bytes into the data registers. */
	for (index = 0U; index < length; index += 4U) {
		chunk = length - index;
		if (chunk > 4U)
			chunk = 4U;
		drv_xe_de_write(de, backlight->aux_control + XE_AUX_DATA + index, drv_xe_aux_pack(message + index, chunk));
	}

	/* The control starts it, clearing the last status and keeping the power request. */
	control = XE_AUX_BUSY |
		XE_AUX_DONE |
		XE_AUX_TIMEOUT |
		XE_AUX_TIMEOUT_MAX |
		XE_AUX_RECEIVE_ERROR |
		((length << XE_AUX_SIZE_SHIFT) & XE_AUX_SIZE_MASK) |
		XE_AUX_FAST_SYNC |
		XE_AUX_SYNC |
		XE_AUX_POWER_REQUEST;
	drv_xe_de_write(de, backlight->aux_control, control);

	/* Waits until the channel is no longer busy. */
	deadline = sched_ticks() + kern_ms_to_ticks(XE_AUX_BUSY_MS);
	for (;;) {
		/* Done once the channel is not busy. */
		status = drv_xe_de_read(de, backlight->aux_control);
		if ((status & XE_AUX_BUSY) == 0U)
			break;

		/* The time ran out. */
		now = sched_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(1U));
	}

	/* The status is cleared for the next message. */
	drv_xe_de_write(de, backlight->aux_control, (status & ~XE_AUX_BUSY) | XE_AUX_DONE | XE_AUX_TIMEOUT | XE_AUX_RECEIVE_ERROR | XE_AUX_POWER_REQUEST);

	/* No answer, or a damaged one. */
	if ((status & XE_AUX_TIMEOUT) != 0U)
		return ETIMEDOUT;
	if ((status & XE_AUX_RECEIVE_ERROR) != 0U)
		return EIO;

	/* The reply's bytes out of the data registers. */
	*reply_length = (status & XE_AUX_SIZE_MASK) >> XE_AUX_SIZE_SHIFT;
	if (*reply_length == 0U || *reply_length > XE_AUX_DATA_REGISTERS * 4U)
		return EIO;
	for (index = 0U; index < *reply_length; index += 4U) {
		chunk = *reply_length - index;
		if (chunk > 4U)
			chunk = 4U;
		drv_xe_aux_unpack(drv_xe_de_read(de, backlight->aux_control + XE_AUX_DATA + index), reply + index, chunk);
	}

	/* Succeeded: the reply. */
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

/* Reads a little-endian 32-bit value. */
static uint32_t
xe_le32(
	const uint8_t *bytes)
{
	/* Succeeded: the value. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/*
 * Finds a block of a VBT that checks ("$VBT", its size inside the buffer,
 * the BDB's header and size inside the VBT, "BIOS_DATA_BLOCK"): its data,
 * its size and the BDB's version.  Returns 0, or EINVAL for a VBT that
 * does not check or lacks the block.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_bios.c (intel_bios_is_valid_vbt(),
 * find_raw_section(), _get_blocksize()).
 */
static int
xe_vbt_block(
	const uint8_t *vbt,
	size_t size,
	unsigned id,
	const uint8_t **block,
	uint32_t *block_size,
	uint32_t *version)
{
	static const char bdb_signature[16] = {
		'B', 'I', 'O', 'S', '_', 'D', 'A', 'T', 'A', '_', 'B', 'L', 'O', 'C', 'K', ' '
	};
	uint32_t vbt_size;
	uint32_t bdb;
	uint32_t bdb_end;
	uint32_t at;
	uint32_t length;
	unsigned index;

	/* The VBT's header and its size. */
	if (size < XE_VBT_HEADER_BYTES || vbt[0] != '$' || vbt[1] != 'V' || vbt[2] != 'B' || vbt[3] != 'T')
		return EINVAL;
	vbt_size = xe_le16(vbt + XE_VBT_SIZE);
	if (vbt_size > size)
		return EINVAL;

	/* The BDB's header inside the VBT, with its signature. */
	bdb = xe_le32(vbt + XE_VBT_BDB_OFFSET);
	if (bdb > vbt_size || vbt_size - bdb < XE_BDB_HEADER_BYTES)
		return EINVAL;
	for (index = 0U; index < 16U; index++) {
		if (vbt[bdb + index] != (uint8_t)bdb_signature[index])
			return EINVAL;
	}
	*version = xe_le16(vbt + bdb + XE_BDB_VERSION);
	bdb_end = bdb + xe_le16(vbt + bdb + XE_BDB_SIZE);
	if (bdb_end > vbt_size)
		return EINVAL;

	/* Walks the blocks after the BDB's header. */
	at = bdb + xe_le16(vbt + bdb + XE_BDB_HEADER_SIZE);
	while (at + XE_BDB_BLOCK_HEADER <= bdb_end) {
		length = xe_le16(vbt + at + 1U);
		if (vbt[at] == XE_BDB_MIPI_SEQUENCE && at + 8U <= bdb_end && vbt[at + 3U] >= 3U)
			length = xe_le32(vbt + at + 4U);
		if (length > bdb_end - at - XE_BDB_BLOCK_HEADER)
			return EINVAL;

		/* The block asked for. */
		if (vbt[at] == id) {
			*block = vbt + at + XE_BDB_BLOCK_HEADER;
			*block_size = length;
			return 0;
		}
		at += XE_BDB_BLOCK_HEADER + length;
	}

	/* The VBT lacks the block. */
	return EINVAL;
}
