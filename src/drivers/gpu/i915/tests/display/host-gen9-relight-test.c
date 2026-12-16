/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the Gen9 flip display's state, on the model of the
 * display 9 hardware (gen9-fake-hw.c): the built-in panel lit again keeps
 * the plane's control the firmware set (so the console's check of the plane
 * still holds), and a mode left by a lease puts the native mode back both
 * at a lease's end and when the flips are given up.
 *
 * The flip display's state is private to display/xd9-flip.c, and its start
 * needs the GGTT, which the host does not model; the source is included
 * here instead, so the test sets the state as the start would leave it.
 * The runner links no other copy of it.  The source's path is a macro so
 * that a mutated copy can be tested.
 *
 *   sh run-gen9-relight-host-test.sh
 */

#include "host-test.h"
#include "gen9-fake-hw.h"

#ifndef I915_HOST_FLIP_SOURCE
#define I915_HOST_FLIP_SOURCE "../../display/xd9-flip.c"
#endif
#include I915_HOST_FLIP_SOURCE

#include "gen9-fake-regs.h"
#include "../../intel/display-regs-xd-south.h"

#include <uapi/errno.h>

#include <stdio.h>
#include <string.h>

/* The surface and the plane's words the firmware of the SV7 left. */
#define I915_HOST_FW_SURF	0x00100000U
#define I915_HOST_FW_STRIDE	0x78U
#define I915_HOST_FW_CONTROL	0x84000000U
#define I915_HOST_FW_SIZE	0x04af077fU

/* A buffer of the driver's, as an armed flip leaves it. */
#define I915_HOST_BUFFER_SURF	0x00600000U

static struct i915_device i915_host_device;
static struct i915_mmio i915_relight_mmio;

/*
 * The flip's completion is not modelled: the model's planes latch at once,
 * so nothing waits, and a wait that is reached ends at once as a timeout.
 */
void
drv_i915_completion_init(
	struct i915_completion *completion,
	const char *name)
{
	(void)completion;
	(void)name;
}

void
drv_i915_reinit_completion(
	struct i915_completion *completion)
{
	(void)completion;
}

int
drv_i915_wait_for_completion(
	struct i915_completion *completion,
	uint64_t deadline)
{
	(void)completion;
	(void)deadline;
	return ETIMEDOUT;
}

/*
 * The register window of the flips: the model's, with the panel power
 * sequencer's status that follows the control and the eDP transcoder's
 * state that follows its enable (the model keeps those registers as they
 * were written, and the waits are for the status the write brings).
 */
static uint32_t
i915_host_flip_read(
	void *context,
	uint32_t offset)
{
	(void)context;
	return i915_gen9_fake_xd_hooks.read(i915_gen9_fake_xd_hooks.context, offset);
}

static void
i915_host_flip_write(
	void *context,
	uint32_t offset,
	uint32_t value)
{
	(void)context;
	i915_gen9_fake_xd_hooks.write(i915_gen9_fake_xd_hooks.context, offset, value);
	if (offset == I915_XD_PP_CONTROL(0U) && (value & I915_XD_PP_CONTROL_POWER_ON) != 0U)
		i915_gen9_fake_set(I915_XD_PP_STATUS(0U), I915_XD_PP_STATUS_ON | I915_XD_PP_STATUS_STATE_ON_IDLE);

	/* The eDP transcoder's state follows its enable (the model's transcoders are A to C). */
	if (offset == I915_XD9_TRANSCONF(I915_XD9_TRANS_EDP)) {
		value &= ~I915_XD9_TRANSCONF_STATE;
		if ((value & I915_XD9_TRANSCONF_ENABLE) != 0U)
			value |= I915_XD9_TRANSCONF_STATE;
		i915_gen9_fake_set(offset, value);
	}
}

static void
i915_host_flip_wait(
	void *context,
	unsigned microseconds)
{
	(void)context;
	i915_gen9_fake_xd_hooks.wait(i915_gen9_fake_xd_hooks.context, microseconds);
}

static const struct i915_xd_io_hooks i915_host_flip_hooks = {
	i915_host_flip_read,
	i915_host_flip_write,
	i915_host_flip_wait,
	NULL,
	NULL
};

static void i915_host_start_state(int rgbx);
static void i915_host_check_relight(void);
static void i915_host_check_relight_order(void);
static void i915_host_check_stop_mode(void);
static void i915_host_check_release_mode(void);
static void i915_host_check_mode_failure(void);

/*
 * Checks the panel lit again and the native mode's way back.
 */
int
main(void)
{
	int status;

	/* The panel lit again. */
	i915_host_check_relight();
	i915_host_check_relight_order();

	/* The mode a lease leaves. */
	i915_host_check_stop_mode();
	i915_host_check_release_mode();
	i915_host_check_mode_failure();

	/* The tally. */
	status = i915_host_report("gen9_relight_host_test");
	if (status != 0)
		return status;

	/* Succeeded: the state is the one the code describes. */
	return 0;
}

/*
 * Sets the flip display as its start leaves the SV7's, with the model's
 * plane as the firmware left it: lit, on its own surface, not flipped.
 */
static void
i915_host_start_state(
	int rgbx)
{
	struct i915_xd9_flip *flip;
	uint32_t control;

	/* The model with an eDP sink on port A, the frames running. */
	i915_gen9_fake_reset();
	i915_gen9_fake_add_dp_sink(I915_SKL_PORT_A, 1U);
	i915_gen9_fake.frames_run = 1;

	/* The plane as the firmware left it. */
	control = I915_HOST_FW_CONTROL;
	if (rgbx)
		control |= I915_XD9_PLANE_CTL_RGBX;
	i915_gen9_fake_set(I915_SKL_PLANE_CTL_1_A, control);
	i915_gen9_fake_set(I915_SKL_PLANE_STRIDE_1_A, I915_HOST_FW_STRIDE);
	i915_gen9_fake_set(I915_SKL_PLANE_SIZE_1_A, I915_HOST_FW_SIZE);
	i915_gen9_fake_set(I915_SKL_PLANE_SURF_1_A, I915_HOST_FW_SURF);

	/* The flips as the start leaves them. */
	flip = &i915_xd9_flip_state;
	memset(flip, 0, sizeof(*flip));
	memset(&i915_host_device, 0, sizeof(i915_host_device));
	i915_host_device.product = 0x5917U;
	flip->ready = 1;
	flip->device = &i915_host_device;
	flip->mmio = &i915_relight_mmio;
	flip->io = *i915_gen9_fake_xd();
	drv_i915_xd_io_set_hooks(&flip->io, &i915_host_flip_hooks);
	flip->readout.pipe = 0U;
	flip->readout.transcoder = I915_XD9_TRANS_EDP;
	flip->readout.width = 1920U;
	flip->readout.height = 1200U;
	flip->readout.stride_bytes = I915_HOST_FW_STRIDE * I915_XD9_PLANE_STRIDE_UNIT;
	flip->readout.surf = I915_HOST_FW_SURF;
	flip->readout.rgbx = rgbx;
	flip->firmware_stride = I915_HOST_FW_STRIDE;
	flip->firmware_control = I915_HOST_FW_CONTROL;
	flip->firmware_size = I915_HOST_FW_SIZE;
	flip->control = control;
	flip->mode_restored = 1;
	flip->native_width = 1920U;
	flip->native_height = 1200U;
	flip->active_width = 1920U;
	flip->active_height = 1200U;
	flip->native_mode.hdisplay = 1920U;
	flip->native_mode.hsync_start = 1968U;
	flip->native_mode.hsync_end = 2000U;
	flip->native_mode.htotal = 2080U;
	flip->native_mode.vdisplay = 1200U;
	flip->native_mode.vsync_start = 1203U;
	flip->native_mode.vsync_end = 1209U;
	flip->native_mode.vtotal = 1235U;
	flip->native_mode.clock_khz = 154000U;
	flip->edp_lanes = 2U;
	flip->edp_rate_khz = 270000U;
	drv_i915_completion_init(&flip->done, "host flip");
}

/* Checks that the panel lit again leaves the plane's control the firmware's. */
static void
i915_host_check_relight(void)
{
	struct i915_xd9_flip *flip;
	int error;

	/* The plane as the firmware left it shows the firmware's picture. */
	i915_host_start_state(0);
	flip = &i915_xd9_flip_state;
	i915_host_check(drv_i915_xd9_flip_shows_firmware() == 1, "before: the plane is the firmware's");

	/* The panel dark, then lit again. */
	flip->panel_is_off = 1;
	error = drv_i915_xd9_panel_on(&i915_host_device);
	i915_host_check(error == 0, "panel on: lit");
	i915_host_check(flip->panel_is_off == 0, "panel on: the panel is on");

	/* The plane's control is the firmware's, in the register and in the state. */
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_CTL_1_A) == I915_HOST_FW_CONTROL, "panel on: PLANE_CTL is the firmware's");
	i915_host_check(flip->control == I915_HOST_FW_CONTROL, "panel on: the state's control is the firmware's");
	i915_host_check((i915_gen9_fake_get(I915_SKL_PLANE_CTL_1_A) & I915_XD9_PLANE_CTL_GAMMA_OFF) == 0U, "panel on: the gamma bit is not added");

	/* The firmware's surface and stride, and the console's check holds. */
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_SURF_1_A) == I915_HOST_FW_SURF, "panel on: the firmware's surface");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_STRIDE_1_A) == I915_HOST_FW_STRIDE, "panel on: the firmware's stride");
	i915_host_check(drv_i915_xd9_flip_shows_firmware() == 1, "panel on: the plane is the firmware's");

	/* The order of a plane that read R, G, B, X is kept, and the rest of the control is the firmware's. */
	i915_host_start_state(1);
	flip = &i915_xd9_flip_state;
	flip->panel_is_off = 1;
	error = drv_i915_xd9_panel_on(&i915_host_device);
	i915_host_check(error == 0, "panel on, rgbx: lit");
	i915_host_check(flip->control == (I915_HOST_FW_CONTROL | I915_XD9_PLANE_CTL_RGBX), "panel on, rgbx: the control keeps the order");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_CTL_1_A) == flip->control, "panel on, rgbx: PLANE_CTL is the state's");

	/* A state that holds another control (the old fixed one) is corrected with the register. */
	i915_host_start_state(0);
	flip = &i915_xd9_flip_state;
	flip->control = I915_HOST_FW_CONTROL | I915_XD9_PLANE_CTL_GAMMA_OFF;
	flip->panel_is_off = 1;
	error = drv_i915_xd9_panel_on(&i915_host_device);
	i915_host_check(error == 0, "panel on, stale state: lit");
	i915_host_check(flip->control == I915_HOST_FW_CONTROL && i915_gen9_fake_get(I915_SKL_PLANE_CTL_1_A) == flip->control, "panel on, stale state: the state follows the register");

	/* A buffer armed before the panel went dark is lit again, with the control the arm gave. */
	i915_host_start_state(0);
	flip = &i915_xd9_flip_state;
	flip->armed = I915_HOST_BUFFER_SURF;
	flip->buffer[0].pitch = 1920U * 4U;
	flip->panel_is_off = 1;
	error = drv_i915_xd9_panel_on(&i915_host_device);
	i915_host_check(error == 0, "panel on, armed: lit");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_SURF_1_A) == I915_HOST_BUFFER_SURF, "panel on, armed: the armed surface");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_CTL_1_A) == I915_HOST_FW_CONTROL, "panel on, armed: PLANE_CTL is the firmware's");
}

/* Checks that the lit-again plane is written in the order the plane needs: its control before its surface. */
static void
i915_host_check_relight_order(void)
{
	int control_at;
	int surface_at;

	i915_host_start_state(0);
	i915_xd9_flip_state.panel_is_off = 1;
	i915_gen9_fake.log_count = 0U;
	(void)drv_i915_xd9_panel_on(&i915_host_device);
	control_at = i915_gen9_fake_written_at(I915_SKL_PLANE_CTL_1_A, 0U, 0U);
	surface_at = i915_gen9_fake_written_at(I915_SKL_PLANE_SURF_1_A, 0U, 0U);
	i915_host_check(control_at >= 0 && surface_at > control_at, "panel on: the surface is written after the control");
}

/* Checks that giving the flips up after a mode change puts the native mode back first. */
static void
i915_host_check_stop_mode(void)
{
	struct i915_xd9_flip *flip;
	unsigned writes;
	int mode_at;
	int surface_at;
	int error;

	/* A lease's mode 1280x800 with a buffer of the driver's armed. */
	i915_host_start_state(0);
	flip = &i915_xd9_flip_state;
	flip->armed = I915_HOST_BUFFER_SURF;
	i915_gen9_fake_set(I915_SKL_PLANE_SURF_1_A, I915_HOST_BUFFER_SURF);
	error = drv_i915_xd9_panel_set_mode(&i915_host_device, 1280U, 800U);
	i915_host_check(error == 0, "stop: the mode set");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_SIZE_1_A) == ((799U << 16) | 1279U), "stop: the plane is on the smaller mode");
	i915_host_check(flip->active_width == 1280U, "stop: the active mode is the smaller one");

	/* A flip fails and the flips are given up. */
	flip->failure = "a flip did not latch within 100 ms";
	i915_gen9_fake.log_count = 0U;
	drv_i915_xd9_flip_stop(&i915_host_device);
	mode_at = i915_gen9_fake_written_at(I915_SKL_PLANE_SIZE_1_A, 0xffffffffU, I915_HOST_FW_SIZE);
	surface_at = i915_gen9_fake_written_at(I915_SKL_PLANE_SURF_1_A, 0xffffffffU, I915_HOST_FW_SURF);
	i915_host_check(mode_at >= 0 && surface_at > mode_at, "stop: the size is native before the firmware's surface");
	i915_host_check(flip->ready == 0, "stop: the flips are over");
	i915_host_check(flip->active_width == flip->native_width && flip->active_height == flip->native_height, "stop: the native mode is active");
	i915_host_check(flip->mode_restored == 1, "stop: the mode is told restored");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_SIZE_1_A) == I915_HOST_FW_SIZE, "stop: the plane's size is the native one");
	i915_host_check(i915_gen9_fake_get(I915_SKL_PLANE_SURF_1_A) == I915_HOST_FW_SURF, "stop: the firmware's surface is back");
	i915_host_check(flip->kept == 0, "stop: the firmware's surface latched");
	i915_host_check(drv_i915_xd9_flip_shows_firmware() == 1, "stop: the plane is the firmware's");

	/* The release after it writes nothing again. */
	writes = i915_gen9_fake.log_count;
	error = drv_i915_xd9_flip_release(&i915_host_device);
	i915_host_check(error == 0, "stop: the release after succeeds");
	i915_host_check(i915_gen9_fake.log_count == writes, "stop: the release after writes nothing");
	i915_host_check(drv_i915_xd9_flip_shows_firmware() == 1, "stop: the plane is still the firmware's");
}

/* Checks that a lease's end puts the native mode back before the firmware's surface. */
static void
i915_host_check_release_mode(void)
{
	struct i915_xd9_flip *flip;
	int mode_at;
	int surface_at;
	int error;

	i915_host_start_state(0);
	flip = &i915_xd9_flip_state;
	flip->armed = I915_HOST_BUFFER_SURF;
	i915_gen9_fake_set(I915_SKL_PLANE_SURF_1_A, I915_HOST_BUFFER_SURF);
	error = drv_i915_xd9_panel_set_mode(&i915_host_device, 1280U, 800U);
	i915_host_check(error == 0, "release: the mode set");
	i915_gen9_fake.log_count = 0U;

	/* The lease ends. */
	error = drv_i915_xd9_flip_release(&i915_host_device);
	i915_host_check(error == 0, "release: the surface came back");
	i915_host_check(flip->mode_restored == 1 && flip->active_width == flip->native_width, "release: the native mode");
	mode_at = i915_gen9_fake_written_at(I915_SKL_PLANE_SIZE_1_A, 0xffffffffU, I915_HOST_FW_SIZE);
	surface_at = i915_gen9_fake_written_at(I915_SKL_PLANE_SURF_1_A, 0xffffffffU, I915_HOST_FW_SURF);
	i915_host_check(mode_at >= 0 && surface_at > mode_at, "release: the size is native before the firmware's surface");
	i915_host_check(drv_i915_xd9_flip_shows_firmware() == 1, "release: the plane is the firmware's");
}

/* Checks that a native mode that cannot be set is told to the console's check. */
static void
i915_host_check_mode_failure(void)
{
	struct i915_xd9_flip *flip;
	int error;

	/* A dark panel on a lease's smaller mode, and a sink that does not answer. */
	i915_host_start_state(0);
	flip = &i915_xd9_flip_state;
	flip->active_width = 1280U;
	flip->active_height = 800U;
	flip->panel_is_off = 1;
	memset(&i915_gen9_fake.sinks[I915_SKL_PORT_A], 0, sizeof(i915_gen9_fake.sinks[I915_SKL_PORT_A]));

	/* The lease ends: the panel cannot be lit at the native mode. */
	error = drv_i915_xd9_flip_release(&i915_host_device);
	i915_host_check(error == 0, "mode failure: the surface needs nothing back");
	i915_host_check(flip->mode_restored == 0, "mode failure: the mode is told not restored");
	i915_host_check(drv_i915_xd9_flip_shows_firmware() == 0, "mode failure: the plane is not the firmware's");
}
