/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kernel's side of a DisplayPort link and stream: the PHY, the pixel
 * clock, the link's training and the stream's enable and disable.
 *
 * The work is split the way the display engine's own driver splits it on
 * this generation: what touches the PHY (the transmitter's enable and
 * disable, the lanes' voltage swing and pre-emphasis) and the pixel clock
 * (the DisplayPort DTO) go through the video BIOS's routines; the
 * DisplayPort logic (the encoder's mode, the lane count, the training
 * pattern, the stream's attributes, M and N, the stream's enable) is
 * written to the registers.  The link's encoder registers belong to the
 * DIG back end, the stream's to the DIG front end.
 *
 * Every public function here expects the caller to hold the display's
 * mode lock; the AUX channel is taken for each DPCD transfer.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/lock.h>
#include <uapi/amdrdna.h>
#include <uapi/errno.h>

#include "drivers/gpu/amdrdna/amdrdna-private.h"
#include "drivers/gpu/amdrdna/amdrdna-sink.h"

/*
 * The video BIOS's routines the link uses: the pixel clock and the
 * transmitter (DIG1TransmitterControl), the transmitter's actions (off,
 * on, and the lanes' voltage swing and pre-emphasis), the encoder mode of
 * DisplayPort, and the PLL number that names the DisplayPort DTO.
 *
 * Values referenced: Linux v7.2 drivers/gpu/drm/amd/include/atomfirmware.h
 * (setpixelclock and dig1transmittercontrol in struct
 * atom_master_list_of_command_functions_v2_1, ATOM_TRANSMITTER_ACTION_DISABLE,
 * ATOM_TRANSMITTER_ACTION_ENABLE, ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH,
 * ATOM_ENCODER_MODE_DP, ATOM_DP_DTO).
 */
#define LINK_CLOCK_ROUTINE		0x0cU
#define LINK_TRANSMITTER_ROUTINE	0x4cU
#define LINK_TRANSMITTER_OFF		0U
#define LINK_TRANSMITTER_ON		1U
#define LINK_TRANSMITTER_LEVELS		11U
#define LINK_MODE_DP			0U
#define LINK_PLL_DTO			11U

/*
 * The fields the link writes in the DIG back end's control (the front ends
 * it takes its stream from, one bit each in bits 14:8; the encoder's
 * mode, bits 18:16, 0 for DisplayPort SST), the front end's control (the
 * start that resets its FIFO, bit 10), the lane configuration (lanes less
 * one), the scrambler control (advance, bit 4; the count of scrambler
 * resets between blanking starts, bits 17:8), the link control (training
 * complete, bit 4), the PHY control (the bypass, bit 16), the PRBS control
 * (enable, bit 0) and the link framing (idle interval, bits 15:0; the
 * VB-ID's disable, bit 24; enhanced framing, bit 28).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DIG0_DIG_BE_CNTL__DIG_FE_SOURCE_SELECT, DIG0_DIG_BE_CNTL__DIG_MODE,
 * DIG0_DIG_FE_CNTL__DIG_START,
 * DP0_DP_CONFIG__DP_UDI_LANES, DP0_DP_DPHY_SCRAM_CNTL__DPHY_SCRAMBLER_ADVANCE,
 * DP0_DP_DPHY_SCRAM_CNTL__DPHY_SCRAMBLER_BS_COUNT,
 * DP0_DP_LINK_CNTL__DP_LINK_TRAINING_COMPLETE, DP0_DP_DPHY_CNTL__DPHY_BYPASS,
 * DP0_DP_DPHY_PRBS_CNTL__DPHY_PRBS_EN,
 * DP0_DP_LINK_FRAMING_CNTL__DP_IDLE_BS_INTERVAL, __DP_VBID_DISABLE,
 * __DP_VID_ENHANCED_FRAME_MODE).
 */
#define LINK_DIG_MODE_FIELD		0x00070000U
#define LINK_FRONT_SOURCE_SHIFT		8U
#define LINK_FRONT_START		0x00000400U
#define LINK_LANES_FIELD		0x00000003U
#define LINK_SCRAMBLER_ADVANCE		0x00000010U
#define LINK_SCRAMBLER_COUNT_FIELD	0x0003ff00U
#define LINK_SCRAMBLER_COUNT_SHIFT	8U
#define LINK_TRAINING_COMPLETE		0x00000010U
#define LINK_PHY_BYPASS			0x00010000U
#define LINK_PRBS_ENABLE		0x00000001U
#define LINK_FRAMING_IDLE_FIELD		0x0000ffffU
#define LINK_FRAMING_VBID_DISABLE	0x01000000U
#define LINK_FRAMING_ENHANCED		0x10000000U

/*
 * The values a link carrying video is left with: an idle pattern every
 * 0x2000 symbols and a scrambler reset count of 0x1ff.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (set_dp_phy_pattern_passthrough_mode).
 */
#define LINK_IDLE_INTERVAL		0x2000U
#define LINK_SCRAMBLER_COUNT		0x1ffU

/*
 * The stream's fields: the video stream control's enable (bit 0), its
 * disable point (bits 9:8, 2 for the next vertical blank) and its status
 * (bit 16); the steering FIFO's reset (bit 0); the video timing's M and N
 * generator (bit 8) and N multiplier (bits 11:10); the pixel format of RGB
 * at 8 bits a component (the component depth 1 in bits 26:24); the MSA's
 * first miscellaneous byte (bits 31:24 of the colorimetry word: 8 bits a
 * component, RGB, the VESA range); and the two bits of the second
 * miscellaneous byte (bits 6 and 7, the VSC colorimetry and the Y-only
 * picture) left clear.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DP0_DP_VID_STREAM_CNTL__DP_VID_STREAM_ENABLE, __DP_VID_STREAM_DIS_DEFER,
 * __DP_VID_STREAM_STATUS, DP0_DP_STEER_FIFO__DP_STEER_FIFO_RESET,
 * DP0_DP_VID_TIMING__DP_VID_M_N_GEN_EN, __DP_VID_N_MUL,
 * DP0_DP_PIXEL_FORMAT__DP_COMPONENT_DEPTH,
 * DP0_DP_MSA_COLORIMETRY__DP_MSA_MISC0) and
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_stream_encoder.c
 * (enc1_stream_encoder_dp_set_stream_attribute: the MISC0 and MISC1 bits).
 */
#define LINK_STREAM_ENABLE		0x00000001U
#define LINK_STREAM_DEFER_FIELD		0x00000300U
#define LINK_STREAM_DEFER_VBLANK	0x00000200U
#define LINK_STREAM_STATUS		0x00010000U
#define LINK_STEER_RESET		0x00000001U
#define LINK_TIMING_GENERATOR		0x00000100U
#define LINK_TIMING_N_MUL_FIELD		0x00000c00U
#define LINK_PIXEL_RGB_8		0x01000000U
#define LINK_MSA_MISC0_RGB_8		0x20000000U
#define LINK_MSA_MISC1_CLEAR		0x000000c0U
#define LINK_VIDEO_N			0x8000U

/*
 * The receiver's DPCD the link reads and writes besides training: its
 * power state (1 is D0, on) and the lane status bytes.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_SET_POWER, DP_SET_POWER_D0, DP_LANE0_1_STATUS).
 */
#define LINK_DPCD_POWER			0x600U
#define LINK_POWER_ON			0x01U
#define LINK_DPCD_STATUS		0x202U
#define LINK_DPCD_IRQ_FIRST		0x200U
#define LINK_DPCD_IRQ_VECTOR		0x201U
#define LINK_IRQ_BYTES			6U
#define LINK_STATUS_BYTES		3U

/*
 * The power side's floor of the PHY clock, which keeps the voltage the
 * link's rate needs: the hard minimum message and the PHY clock's number
 * (the clock in the high 16 bits, MHz in the low 16).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/pm/swsmu/inc/pmfw_if/smu_v11_0_ppsmc.h
 * (PPSMC_MSG_SetHardMinByFreq) and
 * drivers/gpu/drm/amd/pm/swsmu/inc/pmfw_if/smu11_driver_if_navi10.h
 * (PPCLK_PHYCLK); the floor before the rate goes up from
 * drivers/gpu/drm/amd/display/dc/clk_mgr/dcn20/dcn20_clk_mgr.c
 * (dcn2_update_clocks, PP_SMU_NV_PHYCLK).
 */
#define LINK_SMU_FLOOR			0x1cU
#define LINK_SMU_PHY_CLOCK		8U

/*
 * The time limits: the whole of one link's turning on (2 s), the tries at
 * one link setting (2) with the pause between them (10 ms, or 100 ms when
 * the receiver did not answer its AUX channel), the wait a
 * receiver gets after it is woken (1 ms), the steps and limits of the
 * stream's status waits (10 us; 50 ms on, 102 ms off), and the pauses of
 * the stream's start (1 us after the front end's FIFO reset, 10 us of the
 * steering FIFO's reset, 100 us for the logic to prime), and how long a
 * started stream gets to say it runs (polled each 1 ms for 200 ms, more
 * than a frame at 24 Hz).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn20/dcn20_stream_encoder.c
 * (enc2_stream_encoder_dp_unblank), dio/dcn10/dcn10_stream_encoder.c
 * (enc1_stream_encoder_dp_blank, DP_BLANK_MAX_RETRY) and
 * link/protocols/link_dp_training.c (the retries of one link setting).
 */
#define LINK_DEADLINE_US		2000000U
#define LINK_TRIES			2U
#define LINK_RETRY_PAUSE_US		10000U
#define LINK_AUX_PAUSE_US		100000U
#define LINK_WAKE_US			1000U
#define LINK_STEP_US			10U
#define LINK_STREAM_ON_WAIT_US		50000U
#define LINK_STREAM_OFF_WAIT_US		102000U
#define LINK_FRONT_RESET_US		1U
#define LINK_STEER_RESET_US		10U
#define LINK_PRIME_US			100U
#define LINK_STREAM_START_STEP_US	1000U
#define LINK_STREAM_START_WAIT_US	200000U

/*
 * What the training's operations work on: the device, the output's pipe
 * and the link setting being trained (the transmitter's lane levels are
 * sent with the setting's lanes and symbol clock).
 */
struct link_train_owner {
	struct amdrdna_device *device;
	const struct amdrdna_dp_pipe *pipe;
	const struct amdrdna_dp_link_config *config;
};

static int link_train_once(struct amdrdna_device *device, const struct amdrdna_dp_pipe *pipe, const struct amdrdna_dp_caps *caps, const struct amdrdna_dp_link_config *config, uint64_t deadline_us, struct amdrdna_dp_train_result *result);
static void link_forced(uint8_t max_rate, uint8_t max_lanes, uint32_t pixel_khz, struct amdrdna_dp_link_config *config);
static void link_said(const struct amdrdna_dp_link_config *config, const struct amdrdna_dp_train_result *result, unsigned tries, unsigned settings);
static int link_transmitter(struct amdrdna_device *device, const struct amdrdna_dp_pipe *pipe, uint8_t action, uint8_t mode_or_levels, const struct amdrdna_dp_link_config *config);
static void link_pattern_reset(struct amdrdna_device *device, const struct amdrdna_dp_pipe *pipe);
static void link_aux_port(struct amdrdna_device *device, const struct amdrdna_dp_pipe *pipe, struct amdrdna_aux_port *port);
static int link_dpcd_read(struct amdrdna_device *device, const struct amdrdna_dp_pipe *pipe, uint32_t address, uint8_t *bytes, unsigned count);
static int link_dpcd_write(struct amdrdna_device *device, const struct amdrdna_dp_pipe *pipe, uint32_t address, const uint8_t *bytes, unsigned count);
static bool link_wait_stream(struct amdrdna_device *device, const struct amdrdna_dp_pipe *pipe, uint32_t limit_us);
static int train_dpcd_write(void *owner, uint32_t address, const uint8_t *bytes, unsigned count);
static int train_dpcd_read(void *owner, uint32_t address, uint8_t *bytes, unsigned count);
static int train_set_pattern(void *owner, unsigned pattern);
static int train_set_lanes(void *owner, uint8_t lane_set);
static void train_wait(void *owner, uint32_t microseconds);
static uint64_t train_now_us(void *owner);
static uint32_t link_read(void *owner, enum amdrdna_dcn_register which, unsigned instance);
static void link_write(void *owner, enum amdrdna_dcn_register which, unsigned instance, uint32_t value);
static void link_aux_wait(void *owner, uint32_t microseconds);

/*
 * Finds the parts of the firmware's DisplayPort output: the DIG back and
 * front ends, the PHY, the AUX channel, the hot-plug line, the connector's
 * and the encoder's object identifiers and the timing generator.
 *
 * Returns 0; ENOENT before stage A10 read the output's path; ENOTSUP for
 * an output that is not DisplayPort SST or whose receiver was not read.
 */
int
amdrdna_dp_pipe_of(
	struct amdrdna_device *device,
	struct amdrdna_dp_pipe *pipe)
{
	const struct amdrdna_sink *sink;

	/* Stage A10's path of a lit output. */
	sink = amdrdna_sink_ready(device);
	if (sink == NULL || !device->gop.has_output)
		return ENOENT;

	/* A DisplayPort SST output whose receiver was read. */
	if (device->gop.output_kind != AMDRDNA_OUTPUT_DP)
		return ENOTSUP;
	if (!sink->dpcd_read || sink->ddc_line == 0U)
		return ENOTSUP;

	/* The parts. */
	pipe->back = device->gop.output;
	pipe->front = device->gop.output_front;
	pipe->phy = sink->connector.transmitter;
	pipe->aux = sink->ddc_line - 1U;
	pipe->hotplug = device->gop.output_hotplug;
	pipe->connector_id = (uint8_t)(sink->connector.connector_object & 255U);
	pipe->encoder_object = (uint8_t)(sink->connector.encoder_object & 255U);
	pipe->timing = device->gop.timing;

	/* Succeeded: the output's parts are known. */
	return 0;
}

/*
 * Sets the pixel clock of the output's timing generator on the DisplayPort
 * DTO by the video BIOS's pixel clock routine, then reads the DTO back and
 * checks it is on and runs at the clock asked for.
 *
 * Returns 0; the routine's error; or EIO when the DTO does not run at the
 * clock.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dce/dce_clock_source.c
 * (dcn20_program_pix_clk, dce112_program_pix_clk: a DisplayPort signal's
 * clock source is the DP DTO) and display/dc/bios/command_table2.c
 * (set_pixel_clock_v7).
 */
int
amdrdna_dp_pixel_clock(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	uint32_t pixel_khz)
{
	struct amdrdna_pixel_clock_command clock;
	uint32_t words[AMDRDNA_COMMAND_WORDS];
	uint32_t steps;
	uint32_t phase;
	uint32_t modulo;
	uint32_t rate_word;
	bool good;
	int error;

	/* The clock on the DTO, for this timing generator, the encoder and DisplayPort. */
	kern_memset(&clock, 0, sizeof(clock));
	clock.pixel_100hz = pixel_khz * 10U;
	clock.pll = LINK_PLL_DTO;
	clock.encoder_object = pipe->encoder_object;
	clock.mode = LINK_MODE_DP;
	clock.generator = (uint8_t)pipe->timing;
	amdrdna_command_pixel_clock(words, &clock);
	error = amdrdna_bios_run(device, LINK_CLOCK_ROUTINE, words, AMDRDNA_COMMAND_WORDS, &steps);
	if (error != 0) {
		amdrdna_mark("dp clock fail: the pixel clock routine failed (%d)", error);
		return error;
	}

	/* The DTO as the routine left it. */
	phase = link_read(device, AMDRDNA_DCN_DP_CLOCK_PHASE, pipe->timing);
	modulo = link_read(device, AMDRDNA_DCN_DP_CLOCK_MODULO, pipe->timing);
	rate_word = link_read(device, AMDRDNA_DCN_PIXEL_RATE_CONTROL, pipe->timing);
	good = amdrdna_dp_dto_ok(phase, modulo, rate_word, pixel_khz);
	if (!good) {
		amdrdna_mark("dp clock fail phase=%u modulo=%u rate=0x%08x pclk=%ukHz",
		    (unsigned)phase,
		    (unsigned)modulo,
		    (unsigned)rate_word,
		    (unsigned)pixel_khz);
		return EIO;
	}

	/* Succeeded: the timing generator runs at the clock. */
	return 0;
}

/*
 * Stops the video stream at the next vertical blank (when it runs) and
 * resets the steering FIFO, so the encoder ignores the timing generator.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_stream_encoder.c
 * (enc1_stream_encoder_dp_blank).
 */
void
amdrdna_dp_stream_off(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe)
{
	uint32_t word;
	bool stopped;

	/* A stream that does not run is left alone. */
	word = link_read(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front);
	if ((word & LINK_STREAM_ENABLE) == 0U)
		return;

	/* The stream stops at the start of the next vertical blank. */
	word &= ~LINK_STREAM_DEFER_FIELD;
	word |= LINK_STREAM_DEFER_VBLANK;
	link_write(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front, word);
	word &= ~LINK_STREAM_ENABLE;
	link_write(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front, word);
	stopped = link_wait_stream(device, pipe, LINK_STREAM_OFF_WAIT_US);
	if (!stopped)
		amdrdna_mark("dp stream note: the stream's status stayed on");

	/*
	 * The encoder ignores the timing generator from now on.  The reset
	 * comes after the status went off: before it the status sticks on.
	 */
	word = link_read(device, AMDRDNA_DCN_DP_STEER, pipe->front);
	link_write(device, AMDRDNA_DCN_DP_STEER, pipe->front, word | LINK_STEER_RESET);
}

/*
 * Starts the video stream of a timing on a trained link: the encoder's
 * mode, the pixel format and the main stream attributes (MSA), M and N
 * with their generator, the FIFOs' resets, then the stream's enable, which
 * the encoder takes at the start of the next frame.
 *
 * Returns 0; EIO when the stream's status did not go off before the start
 * or did not come on after it.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_stream_encoder.c
 * (enc1_stream_encoder_dp_set_stream_attribute),
 * dio/dcn20/dcn20_stream_encoder.c (enc2_stream_encoder_dp_unblank) and
 * link/link_dpms.c (link_set_dpms_on: the encoder's mode written again
 * before the stream) and dio/dcn10/dcn10_link_encoder.c
 * (dcn10_link_encoder_connect_dig_be_to_fe).
 */
int
amdrdna_dp_stream_on(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	const struct amdrdna_timing *timing,
	struct amdrdna_dp_link *link)
{
	uint32_t msa[4];
	uint32_t word;
	uint32_t m_value;
	uint32_t waited;
	uint32_t back_word;
	uint32_t front_word;
	bool stopped;

	/*
	 * The back end in DisplayPort SST mode, joined to the front end: the
	 * transmitter routine's disable leaves the join cleared, and without
	 * it the front end gets no symbol clock and sends nothing.
	 */
	word = link_read(device, AMDRDNA_DCN_ENCODER_BACK_CONTROL, pipe->back);
	word &= ~LINK_DIG_MODE_FIELD;
	word |= (1U << pipe->front) << LINK_FRONT_SOURCE_SHIFT;
	link_write(device, AMDRDNA_DCN_ENCODER_BACK_CONTROL, pipe->back, word);

	/* RGB at 8 bits a component, said again in the MSA's miscellaneous bytes. */
	link_write(device, AMDRDNA_DCN_DP_PIXEL_FORMAT, pipe->front, LINK_PIXEL_RGB_8);
	link_write(device, AMDRDNA_DCN_DP_MSA_COLORS, pipe->front, LINK_MSA_MISC0_RGB_8);
	word = link_read(device, AMDRDNA_DCN_DP_MSA_MISC, pipe->front);
	link_write(device, AMDRDNA_DCN_DP_MSA_MISC, pipe->front, word & ~LINK_MSA_MISC1_CLEAR);

	/* The timing as the MSA tells it to the receiver. */
	amdrdna_dp_msa_words(timing, msa);
	link_write(device, AMDRDNA_DCN_DP_MSA_1, pipe->front, msa[0]);
	link_write(device, AMDRDNA_DCN_DP_MSA_2, pipe->front, msa[1]);
	link_write(device, AMDRDNA_DCN_DP_MSA_3, pipe->front, msa[2]);
	link_write(device, AMDRDNA_DCN_DP_MSA_4, pipe->front, msa[3]);

	/*
	 * M over N is the pixel clock over the link's symbol clock.  The
	 * generator measures it, but needs a whole N of symbols to start, so a
	 * first M and N are written with the generator off.
	 */
	m_value = amdrdna_dp_vid_m(timing->pixel_khz, link->rate);
	word = link_read(device, AMDRDNA_DCN_DP_VIDEO_TIMING, pipe->front);
	link_write(device, AMDRDNA_DCN_DP_VIDEO_TIMING, pipe->front, word & ~LINK_TIMING_GENERATOR);
	link_write(device, AMDRDNA_DCN_DP_VIDEO_N, pipe->front, LINK_VIDEO_N);
	link_write(device, AMDRDNA_DCN_DP_VIDEO_M, pipe->front, m_value);
	word &= ~LINK_TIMING_N_MUL_FIELD;
	link_write(device, AMDRDNA_DCN_DP_VIDEO_TIMING, pipe->front, word | LINK_TIMING_GENERATOR);

	/* The stream off, as the FIFO resets need. */
	word = link_read(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front);
	link_write(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front, word & ~LINK_STREAM_ENABLE);
	stopped = link_wait_stream(device, pipe, LINK_STREAM_ON_WAIT_US);
	if (!stopped) {
		amdrdna_mark("dp stream fail: the stream's status stayed on before the start");
		__atomic_store_n(&link->busy, false, __ATOMIC_RELEASE);
		return EIO;
	}

	/* The front end's FIFO reset and released. */
	word = link_read(device, AMDRDNA_DCN_ENCODER_FRONT_CONTROL, pipe->front);
	link_write(device, AMDRDNA_DCN_ENCODER_FRONT_CONTROL, pipe->front, word | LINK_FRONT_START);
	kern_usleep_range(LINK_FRONT_RESET_US, LINK_FRONT_RESET_US + LINK_STEP_US);
	link_write(device, AMDRDNA_DCN_ENCODER_FRONT_CONTROL, pipe->front, word & ~LINK_FRONT_START);

	/* The steering FIFO reset and released: the encoder follows the timing generator again; the logic primes. */
	word = link_read(device, AMDRDNA_DCN_DP_STEER, pipe->front);
	link_write(device, AMDRDNA_DCN_DP_STEER, pipe->front, word | LINK_STEER_RESET);
	kern_usleep_range(LINK_STEER_RESET_US, LINK_STEER_RESET_US + LINK_STEP_US);
	link_write(device, AMDRDNA_DCN_DP_STEER, pipe->front, word & ~LINK_STEER_RESET);
	kern_usleep_range(LINK_PRIME_US, LINK_PRIME_US + LINK_STEP_US);

	/* The stream on: video from the start of the next frame. */
	word = link_read(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front);
	link_write(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front, word | LINK_STREAM_ENABLE);

	/* The stream's status says it runs from the next frame; one that never starts sends the receiver nothing. */
	for (waited = 0U; waited < LINK_STREAM_START_WAIT_US; waited += LINK_STREAM_START_STEP_US) {
		word = link_read(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front);
		if ((word & LINK_STREAM_STATUS) != 0U)
			break;
		kern_usleep_range(LINK_STREAM_START_STEP_US, LINK_STREAM_START_STEP_US * 2U);
	}

	/* A stream that never started is reported with the registers that say why. */
	if ((word & LINK_STREAM_STATUS) == 0U) {
		back_word = link_read(device, AMDRDNA_DCN_ENCODER_BACK_CONTROL, pipe->back);
		front_word = link_read(device, AMDRDNA_DCN_ENCODER_FRONT_CONTROL, pipe->front);
		amdrdna_mark("dp stream fail: the stream did not start (control 0x%08x, back end 0x%08x, front end 0x%08x)",
		    (unsigned)word,
		    (unsigned)back_word,
		    (unsigned)front_word);
		__atomic_store_n(&link->busy, false, __ATOMIC_RELEASE);
		return EIO;
	}

	/* The stream runs: the receiver's requests for a look at the link are its own again. */
	__atomic_store_n(&link->busy, false, __ATOMIC_RELEASE);

	/* Succeeded: the stream runs. */
	return 0;
}

/*
 * Turns the link off: the transmitter off by the video BIOS's routine,
 * the training pattern and the training's completion cleared.  The
 * receiver stays powered (D0): an active converter may stop its own output
 * when it is told to sleep.
 *
 * Returns 0, or the routine's error (the link counts as off either way).
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (dcn10_link_encoder_disable_output, link_encoder_disable).
 */
int
amdrdna_dp_link_off(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	struct amdrdna_dp_link *link)
{
	int error;

	/* The transmitter off, then the encoder's training state cleared. */
	error = link_transmitter(device, pipe, LINK_TRANSMITTER_OFF, LINK_MODE_DP, NULL);
	link_pattern_reset(device, pipe);

	/* The link is no longer trained, whatever the routine said. */
	link->good = false;
	link->from_firmware = false;
	if (error != 0)
		return error;

	/* Succeeded: the link is off. */
	return 0;
}

/*
 * Reads what a receiver's request for attention carries: the sink count,
 * the request vector and the lane status (DPCD 0x200 to 0x205), and gives
 * the vector's bits back to the receiver (written to 0x201) so it can raise
 * them again.
 *
 * Returns 0, or the AUX transfer's error (irq is then not filled).
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/protocols/link_dp_irq_handler.c
 * (dc_link_dp_handle_link_loss, dp_read_hpd_rx_irq_data,
 * dp_handle_hpd_rx_irq: the request vector read with the status and
 * cleared by writing its bits back).
 */
int
amdrdna_dp_irq_read(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	struct amdrdna_dp_irq *irq)
{
	uint8_t bytes[LINK_IRQ_BYTES];
	uint8_t vector;
	int error;

	/* The six bytes in one transfer. */
	error = link_dpcd_read(device, pipe, LINK_DPCD_IRQ_FIRST, bytes, LINK_IRQ_BYTES);
	if (error != 0)
		return error;

	/* The bits the receiver raised are given back to it. */
	vector = bytes[1];
	if (vector != 0U) {
		error = link_dpcd_write(device, pipe, LINK_DPCD_IRQ_VECTOR, &vector, 1U);
		if (error != 0)
			return error;
	}

	/* What the request carries. */
	irq->sink_count = amdrdna_dp_sink_count(bytes[0]);
	irq->vector = vector;
	irq->status[0] = bytes[2];
	irq->status[1] = bytes[3];
	irq->status[2] = bytes[4];

	/* Succeeded: the request is read. */
	return 0;
}

/*
 * Turns the link on for a pixel clock and trains it: the slowest link
 * setting the receiver and the source can run that carries the clock (or
 * the one the boot line names, when it carries it), then the settings the
 * fallback rules give, each tried twice, within 2 s in all.
 *
 * Returns 0 with link holding the trained setting; ENOENT without a read
 * receiver; ERANGE when no setting carries the clock; EIO when no setting
 * trained; or the error of an AUX transfer or a video BIOS routine (the
 * link is left off; an AUX timeout is first tried once more).
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/link_dpms.c (link_set_dpms_on,
 * enable_link_dp), link/protocols/link_dp_phy.c (dp_enable_link_phy),
 * dio/dcn10/dcn10_link_encoder.c (dcn10_link_encoder_enable_dp_output,
 * enc1_configure_encoder) and link/protocols/link_dp_capability.c
 * (decide_fallback_link_setting).
 */
int
amdrdna_dp_link_on(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	uint32_t pixel_khz,
	struct amdrdna_dp_link *link)
{
	const struct amdrdna_sink *sink;
	struct amdrdna_dp_link_config config;
	struct amdrdna_dp_train_result result;
	uint64_t deadline_us;
	uint64_t now_us;
	uint8_t max_rate;
	uint8_t max_lanes;
	uint8_t limit_rate;
	unsigned tries;
	unsigned settings;
	bool chosen;
	bool lower;
	int error;

	/* The receiver's capabilities, bounded by what the source drives. */
	sink = amdrdna_sink_ready(device);
	if (sink == NULL)
		return ENOENT;
	max_rate = sink->dp.max_rate;
	if (max_rate > AMDRDNA_DP_SOURCE_RATE)
		max_rate = AMDRDNA_DP_SOURCE_RATE;
	max_lanes = sink->dp.max_lanes;
	if (max_lanes > AMDRDNA_DP_SOURCE_LANES)
		max_lanes = AMDRDNA_DP_SOURCE_LANES;

	/* The rate the fallback returns to: the receiver's and the source's, which the equalization failures lower. */
	limit_rate = max_rate;

	/* The first setting: the slowest that carries the clock, or the boot line's. */
	chosen = amdrdna_dp_link_choose(max_rate, max_lanes, pixel_khz, &config);
	if (!chosen) {
		amdrdna_mark("dp link fail: no link up to rate 0x%02x x%u carries %ukHz", (unsigned)max_rate, (unsigned)max_lanes,
		    (unsigned)pixel_khz);
		return ERANGE;
	}

	/* A setting the boot line names replaces the chosen one. */
	link_forced(max_rate, max_lanes, pixel_khz, &config);

	/* The whole turning on has a deadline; the link is not good until a setting trains. */
	deadline_us = amdrdna_display_now_us() + LINK_DEADLINE_US;
	link->good = false;
	link->from_firmware = false;

	/* The receiver's requests for a look at the link are ignored until the stream runs (they answer the training and the turning off). */
	__atomic_store_n(&link->busy, true, __ATOMIC_RELEASE);

	/* Each setting in turn, twice at most, until one trains. */
	settings = 0U;
	kern_memset(&result, 0, sizeof(result));
	for (;;) {
		settings++;
		for (tries = 1U; tries <= LINK_TRIES; tries++) {
			error = link_train_once(device, pipe, &sink->dp, &config, deadline_us, &result);
			if (error != 0) {
				(void)link_transmitter(device, pipe, LINK_TRANSMITTER_OFF, LINK_MODE_DP, NULL);
				link_pattern_reset(device, pipe);

				/* A receiver that did not answer (a converter busy with its own output) gets the second try after a pause. */
				if (error == ETIMEDOUT && tries < LINK_TRIES) {
					amdrdna_mark("dp link note: rate=0x%02x lanes=%u, the receiver did not answer; trying again",
					    (unsigned)config.rate, (unsigned)config.lanes);
					kern_usleep_range(LINK_AUX_PAUSE_US, LINK_AUX_PAUSE_US + LINK_STEP_US);
					continue;
				}

				/* Any other failure, or a second silence, ends the turning on. */
				amdrdna_mark("dp link fail: rate=0x%02x lanes=%u, a step failed (%d)", (unsigned)config.rate,
				    (unsigned)config.lanes, error);
				__atomic_store_n(&link->busy, false, __ATOMIC_RELEASE);
				return error;
			}

			/* A trained link: kept and said. */
			if (result.ok) {
				link->rate = config.rate;
				link->lanes = config.lanes;
				link->lane_set = result.lane_set;
				link->enhanced = sink->dp.enhanced_frame;
				link->good = true;
				link->trainings++;
				amdrdna_dp_link_remember(link);
				link_said(&config, &result, tries, settings);
				return 0;
			}

			/* A failed training: said, the link off, a pause before the next try. */
			link_said(&config, &result, tries, settings);
			(void)link_transmitter(device, pipe, LINK_TRANSMITTER_OFF, LINK_MODE_DP, NULL);
			link_pattern_reset(device, pipe);

			/* Gives up the tries when the time is spent, and otherwise pauses before the next one. */
			now_us = amdrdna_display_now_us();
			if (now_us > deadline_us)
				break;
			kern_usleep_range(LINK_RETRY_PAUSE_US, LINK_RETRY_PAUSE_US + LINK_STEP_US);
		}

		/* The next lower setting, while time is left and it still carries the clock. */
		now_us = amdrdna_display_now_us();
		if (now_us > deadline_us)
			break;
		lower = amdrdna_dp_link_next(result.failure, &limit_rate, max_lanes, pixel_khz, &config);
		if (!lower)
			break;
	}

	/* No setting trained. */
	amdrdna_mark("dp link fail: no setting trained for %ukHz (%u settings)", (unsigned)pixel_khz, settings);
	__atomic_store_n(&link->busy, false, __ATOMIC_RELEASE);
	return EIO;
}

/*
 * Reads the receiver's lane status and says in link whether every lane
 * the link uses is still locked and aligned.
 *
 * Returns 0, or the AUX transfer's error (link is then not good).
 */
int
amdrdna_dp_link_check(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	struct amdrdna_dp_link *link)
{
	uint8_t status[LINK_STATUS_BYTES];
	bool good;
	int error;

	/* The three status bytes. */
	error = link_dpcd_read(device, pipe, LINK_DPCD_STATUS, status, LINK_STATUS_BYTES);
	if (error != 0) {
		link->good = false;
		return error;
	}

	/* Every lane used: clock recovered, equalized, symbol-locked, and the lanes aligned. */
	good = amdrdna_dp_lanes_good(status, link->lanes, true);
	link->good = good;
	amdrdna_dp_link_remember(link);

	/* Succeeded: link says how it was found. */
	return 0;
}

/*
 * Turns the transmitter on at one link setting and trains it once: the
 * PHY clock's voltage floor, the receiver woken, the encoder set up for
 * the lanes, the transmitter on, then the training.
 */
static int
link_train_once(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	const struct amdrdna_dp_caps *caps,
	const struct amdrdna_dp_link_config *config,
	uint64_t deadline_us,
	struct amdrdna_dp_train_result *result)
{
	struct link_train_owner owner;
	struct amdrdna_dp_train_ops ops;
	uint32_t phy_mhz;
	uint32_t word;
	uint8_t power;
	int floor_error;
	int error;

	/* The PHY clock's voltage for the rate; a refusal is only said (the link may still train). */
	phy_mhz = (uint32_t)config->rate * 27U;
	floor_error = amdrdna_smu_message(device, LINK_SMU_FLOOR, (LINK_SMU_PHY_CLOCK << 16) | phy_mhz, NULL);
	if (floor_error != 0)
		amdrdna_mark("dp link note: the PHY clock's floor of %uMHz was refused (%d)", (unsigned)phy_mhz, floor_error);

	/* The receiver awake (some converters need a moment after the wake). */
	error = link_dpcd_read(device, pipe, LINK_DPCD_POWER, &power, 1U);
	if (error != 0)
		return error;

	/* Wakes a receiver that is not in D0. */
	if (power != LINK_POWER_ON) {
		power = LINK_POWER_ON;
		error = link_dpcd_write(device, pipe, LINK_DPCD_POWER, &power, 1U);
		if (error != 0)
			return error;
		kern_usleep_range(LINK_WAKE_US, LINK_WAKE_US + LINK_STEP_US);
	}

	/* The back end in DisplayPort SST mode, the lanes, the scrambler's advance. */
	word = link_read(device, AMDRDNA_DCN_ENCODER_BACK_CONTROL, pipe->back);
	link_write(device, AMDRDNA_DCN_ENCODER_BACK_CONTROL, pipe->back, word & ~LINK_DIG_MODE_FIELD);
	word = link_read(device, AMDRDNA_DCN_DP_LANES, pipe->back);
	word &= ~LINK_LANES_FIELD;
	link_write(device, AMDRDNA_DCN_DP_LANES, pipe->back, word | (uint32_t)(config->lanes - 1U));
	word = link_read(device, AMDRDNA_DCN_DP_SCRAMBLER, pipe->back);
	link_write(device, AMDRDNA_DCN_DP_SCRAMBLER, pipe->back, word | LINK_SCRAMBLER_ADVANCE);

	/* The transmitter on at the rate and the lanes. */
	error = link_transmitter(device, pipe, LINK_TRANSMITTER_ON, LINK_MODE_DP, config);
	if (error != 0)
		return error;

	/* The training, with the DPCD, the transmitter and the time as its operations. */
	owner.device = device;
	owner.pipe = pipe;
	owner.config = config;
	ops.owner = &owner;
	ops.dpcd_write = train_dpcd_write;
	ops.dpcd_read = train_dpcd_read;
	ops.set_pattern = train_set_pattern;
	ops.set_lanes = train_set_lanes;
	ops.wait = train_wait;
	ops.now_us = train_now_us;
	ops.deadline_us = deadline_us;
	error = amdrdna_dp_train(&ops, caps, config, result);
	if (error != 0)
		return error;

	/* Succeeded: the training ran to its end (result says how). */
	return 0;
}

/*
 * Replaces the chosen link setting with the one the boot line names
 * (amdrdna.disp.dp.link=<the rate code times 256 plus the lanes, in
 * decimal>: 5124 is 5.4 Gbit/s on four lanes; a diagnostic of the link's
 * rates), when the receiver and the source run it and it carries the
 * clock.
 */
static void
link_forced(
	uint8_t max_rate,
	uint8_t max_lanes,
	uint32_t pixel_khz,
	struct amdrdna_dp_link_config *config)
{
	uint32_t asked;
	uint8_t rate;
	uint8_t lanes;
	uint64_t carried_kbps;

	/* The boot word: none is the usual case. */
	asked = amdrdna_parameter_number("amdrdna.disp.dp.link", 0U);
	if (asked == 0U)
		return;
	rate = (uint8_t)((asked >> 8) & 255U);
	lanes = (uint8_t)(asked & 255U);

	/* A rate the link knows, within what both ends run. */
	if (rate != AMDRDNA_DP_RATE_RBR &&
	    rate != AMDRDNA_DP_RATE_HBR &&
	    rate != AMDRDNA_DP_RATE_HBR2)
		return;
	if (rate > max_rate)
		return;
	if (lanes != 1U && lanes != 2U && lanes != 4U)
		return;
	if (lanes > max_lanes)
		return;

	/* A setting that carries the clock. */
	carried_kbps = amdrdna_dp_link_kbps(rate, lanes);
	if (carried_kbps < (uint64_t)pixel_khz * 24U)
		return;

	/* The boot line's setting. */
	config->rate = rate;
	config->lanes = lanes;
}

/* Says how one training of a link setting ended. */
static void
link_said(
	const struct amdrdna_dp_link_config *config,
	const struct amdrdna_dp_train_result *result,
	unsigned tries,
	unsigned settings)
{
	/* A trained link. */
	if (result->ok) {
		amdrdna_mark("dp link on rate=0x%02x lanes=%u pattern=%u cr=%u eq=%u set=0x%02x tries=%u settings=%u status=%02x %02x %02x ok",
		    (unsigned)config->rate,
		    (unsigned)config->lanes,
		    (unsigned)result->pattern,
		    (unsigned)result->cr_loops,
		    (unsigned)result->eq_loops,
		    (unsigned)result->lane_set,
		    tries,
		    settings,
		    (unsigned)result->status[0],
		    (unsigned)result->status[1],
		    (unsigned)result->status[2]);
		return;
	}

	/* A failed training, with the phase that failed and the last status. */
	amdrdna_mark("dp link note: rate=0x%02x lanes=%u %s failed cr=%u eq=%u set=0x%02x status=%02x %02x %02x %02x %02x %02x",
	    (unsigned)config->rate,
	    (unsigned)config->lanes,
	    amdrdna_dp_failure_name(result->failure),
	    (unsigned)result->cr_loops,
	    (unsigned)result->eq_loops,
	    (unsigned)result->lane_set,
	    (unsigned)result->status[0],
	    (unsigned)result->status[1],
	    (unsigned)result->status[2],
	    (unsigned)result->status[3],
	    (unsigned)result->status[4],
	    (unsigned)result->status[5]);
}

/*
 * Runs the transmitter routine: off (the connector named), on at a link
 * setting, or the lanes' levels at a link setting (the lane setting in the
 * mode's place).  The front end is not named: it is joined to the back end
 * in the back end's control, which the firmware's output already has.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/bios/command_table2.c
 * (transmitter_control_v1_6) and
 * display/dc/bios/dce112/command_table_helper2_dce112.c
 * (dig_encoder_sel_to_atom: no front end after DCE 8).
 */
static int
link_transmitter(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	uint8_t action,
	uint8_t mode_or_levels,
	const struct amdrdna_dp_link_config *config)
{
	struct amdrdna_transmitter_command transmitter;
	uint32_t words[AMDRDNA_COMMAND_WORDS];
	uint32_t steps;
	int error;

	/* The PHY, the action and the hot-plug line; the link setting when one is given. */
	kern_memset(&transmitter, 0, sizeof(transmitter));
	transmitter.phy = (uint8_t)pipe->phy;
	transmitter.action = action;
	transmitter.mode = mode_or_levels;
	transmitter.hotplug = (uint8_t)(pipe->hotplug + 1U);
	transmitter.connector_id = pipe->connector_id;
	if (config != NULL) {
		transmitter.lanes = config->lanes;
		transmitter.symbol_10khz = (uint32_t)config->rate * 2700U;
	}

	/* Runs the routine with the command's words. */
	amdrdna_command_transmitter(words, &transmitter);
	error = amdrdna_bios_run(device, LINK_TRANSMITTER_ROUTINE, words, AMDRDNA_COMMAND_WORDS, &steps);
	if (error != 0) {
		amdrdna_mark("dp link note: the transmitter routine (action %u) failed (%d)", (unsigned)action, error);
		return error;
	}

	/* Succeeded: the routine ran. */
	return 0;
}

/*
 * Clears the encoder's training state after the link went off: no
 * training pattern, training not complete.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (link_encoder_disable).
 */
static void
link_pattern_reset(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe)
{
	uint32_t word;

	/* Pattern 0 (the first), and the completion cleared. */
	link_write(device, AMDRDNA_DCN_DP_PATTERN, pipe->back, 0U);
	word = link_read(device, AMDRDNA_DCN_DP_LINK_CONTROL, pipe->back);
	link_write(device, AMDRDNA_DCN_DP_LINK_CONTROL, pipe->back, word & ~LINK_TRAINING_COMPLETE);
}

/* Fills in the output's AUX channel: the channel's own pad, watching the output's hot-plug line. */
static void
link_aux_port(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	struct amdrdna_aux_port *port)
{
	/* The register access, and the channel and pad of the output. */
	port->owner = device;
	port->read = link_read;
	port->write = link_write;
	port->wait = link_aux_wait;
	port->channel = pipe->aux;
	port->pad_line = pipe->aux;
	port->hotplug = pipe->hotplug;
}

/* Reads bytes of the receiver's DPCD with the AUX channel held. */
static int
link_dpcd_read(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	uint32_t address,
	uint8_t *bytes,
	unsigned count)
{
	struct amdrdna_aux_port port;
	struct amdrdna_aux_counts counts;
	int error;

	/* The read, with the channel held for it. */
	link_aux_port(device, pipe, &port);
	kern_memset(&counts, 0, sizeof(counts));
	mutex_lock(&device->display.aux_lock);
	error = amdrdna_aux_native_read(&port, address, bytes, count, &counts);
	mutex_unlock(&device->display.aux_lock);

	/* Reports a failed read. */
	if (error != 0)
		return error;

	/* Succeeded: the bytes are read. */
	return 0;
}

/* Writes bytes of the receiver's DPCD with the AUX channel held. */
static int
link_dpcd_write(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	uint32_t address,
	const uint8_t *bytes,
	unsigned count)
{
	struct amdrdna_aux_port port;
	struct amdrdna_aux_counts counts;
	int error;

	/* The write, with the channel held for it. */
	link_aux_port(device, pipe, &port);
	kern_memset(&counts, 0, sizeof(counts));
	mutex_lock(&device->display.aux_lock);
	error = amdrdna_aux_native_write(&port, address, bytes, count, &counts);
	mutex_unlock(&device->display.aux_lock);

	/* Reports a failed write. */
	if (error != 0)
		return error;

	/* Succeeded: the bytes are written. */
	return 0;
}

/* Waits for the video stream's status to go off; false when it did not within the limit. */
static bool
link_wait_stream(
	struct amdrdna_device *device,
	const struct amdrdna_dp_pipe *pipe,
	uint32_t limit_us)
{
	uint32_t word;
	uint32_t waited;

	/* The status, polled every 10 us. */
	for (waited = 0U; waited <= limit_us; waited += LINK_STEP_US) {
		word = link_read(device, AMDRDNA_DCN_DP_STREAM_CONTROL, pipe->front);
		if ((word & LINK_STREAM_STATUS) == 0U)
			return true;
		kern_usleep_range(LINK_STEP_US, LINK_STEP_US * 2U);
	}

	/* The status stayed on past the limit. */
	return false;
}

/* The training's DPCD write: through the output's AUX channel, held for the transfer. */
static int
train_dpcd_write(
	void *owner,
	uint32_t address,
	const uint8_t *bytes,
	unsigned count)
{
	struct link_train_owner *train;
	int error;

	/* The write on the output's channel. */
	train = owner;
	error = link_dpcd_write(train->device, train->pipe, address, bytes, count);
	if (error != 0)
		return error;

	/* Succeeded: written. */
	return 0;
}

/* The training's DPCD read: through the output's AUX channel, held for the transfer. */
static int
train_dpcd_read(
	void *owner,
	uint32_t address,
	uint8_t *bytes,
	unsigned count)
{
	struct link_train_owner *train;
	int error;

	/* The read on the output's channel. */
	train = owner;
	error = link_dpcd_read(train->device, train->pipe, address, bytes, count);
	if (error != 0)
		return error;

	/* Succeeded: read. */
	return 0;
}

/*
 * The training's pattern on the transmitter: a training pattern (1 to 4)
 * with training not complete, the PHY's bypass and PRBS off; or video (0):
 * the link's framing and scrambler as a link carrying video has them, and
 * training complete.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (dcn10_link_encoder_set_dp_phy_pattern_training_pattern,
 * set_dp_phy_pattern_passthrough_mode).
 */
static int
train_set_pattern(
	void *owner,
	unsigned pattern)
{
	struct link_train_owner *train;
	struct amdrdna_device *device;
	unsigned back;
	uint32_t word;

	/* The back end the link's registers belong to. */
	train = owner;
	device = train->device;
	back = train->pipe->back;

	/* A training pattern: the pattern (0 is the first), training not complete, the bypass and PRBS off. */
	if (pattern != 0U) {
		link_write(device, AMDRDNA_DCN_DP_PATTERN, back, (uint32_t)(pattern - 1U));
		word = link_read(device, AMDRDNA_DCN_DP_LINK_CONTROL, back);
		link_write(device, AMDRDNA_DCN_DP_LINK_CONTROL, back, word & ~LINK_TRAINING_COMPLETE);
		word = link_read(device, AMDRDNA_DCN_DP_PHY_CONTROL, back);
		link_write(device, AMDRDNA_DCN_DP_PHY_CONTROL, back, word & ~LINK_PHY_BYPASS);
		word = link_read(device, AMDRDNA_DCN_DP_PRBS, back);
		link_write(device, AMDRDNA_DCN_DP_PRBS, back, word & ~LINK_PRBS_ENABLE);
		return 0;
	}

	/* Video: the idle interval, the VB-ID on, enhanced framing, the scrambler's reset count. */
	word = link_read(device, AMDRDNA_DCN_DP_FRAMING, back);
	word &= ~(LINK_FRAMING_IDLE_FIELD | LINK_FRAMING_VBID_DISABLE);
	word |= LINK_IDLE_INTERVAL | LINK_FRAMING_ENHANCED;
	link_write(device, AMDRDNA_DCN_DP_FRAMING, back, word);
	word = link_read(device, AMDRDNA_DCN_DP_SCRAMBLER, back);
	word &= ~LINK_SCRAMBLER_COUNT_FIELD;
	link_write(device, AMDRDNA_DCN_DP_SCRAMBLER, back, word | (LINK_SCRAMBLER_COUNT << LINK_SCRAMBLER_COUNT_SHIFT));

	/* Training complete, the bypass and PRBS off. */
	word = link_read(device, AMDRDNA_DCN_DP_LINK_CONTROL, back);
	link_write(device, AMDRDNA_DCN_DP_LINK_CONTROL, back, word | LINK_TRAINING_COMPLETE);
	word = link_read(device, AMDRDNA_DCN_DP_PHY_CONTROL, back);
	link_write(device, AMDRDNA_DCN_DP_PHY_CONTROL, back, word & ~LINK_PHY_BYPASS);
	word = link_read(device, AMDRDNA_DCN_DP_PRBS, back);
	link_write(device, AMDRDNA_DCN_DP_PRBS, back, word & ~LINK_PRBS_ENABLE);

	/* Succeeded: the transmitter sends what was asked. */
	return 0;
}

/*
 * The training's lane levels on the transmitter: the voltage swing and
 * pre-emphasis by the transmitter routine, the same on every lane.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (dcn10_link_encoder_dp_set_lane_settings).
 */
static int
train_set_lanes(
	void *owner,
	uint8_t lane_set)
{
	struct link_train_owner *train;
	int error;

	/* The routine's levels action, with the setting's lanes and symbol clock. */
	train = owner;
	error = link_transmitter(train->device, train->pipe, LINK_TRANSMITTER_LEVELS, lane_set, train->config);
	if (error != 0)
		return error;

	/* Succeeded: the lanes run at the levels. */
	return 0;
}

/* The training's wait: at least that long. */
static void
train_wait(
	void *owner,
	uint32_t microseconds)
{
	UNUSED_PARAMETER(owner);

	/* A sleep of at least the time asked. */
	kern_usleep_range(microseconds, microseconds + microseconds / 8U + 1U);
}

/* The training's clock: the display's monotonic microseconds. */
static uint64_t
train_now_us(
	void *owner)
{
	uint64_t now;

	UNUSED_PARAMETER(owner);

	/* The display's clock. */
	now = amdrdna_display_now_us();

	/* Succeeded: the time now. */
	return now;
}

/* Reads a display register of the link's (0 when the display block lacks it). */
static uint32_t
link_read(
	void *owner,
	enum amdrdna_dcn_register which,
	unsigned instance)
{
	struct amdrdna_device *device;
	uint32_t index;
	uint32_t value;

	/* Its index, then the read. */
	device = owner;
	index = amdrdna_dcn_index(&device->blocks.blocks[AMDRDNA_BLOCK_DCN], which, instance);
	if (index == 0U)
		return 0U;
	value = amdrdna_read(device, index);

	/* Succeeded: the register's value. */
	return value;
}

/* Writes a display register of the link's (nothing when the display block lacks it). */
static void
link_write(
	void *owner,
	enum amdrdna_dcn_register which,
	unsigned instance,
	uint32_t value)
{
	struct amdrdna_device *device;
	uint32_t index;

	/* Its index, then the write. */
	device = owner;
	index = amdrdna_dcn_index(&device->blocks.blocks[AMDRDNA_BLOCK_DCN], which, instance);
	if (index == 0U)
		return;
	amdrdna_write(device, index, value);
}

/* A wait of the AUX channel's engine. */
static void
link_aux_wait(
	void *owner,
	uint32_t microseconds)
{
	UNUSED_PARAMETER(owner);

	/* At least that long. */
	kern_usleep_range(microseconds, microseconds + microseconds / 8U + 1U);
}
