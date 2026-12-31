/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the CD clock a second output needs beside the built-in
 * panel (display/head.c): the new lighting of the resident output a head's
 * frame asks for when the head's pixels need a higher step or its port a
 * higher level than the one running, asked for once; the step and level a
 * run is to set for the claimed head while every pipe is dark; and the
 * 1080p steps of Tiger Lake and Alder Lake-P, which ask for nothing.
 * Also the record of the CD clock (display/display.c) after a change the
 * firmware refused, on the register model (xd-fake-regs.c): it follows the
 * registers, so a PLL that already changed is not forgotten.
 */

#include "host-test.h"
#include "xd-fake-regs.h"

#include "../../display/internal.h"
#include "../../display/clock.h"
#include "../../display/head.h"
#include "../../display/xd-clock.h"
#include "../../display/xd-io.h"
#include "../../i915.h"
#include "../../intel/display-regs-xd.h"

#include <stdint.h>
#include <string.h>

/* The devices the checks describe: a Tiger Lake and the 5330's Alder Lake-P. */
#define I915_HC_TGL		0x9a49U
#define I915_HC_TGL_REVID	0x01U
#define I915_HC_ADLP		0x46a6U
#define I915_HC_ADLP_REVID	0x0cU

/* The head's pipe B and the port's link rate at HBR2 and HBR3. */
#define I915_HC_HEAD_PIPE	1U
#define I915_HC_HBR2_KHZ	270000U
#define I915_HC_HBR3_KHZ	810000U

/*
 * The CD clock the model's firmware leaves: a 38.4 MHz reference, the PLL
 * at ratio 10 (384 MHz), divided by 1 to 192 MHz with no pipe to wait
 * for; and the decimal field of 192 MHz.
 */
#define I915_HC_DSSM		0x40000000U
#define I915_HC_PLL		0xc000000aU
#define I915_HC_CTL		0x0038017eU

/*
 * What the model's firmware answers: whether it is ready for a change,
 * and whether it refuses the voltage level.
 */
struct i915_hc_firmware {
	int ready;
	int refuse_voltage;
};

/* The device and its display, rebuilt by each setup. */
static struct i915_device i915_hc_device;
static struct i915_display i915_hc_display;

/* The model's firmware. */
static struct i915_hc_firmware i915_hc_firmware;

static void i915_hc_setup(uint16_t device, uint8_t revid, uint32_t vco_khz, uint32_t cdclk_khz);
static void i915_hc_head(int clock_khz, uint32_t rate_khz);
static void i915_hc_test_relight(void);
static void i915_hc_test_run_clock(void);
static void i915_hc_test_adlp(void);
static void i915_hc_model(int ready, int refuse_voltage);
static void i915_hc_mailbox(uint32_t offset, uint32_t value, void *context);
static void i915_hc_test_refused(void);

/* Runs the families in order. */
int
main(void)
{
	int failures;

	/* The families. */
	i915_hc_test_relight();
	i915_hc_test_run_clock();
	i915_hc_test_adlp();
	i915_hc_test_refused();

	/* Reports the tally. */
	failures = i915_host_report("host_xd_head_clock_test");
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Makes a device with the panel lit on pipe A and a head claimed on pipe B, at a running CD clock. */
static void
i915_hc_setup(
	uint16_t device,
	uint8_t revid,
	uint32_t vco_khz,
	uint32_t cdclk_khz)
{
	int error;

	/* The device and the display know each other. */
	memset(&i915_hc_device, 0, sizeof(i915_hc_device));
	memset(&i915_hc_display, 0, sizeof(i915_hc_display));
	i915_hc_device.display = &i915_hc_display;
	i915_hc_display.device = &i915_hc_device;

	/* The platform and the CD clock the start left. */
	error = drv_i915_xd_platform_choose(device, revid, 0, 0U, &i915_hc_display.xd.choice);
	i915_host_check(error == 0, "setup: the device's description");
	i915_hc_display.cdclk.hw.ref = 38400U;
	i915_hc_display.cdclk.hw.vco = vco_khz;
	i915_hc_display.cdclk.hw.cdclk = cdclk_khz;
	i915_hc_display.cdclk.hw.bypass = 19200U;
	i915_hc_display.cdclk.hw.voltage_level = 0U;

	/* The panel is the resident output; a DisplayPort head is claimed on pipe B; the run left it room. */
	i915_hc_display.output.kind = I915_OUTPUT_KIND_PANEL;
	i915_hc_display.head.claimed = 1;
	i915_hc_display.head.pipe = I915_HC_HEAD_PIPE;
	i915_hc_display.head.output.kind = I915_OUTPUT_KIND_DP_EXT;
	i915_hc_display.window.run_pipes = 1U << I915_HC_HEAD_PIPE;
}

/* The head's mode: its pixel clock and its port's link rate. */
static void
i915_hc_head(
	int clock_khz,
	uint32_t rate_khz)
{
	/* The mode and the link the claim planned. */
	i915_hc_display.head.output.mode.clock_khz = clock_khz;
	i915_hc_display.head.output.link.rate_khz = rate_khz;
}

/* H1-H7: what a head's frame asks of the resident output on a Tiger Lake at 172.8 MHz. */
static void
i915_hc_test_relight(void)
{
	int relight;

	/* 1080p beside the panel needs the running step. */
	i915_hc_setup(I915_HC_TGL, I915_HC_TGL_REVID, 345600U, 172800U);
	i915_hc_head(148500, I915_HC_HBR2_KHZ);
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 0, "H1: 1080p on the running step asks for nothing");

	/* A run that left the head's pipe no room. */
	i915_hc_display.window.run_pipes = 0U;
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 1, "H2: no room for the head's pipe asks for one new lighting");

	/* 1440p needs a higher step than the one running. */
	i915_hc_setup(I915_HC_TGL, I915_HC_TGL_REVID, 345600U, 172800U);
	i915_hc_head(241500, I915_HC_HBR2_KHZ);
	i915_hc_display.window.run_clock_khz = 172800U;
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 1, "H3: a higher step than the run left asks for one new lighting");

	/* The run asked for that step already and could not set it. */
	i915_hc_display.window.run_clock_khz = 307200U;
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 0, "H4: a step the run already set aims for is not asked again");

	/* A lower need than the running step. */
	i915_hc_setup(I915_HC_TGL, I915_HC_TGL_REVID, 614400U, 307200U);
	i915_hc_head(148500, I915_HC_HBR2_KHZ);
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 0, "H5: a lower need than the running step asks for nothing");

	/* An HBR3 port needs a voltage level above the running one. */
	i915_hc_setup(I915_HC_TGL, I915_HC_TGL_REVID, 345600U, 172800U);
	i915_hc_head(148500, I915_HC_HBR3_KHZ);
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 1, "H6: a higher level alone asks for one new lighting");
	i915_hc_display.window.run_clock_level = 2U;
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 0, "H6: a level the run already set aims for is not asked again");

	/* A lit head and a head whose stop was not confirmed. */
	i915_hc_setup(I915_HC_TGL, I915_HC_TGL_REVID, 345600U, 172800U);
	i915_hc_head(241500, I915_HC_HBR2_KHZ);
	i915_hc_display.head.up = 1;
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 0, "H7: a lit head asks for nothing");
	i915_hc_display.head.up = 0;
	i915_hc_display.head.broken = 1;
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 0, "H7: a broken head asks for nothing");
}

/* H8: the step and level a run is to set for the claimed head. */
static void
i915_hc_test_run_clock(void)
{
	uint32_t khz;
	uint8_t level;

	/* 1440p, then 4K at 60 Hz. */
	i915_hc_setup(I915_HC_TGL, I915_HC_TGL_REVID, 345600U, 172800U);
	i915_hc_head(241500, I915_HC_HBR2_KHZ);
	drv_i915_head_run_clock(&i915_hc_display, &khz, &level);
	i915_host_check(khz == 307200U && level == 0U, "H8: 241.5 MHz pixels: 307.2 MHz, level 0");
	i915_hc_head(533250, I915_HC_HBR2_KHZ);
	drv_i915_head_run_clock(&i915_hc_display, &khz, &level);
	i915_host_check(khz == 556800U && level == 2U, "H8: 533.25 MHz pixels: 556.8 MHz, level 2");

	/* No head, and a resident output that is not the panel. */
	i915_hc_display.head.claimed = 0;
	drv_i915_head_run_clock(&i915_hc_display, &khz, &level);
	i915_host_check(khz == 0U && level == 0U, "H8: no claimed head needs nothing");
	i915_hc_display.head.claimed = 1;
	i915_hc_display.output.kind = I915_OUTPUT_KIND_HDMI;
	drv_i915_head_run_clock(&i915_hc_display, &khz, &level);
	i915_host_check(khz == 0U && level == 0U, "H8: a head beside an HDMI resident output needs nothing");
}

/* H9: the 5330's Alder Lake-P at 179.2 MHz: up to 4K at 30 Hz nothing changes. */
static void
i915_hc_test_adlp(void)
{
	static const int pixels[3] = { 148500, 241500, 297000 };
	unsigned index;
	int relight;

	/* The pixel clocks the running step carries. */
	i915_hc_setup(I915_HC_ADLP, I915_HC_ADLP_REVID, 537600U, 179200U);
	for (index = 0U; index < 3U; index++) {
		i915_hc_head(pixels[index], I915_HC_HBR2_KHZ);
		relight = drv_i915_head_needs_relight(&i915_hc_device);
		i915_host_check(relight == 0, "H9: Alder Lake-P: a pixel clock the running step carries asks for nothing");
	}

	/* 4K at 60 Hz needs the next step. */
	i915_hc_head(533250, I915_HC_HBR2_KHZ);
	relight = drv_i915_head_needs_relight(&i915_hc_device);
	i915_host_check(relight == 1, "H9: Alder Lake-P: 533.25 MHz pixels ask for one new lighting");
}

/* A Tiger Lake whose register model runs the firmware's CD clock, and a firmware that answers as asked. */
static void
i915_hc_model(
	int ready,
	int refuse_voltage)
{
	struct i915_xd_io_hooks hooks;

	/* A device whose display reads and changes the model's registers. */
	i915_hc_setup(I915_HC_TGL, I915_HC_TGL_REVID, 0U, 0U);
	i915_xd_fake_reset();
	i915_xd_fake_hooks(&hooks);
	drv_i915_xd_io_init(&i915_hc_display.xd.io, NULL, NULL);
	drv_i915_xd_io_set_hooks(&i915_hc_display.xd.io, &hooks);
	i915_hc_display.cdclk.xd = &i915_hc_display.xd;

	/* The firmware's CD clock; the PLL's lock follows its enable. */
	i915_xd_fake_set(I915_XD_DSSM, I915_HC_DSSM);
	i915_xd_fake_set(I915_XD_CDCLK_PLL_ENABLE, I915_HC_PLL);
	i915_xd_fake_set(I915_XD_CDCLK_CTL, I915_HC_CTL);
	i915_xd_fake_rule_mirror(I915_XD_CDCLK_PLL_ENABLE, I915_XD_CDCLK_PLL_ON, I915_XD_CDCLK_PLL_ENABLE, -1, 0U);

	/* The firmware that answers the mailbox. */
	i915_hc_firmware.ready = ready;
	i915_hc_firmware.refuse_voltage = refuse_voltage;
	i915_xd_fake_rule_call(I915_XD_GTDRIVER_MAILBOX, i915_hc_mailbox, &i915_hc_firmware);

	/* The record starts at what the registers hold. */
	drv_i915_cdclk_refresh(&i915_hc_display.cdclk);
}

/* Answers a CD clock request of the mailbox: a prepare with ready or not, a voltage level accepted or refused. */
static void
i915_hc_mailbox(
	uint32_t offset,
	uint32_t value,
	void *context)
{
	struct i915_hc_firmware *firmware;
	uint32_t data;
	uint32_t status;

	UNUSED_PARAMETER(offset);

	/* Only a command handed over is answered. */
	firmware = context;
	if ((value & I915_XD_GTDRIVER_MAILBOX_BUSY) == 0U)
		return;

	/* The CD clock command: a prepare, or a voltage level. */
	status = I915_XD_GTDRIVER_STATUS_OK;
	data = i915_xd_fake_get(I915_XD_GTDRIVER_DATA0);
	if ((value & 0xffU) == I915_XD_MAILBOX_CDCLK_CONTROL) {
		if (data == I915_XD_MAILBOX_CDCLK_PREPARE) {
			i915_xd_fake_set(I915_XD_GTDRIVER_DATA0, 0U);
			if (firmware->ready)
				i915_xd_fake_set(I915_XD_GTDRIVER_DATA0, I915_XD_MAILBOX_CDCLK_READY);
		} else if (firmware->refuse_voltage) {
			status = I915_XD_GTDRIVER_STATUS_REJECTED;
		}
	}

	/* The answer: no busy bit, the status. */
	i915_xd_fake_set(I915_XD_GTDRIVER_MAILBOX, status);
}

/* A change of the CD clock the firmware refuses leaves the record at what the registers hold. */
static void
i915_hc_test_refused(void)
{
	struct i915_xd_picture_status status;
	struct i915_cdclk_config before;
	struct i915_xd_cdclk registers;
	int error;

	/* The change asked for: Tiger Lake's 307.2 MHz step. */
	memset(&status, 0, sizeof(status));
	status.cdclk_required_khz = 307200;
	status.cdclk_required_vco = 614400;
	status.cdclk_required_level = 0;

	/* A refused voltage level comes after the PLL has changed. */
	i915_hc_model(1, 1);
	error = drv_i915_display_cdclk_apply(&i915_hc_display, &status, 1);
	drv_i915_xd_cdclk_read(&i915_hc_display.xd.io, i915_hc_display.xd.choice.platform, &registers);
	i915_host_check(error != 0, "refused: a voltage level the firmware rejects is an error");
	i915_host_check(registers.cdclk_khz == 307200U && i915_hc_display.cdclk.hw.cdclk == 307200U && i915_hc_display.cdclk.hw.vco == 614400U,
			"refused: the record follows the PLL that already changed");

	/* A firmware that is never ready: nothing is written, the record stays. */
	i915_hc_model(0, 0);
	before = i915_hc_display.cdclk.hw;
	error = drv_i915_display_cdclk_apply(&i915_hc_display, &status, 1);
	i915_host_check(error != 0, "refused: a firmware that is never ready is an error");
	i915_host_check(before.cdclk == 192000U && i915_hc_display.cdclk.hw.cdclk == before.cdclk && i915_hc_display.cdclk.hw.vco == before.vco &&
			i915_hc_display.cdclk.hw.voltage_level == before.voltage_level,
			"refused: a change never begun leaves the record");
}
