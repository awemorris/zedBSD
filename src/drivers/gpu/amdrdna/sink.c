/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stage A10: reading the sink of the firmware's output, without changing
 * the picture.
 *
 * The output the firmware lit is driven by one display transmitter (the
 * encoder back end's number); the video BIOS's path table names the
 * connector behind it, its I2C line and its pad.  The EDID is read twice:
 * by the display engine's I2C engine on that line, and by the video BIOS's
 * own I2C routine run by the driver's runner (bytecode.c) on the board's
 * registers, which checks the runner on the hardware; the two must read
 * the same bytes.  A DisplayPort signal also has its receiver's
 * capabilities read over the AUX channel.  Of the modes the EDID lists
 * the output shows those inside the signal's pixel clock, held by the
 * display's frames and planned at the clocks the board runs (mode-plan.c):
 * the display's mode enumeration offers those, and a present of one of
 * their sizes sets it.  A monitor's plug reads the sink again the same
 * way.
 *
 * Every engine is taken through its arbitration and given back, and the
 * pad's mode word is put back as it was.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <uapi/amdrdna.h>
#include <uapi/errno.h>

#include "drivers/gpu/amdrdna/amdrdna-bytecode.h"
#include "drivers/gpu/amdrdna/amdrdna-private.h"
#include "drivers/gpu/amdrdna/amdrdna-sink.h"

/*
 * The I2C engine's words (GC... the display block's window 2).
 *
 * The control word: go (bit 0), soft reset (1), send a bus reset (2),
 * reset the status (3), the line (bits 10:8, the line less one) and the
 * transactions less one (21:20).  The arbitration word: the owner (bits
 * 3:2: 0 idle, 1 software, 2 the hardware or the micro-controller),
 * queue no software start (4), ask for the engine (20), give it back
 * (21).  The status word: the state (bits 1:0, 1 busy for software), done
 * (2), aborted (4), timed out (5), stopped on a NACK (8).  A line's speed
 * word: the threshold (bits 1:0), the start and stop timing (9:8) and the
 * prescale (31:16); its setup word: the data and clock drive (0, 7), the
 * drive select (1), the bus reset length (2), enable (6), the delays
 * (15:8, 23:16) and the time limit (31:24).  A transaction word: read
 * (bit 0), stop on a NACK (8), start (12), stop (13) and the count
 * (25:16).  The data word: read (bit 0), the byte (15:8), the index
 * (25:16) and write the index (31).  The microsecond time base: its
 * divider (bits 6:0) and the crystal's divider (14:8).
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DC_I2C_CONTROL, DC_I2C_ARBITRATION, DC_I2C_SW_STATUS,
 * DC_I2C_DDC1_SPEED, DC_I2C_DDC1_SETUP, DC_I2C_TRANSACTION0, DC_I2C_DATA,
 * MICROSECOND_TIME_BASE_DIV) and display/dc/dce/dce_i2c_hw.h
 * (enum dc_i2c_status, DC_I2C_REG_RW_CNTL_STATUS_DMCU_ONLY).
 */
#define I2C_GO				0x00000001U
#define I2C_SOFT_RESET			0x00000002U
#define I2C_SEND_RESET			0x00000004U
#define I2C_STATUS_RESET		0x00000008U
#define I2C_LINE_SHIFT			8U
#define I2C_LINE_FIELD			0x00000700U
#define I2C_COUNT_SHIFT			20U
#define I2C_COUNT_FIELD			0x00300000U
#define I2C_OWNER_SHIFT			2U
#define I2C_OWNER_FIELD			0x3U
#define I2C_OWNER_SOFTWARE		1U
#define I2C_OWNER_OTHER			2U
#define I2C_NO_QUEUED_GO		0x00000010U
#define I2C_ASK				0x00100000U
#define I2C_GIVE_BACK			0x00200000U
#define I2C_STATE_FIELD			0x00000003U
#define I2C_STATE_BUSY			1U
#define I2C_DONE			0x00000004U
#define I2C_ABORTED			0x00000010U
#define I2C_TIMED_OUT			0x00000020U
#define I2C_NACK			0x00000100U
#define I2C_THRESHOLD_FIELD		0x00000003U
#define I2C_START_STOP_FIELD		0x00000300U
#define I2C_START_STOP_SHIFT		8U
#define I2C_PRESCALE_SHIFT		16U
#define I2C_PRESCALE_FIELD		0xffff0000U
#define I2C_DRIVES			0x00ffff83U
#define I2C_RESET_LENGTH		0x00000004U
#define I2C_ENABLE			0x00000040U
#define I2C_LIMIT_SHIFT			24U
#define I2C_LIMIT_FIELD			0xff000000U
#define I2C_READ			0x00000001U
#define I2C_STOP_ON_NACK		0x00000100U
#define I2C_START			0x00001000U
#define I2C_STOP			0x00002000U
#define I2C_BYTES_SHIFT			16U
#define I2C_DATA_READ			0x00000001U
#define I2C_DATA_SHIFT			8U
#define I2C_DATA_FIELD			0x0000ff00U
#define I2C_INDEX_SHIFT			16U
#define I2C_INDEX_WRITE			0x80000000U
#define TIME_BASE_FIELD			0x0000007fU
#define TIME_CRYSTAL_SHIFT		8U
#define TIME_CRYSTAL_FIELD		0x7fU

/*
 * What the I2C engine is set to: 100 kHz (with the threshold 2 and the
 * start and stop timing of a speed over 50 kHz, 2), a time limit of 3
 * and the 9-clock bus reset; the reference clock when the time base gives
 * none (the crystal's 100 MHz, from the board's display table), the
 * crystal divider when it gives none (2), and the engine's buffer.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/amd/display/dc/resource/dcn20/dcn20_resource.c
 * (i2c_speed_in_khz 100), display/dc/dce/dce_i2c_hw.c (set_speed,
 * setup_engine, dcn2_i2c_hw_construct) and dce_i2c_hw.h
 * (I2C_SETUP_TIME_LIMIT_DCN 3, I2C_SEND_RESET_LENGTH_9,
 * I2C_HW_BUFFER_SIZE_DCE100 538).
 */
#define I2C_SPEED_KHZ			100U
#define I2C_THRESHOLD			2U
#define I2C_START_STOP			2U
#define I2C_LIMIT			3U
#define I2C_REFERENCE_KHZ		100000U
#define I2C_CRYSTAL_DIVIDER		2U
#define I2C_BUFFER_BYTES		538U

/* How long an I2C transfer is waited for, in steps of 10 us (100 ms). */
#define I2C_WAIT_STEPS			10000U
#define I2C_WAIT_STEP_US		10U

/*
 * A line's pad word: the clock and data outputs left to the engine (bits
 * 0 and 8 clear), their pull-downs (4 and 12), and the AUX pad mode (16;
 * clear for I2C).  The output word of a line's pad is the word after it
 * (the pin table names that one).
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DC_GPIO_DDC1_MASK: DC_GPIO_DDC1CLK_MASK, DC_GPIO_DDC1CLK_PD_EN,
 * DC_GPIO_DDC1DATA_MASK, DC_GPIO_DDC1DATA_PD_EN, AUX_PAD1_MODE),
 * dcn_2_0_0_offset.h (mmDC_GPIO_DDC1_MASK 0x28d0, mmDC_GPIO_DDC1_A 0x28d1),
 * and display/dc/gpio/hw_ddc.c, hw_gpio.c (set_config,
 * dal_hw_gpio_config_mode: the hardware mode and the I2C pad mode).
 */
#define PAD_CLOCK_SOFTWARE		0x00000001U
#define PAD_DATA_SOFTWARE		0x00000100U
#define PAD_CLOCK_PULL_DOWN		0x00000010U
#define PAD_DATA_PULL_DOWN		0x00001000U
#define PAD_AUX_MODE			0x00010000U
#define PAD_OUTPUT_AFTER_MASK		1U

/*
 * The places in the receiver's DPCD the driver reads: its capabilities
 * (16 bytes), a downstream port's description (16 bytes, or 4 when the
 * receiver gives no detailed ones), the link as set (the rate and the lane
 * count), the sink count and what follows it (6 bytes), the link's lane
 * status (6 bytes), a branch device's identity (12 bytes), and the extended
 * capabilities (16 bytes, which replace the first 16 when the receiver says
 * it has them).
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_DPCD_REV, DP_DOWNSTREAM_PORT_0, DP_LINK_BW_SET, DP_LANE_COUNT_SET,
 * DP_SINK_COUNT, DP_LANE0_1_STATUS, DP_BRANCH_OUI, DP_DP13_DPCD_REV).
 */
#define DPCD_ADDRESS_CAPABILITIES	0x000U
#define DPCD_ADDRESS_PORTS		0x080U
#define DPCD_ADDRESS_LINK		0x100U
#define DPCD_ADDRESS_SINK_COUNT		0x200U
#define DPCD_ADDRESS_STATUS		0x202U
#define DPCD_ADDRESS_BRANCH		0x500U
#define DPCD_ADDRESS_EXTENDED		0x2200U
#define DPCD_CAPABILITY_BYTES		16U
#define DPCD_PORT_BYTES_DETAILED	16U
#define DPCD_PORT_BYTES_COARSE		4U
#define DPCD_LINK_BYTES			2U
#define DPCD_SINK_BYTES			6U
#define DPCD_STATUS_BYTES		6U
#define DPCD_BRANCH_BYTES		12U

/*
 * Which bits of the capability bytes tell what is to be read next: bit 7 of
 * byte 14 says the receiver has extended capabilities, bit 0 of byte 5 that
 * a branch device stands between the source and the display, and bit 4 of
 * byte 5 that the branch device describes its downstream ports in detail.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_TRAINING_AUX_RD_INTERVAL, DP_EXTENDED_RECEIVER_CAP_FIELD_PRESENT,
 * DP_DOWNSTREAMPORT_PRESENT, DP_DWN_STRM_PORT_PRESENT,
 * DP_DETAILED_CAP_INFO_AVAILABLE).
 */
#define DPCD_INTERVAL			14U
#define DPCD_EXTENDED_PRESENT		0x80U
#define DPCD_PORT_PRESENT		5U
#define DPCD_BRANCH_PRESENT		0x01U
#define DPCD_DETAILED_PRESENT		0x10U

/*
 * The I2C address of the EDID (0x50, 0xa0 to write and 0xa1 to read on the
 * wire).
 *
 * Value referenced: VESA Enhanced Display Data Channel Standard (E-DDC)
 * Version 1.2, section 2.2 (the EDID's address A0h/A1h).
 */
#define EDID_ADDRESS			0x50U

/*
 * The sink's status and control data channel (SCDC): I2C address 0x54 and
 * its registers: Sink_Version (0x01), Source_Version (0x02), TMDS_Config
 * (0x20; bit 0 scrambling on, bit 1 clock ratio 1/40) and Scrambler_Status
 * (0x21; bit 0 scrambling seen).
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_scdc.h
 * (SCDC_SINK_VERSION, SCDC_SOURCE_VERSION, SCDC_TMDS_CONFIG,
 * SCDC_SCRAMBLER_STATUS) and
 * drivers/gpu/drm/display/drm_scdc_helper.c (address 0x54).
 */
#define SCDC_ADDRESS			0x54U
#define SCDC_SINK_VERSION		0x01U
#define SCDC_SOURCE_VERSION		0x02U
#define SCDC_TMDS_CONFIG		0x20U
#define SCDC_SCRAMBLER_STATUS		0x21U
#define SCDC_VERSION_2			0x01U
#define SCDC_UNREAD			0xffU

/* How long a failed SCDC write waits before it is tried once more (in microseconds). */
#define SCDC_RETRY_US			100000U

/*
 * The video BIOS's I2C routine (54 in the command list) and its eight
 * parameter bytes: the speed in kHz (0), the register index, which comes
 * back as the status (1; 1 for success), the data to write (2, 3), the
 * flag (4; 0 to read), the bytes (5), the address on the wire (6) and the
 * line's identifier (7); what it reads lands at the start of the scratch
 * area; its speed of 50 kHz and its limit of 255 bytes a read.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/amd/include/atomfirmware.h
 * (struct atom_master_list_of_command_functions_v2_1:
 * processi2cchanneltransaction), atombios.h
 * (PROCESS_I2C_CHANNEL_TRANSACTION_PARAMETERS, HW_I2C_READ,
 * HW_ASSISTED_I2C_STATUS_SUCCESS) and
 * drivers/gpu/drm/amd/amdgpu/atombios_i2c.c (TARGET_HW_I2C_CLOCK 50,
 * ATOM_MAX_HW_I2C_READ 255, the data read from the scratch area's start).
 */
#define BIOS_I2C_ROUTINE		0x36U
#define BIOS_I2C_SPEED_KHZ		50U
#define BIOS_I2C_READ			0U
#define BIOS_I2C_OK			1U
#define BIOS_I2C_PARAMETER_WORDS	2U

/* The scratch area the video BIOS's routines are given (20 KiB, as the reference gives one without a reservation). */
#define BIOS_SCRATCH_BYTES		(20U * 1024U)

/*
 * The pixel clock a single-link DVI link carries at most here; an HDMI
 * link's limit comes from the board's encoder and the sink's EDID
 * (amdrdna_hdmi_limit_khz()) and a DisplayPort link's from its receiver
 * (amdrdna_dp_limit_khz()).
 *
 * Value referenced: DVI 1.0 section 2.2.4 (165 MHz single link).
 */
#define LIMIT_DVI_KHZ			165000U

/* How near two refreshes are to be the same mode (half a hertz). */
#define SINK_SAME_REFRESH_MILLIHZ	500U

/* No limit on the pixel clock (in kHz); the bytes of a pixel of the surface. */
#define SINK_NO_LIMIT_KHZ		4294967295U
#define SINK_PIXEL_BYTES		4U

/* The pitch a mode wider than the firmware's surface gets: a whole 64 pixels, as the mode set gives it. */
#define SINK_PITCH_PIXELS		64U

/* The names of the transmitters for the log. */
static const char transmitter_letters[AMDRDNA_TRANSMITTERS + 1U] = "ABCDEFG";

/* The names of a branch device's downstream port types, and the bits a colour channel's highest code stands for, for the log. */
static const char *const sink_port_names[AMDRDNA_DP_PORT_DP_DUAL + 1U] = { "DP", "VGA", "DVI", "HDMI", "no-EDID", "DP++" };
static const uint8_t sink_bpc_bits[4] = { 8U, 10U, 12U, 16U };

/* What a run of the video BIOS's routines reaches: the device's registers. */
struct sink_bios {
	struct amdrdna_device *device;
};

static int sink_path(struct amdrdna_device *device, const struct amdrdna_output_place *place, struct amdrdna_sink *sink);
static unsigned sink_ddc_line(struct amdrdna_device *device, uint32_t pad_register);
static void sink_paths(struct amdrdna_device *device);
static const char *sink_connector_name(enum amdrdna_connector_kind kind);
static int sink_edid_engine(struct amdrdna_device *device, struct amdrdna_sink *sink);
static int sink_edid_bios(struct amdrdna_device *device, struct amdrdna_sink *sink);
static int sink_bios_run(struct amdrdna_device *device, unsigned routine, uint32_t *parameters, uint32_t parameter_words, uint32_t *steps, uint32_t *scratch_out, uint32_t scratch_words);
static int sink_dp_read(struct amdrdna_device *device, struct amdrdna_sink *sink);
static int sink_edid_aux(struct amdrdna_device *device, struct amdrdna_sink *sink);
static void sink_aux_port(struct amdrdna_device *device, const struct amdrdna_sink *sink, struct amdrdna_aux_port *port);
static int sink_aux_get(struct amdrdna_device *device, struct amdrdna_sink *sink, struct amdrdna_aux_port *port, uint32_t address, uint8_t *bytes, unsigned count);
static void sink_aux_counts_add(struct amdrdna_aux_counts *total, const struct amdrdna_aux_counts *one);
static void sink_limit(struct amdrdna_device *device, struct amdrdna_sink *sink);
static void sink_carried(struct amdrdna_device *device, struct amdrdna_sink *sink);
static bool sink_same_refresh(uint32_t listed, uint32_t asked);
static unsigned sink_find(const struct amdrdna_sink *sink, uint32_t width, uint32_t height, uint32_t refresh_millihz);
static int i2c_read(struct amdrdna_device *device, unsigned line, uint8_t offset, uint8_t *bytes, unsigned count);
static int i2c_transfer(struct amdrdna_device *device, unsigned line, unsigned address, uint8_t offset, uint8_t *bytes,
    unsigned count, bool write);
static int scdc_read(struct amdrdna_device *device, unsigned line, uint8_t offset, uint8_t *value);
static int scdc_write(struct amdrdna_device *device, unsigned line, uint8_t offset, uint8_t value);
static int i2c_take(struct amdrdna_device *device, unsigned line);
static void i2c_give_back(struct amdrdna_device *device, unsigned line);
static int i2c_wait(struct amdrdna_device *device);
static uint32_t sink_aux_read(void *owner, enum amdrdna_dcn_register which, unsigned instance);
static void sink_aux_write(void *owner, enum amdrdna_dcn_register which, unsigned instance, uint32_t value);
static void sink_aux_wait(void *owner, uint32_t microseconds);
static uint32_t sink_read(struct amdrdna_device *device, enum amdrdna_dcn_register which, unsigned instance);
static void sink_write(struct amdrdna_device *device, enum amdrdna_dcn_register which, unsigned instance, uint32_t value);
static uint32_t bios_read(void *owner, uint32_t index);
static void bios_write(void *owner, uint32_t index, uint32_t value);
static void bios_wait(void *owner, uint32_t microseconds);

/*
 * Stage A10: finds the firmware's output's path, reads the sink's EDID by
 * the I2C engine and by the video BIOS's routine and compares them, reads
 * a DisplayPort receiver's capabilities, and keeps the modes the output
 * can show.  Nothing on the screen changes.
 *
 * Returns 0, or the error of the step that failed (no output, no path,
 * no EDID).
 */
int
amdrdna_a10_sink(
	struct amdrdna_device *device)
{
	struct amdrdna_sink *sink;
	struct amdrdna_timing preferred;
	struct amdrdna_dp_link link;
	const char *atom_word;
	const char *dpcd_word;
	bool is_dp;
	int error;

	/* The display clock's levels, which say which modes a raised display clock carries. */
	amdrdna_mode_clock_levels(device);

	/* The sink, read into the device's record and published. */
	sink = &device->sink;
	error = amdrdna_sink_read(device, sink);
	if (error != 0)
		return error;
	__atomic_store_n(&sink->ready, true, __ATOMIC_RELEASE);

	/* Says what was read, with the preferred mode when the EDID names one. */
	is_dp = sink->kind == AMDRDNA_OUTPUT_DP;
	atom_word = "same";
	dpcd_word = "none";
	if (sink->dpcd_read)
		dpcd_word = "read";
	if (sink->bios_error != 0)
		atom_word = "differs";
	if (is_dp)
		atom_word = "skipped";
	preferred = (struct amdrdna_timing){ 0 };
	if (sink->edid.mode_count != 0U && sink->edid.modes[0].source == AMDRDNA_TIMING_PREFERRED)
		preferred = sink->edid.modes[0];
	if (sink->edid_length == 0U) {
		/* A branch device with no display behind it: nothing to list. */
		amdrdna_mark("A10 ok conn=%s signal=%u ddc=%u edid=none sink_count=%u limit=%ukHz atom=%s(%d, %u steps) dpcd=%s",
		    sink_connector_name(sink->connector.kind),
		    sink->kind,
		    sink->ddc_line,
		    (unsigned)sink->dp.sink_count,
		    (unsigned)sink->limit_khz,
		    atom_word,
		    sink->bios_error,
		    (unsigned)sink->bios_steps,
		    dpcd_word);
	} else {
		amdrdna_mark("A10 ok conn=%s signal=%u ddc=%u edid=%s %04x \"%s\" %ux%u@%u.%03u blocks=%u modes=%u/%u limit=%ukHz atom=%s(%d, %u steps) dpcd=%s",
		    sink_connector_name(sink->connector.kind),
		    sink->kind,
		    sink->ddc_line,
		    sink->edid.vendor,
		    (unsigned)sink->edid.product,
		    sink->edid.name,
		    (unsigned)preferred.width,
		    (unsigned)preferred.height,
		    (unsigned)(preferred.refresh_millihz / 1000U),
		    (unsigned)(preferred.refresh_millihz % 1000U),
		    sink->edid.blocks,
		    sink->usable_modes,
		    sink->edid.mode_count,
		    (unsigned)sink->limit_khz,
		    atom_word,
		    sink->bios_error,
		    (unsigned)sink->bios_steps,
		    dpcd_word);

		/* What the EDID says of an HDMI sink (also behind a converter), against what the board's encoder carries. */
		amdrdna_note("A10 hdmi block=%u max_tmds=%ukHz scdc=%u board6g=%u",
		    (unsigned)sink->edid.hdmi,
		    (unsigned)sink->edid.max_tmds_khz,
		    (unsigned)sink->edid.scdc,
		    (unsigned)sink->connector.hdmi_6g);
	}

	/* Says the receiver's capabilities when its DPCD was read. */
	if (sink->dpcd_read) {
		amdrdna_note("A10 dpcd rev=%u.%u rate=0x%02x lanes=%u",
		    (unsigned)(sink->dp.revision >> 4),
		    (unsigned)(sink->dp.revision & 0xfU),
		    (unsigned)sink->dp.max_rate,
		    (unsigned)sink->dp.max_lanes);
	}

	/* The link the firmware left on the receiver is the one the driver holds until it trains its own. */
	if (is_dp && sink->dpcd_read) {
		kern_memset(&link, 0, sizeof(link));
		link.rate = sink->dp_now.rate;
		link.lanes = sink->dp_now.lanes;
		link.enhanced = sink->dp_now.enhanced;
		link.good = sink->dp_now.good;
		link.from_firmware = true;
		amdrdna_dp_link_remember(&link);
		mutex_lock(&device->display.mode_lock);
		device->display.link = link;
		mutex_unlock(&device->display.mode_lock);
	}

	/* The board's other paths, for the output's move. */
	sink_paths(device);

	/* The hot-plug lines of the board's other outputs are listened to from here on. */
	amdrdna_display_watch(device);

	/* Succeeded: the sink is read. */
	return 0;
}

/*
 * Reads the firmware's output's sink into a record, which is not
 * published: the output's path, the EDID by the I2C engine and by the
 * video BIOS's routine, a DisplayPort receiver's capabilities, the
 * signal's limit and the modes the output shows.  The bring-up thread
 * calls it (it runs the video BIOS).
 *
 * Returns 0, or the error of the step that failed (no output, no path,
 * no EDID).
 */
int
amdrdna_sink_read(
	struct amdrdna_device *device,
	struct amdrdna_sink *sink)
{
	struct amdrdna_output_place place;

	/* An output the firmware lit. */
	if (!device->gop.has_output) {
		*sink = (struct amdrdna_sink){ 0 };
		amdrdna_mark("A10 fail: the firmware lit no output");
		return ENODEV;
	}

	/* Where it is. */
	place.transmitter = device->gop.output;
	place.kind = device->gop.output_kind;
	place.hotplug = device->gop.output_hotplug;
	place.tmds_by_edid = false;

	/* Succeeded: its sink, read. */
	return amdrdna_sink_read_at(device, &place, sink);
}

/*
 * Reads the sink of an output into a record, which is not published, as
 * amdrdna_sink_read() does for the firmware's output.  The bring-up thread
 * calls it.
 *
 * Returns 0, or the error of the step that failed.
 */
int
amdrdna_sink_read_at(
	struct amdrdna_device *device,
	const struct amdrdna_output_place *place,
	struct amdrdna_sink *sink)
{
	unsigned usable;
	unsigned index;
	int error;

	/* Starts over. */
	*sink = (struct amdrdna_sink){ 0 };
	sink->kind = place->kind;
	sink->hotplug = place->hotplug;

	/* The output's path. */
	error = sink_path(device, place, sink);
	if (error != 0)
		return error;

	/* A receiver the driver cannot drive (several displays on one link) is refused. */
	if (place->kind == AMDRDNA_OUTPUT_DP_MST) {
		amdrdna_mark("A10 fail: DisplayPort MST is not driven");
		return ENOTSUP;
	}

	/* A DisplayPort receiver: its capabilities and the link the firmware left, then its EDID over the AUX channel. */
	if (place->kind == AMDRDNA_OUTPUT_DP) {
		error = sink_dp_read(device, sink);
		if (error != 0) {
			sink->dpcd_error = error;
			amdrdna_mark("A10 fail: no DPCD on AUX %u (%d)", sink->ddc_line - 1U, error);
			return error;
		}

		/* A converter with no display behind it has no EDID to read; that is not a failure. */
		if (!sink->dp.branch || sink->dp.sink_count != 0U) {
			error = sink_edid_aux(device, sink);
			if (error != 0) {
				amdrdna_mark("A10 fail: no EDID on AUX %u (%d)", sink->ddc_line - 1U, error);
				return error;
			}
		}
	} else {
		/* The EDID by the I2C engine; a sink that does not answer has no modes to offer. */
		error = sink_edid_engine(device, sink);
		if (error != 0) {
			amdrdna_mark("A10 fail: no EDID on line %u (%d)", sink->ddc_line, error);
			return error;
		}

		/* The same block by the video BIOS's routine (the runner on the board); a difference is noted, not fatal. */
		sink->bios_error = sink_edid_bios(device, sink);

		/* An HDMI connector whose sink does not say it takes HDMI is driven as DVI. */
		if (place->tmds_by_edid) {
			sink->kind = amdrdna_output_kind_of(sink->connector.kind, sink->edid.hdmi);
			if (sink->kind == AMDRDNA_OUTPUT_NONE) {
				amdrdna_mark("A10 fail: connector kind %u carries no signal", (unsigned)sink->connector.kind);
				return ENOTSUP;
			}
		}
	}

	/* What the signal carries, and the modes the output shows. */
	sink_limit(device, sink);
	sink_carried(device, sink);
	usable = 0U;
	for (index = 0U; index < sink->edid.mode_count; index++) {
		if (sink->carried[index])
			usable++;
	}
	sink->usable_modes = usable;

	/* Succeeded: the record is complete. */
	return 0;
}

/*
 * Reports the sink stage A10 read, or NULL before it did (the stage's
 * thread publishes it once, after every field).
 */
const struct amdrdna_sink *
amdrdna_sink_ready(
	const struct amdrdna_device *device)
{
	bool ready;

	/* Published once. */
	ready = __atomic_load_n(&device->sink.ready, __ATOMIC_ACQUIRE);
	if (!ready)
		return NULL;

	/* Succeeded: the sink is read. */
	return &device->sink;
}

/*
 * Reports the index-th mode the output offers: index 0 is the output's
 * default (the one the sink prefers, else the current one), then the
 * sink's other modes the output carries, then the current one when the
 * sink does not list it; returns false past the last.  count gets how
 * many there are.
 */
bool
amdrdna_sink_mode(
	const struct amdrdna_device *device,
	unsigned index,
	uint32_t *width,
	uint32_t *height,
	uint32_t *refresh_millihz,
	unsigned *count)
{
	const struct amdrdna_sink *sink;
	const struct amdrdna_timing *mode;
	struct amdrdna_timing current;
	struct amdrdna_timing first;
	unsigned listed;
	unsigned at;
	bool preferred;
	bool carried;

	/* The mode shown now. */
	kern_memset(&current, 0, sizeof(current));
	current.width = device->display.width;
	current.height = device->display.height;
	current.refresh_millihz = device->display.refresh_millihz;

	/* The default is the first, whatever is shown now: the mode the sink prefers, else the current one. */
	sink = amdrdna_sink_ready(device);
	first = current;
	preferred = false;
	if (sink != NULL)
		preferred = amdrdna_sink_preferred(sink, &first);
	listed = 1U;
	if (index == 0U) {
		*width = first.width;
		*height = first.height;
		*refresh_millihz = first.refresh_millihz;
	}

	/* The sink's modes the output carries, each but the default's double. */
	for (at = 0U; preferred && at < sink->edid.mode_count; at++) {
		mode = &sink->edid.modes[at];
		if (!sink->carried[at])
			continue;
		if (mode->width == first.width && mode->height == first.height && sink_same_refresh(mode->refresh_millihz, first.refresh_millihz))
			continue;
		if (listed == index) {
			*width = mode->width;
			*height = mode->height;
			*refresh_millihz = mode->refresh_millihz;
		}
		listed++;
	}

	/* The mode shown now, when the sink does not list it (the firmware's). */
	carried = true;
	if (preferred)
		carried = amdrdna_sink_carries(sink, &current);
	if (!carried) {
		if (listed == index) {
			*width = current.width;
			*height = current.height;
			*refresh_millihz = current.refresh_millihz;
		}
		listed++;
	}

	/* The count, and whether the index was one of them. */
	*count = listed;
	if (index >= listed)
		return false;

	/* Succeeded: the mode is given. */
	return true;
}

/*
 * Checks a mode without setting it: the current one, or a mode the sink
 * lists that the output carries; *refresh_millihz 0 asks for the
 * preferred refresh of that size (the current one's, else the sink's).
 * Returns 0 with the refresh, ERANGE for a listed mode past what the
 * output carries now, or EINVAL for one the sink does not list.
 */
int
amdrdna_sink_check(
	const struct amdrdna_device *device,
	uint32_t width,
	uint32_t height,
	uint32_t *refresh_millihz)
{
	const struct amdrdna_sink *sink;
	const struct amdrdna_display *display;
	const struct amdrdna_timing *mode;
	unsigned index;
	unsigned listed;
	bool current;

	/* The current mode at its refresh (none asked for, or within half a hertz of it). */
	display = &device->display;
	current = false;
	if (width == display->width && height == display->height && *refresh_millihz == 0U) {
		current = true;
	} else if (width == display->width && height == display->height) {
		current = sink_same_refresh(display->refresh_millihz, *refresh_millihz);
	}
	if (current) {
		*refresh_millihz = display->refresh_millihz;
		return 0;
	}

	/* The firmware's mode, which a mode set left (it is always shown again). */
	if (display->mode_known && width == display->firmware_mode.width && height == display->firmware_mode.height) {
		current = true;
		if (*refresh_millihz != 0U)
			current = sink_same_refresh(display->firmware_mode.refresh_millihz, *refresh_millihz);
		if (current) {
			*refresh_millihz = display->firmware_mode.refresh_millihz;
			return 0;
		}
	}

	/* A mode the sink lists. */
	sink = amdrdna_sink_ready(device);
	if (sink == NULL)
		return EINVAL;
	index = sink_find(sink, width, height, *refresh_millihz);
	if (index >= sink->edid.mode_count) {
		/* Listed but not shown here, or not listed at all. */
		listed = amdrdna_edid_find(&sink->edid, width, height, *refresh_millihz);
		if (listed < sink->edid.mode_count)
			return ERANGE;
		return EINVAL;
	}
	mode = &sink->edid.modes[index];
	*refresh_millihz = mode->refresh_millihz;

	/* Succeeded: the mode can be lit. */
	return 0;
}

/*
 * Gives the timing of a mode a present asks for: the firmware's (its
 * size, at its refresh or none asked for), else a mode the sink lists
 * that the output shows (0 asks for the first of that size).
 *
 * Returns 0; EINVAL for a size neither is; ERANGE for a listed mode the
 * output does not show.
 */
int
amdrdna_sink_choose(
	const struct amdrdna_device *device,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_millihz,
	struct amdrdna_timing *timing)
{
	const struct amdrdna_display *display;
	const struct amdrdna_sink *sink;
	unsigned index;
	unsigned listed;
	bool same;

	/* The firmware's mode. */
	display = &device->display;
	if (display->mode_known && width == display->firmware_mode.width && height == display->firmware_mode.height) {
		same = true;
		if (refresh_millihz != 0U)
			same = sink_same_refresh(display->firmware_mode.refresh_millihz, refresh_millihz);
		if (same) {
			*timing = display->firmware_mode;
			return 0;
		}
	}

	/* A mode the sink lists. */
	sink = amdrdna_sink_ready(device);
	if (sink == NULL)
		return EINVAL;
	index = sink_find(sink, width, height, refresh_millihz);
	if (index >= sink->edid.mode_count) {
		/* Listed but not shown here, or not listed at all. */
		listed = amdrdna_edid_find(&sink->edid, width, height, refresh_millihz);
		if (listed < sink->edid.mode_count)
			return ERANGE;
		return EINVAL;
	}

	/* Succeeded: the timing is given. */
	*timing = sink->edid.modes[index];
	return 0;
}

/*
 * Tells whether a sink record lists a mode with a timing's size and
 * refresh (within half a hertz) that the output shows.
 */
bool
amdrdna_sink_carries(
	const struct amdrdna_sink *sink,
	const struct amdrdna_timing *timing)
{
	const struct amdrdna_timing *mode;
	unsigned at;
	bool same;

	/* Each mode the output shows, until one is the timing's. */
	for (at = 0U; at < sink->edid.mode_count; at++) {
		mode = &sink->edid.modes[at];
		if (!sink->carried[at])
			continue;
		if (mode->width != timing->width || mode->height != timing->height)
			continue;
		same = sink_same_refresh(mode->refresh_millihz, timing->refresh_millihz);
		if (same)
			return true;
	}

	/* Succeeded: no; none is. */
	return false;
}

/*
 * Gives the mode a sink record prefers that the output shows: the EDID's
 * preferred mode, else the first it lists that the output shows.  Returns
 * false when the output shows none.
 */
bool
amdrdna_sink_preferred(
	const struct amdrdna_sink *sink,
	struct amdrdna_timing *timing)
{
	unsigned at;

	/* The preferred mode, when the output shows it. */
	if (sink->edid.mode_count != 0U && sink->edid.modes[0].source == AMDRDNA_TIMING_PREFERRED && sink->carried[0]) {
		*timing = sink->edid.modes[0];
		return true;
	}

	/* Else the first the output shows. */
	for (at = 0U; at < sink->edid.mode_count; at++) {
		if (!sink->carried[at])
			continue;
		*timing = sink->edid.modes[at];
		return true;
	}

	/* Succeeded: no; the output shows none. */
	return false;
}

/*
 * Gives the largest frame the output's shown modes need: its size in
 * bytes (a row is the larger of the firmware's pitch and the mode's width
 * to a whole 64 pixels, 4 bytes a pixel, as a mode set takes it), its
 * widest width and its tallest height.  A value is only raised, so the
 * caller's own (the firmware's) are kept as a floor.
 */
void
amdrdna_sink_largest(
	const struct amdrdna_sink *sink,
	uint32_t pitch_pixels,
	uint64_t *frame_bytes,
	uint32_t *width,
	uint32_t *height)
{
	const struct amdrdna_timing *mode;
	unsigned at;
	uint64_t pitch;
	uint64_t bytes;

	/* Raises the caller's three values to what each mode the output shows needs. */
	for (at = 0U; at < sink->edid.mode_count; at++) {
		/* A mode the output does not show asks for nothing. */
		if (!sink->carried[at])
			continue;

		/* The mode's frame: a row of a whole 64 pixels, at least the caller's pitch, 4 bytes a pixel. */
		mode = &sink->edid.modes[at];
		pitch = ((uint64_t)mode->width + 63U) & ~(uint64_t)63U;
		if (pitch < pitch_pixels)
			pitch = pitch_pixels;
		bytes = pitch * 4U * mode->height;

		/* The largest frame, the widest width and the tallest height so far. */
		if (bytes > *frame_bytes)
			*frame_bytes = bytes;
		if (mode->width > *width)
			*width = mode->width;
		if (mode->height > *height)
			*height = mode->height;
	}
}

/*
 * Bounds the output's modes by the highest link setting a failed mode set
 * left proven (rate_lanes, the rate code in bits 15:8 and the lane count in
 * bits 7:0): the signal's limit and the modes the output shows are worked
 * out again.  The caller holds the node's display lock and the display's
 * mode lock (the readers of the record hold the first).
 */
void
amdrdna_sink_verify(
	struct amdrdna_device *device,
	uint32_t rate_lanes)
{
	struct amdrdna_sink *sink;
	unsigned usable;
	unsigned index;

	/* The record the output shows modes from. */
	sink = &device->sink;
	if (!sink->ready)
		return;
	sink->verified_rate_lanes = rate_lanes;

	/* The limit, then the modes inside it. */
	sink_limit(device, sink);
	sink_carried(device, sink);
	usable = 0U;
	for (index = 0U; index < sink->edid.mode_count; index++) {
		if (sink->carried[index])
			usable++;
	}

	/* The count of modes the output still shows. */
	sink->usable_modes = usable;

	/* Says what the proven link leaves of the modes. */
	amdrdna_mark("A10 note: the output's modes are bounded by link rate 0x%02x x%u: limit=%ukHz modes=%u/%u",
	    (unsigned)((rate_lanes >> 8) & 0xffU),
	    (unsigned)(rate_lanes & 0xffU),
	    (unsigned)sink->limit_khz,
	    sink->usable_modes,
	    sink->edid.mode_count);
}

/*
 * Runs a video BIOS routine on the board's registers with its parameters
 * (the runner and a scratch area of its own, made for the run); steps
 * gets the instructions it ran.  The scratch area's first dwords, where a
 * routine leaves what it reads, are copied to scratch_out (scratch_words
 * of them, none when NULL).
 *
 * Returns 0; ENOMEM; or the runner's error (the reason is said).
 */
int
amdrdna_bios_run(
	struct amdrdna_device *device,
	unsigned routine,
	uint32_t *parameters,
	uint32_t parameter_words,
	uint32_t *steps)
{
	int error;

	/* The run without its scratch area's bytes. */
	error = sink_bios_run(device, routine, parameters, parameter_words, steps, NULL, 0U);
	if (error != 0)
		return error;

	/* Succeeded: the routine ran. */
	return 0;
}

/*
 * Reports the I2C line (1 to 6) whose pad's output word is pad_register
 * (the word after the line's mask word), or 0 for none.
 */
static unsigned
sink_ddc_line(
	struct amdrdna_device *device,
	uint32_t pad_register)
{
	uint32_t pad;
	unsigned line;

	/* The line whose pad's output word the pin table names. */
	for (line = 0U; line < AMDRDNA_DISPLAY_PIPES; line++) {
		pad = amdrdna_dcn_index(&device->blocks.blocks[AMDRDNA_BLOCK_DCN], AMDRDNA_DCN_DDC_PAD_MASK, line);
		if (pad != 0U && pad + PAD_OUTPUT_AFTER_MASK == pad_register)
			return line + 1U;
	}

	/* Succeeded: no line. */
	return 0U;
}

/*
 * Reads every display path of the board from the video BIOS into the
 * display's list, each with its I2C line and hot-plug line, and says them.
 * A video BIOS that has none leaves the list empty; that is noted, not
 * failed.
 */
static void
sink_paths(
	struct amdrdna_device *device)
{
	struct amdrdna_vbios_connector list[AMDRDNA_VBIOS_CONNECTORS];
	struct amdrdna_display *display;
	struct amdrdna_output_path *path;
	uint32_t hotplug_a;
	unsigned count;
	unsigned index;
	bool lit;
	int error;

	/* The paths of the image. */
	display = &device->display;
	display->path_count = 0U;
	count = 0U;
	if (device->vbios == NULL)
		return;
	error = amdrdna_vbios_connectors(device->vbios, device->vbios_bytes, &device->vbios_info, list, AMDRDNA_VBIOS_CONNECTORS, &count);
	if (error != 0) {
		amdrdna_mark("A10 note: no display paths (%d)", error);
		return;
	}

	/* Each path's lines. */
	hotplug_a = amdrdna_dcn_index(&device->blocks.blocks[AMDRDNA_BLOCK_DCN], AMDRDNA_DCN_HOTPLUG_PAD, 0U);
	for (index = 0U; index < count; index++) {
		path = &display->paths[index];
		path->connector = list[index];
		path->ddc_line = sink_ddc_line(device, list[index].ddc_pad_register);
		path->hotplug = amdrdna_hotplug_line_of_pin(list[index].hotplug_pad_register, list[index].hotplug_shift, hotplug_a);
		lit = device->gop.has_output && list[index].transmitter == device->gop.output;
		amdrdna_note("A10 path %u: transmitter=%c connector=%s(0x%04x) line=%u hotplug=%u hdmi6g=%u%s",
		    index,
		    transmitter_letters[list[index].transmitter < AMDRDNA_TRANSMITTERS ? list[index].transmitter : AMDRDNA_TRANSMITTERS],
		    sink_connector_name(list[index].kind),
		    (unsigned)list[index].connector_object,
		    path->ddc_line,
		    path->hotplug,
		    list[index].hdmi_6g ? 1U : 0U,
		    lit ? " lit" : "");

		/* The firmware's own output's line is what the board names for it, or the board's list is wrong. */
		if (lit && path->hotplug != device->gop.output_hotplug) {
			amdrdna_mark("A10 note: the firmware's output uses hot-plug line %u, the video BIOS names %u",
			    device->gop.output_hotplug, path->hotplug);
		}
	}
	display->path_count = count;
}

/*
 * Finds the path of the firmware's output: its transmitter (the encoder
 * back end's number), the video BIOS's path of it, and the I2C line whose
 * pad the path's I2C identifier names.
 */
static int
sink_path(
	struct amdrdna_device *device,
	const struct amdrdna_output_place *place,
	struct amdrdna_sink *sink)
{
	int error;

	/* The image to read the path from. */
	if (device->vbios == NULL) {
		amdrdna_mark("A10 fail: no video BIOS image");
		return ENOENT;
	}

	/* The path of the transmitter. */
	error = amdrdna_vbios_connector(device->vbios, device->vbios_bytes, &device->vbios_info, place->transmitter, &sink->connector);
	if (error != 0) {
		amdrdna_mark("A10 fail: no path for transmitter %u (%d)", place->transmitter, error);
		return error;
	}

	/* The line whose pad's output word the pin table names. */
	sink->ddc_line = sink_ddc_line(device, sink->connector.ddc_pad_register);
	amdrdna_note("A10 path transmitter=%c connector=0x%04x encoder=0x%04x i2c=0x%02x pad=0x%x line=%u hotplug=%u",
	    transmitter_letters[place->transmitter < AMDRDNA_TRANSMITTERS ? place->transmitter : AMDRDNA_TRANSMITTERS],
	    (unsigned)sink->connector.connector_object,
	    (unsigned)sink->connector.encoder_object,
	    (unsigned)sink->connector.ddc_identifier,
	    (unsigned)sink->connector.ddc_pad_register,
	    sink->ddc_line,
	    (unsigned)sink->connector.hotplug_pin);
	if (sink->ddc_line == 0U)
		return ENOENT;

	/* Succeeded: the path is known. */
	return 0;
}

/*
 * Reads the EDID by the I2C engine: the base block, then the extensions
 * it announces up to what one segment holds (two blocks), and decodes it.
 */
static int
sink_edid_engine(
	struct amdrdna_device *device,
	struct amdrdna_sink *sink)
{
	unsigned blocks;
	unsigned block;
	int error;

	/* The base block. */
	error = i2c_read(device, sink->ddc_line, 0U, sink->edid_bytes, AMDRDNA_EDID_BLOCK_BYTES);
	if (error != 0)
		return error;
	sink->edid_length = AMDRDNA_EDID_BLOCK_BYTES;

	/* The extensions of the first segment. */
	blocks = 1U + sink->edid_bytes[AMDRDNA_EDID_BLOCK_BYTES - 2U];
	if (blocks > 2U)
		blocks = 2U;
	for (block = 1U; block < blocks; block++) {
		error = i2c_read(device, sink->ddc_line, (uint8_t)(block * AMDRDNA_EDID_BLOCK_BYTES),
		    sink->edid_bytes + block * AMDRDNA_EDID_BLOCK_BYTES, AMDRDNA_EDID_BLOCK_BYTES);
		if (error != 0)
			break;
		sink->edid_length += AMDRDNA_EDID_BLOCK_BYTES;
	}

	/* The decode. */
	error = amdrdna_edid_decode(sink->edid_bytes, sink->edid_length, &sink->edid);
	if (error != 0)
		return error;

	/* Succeeded: the EDID is read. */
	return 0;
}

/* Runs a routine as amdrdna_bios_run() does, copying the scratch area's first words out. */
static int
sink_bios_run(
	struct amdrdna_device *device,
	unsigned routine,
	uint32_t *parameters,
	uint32_t parameter_words,
	uint32_t *steps,
	uint32_t *scratch_out,
	uint32_t scratch_words)
{
	struct amdrdna_bytecode_access access;
	struct amdrdna_bytecode *runner;
	struct sink_bios bios;
	uint32_t *scratch;
	int error;

	/* The runner and its scratch area. */
	*steps = 0U;
	runner = kern_calloc(1U, sizeof(*runner));
	scratch = kern_calloc(1U, BIOS_SCRATCH_BYTES);
	if (runner == NULL || scratch == NULL) {
		if (runner != NULL)
			kern_free(runner);
		if (scratch != NULL)
			kern_free(scratch);
		return ENOMEM;
	}
	bios.device = device;
	access.owner = &bios;
	access.read = bios_read;
	access.write = bios_write;
	access.wait = bios_wait;
	error = amdrdna_bytecode_open(runner, device->vbios, device->vbios_bytes, &access, scratch, BIOS_SCRATCH_BYTES);

	/* The routine. */
	if (error == 0) {
		error = amdrdna_bytecode_run(runner, routine, parameters, parameter_words);
		*steps = (uint32_t)runner->steps;
		if (error != 0)
			amdrdna_mark("the video BIOS's routine 0x%02x stopped: %s at 0x%x (%d)", routine,
			    runner->failure != NULL ? runner->failure : "?", (unsigned)runner->failed_at, error);
	}

	/* What it left in the scratch area. */
	if (error == 0 && scratch_out != NULL)
		kern_memcpy(scratch_out, scratch, (size_t)scratch_words * 4U);

	/* The runner given back. */
	kern_free(scratch);
	kern_free(runner);
	if (error != 0)
		return error;

	/* Succeeded: the routine ran. */
	return 0;
}

/*
 * Reads the base block again by the video BIOS's I2C routine, run on the
 * board's registers, and compares it with the engine's.  Returns 0 when
 * the two are the same; ENOENT when the image has no such routine; EIO
 * when the routine reported a failure or read other bytes; the runner's
 * error when it stopped.
 */
static int
sink_edid_bios(
	struct amdrdna_device *device,
	struct amdrdna_sink *sink)
{
	uint32_t parameters[BIOS_I2C_PARAMETER_WORDS];
	uint32_t block[AMDRDNA_EDID_BLOCK_BYTES / 4U];
	uint8_t status;
	int error;

	/* A read of the base block on the path's line: speed, index 0, read, the bytes, the address, the line. */
	parameters[0] = BIOS_I2C_SPEED_KHZ;
	parameters[1] = BIOS_I2C_READ | ((uint32_t)AMDRDNA_EDID_BLOCK_BYTES << 8) | ((uint32_t)(EDID_ADDRESS << 1) << 16) |
			((uint32_t)sink->connector.ddc_identifier << 24);
	error = sink_bios_run(device, BIOS_I2C_ROUTINE, parameters, BIOS_I2C_PARAMETER_WORDS, &sink->bios_steps, block,
	    AMDRDNA_EDID_BLOCK_BYTES / 4U);
	if (error != 0)
		return error;

	/* Its status, then its bytes against the engine's. */
	status = (uint8_t)(parameters[0] >> 8);
	if (status != BIOS_I2C_OK)
		error = EIO;
	else if (kern_memcmp(block, sink->edid_bytes, AMDRDNA_EDID_BLOCK_BYTES) != 0)
		error = EIO;
	if (error != 0) {
		amdrdna_mark("A10 note: the video BIOS's I2C read status %u, first bytes %08x %08x", (unsigned)status,
		    (unsigned)block[0], (unsigned)block[1]);
		return error;
	}

	/* Succeeded: the routine read the same block. */
	return 0;
}

/* Fills in the AUX channel the path names: the line's, with its pad, watching the output's hot-plug line. */
static void
sink_aux_port(
	struct amdrdna_device *device,
	const struct amdrdna_sink *sink,
	struct amdrdna_aux_port *port)
{
	/* The register access, and the channel and pad the path names. */
	port->owner = device;
	port->read = sink_aux_read;
	port->write = sink_aux_write;
	port->wait = sink_aux_wait;
	port->channel = sink->ddc_line - 1U;
	port->pad_line = sink->ddc_line - 1U;
	port->hotplug = sink->hotplug;
}

/* Adds what one transfer met to the sum of what the sink's transfers met. */
static void
sink_aux_counts_add(
	struct amdrdna_aux_counts *total,
	const struct amdrdna_aux_counts *one)
{
	/* Each kind of event, summed without wrapping. */
	total->defers = (uint16_t)(total->defers + one->defers);
	total->i2c_defers = (uint16_t)(total->i2c_defers + one->i2c_defers);
	total->timeouts = (uint16_t)(total->timeouts + one->timeouts);
	total->invalid = (uint16_t)(total->invalid + one->invalid);
	total->short_replies = (uint16_t)(total->short_replies + one->short_replies);
}

/* Reads bytes of the receiver's DPCD with the AUX channel held, and counts what the read met. */
static int
sink_aux_get(
	struct amdrdna_device *device,
	struct amdrdna_sink *sink,
	struct amdrdna_aux_port *port,
	uint32_t address,
	uint8_t *bytes,
	unsigned count)
{
	struct amdrdna_aux_counts counts;
	int error;

	/* The read, with the AUX channel held for it. */
	kern_memset(&counts, 0, sizeof(counts));
	mutex_lock(&device->display.aux_lock);
	error = amdrdna_aux_native_read(port, address, bytes, count, &counts);
	mutex_unlock(&device->display.aux_lock);

	/* What it met, also when it failed. */
	sink_aux_counts_add(&sink->aux_counts, &counts);

	/* Reports a failed read. */
	if (error != 0)
		return error;

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Reads a DisplayPort receiver over the path's AUX channel and decodes it:
 * its capabilities (the extended ones when it has them), a branch device's
 * port and identity, its sink count and the link the firmware left on it.
 * The reads go in the order the receiver's registers lie, the status last.
 */
static int
sink_dp_read(
	struct amdrdna_device *device,
	struct amdrdna_sink *sink)
{
	struct amdrdna_aux_port port;
	uint8_t capability[DPCD_CAPABILITY_BYTES];
	uint8_t extended_data[DPCD_CAPABILITY_BYTES];
	uint8_t port_data[DPCD_PORT_BYTES_DETAILED];
	uint8_t sink_data[DPCD_SINK_BYTES];
	uint8_t link_data[DPCD_LINK_BYTES];
	uint8_t branch_data[DPCD_BRANCH_BYTES];
	uint8_t status_data[DPCD_STATUS_BYTES];
	const uint8_t *extended;
	const uint8_t *ports;
	const uint8_t *branch;
	const char *port_name;
	unsigned port_count;
	unsigned bpc_index;
	int error;

	/* The channel the path names. */
	sink_aux_port(device, sink, &port);

	/* The capability bytes. */
	error = sink_aux_get(device, sink, &port, DPCD_ADDRESS_CAPABILITIES, capability, DPCD_CAPABILITY_BYTES);
	if (error != 0)
		return error;

	/* The extended capabilities, which replace the first ones when the receiver says it has them. */
	extended = NULL;
	if ((capability[DPCD_INTERVAL] & DPCD_EXTENDED_PRESENT) != 0U) {
		error = sink_aux_get(device, sink, &port, DPCD_ADDRESS_EXTENDED, extended_data, DPCD_CAPABILITY_BYTES);
		if (error != 0)
			return error;
		extended = extended_data;
	}

	/* A branch device's downstream port, in detail when it gives that. */
	ports = NULL;
	port_count = 0U;
	if ((capability[DPCD_PORT_PRESENT] & DPCD_BRANCH_PRESENT) != 0U) {
		port_count = DPCD_PORT_BYTES_COARSE;
		if ((capability[DPCD_PORT_PRESENT] & DPCD_DETAILED_PRESENT) != 0U)
			port_count = DPCD_PORT_BYTES_DETAILED;
		error = sink_aux_get(device, sink, &port, DPCD_ADDRESS_PORTS, port_data, port_count);
		if (error != 0)
			return error;
		ports = port_data;
	}

	/* The sink count and what follows it, then the link as set. */
	error = sink_aux_get(device, sink, &port, DPCD_ADDRESS_SINK_COUNT, sink_data, DPCD_SINK_BYTES);
	if (error != 0)
		return error;
	error = sink_aux_get(device, sink, &port, DPCD_ADDRESS_LINK, link_data, DPCD_LINK_BYTES);
	if (error != 0)
		return error;

	/* A branch device's identity. */
	branch = NULL;
	if (ports != NULL) {
		error = sink_aux_get(device, sink, &port, DPCD_ADDRESS_BRANCH, branch_data, DPCD_BRANCH_BYTES);
		if (error != 0)
			return error;
		branch = branch_data;
	}

	/* The link's lane status, read last so that it is the freshest. */
	error = sink_aux_get(device, sink, &port, DPCD_ADDRESS_STATUS, status_data, DPCD_STATUS_BYTES);
	if (error != 0)
		return error;

	/* What it all says. */
	error = amdrdna_dp_caps_decode(capability, extended, ports, port_count, branch, &sink->dp);
	if (error != 0)
		return error;
	sink->dp.sink_count = amdrdna_dp_sink_count(sink_data[0]);
	amdrdna_dp_link_now_decode(link_data, status_data, &sink->dp_now);
	kern_memcpy(sink->dpcd, sink->dp.raw, DPCD_CAPABILITY_BYTES);
	sink->dpcd_read = true;

	/* The log's lines: the capabilities, the branch device, the link as found. */
	amdrdna_note("A10 dp aux=%u rev=%u.%u rate=0x%02x lanes=%u tps3=%u tps4=%u spread=%u enhanced=%u ext=%u defer=%u/%u timeout=%u",
	    sink->ddc_line - 1U,
	    (unsigned)(sink->dp.revision >> 4),
	    (unsigned)(sink->dp.revision & 0xfU),
	    (unsigned)sink->dp.max_rate,
	    (unsigned)sink->dp.max_lanes,
	    (unsigned)sink->dp.tps3,
	    (unsigned)sink->dp.tps4,
	    (unsigned)sink->dp.downspread,
	    (unsigned)sink->dp.enhanced_frame,
	    (unsigned)sink->dp.extended,
	    (unsigned)sink->aux_counts.defers,
	    (unsigned)sink->aux_counts.i2c_defers,
	    (unsigned)sink->aux_counts.timeouts);
	port_name = "?";
	if (sink->dp.port_type <= AMDRDNA_DP_PORT_DP_DUAL)
		port_name = sink_port_names[sink->dp.port_type];
	bpc_index = sink->dp.max_bpc_code & 3U;
	amdrdna_note("A10 dp branch=%u port=%s tmds=%ukHz bpc=%u sink_count=%u oui=%02x-%02x-%02x id=\"%s\"",
	    (unsigned)sink->dp.branch,
	    port_name,
	    (unsigned)sink->dp.max_tmds_khz,
	    (unsigned)sink_bpc_bits[bpc_index],
	    (unsigned)sink->dp.sink_count,
	    (unsigned)sink->dp.oui[0],
	    (unsigned)sink->dp.oui[1],
	    (unsigned)sink->dp.oui[2],
	    sink->dp.branch_id);
	amdrdna_note("A10 dp now rate=0x%02x lanes=%u status=%02x %02x %02x good=%u (firmware)",
	    (unsigned)sink->dp_now.rate,
	    (unsigned)sink->dp_now.lanes,
	    (unsigned)sink->dp_now.status[0],
	    (unsigned)sink->dp_now.status[1],
	    (unsigned)sink->dp_now.status[2],
	    (unsigned)sink->dp_now.good);

	/* Succeeded: the receiver is read. */
	return 0;
}

/*
 * Reads the EDID over the AUX channel: the base block, then the extensions
 * it announces up to what the sink record holds, and decodes it.  A block
 * that fails after the base block ends the read there.
 */
static int
sink_edid_aux(
	struct amdrdna_device *device,
	struct amdrdna_sink *sink)
{
	struct amdrdna_aux_port port;
	struct amdrdna_aux_counts counts;
	unsigned blocks;
	unsigned block;
	int error;

	/* The channel the path names, and the base block with it held. */
	sink_aux_port(device, sink, &port);
	kern_memset(&counts, 0, sizeof(counts));
	mutex_lock(&device->display.aux_lock);
	error = amdrdna_aux_edid_read(&port, 0U, sink->edid_bytes, &counts);
	mutex_unlock(&device->display.aux_lock);
	sink_aux_counts_add(&sink->aux_counts, &counts);
	if (error != 0)
		return error;
	sink->edid_length = AMDRDNA_EDID_BLOCK_BYTES;

	/* The extensions the base block announces. */
	blocks = 1U + sink->edid_bytes[AMDRDNA_EDID_BLOCK_BYTES - 2U];
	if (blocks > AMDRDNA_EDID_BLOCKS)
		blocks = AMDRDNA_EDID_BLOCKS;
	for (block = 1U; block < blocks; block++) {
		kern_memset(&counts, 0, sizeof(counts));
		mutex_lock(&device->display.aux_lock);
		error = amdrdna_aux_edid_read(&port, block, sink->edid_bytes + block * AMDRDNA_EDID_BLOCK_BYTES, &counts);
		mutex_unlock(&device->display.aux_lock);
		sink_aux_counts_add(&sink->aux_counts, &counts);

		/* A block that is not read is left out, as with the I2C engine's read. */
		if (error != 0)
			break;
		sink->edid_length += AMDRDNA_EDID_BLOCK_BYTES;
	}

	/* The decode. */
	error = amdrdna_edid_decode(sink->edid_bytes, sink->edid_length, &sink->edid);
	if (error != 0)
		return error;

	/* Succeeded: the EDID is read. */
	return 0;
}

/*
 * Works out the highest pixel clock the output's signal carries: the
 * signal's limit (a DisplayPort link's from its receiver's rate and
 * lanes and a converter's HDMI sink's highest TMDS clock; the boot
 * display clock for a signal of no known limit) and, but for a
 * DisplayPort output, the sink's range limit.  The display clock the
 * board runs now is the plan's to judge (sink_carried()).
 */
static void
sink_limit(
	struct amdrdna_device *device,
	struct amdrdna_sink *sink)
{
	uint32_t limit;
	uint32_t dp_limit;
	uint32_t verified_khz;

	/* No limit until the signal's. */
	limit = SINK_NO_LIMIT_KHZ;

	/* The signal's limit. */
	switch (sink->kind) {
	case AMDRDNA_OUTPUT_DVI:
		if (LIMIT_DVI_KHZ < limit)
			limit = LIMIT_DVI_KHZ;
		break;
	case AMDRDNA_OUTPUT_HDMI:
		limit = amdrdna_hdmi_limit_khz(sink->connector.hdmi_6g, sink->edid.scdc, sink->edid.max_tmds_khz);
		break;
	case AMDRDNA_OUTPUT_DP:
	case AMDRDNA_OUTPUT_DP_MST:
		/* What the link both ends run carries (and a converter's own clock), once the receiver is read. */
		dp_limit = amdrdna_dp_limit_khz(&sink->dp);
		if (sink->dpcd_read && dp_limit < limit)
			limit = dp_limit;

		/* A converter's HDMI sink says its own highest TMDS clock (DisplayPort has no range limit of its own). */
		if (sink->dp.branch && sink->edid.max_tmds_khz != 0U && sink->edid.max_tmds_khz < limit) {
			limit = sink->edid.max_tmds_khz;
			amdrdna_mark("A10 note: the HDMI sink behind the converter says max TMDS %ukHz", limit);
		}
		break;
	default:
		limit = device->vbios_info.boot_display_clock_10khz * 10U;
		break;
	}

	/* A setting a mode set failed above is not offered (the highest one seen aligned bounds the modes). */
	if (sink->verified_rate_lanes != 0U) {
		verified_khz = amdrdna_dp_verified_khz(sink->verified_rate_lanes);
		if (verified_khz < limit)
			limit = verified_khz;
	}

	/* The firmware already lit its mode on this link; do not underestimate below it (a monitor moved to another connector is not held to it). */
	if (!device->display.moved && device->gop.h_total != 0U && device->gop.v_total != 0U && device->display.refresh_millihz != 0U) {
		uint64_t fw_khz = ((uint64_t)device->gop.h_total * device->gop.v_total *
		    device->display.refresh_millihz + 500000ULL) / 1000000ULL;
		if (fw_khz > limit)
			limit = (uint32_t)fw_khz;
	}

	/* The mode the firmware lit is carried whatever the signal's limit says. */
	if (!device->display.moved && device->display.mode_known && device->display.firmware_mode.pixel_khz > limit)
		limit = device->display.firmware_mode.pixel_khz;

	/* The sink's own range limit; a DisplayPort output is not held to it (the link and the converter's clock decide). */
	if (sink->kind != AMDRDNA_OUTPUT_DP && sink->kind != AMDRDNA_OUTPUT_DP_MST) {
		if (sink->edid.max_pixel_khz != 0U && sink->edid.max_pixel_khz < limit)
			limit = sink->edid.max_pixel_khz;
	}
	sink->limit_khz = limit;
}

/*
 * Marks the listed modes the output shows: progressive, with known syncs,
 * inside the signal's limit, held by the display's frames or the largest
 * they grow to (once stage A6 made them) and planned at the clocks the board runs, or at the raised
 * display and pipe clocks a mode set would give the mode.  Without the
 * clocks (their routine failed) the signal's limit alone decides.
 */
static void
sink_carried(
	struct amdrdna_device *device,
	struct amdrdna_sink *sink)
{
	struct amdrdna_mode_plan_input input;
	struct amdrdna_mode_plan plan;
	const struct amdrdna_display *display;
	const struct amdrdna_timing *mode;
	uint32_t pitch;
	uint32_t mode_pitch;
	uint32_t display_khz;
	uint32_t pipe_khz;
	uint64_t mode_stride;
	unsigned at;
	int clock_error;
	int error;

	/* The clocks once, and the surface's pitch in pixels (the firmware's). */
	display = &device->display;
	input = (struct amdrdna_mode_plan_input){ 0 };
	clock_error = amdrdna_mode_clocks(device, &input);
	if (clock_error != 0)
		amdrdna_mark("A10 note: the board's clocks were not read (%d); the signal's limit alone decides", clock_error);
	pitch = (device->gop.loader_stride != 0U) ? device->gop.loader_stride : (device->gop.pitch_word + 1U);
	display_khz = input.display_khz;
	pipe_khz = input.pipe_khz;

	/* Each listed mode. */
	for (at = 0U; at < sink->edid.mode_count; at++) {
		mode = &sink->edid.modes[at];
		sink->carried[at] = false;
		if (mode->pixel_khz == 0U || mode->interlaced || mode->pixel_khz > sink->limit_khz)
			continue;
		if (mode->h_pulse == 0U || mode->v_pulse == 0U)
			continue;

		/* The frames hold its rows and lines, or can grow to (once they exist). */
		if (display->frame_bytes != 0U) {
			mode_stride = (uint64_t)mode->width * SINK_PIXEL_BYTES;
			if (mode_stride * mode->height > display->frame_bytes &&
			    mode_stride * mode->height > AMDRDNA_DISPLAY_FRAME_MOST)
				continue;
		}

		/* The plan at the board's clocks, raised as a mode set would raise them for this mode. */
		if (clock_error == 0) {
			mode_pitch = pitch;
			if (mode->width > mode_pitch)
				mode_pitch = (mode->width + SINK_PITCH_PIXELS - 1U) & ~(SINK_PITCH_PIXELS - 1U);
			amdrdna_mode_timing_input(mode, mode_pitch, &input);
			input.display_khz = display_khz;
			input.pipe_khz = pipe_khz;
			error = amdrdna_mode_plan_lifted(device, &input, &plan);
			if (error != 0)
				continue;
		}
		sink->carried[at] = true;
	}
}

/*
 * Finds a listed mode of a size the output shows: at the refresh asked
 * for (within half a hertz), or with 0 the preferred one, else the
 * highest refresh.  Returns its index, or AMDRDNA_EDID_MODES.
 */
static unsigned
sink_find(
	const struct amdrdna_sink *sink,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_millihz)
{
	const struct amdrdna_timing *mode;
	unsigned best;
	unsigned at;
	bool same;

	/* Each mode of the size that the output shows. */
	best = AMDRDNA_EDID_MODES;
	for (at = 0U; at < sink->edid.mode_count; at++) {
		mode = &sink->edid.modes[at];
		if (!sink->carried[at] ||
		    mode->width != width ||
		    mode->height != height)
			continue;

		/* A refresh asked for. */
		if (refresh_millihz != 0U) {
			same = sink_same_refresh(mode->refresh_millihz, refresh_millihz);
			if (same)
				return at;
			continue;
		}

		/* None asked for: the preferred mode, else the highest refresh. */
		if (mode->source == AMDRDNA_TIMING_PREFERRED)
			return at;
		if (best == AMDRDNA_EDID_MODES || mode->refresh_millihz > sink->edid.modes[best].refresh_millihz)
			best = at;
	}

	/* Succeeded: the best of the size, or none. */
	return best;
}

/* Tells whether a listed refresh is the one asked for: within half a hertz. */
static bool
sink_same_refresh(
	uint32_t listed,
	uint32_t asked)
{
	/* Too low, or too high. */
	if (listed + SINK_SAME_REFRESH_MILLIHZ < asked)
		return false;
	if (listed > asked + SINK_SAME_REFRESH_MILLIHZ)
		return false;

	/* Succeeded: the same refresh. */
	return true;
}

/*
 * Readies a TMDS stream at pixel_khz after the encoder's routine and
 * before the transmitter comes on.  The front end's HDMI_CONTROL gets its
 * scramble bits both cleared for a DVI stream and for a clock of 340 MHz
 * or less, both set over 340 MHz; for HDMI the sink's SCDC is told the
 * same (Source_Version when the sink is version 1, then TMDS_Config, a
 * failed write tried once more).  A clock over 340 MHz the SCDC cannot be
 * told is not sent.
 *
 * Returns 0; EINVAL when the sink cannot take the clock; or the I2C error
 * of the SCDC write a clock over 340 MHz needs.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/link_dpms.c (enable_link_hdmi:
 * write_scdc_data, setup_stream_encoder, enable_tmds_link_output,
 * read_scdc_data) and display/dc/link/protocols/link_ddc.c
 * (write_scdc_data).
 */
int
amdrdna_hdmi_ready(
	struct amdrdna_device *device,
	const struct amdrdna_sink *sink,
	unsigned front,
	uint32_t pixel_khz,
	bool hdmi)
{
	struct amdrdna_hdmi_plan plan;
	uint32_t word;
	uint8_t version;
	int error;

	/* A DVI stream is never scrambled; the bits an earlier HDMI stream left on this front end go. */
	if (!hdmi) {
		word = sink_read(device, AMDRDNA_DCN_HDMI_CONTROL, front);
		sink_write(device, AMDRDNA_DCN_HDMI_CONTROL, front, amdrdna_hdmi_control_word(word, false));
		return 0;
	}

	/* A clock that needs scrambling needs a sink with the SCDC to turn it on. */
	if (!amdrdna_hdmi_plan(pixel_khz, sink->edid.scdc, &plan)) {
		amdrdna_mark("hdmi fail: %ukHz needs scrambling and the sink has no SCDC", (unsigned)pixel_khz);
		return EINVAL;
	}

	/* The front end's bits are written whatever they were. */
	word = sink_read(device, AMDRDNA_DCN_HDMI_CONTROL, front);
	sink_write(device, AMDRDNA_DCN_HDMI_CONTROL, front, amdrdna_hdmi_control_word(word, plan.scramble));
	if (!plan.write_scdc)
		return 0;

	/* A version 1 sink is told the source's version too (a failure here does not matter). */
	version = 0U;
	if (scdc_read(device, sink->ddc_line, SCDC_SINK_VERSION, &version) == 0 && version == SCDC_VERSION_2)
		(void)scdc_write(device, sink->ddc_line, SCDC_SOURCE_VERSION, SCDC_VERSION_2);

	/* The scrambling setting, written again after a wait when it fails. */
	error = scdc_write(device, sink->ddc_line, SCDC_TMDS_CONFIG, plan.tmds_config);
	if (error != 0) {
		kern_usleep_range(SCDC_RETRY_US, SCDC_RETRY_US + SCDC_RETRY_US / 8U);
		error = scdc_write(device, sink->ddc_line, SCDC_TMDS_CONFIG, plan.tmds_config);
	}
	if (error != 0) {
		/* A scrambled clock the sink was not told of is not sent; a plain one goes on as for a sink without an SCDC. */
		if (plan.scramble) {
			amdrdna_mark("hdmi fail: SCDC write (%d)", error);
			return error;
		}
		amdrdna_mark("hdmi note: SCDC write failed (%d); going on", error);
	}

	/* Succeeded: the stream is readied. */
	return 0;
}

/*
 * After the transmitter came on: reads the sink's TMDS_Config and
 * Scrambler_Status back, and marks them with the front end's HDMI_CONTROL
 * (only when the sink has an SCDC).  Nothing is changed here.
 */
void
amdrdna_hdmi_note(
	struct amdrdna_device *device,
	const struct amdrdna_sink *sink,
	unsigned front,
	uint32_t pixel_khz)
{
	uint8_t config;
	uint8_t status;
	int error;
	int status_error;

	/* A sink without an SCDC has nothing to read. */
	if (!sink->edid.scdc)
		return;

	/* The two bytes; a byte not read says 0xff. */
	config = SCDC_UNREAD;
	status = SCDC_UNREAD;
	error = scdc_read(device, sink->ddc_line, SCDC_TMDS_CONFIG, &config);
	status_error = scdc_read(device, sink->ddc_line, SCDC_SCRAMBLER_STATUS, &status);
	if (error == 0)
		error = status_error;

	/* Says what the sink has and what the encoder was told. */
	amdrdna_mark_if(error != 0,
	    "hdmi scdc tmds_config=0x%02x status=0x%02x control=0x%08x pclk=%ukHz (%d)",
	    (unsigned)config,
	    (unsigned)status,
	    (unsigned)sink_read(device, AMDRDNA_DCN_HDMI_CONTROL, front),
	    (unsigned)pixel_khz,
	    error);
}

/*
 * Reads count bytes from offset of the EDID's address on a line (1 to 6)
 * by the I2C engine.
 */
static int
i2c_read(
	struct amdrdna_device *device,
	unsigned line,
	uint8_t offset,
	uint8_t *bytes,
	unsigned count)
{
	/* The EDID's address, read. */
	return i2c_transfer(device, line, EDID_ADDRESS, offset, bytes, count, false);
}

/* Reads one byte of the sink's SCDC at offset. */
static int
scdc_read(
	struct amdrdna_device *device,
	unsigned line,
	uint8_t offset,
	uint8_t *value)
{
	/* The SCDC's address, one byte. */
	return i2c_transfer(device, line, SCDC_ADDRESS, offset, value, 1U, false);
}

/* Writes one byte of the sink's SCDC at offset. */
static int
scdc_write(
	struct amdrdna_device *device,
	unsigned line,
	uint8_t offset,
	uint8_t value)
{
	/* The SCDC's address, one byte. */
	return i2c_transfer(device, line, SCDC_ADDRESS, offset, &value, 1U, true);
}

/*
 * Moves count bytes at offset of a device's address (7 bits) on a line (1
 * to 6) by the I2C engine.  A read writes the offset, then reads the bytes
 * in one go with a repeated start; a write is one transaction of the
 * offset and the bytes.
 *
 * Returns 0; EBUSY when another owner has the engine; ENXIO when the sink
 * does not answer; ETIMEDOUT or EIO when the transfer timed out or was
 * aborted.
 *
 * Procedure referenced: Linux v6.19
 * drivers/gpu/drm/amd/display/dc/dce/dce_i2c_hw.c (process_transaction,
 * execute_transaction, dce_i2c_hw_engine_submit_payload,
 * process_channel_reply, get_channel_status).
 */
static int
i2c_transfer(
	struct amdrdna_device *device,
	unsigned line,
	unsigned address,
	uint8_t offset,
	uint8_t *bytes,
	unsigned count,
	bool write)
{
	uint32_t word;
	unsigned index;
	int error;

	/* A transfer the buffer holds (the two addresses and the offset besides). */
	if (line == 0U ||
	    line > AMDRDNA_DISPLAY_PIPES ||
	    count == 0U ||
	    count + 3U > I2C_BUFFER_BYTES)
		return EINVAL;

	/* Holds the AUX lock, so no AUX transfer switches the line's pad while the I2C engine has it. */
	mutex_lock(&device->display.aux_lock);

	/* The engine. */
	error = i2c_take(device, line);
	if (error != 0) {
		mutex_unlock(&device->display.aux_lock);
		return error;
	}

	if (write) {
		/* One transaction writes the offset and the bytes and stops (the count leaves the address out). */
		sink_write(device, AMDRDNA_DCN_I2C_TRANSACTION, 0U,
		    I2C_STOP_ON_NACK | I2C_START | I2C_STOP | ((1U + count) << I2C_BYTES_SHIFT));
		sink_write(device, AMDRDNA_DCN_I2C_DATA, 0U, ((uint32_t)(address << 1) << I2C_DATA_SHIFT) | I2C_INDEX_WRITE);
		sink_write(device, AMDRDNA_DCN_I2C_DATA, 0U, (uint32_t)offset << I2C_DATA_SHIFT);
		for (index = 0U; index < count; index++)
			sink_write(device, AMDRDNA_DCN_I2C_DATA, 0U, (uint32_t)bytes[index] << I2C_DATA_SHIFT);
	} else {
		/* The first transaction writes the offset and keeps the bus (no stop). */
		sink_write(device, AMDRDNA_DCN_I2C_TRANSACTION, 0U, I2C_STOP_ON_NACK | I2C_START | (1U << I2C_BYTES_SHIFT));
		sink_write(device, AMDRDNA_DCN_I2C_DATA, 0U, ((uint32_t)(address << 1) << I2C_DATA_SHIFT) | I2C_INDEX_WRITE);
		sink_write(device, AMDRDNA_DCN_I2C_DATA, 0U, (uint32_t)offset << I2C_DATA_SHIFT);

		/* The second reads the bytes and stops. */
		sink_write(device, AMDRDNA_DCN_I2C_TRANSACTION, 1U,
		    I2C_READ | I2C_STOP_ON_NACK | I2C_START | I2C_STOP | ((uint32_t)count << I2C_BYTES_SHIFT));
		sink_write(device, AMDRDNA_DCN_I2C_DATA, 0U, (uint32_t)((address << 1) | 1U) << I2C_DATA_SHIFT);
	}

	/* The status reset, the drives off, the transactions (one or two), then go. */
	word = sink_read(device, AMDRDNA_DCN_I2C_CONTROL, 0U);
	sink_write(device, AMDRDNA_DCN_I2C_CONTROL, 0U, word | I2C_STATUS_RESET);
	word = sink_read(device, AMDRDNA_DCN_I2C_LINE_SETUP, line - 1U);
	sink_write(device, AMDRDNA_DCN_I2C_LINE_SETUP, line - 1U, word & ~I2C_DRIVES);
	word = sink_read(device, AMDRDNA_DCN_I2C_CONTROL, 0U);
	word &= ~(I2C_SOFT_RESET | I2C_STATUS_RESET | I2C_SEND_RESET | I2C_GO | I2C_COUNT_FIELD);
	if (!write)
		word |= (1U << I2C_COUNT_SHIFT);
	sink_write(device, AMDRDNA_DCN_I2C_CONTROL, 0U, word);
	sink_write(device, AMDRDNA_DCN_I2C_CONTROL, 0U, word | I2C_GO);

	/* The transfer, then (a read) the bytes from after the three written ones. */
	error = i2c_wait(device);
	if (error == 0 && !write) {
		sink_write(device, AMDRDNA_DCN_I2C_DATA, 0U, I2C_DATA_READ | (3U << I2C_INDEX_SHIFT) | I2C_INDEX_WRITE);
		for (index = 0U; index < count; index++) {
			word = sink_read(device, AMDRDNA_DCN_I2C_DATA, 0U);
			bytes[index] = (uint8_t)((word & I2C_DATA_FIELD) >> I2C_DATA_SHIFT);
		}
	}

	/* The engine given back, and the AUX lock released. */
	i2c_give_back(device, line);
	mutex_unlock(&device->display.aux_lock);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are moved. */
	return 0;
}

/*
 * Takes the I2C engine for a line: the line's pad to the engine in I2C
 * mode (its word kept for the give-back), the engine out of reset, the
 * arbitration won, the line's speed and setup, and the line selected.
 *
 * Procedure referenced: Linux v6.19
 * drivers/gpu/drm/amd/display/dc/dce/dce_i2c_hw.c (acquire_engine,
 * setup_engine, set_speed) and display/dc/gpio/hw_ddc.c (set_config of
 * the I2C mode).
 */
static int
i2c_take(
	struct amdrdna_device *device,
	unsigned line)
{
	uint32_t word;
	uint32_t owner;
	uint32_t base;
	uint32_t crystal;
	uint32_t reference;
	uint32_t prescale;

	/* The pad: its word kept; the outputs to the engine, the pull-downs on, the I2C pad mode. */
	word = sink_read(device, AMDRDNA_DCN_DDC_PAD_MASK, line - 1U);
	device->sink.pad_word = word;
	word &= ~(PAD_CLOCK_SOFTWARE | PAD_DATA_SOFTWARE | PAD_AUX_MODE);
	word |= PAD_CLOCK_PULL_DOWN | PAD_DATA_PULL_DOWN;
	sink_write(device, AMDRDNA_DCN_DDC_PAD_MASK, line - 1U, word);

	/* The engine out of soft reset. */
	word = sink_read(device, AMDRDNA_DCN_I2C_CONTROL, 0U);
	sink_write(device, AMDRDNA_DCN_I2C_CONTROL, 0U, word & ~I2C_SOFT_RESET);

	/* The arbitration: software has it, or asks for it and must get it. */
	word = sink_read(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U);
	owner = (word >> I2C_OWNER_SHIFT) & I2C_OWNER_FIELD;
	if (owner == I2C_OWNER_OTHER) {
		sink_write(device, AMDRDNA_DCN_DDC_PAD_MASK, line - 1U, device->sink.pad_word);
		return EBUSY;
	}
	if (owner != I2C_OWNER_SOFTWARE) {
		sink_write(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U, word | I2C_ASK);
		word = sink_read(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U);
		owner = (word >> I2C_OWNER_SHIFT) & I2C_OWNER_FIELD;
		if (owner != I2C_OWNER_SOFTWARE) {
			sink_write(device, AMDRDNA_DCN_DDC_PAD_MASK, line - 1U, device->sink.pad_word);
			return EBUSY;
		}
	}

	/* The speed: the reference over the crystal divider over 100 kHz. */
	word = sink_read(device, AMDRDNA_DCN_TIME_BASE, 0U);
	base = word & TIME_BASE_FIELD;
	crystal = (word >> TIME_CRYSTAL_SHIFT) & TIME_CRYSTAL_FIELD;
	if (crystal == 0U)
		crystal = I2C_CRYSTAL_DIVIDER;
	reference = I2C_REFERENCE_KHZ;
	if (base != 0U)
		reference = base * 1000U;
	prescale = reference / crystal / I2C_SPEED_KHZ;
	word = sink_read(device, AMDRDNA_DCN_I2C_LINE_SPEED, line - 1U);
	word &= ~(I2C_PRESCALE_FIELD | I2C_THRESHOLD_FIELD | I2C_START_STOP_FIELD);
	word |= (prescale << I2C_PRESCALE_SHIFT) | I2C_THRESHOLD | (I2C_START_STOP << I2C_START_STOP_SHIFT);
	sink_write(device, AMDRDNA_DCN_I2C_LINE_SPEED, line - 1U, word);

	/* The line selected, no transaction yet, the status reset. */
	word = sink_read(device, AMDRDNA_DCN_I2C_CONTROL, 0U);
	word &= ~(I2C_GO | I2C_SEND_RESET | I2C_COUNT_FIELD | I2C_LINE_FIELD);
	word |= I2C_STATUS_RESET | ((line - 1U) << I2C_LINE_SHIFT);
	sink_write(device, AMDRDNA_DCN_I2C_CONTROL, 0U, word);

	/* The line's time limit and bus reset length, enabled. */
	word = sink_read(device, AMDRDNA_DCN_I2C_LINE_SETUP, line - 1U);
	word &= ~I2C_LIMIT_FIELD;
	word |= (I2C_LIMIT << I2C_LIMIT_SHIFT) | I2C_RESET_LENGTH | I2C_ENABLE;
	sink_write(device, AMDRDNA_DCN_I2C_LINE_SETUP, line - 1U, word);

	/* Software starts queue behind the hardware's. */
	word = sink_read(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U);
	sink_write(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U, word & ~I2C_NO_QUEUED_GO);

	/* Succeeded: the engine is the driver's. */
	return 0;
}

/*
 * Gives the I2C engine back: reset (a soft reset when software still has
 * it), given back through the arbitration (twice when it stays taken),
 * and the line's pad word put back.
 *
 * Procedure referenced: Linux v6.19
 * drivers/gpu/drm/amd/display/dc/dce/dce_i2c_hw.c (release_engine,
 * cntl_stuck_hw_workaround) and display/dc/gpio/hw_gpio.c
 * (dal_hw_gpio_close: the pad's words restored).
 */
static void
i2c_give_back(
	struct amdrdna_device *device,
	unsigned line)
{
	uint32_t word;
	uint32_t status;

	/* The engine's reset; a soft one when software still owns its state. */
	status = sink_read(device, AMDRDNA_DCN_I2C_STATUS, 0U) & I2C_STATE_FIELD;
	word = sink_read(device, AMDRDNA_DCN_I2C_CONTROL, 0U) | I2C_STATUS_RESET;
	if (status == I2C_STATE_BUSY)
		word |= I2C_SOFT_RESET;
	sink_write(device, AMDRDNA_DCN_I2C_CONTROL, 0U, word);

	/* Given back, and again when it stays taken. */
	word = sink_read(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U);
	sink_write(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U, word | I2C_GIVE_BACK);
	word = sink_read(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U);
	if (((word >> I2C_OWNER_SHIFT) & I2C_OWNER_FIELD) == I2C_OWNER_SOFTWARE)
		sink_write(device, AMDRDNA_DCN_I2C_ARBITRATION, 0U, word | I2C_GIVE_BACK);

	/* The pad as it was. */
	sink_write(device, AMDRDNA_DCN_DDC_PAD_MASK, line - 1U, device->sink.pad_word);
}

/* Waits for the I2C transfer to leave the busy state, and reports how it ended. */
static int
i2c_wait(
	struct amdrdna_device *device)
{
	uint32_t status;
	unsigned step;

	/* Polls the status while the engine works. */
	status = 0U;
	for (step = 0U; step < I2C_WAIT_STEPS; step++) {
		status = sink_read(device, AMDRDNA_DCN_I2C_STATUS, 0U);
		if ((status & I2C_STATE_FIELD) != I2C_STATE_BUSY)
			break;
		kern_usleep_range(I2C_WAIT_STEP_US, I2C_WAIT_STEP_US * 2U);
	}

	/* How it ended: still busy, no answer, a timeout, an abort. */
	if ((status & I2C_STATE_FIELD) == I2C_STATE_BUSY)
		return ETIMEDOUT;
	if ((status & I2C_NACK) != 0U)
		return ENXIO;
	if ((status & I2C_TIMED_OUT) != 0U)
		return ETIMEDOUT;
	if ((status & I2C_ABORTED) != 0U)
		return EIO;

	/* Succeeded: the transfer is done. */
	return 0;
}

/* Names a connector kind for the log. */
static const char *
sink_connector_name(
	enum amdrdna_connector_kind kind)
{
	/* The kinds the driver tells apart. */
	switch (kind) {
	case AMDRDNA_CONNECTOR_DP:
		return "DP";
	case AMDRDNA_CONNECTOR_HDMI:
		return "HDMI";
	case AMDRDNA_CONNECTOR_DVI:
		return "DVI";
	default:
		break;
	}

	/* Succeeded: another kind. */
	return "other";
}

/* Reads a display register of the sink's (0 when the display block lacks it). */
static uint32_t
sink_read(
	struct amdrdna_device *device,
	enum amdrdna_dcn_register which,
	unsigned instance)
{
	uint32_t index;
	uint32_t value;

	/* Its index, then the read. */
	index = amdrdna_dcn_index(&device->blocks.blocks[AMDRDNA_BLOCK_DCN], which, instance);
	if (index == 0U)
		return 0U;
	value = amdrdna_read(device, index);

	/* Succeeded: the register's value. */
	return value;
}

/* Writes a display register of the sink's (nothing when the display block lacks it). */
static void
sink_write(
	struct amdrdna_device *device,
	enum amdrdna_dcn_register which,
	unsigned instance,
	uint32_t value)
{
	uint32_t index;

	/* Its index, then the write. */
	index = amdrdna_dcn_index(&device->blocks.blocks[AMDRDNA_BLOCK_DCN], which, instance);
	if (index == 0U)
		return;
	amdrdna_write(device, index, value);
}

/* A register read of the AUX channel's engine. */
static uint32_t
sink_aux_read(
	void *owner,
	enum amdrdna_dcn_register which,
	unsigned instance)
{
	struct amdrdna_device *device;
	uint32_t value;

	/* The device's display register. */
	device = owner;
	value = sink_read(device, which, instance);

	/* Succeeded: its value. */
	return value;
}

/* A register write of the AUX channel's engine. */
static void
sink_aux_write(
	void *owner,
	enum amdrdna_dcn_register which,
	unsigned instance,
	uint32_t value)
{
	struct amdrdna_device *device;

	/* The device's display register. */
	device = owner;
	sink_write(device, which, instance, value);
}

/* A wait of the AUX channel's engine. */
static void
sink_aux_wait(
	void *owner,
	uint32_t microseconds)
{
	UNUSED_PARAMETER(owner);

	/* At least that long. */
	kern_usleep_range(microseconds, microseconds + microseconds / 8U + 1U);
}

/* A register read of the video BIOS's routines. */
static uint32_t
bios_read(
	void *owner,
	uint32_t index)
{
	struct sink_bios *bios;
	uint32_t value;

	/* The device's register. */
	bios = owner;
	value = amdrdna_read(bios->device, index);

	/* Succeeded: its value. */
	return value;
}

/* A register write of the video BIOS's routines. */
static void
bios_write(
	void *owner,
	uint32_t index,
	uint32_t value)
{
	struct sink_bios *bios;

	/* The device's register. */
	bios = owner;
	amdrdna_write(bios->device, index, value);
}

/* A wait of the video BIOS's routines. */
static void
bios_wait(
	void *owner,
	uint32_t microseconds)
{
	UNUSED_PARAMETER(owner);

	/* At least that long. */
	kern_usleep_range(microseconds, microseconds + microseconds / 8U + 1U);
}
