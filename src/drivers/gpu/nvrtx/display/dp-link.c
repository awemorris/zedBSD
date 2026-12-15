/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DisplayPort side of the display under the GSP: the sink's reading
 * (receiver capabilities, sink count, EDID) over the AUX channel the resource
 * manager carries, the link's training and its switching off, the single
 * stream's setup, and the checks of the link's state.
 *
 * The decoding and the arithmetic are in dp-format.c and are tested on the
 * host; this file only moves the bytes through the resource manager's
 * controls and says what it did in the log.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/nvrtx-gpu.h"

/*
 * The sink's registers the link code reads and writes (the DPCD).
 *
 * Values referenced: VESA DisplayPort 1.4 (the DPCD map) as Linux v7.2
 * include/drm/display/drm_dp.h (DP_DPCD_REV, DP_TRAINING_AUX_RD_INTERVAL,
 * DP_EXTENDED_RECEIVER_CAP_FIELD_PRESENT, DP_DOWNSTREAM_PORT_0,
 * DP_LINK_BW_SET, DP_LANE_COUNT_SET, DP_ENHANCED_FRAME_EN, DP_SINK_COUNT,
 * DP_DEVICE_SERVICE_IRQ_VECTOR, DP_LANE0_1_STATUS, DP_SET_POWER,
 * DP_SET_POWER_D0, DP_SET_POWER_MASK).
 */
#define LINK_DPCD_RECEIVER		0x000U
#define LINK_DPCD_RECEIVER_BYTES	16U
#define LINK_DPCD_EXTENDED_FLAG_AT	0x00eU
#define LINK_DPCD_EXTENDED_FLAG		0x80U
#define LINK_DPCD_BRANCH_AT		5U
#define LINK_DPCD_BRANCH_BIT		0x01U
#define LINK_DPCD_EXTENDED		0x2200U
#define LINK_DPCD_PORT			0x080U
#define LINK_DPCD_PORT_BYTES		4U
#define LINK_DPCD_SINK_COUNT		0x200U
#define LINK_DPCD_SERVICE		0x201U
#define LINK_DPCD_LANE_STATUS		0x202U
#define LINK_DPCD_LANE_STATUS_BYTES	3U
#define LINK_DPCD_CHECK_BYTES		4U
#define LINK_DPCD_IRQ_BYTES		5U
#define LINK_DPCD_LINK_SET		0x100U
#define LINK_DPCD_LINK_SET_BYTES	2U
#define LINK_DPCD_ENHANCED_BIT		0x80U
#define LINK_DPCD_LANES_MASK		0x1fU
#define LINK_DPCD_POWER			0x600U
#define LINK_DPCD_POWER_MASK		0x07U
#define LINK_DPCD_POWER_D0		0x01U

/*
 * The resource manager's statuses that mean "busy, ask again after the
 * time the reply names", and how many times that is done.
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/sdk/nvidia/inc/nvstatuscodes.h (NV_ERR_NOT_READY,
 * NV_ERR_TIMEOUT_RETRY) and Linux v7.2
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (r535_dp_aux_xfer,
 * r535_dp_train_target: at most three more tries).
 */
#define LINK_STATUS_NOT_READY		0x55U
#define LINK_STATUS_TIMEOUT_RETRY	0x66U
#define LINK_BUSY_RETRIES		3U

/*
 * Waits: one millisecond after a sink is put in D0, and the longest the
 * resource manager's retry time is believed (the reply's value, bounded).
 */
#define LINK_WAIT_POWER_US		1000U
#define LINK_WAIT_RETRY_MAX_MS		100U

/*
 * The EDID's size at most (four blocks) and the first bytes of one, and the
 * place of its video input byte with the digital DisplayPort interface.
 *
 * Values referenced: VESA E-EDID 1.4 (the header, the video input
 * definition: bit 7 digital, bits 3:0 the interface, 5 = DisplayPort).
 */
#define LINK_EDID_BYTES			512U
#define LINK_EDID_HEADER_BYTES		8U
#define LINK_EDID_INPUT_AT		20U
#define LINK_EDID_INPUT_DIGITAL		0x80U
#define LINK_EDID_INTERFACE_MASK	0x0fU
#define LINK_EDID_INTERFACE_DP		0x05U

/* The downstream port type of a dual-mode DP++ port. */
#define LINK_PORT_DUAL_MODE		4U

/*
 * The output resource protocol of the second DisplayPort link, and the
 * rate a source that cannot tell its highest rate is taken to have.
 *
 * Values referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/common/sdk/nvidia/inc/ctrl/ctrl0073/ctrl0073specific.h
 * (NV0073_CTRL_SPECIFIC_OR_PROTOCOL_SOR_DP_B).
 */
#define LINK_PROTOCOL_DP_B		9U

/* What an AUX transfer needs to reach the sink: the GPU and the output, and the last answer for the log. */
struct link_aux {
	struct nvrtx_gpu *gpu;
	uint32_t display_id;
	uint32_t last_reply;
	uint32_t last_status;
};

static int link_aux_transfer(void *context, uint32_t command, uint32_t address, uint8_t *data, uint32_t *length, uint32_t *reply);
static void link_aux_pause(void *context, uint32_t microseconds);
static int link_aux_read(struct link_aux *aux, uint32_t address, uint8_t *data, uint32_t length);
static void link_aux_ops(struct link_aux *aux, struct nvrtx_dp_aux_ops *ops);
static void link_power_on(struct link_aux *aux);
static int link_edid(struct nvrtx_gpu *gpu, struct link_aux *aux, uint32_t index, uint8_t *edid, uint32_t *length, const char **source);
static int link_edid_valid(const uint8_t *edid, uint32_t length);
static int link_control(struct nvrtx_gpu *gpu, uint32_t command, uint8_t *params, size_t length, uint32_t *status);

/*
 * Reads a DisplayPort output's sink: wakes it, reads its receiver
 * capabilities (the extended field when it has one) and, for a branch
 * device, the first downstream port and the sink count, decodes them, and
 * reads the EDID (over the AUX channel first, from the resource manager when
 * that gives none).  The result is kept for the output; the EDID goes
 * through nvrtx_display_edid_keep().
 *
 * Returns 0, ENODEV when a branch device reports no sink behind it, or the
 * error of the read that failed.
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/nouveau/nouveau_dp.c
 * (nouveau_dp_probe_dpcd: the power state first, then the capabilities, the
 * extended field and the sink count) and drivers/gpu/drm/display/
 * drm_dp_helper.c (drm_dp_read_dpcd_caps).
 */
int
nvrtx_dp_probe(
	struct nvrtx_gpu *gpu,
	uint32_t index)
{
	struct nvrtx_display_state *display;
	struct nvrtx_dp_aux_ops ops;
	struct nvrtx_dp_caps caps;
	struct link_aux aux;
	uint8_t receiver[LINK_DPCD_RECEIVER_BYTES];
	uint8_t extended[LINK_DPCD_RECEIVER_BYTES];
	uint8_t port[LINK_DPCD_PORT_BYTES];
	uint8_t count;
	uint8_t *edid;
	uint32_t length;
	const char *source;
	int error;

	display = &gpu->display;

	/* The AUX channel of this output. */
	aux.gpu = gpu;
	aux.display_id = 1U << index;
	aux.last_reply = 0U;
	aux.last_status = 0U;
	link_aux_ops(&aux, &ops);

	/* The sink in D0 first: a converter in D3 answers with an empty sink count or no EDID. */
	link_power_on(&aux);

	/* The receiver capabilities. */
	kern_memset(port, 0, sizeof(port));
	error = link_aux_read(&aux, LINK_DPCD_RECEIVER, receiver, LINK_DPCD_RECEIVER_BYTES);
	if (error != 0)
		return error;

	/* A sink with an extended field has its real capabilities there. */
	if ((receiver[LINK_DPCD_EXTENDED_FLAG_AT] & LINK_DPCD_EXTENDED_FLAG) != 0U) {
		error = link_aux_read(&aux, LINK_DPCD_EXTENDED, extended, LINK_DPCD_RECEIVER_BYTES);
		if (error == 0)
			kern_memcpy(receiver, extended, LINK_DPCD_RECEIVER_BYTES);
	}

	/* A branch device's first downstream port; a refusal leaves its bytes zero. */
	if ((receiver[LINK_DPCD_BRANCH_AT] & LINK_DPCD_BRANCH_BIT) != 0U) {
		error = link_aux_read(&aux, LINK_DPCD_PORT, port, LINK_DPCD_PORT_BYTES);
		if (error != 0)
			kern_memset(port, 0, sizeof(port));
	}

	/* The sink count. */
	count = 1U;
	error = link_aux_read(&aux, LINK_DPCD_SINK_COUNT, &count, 1U);
	if (error != 0)
		return error;

	/* The decoded capabilities. */
	error = nvrtx_dp_caps_decode(receiver, LINK_DPCD_RECEIVER_BYTES, port, LINK_DPCD_PORT_BYTES, count, &caps);
	if (error != 0) {
		nvrtx_stage_mark("dp caps fail: output %x: the receiver bytes %02x %02x %02x name no link (%d)",
		    (unsigned)aux.display_id, (unsigned)receiver[0], (unsigned)receiver[1], (unsigned)receiver[2], error);
		return error;
	}

	display->output_dp[index] = caps;

	/* A branch device with nothing behind it has no monitor. */
	if (caps.branch != 0 && caps.sink_count == 0U) {
		nvrtx_stage_mark("dp caps output %x: a branch device with no sink behind it", (unsigned)aux.display_id);
		return ENODEV;
	}

	/* The EDID, over the AUX channel or from the resource manager. */
	edid = kern_calloc(1U, LINK_EDID_BYTES);
	if (edid == NULL)
		return ENOMEM;

	length = 0U;
	source = "aux";
	error = link_edid(gpu, &aux, index, edid, &length, &source);
	if (error == 0) {
		/* A dual-mode port on a sink whose EDID says DisplayPort carries no TMDS. */
		if (caps.port_type == LINK_PORT_DUAL_MODE &&
		    (edid[LINK_EDID_INPUT_AT] & (LINK_EDID_INPUT_DIGITAL | LINK_EDID_INTERFACE_MASK)) == (LINK_EDID_INPUT_DIGITAL | LINK_EDID_INTERFACE_DP))
			display->output_dp[index].dfp_max_tmds_khz = 0U;

		nvrtx_display_edid_keep(gpu, index, edid, length, source);
	}

	kern_free(edid);

	nvrtx_stage_mark("dp caps output %x: rev %02x rate %02x lanes %u%s%s%s sink %u%s, TMDS to %u kHz, source rate %02x",
	    (unsigned)aux.display_id,
	    (unsigned)caps.revision,
	    (unsigned)caps.max_rate,
	    (unsigned)caps.max_lanes,
	    caps.enhanced_framing != 0 ? " EF" : "",
	    caps.tps3 != 0 ? " TPS3" : "",
	    caps.tps4 != 0 ? " TPS4" : "",
	    (unsigned)caps.sink_count,
	    caps.branch != 0 ? " branch" : "",
	    (unsigned)display->output_dp[index].dfp_max_tmds_khz,
	    (unsigned)display->dp_source_rate);

	/* A sink without an EDID is still a sink; the mode comes from the link alone. */
	if (error != 0) {
		nvrtx_stage_mark("dp edid fail: output %x (%d)", (unsigned)aux.display_id, error);
		return error;
	}

	/* Succeeded: the sink is read. */
	return 0;
}

/*
 * Trains the link of an output to the given lanes and rate: wakes the sink,
 * asks the resource manager to train (again, for the times it says it is
 * busy), and reads the sink's own account of the result: every lane locked and
 * aligned, and the rate, lanes and framing it was set to.
 *
 * Returns 0, EIO when the resource manager reports a failure or the lanes are
 * not all trained, or the error of a control.  The link is kept in the
 * display state only when it succeeds.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (r535_dp_train_target,
 * with the framing applied by its command bit only) and
 * drivers/gpu/drm/nouveau/nouveau_dp.c (the sink in D0 before training).
 */
int
nvrtx_dp_link_on(
	struct nvrtx_gpu *gpu,
	uint32_t index,
	const struct nvrtx_dp_link *link)
{
	struct nvrtx_display_state *display;
	struct link_aux aux;
	uint8_t params[NVRTX_DISP_TRAIN_BYTES];
	uint8_t lanes[LINK_DPCD_LANE_STATUS_BYTES];
	uint8_t set[LINK_DPCD_LINK_SET_BYTES];
	uint32_t command;
	uint32_t data;
	uint32_t status;
	uint32_t train_error;
	uint32_t retry_ms;
	unsigned tries;
	int enhanced;
	int error;

	display = &gpu->display;
	enhanced = display->output_dp[index].enhanced_framing;

	/* The AUX channel of this output. */
	aux.gpu = gpu;
	aux.display_id = 1U << index;
	aux.last_reply = 0U;
	aux.last_status = 0U;

	/* The sink in D0, then the words that train. */
	link_power_on(&aux);
	nvrtx_dp_train_words(link, enhanced, &command, &data);

	/* Trains, asking again while the resource manager says it is busy. */
	status = 0U;
	train_error = 0U;
	for (tries = 1U; tries <= LINK_BUSY_RETRIES; tries++) {
		nvrtx_disp_dp_train_params(params, aux.display_id, command, data);
		error = link_control(gpu, NVRTX_DISP_CTL_DP_TRAIN, params, NVRTX_DISP_TRAIN_BYTES, &status);
		if (error != 0) {
			nvrtx_stage_mark("dp link fail: output %x rate %02x lanes %u: the control failed (%d)",
			    (unsigned)aux.display_id, (unsigned)link->rate, (unsigned)link->lanes, error);
			return error;
		}

		nvrtx_disp_dp_train_result(params, &train_error, &retry_ms);
		if (status != LINK_STATUS_NOT_READY && status != LINK_STATUS_TIMEOUT_RETRY)
			break;

		/* A busy answer with no time to wait is a failure. */
		if (retry_ms == 0U)
			break;

		if (retry_ms > LINK_WAIT_RETRY_MAX_MS)
			retry_ms = LINK_WAIT_RETRY_MAX_MS;
		kern_usleep_range(retry_ms * 1000U, retry_ms * 1000U);
	}

	if (status != 0U || train_error != 0U) {
		nvrtx_stage_mark("dp link fail: output %x rate %02x lanes %u: status %x error %x after %u tries",
		    (unsigned)aux.display_id, (unsigned)link->rate, (unsigned)link->lanes,
		    (unsigned)status, (unsigned)train_error, tries > LINK_BUSY_RETRIES ? LINK_BUSY_RETRIES : tries);
		return EIO;
	}

	/* The sink's account: every lane locked, equalized and aligned. */
	error = link_aux_read(&aux, LINK_DPCD_LANE_STATUS, lanes, LINK_DPCD_LANE_STATUS_BYTES);
	if (error != 0)
		return error;

	error = nvrtx_dp_lanes_ok(lanes, link->lanes);
	if (error == 0) {
		nvrtx_stage_mark("dp link fail: output %x rate %02x lanes %u: lane status %02x %02x %02x",
		    (unsigned)aux.display_id, (unsigned)link->rate, (unsigned)link->lanes,
		    (unsigned)lanes[0], (unsigned)lanes[1], (unsigned)lanes[2]);
		return EIO;
	}

	/* The rate, lanes and framing the sink was set to, which the log shows when they differ from the request. */
	error = link_aux_read(&aux, LINK_DPCD_LINK_SET, set, LINK_DPCD_LINK_SET_BYTES);
	if (error == 0) {
		if ((uint32_t)set[0] != link->rate ||
		    ((uint32_t)set[1] & LINK_DPCD_LANES_MASK) != link->lanes ||
		    (((uint32_t)set[1] & LINK_DPCD_ENHANCED_BIT) != 0U) != (enhanced != 0))
			nvrtx_stage_mark("dp link readback differs: output %x asked rate %02x lanes %u framing %d, sink has %02x %02x",
			    (unsigned)aux.display_id, (unsigned)link->rate, (unsigned)link->lanes, enhanced,
			    (unsigned)set[0], (unsigned)set[1]);
	}

	display->dp_link = *link;
	display->dp_link_on = 1;
	display->dp_enhanced = enhanced;

	/* Succeeded: the link is trained. */
	nvrtx_stage_mark("dp link on rate=%02x lanes=%u tries=%u status=%02x %02x %02x ok",
	    (unsigned)link->rate, (unsigned)link->lanes, tries,
	    (unsigned)lanes[0], (unsigned)lanes[1], (unsigned)lanes[2]);
	return 0;
}

/*
 * Reads the link a sink was trained to before the driver (the firmware's):
 * the rate code, the lanes and whether enhanced framing is on.
 *
 * Returns 0, EINVAL when the sink names no lanes or no rate the source
 * knows, or the error of the AUX read.
 */
int
nvrtx_dp_link_read(
	struct nvrtx_gpu *gpu,
	uint32_t index,
	struct nvrtx_dp_link *link,
	int *enhanced)
{
	struct link_aux aux;
	uint8_t set[LINK_DPCD_LINK_SET_BYTES];
	uint32_t rate_khz;
	int error;

	/* The AUX channel of this output. */
	aux.gpu = gpu;
	aux.display_id = 1U << index;
	aux.last_reply = 0U;
	aux.last_status = 0U;

	/* The rate and the lanes the sink was set to. */
	error = link_aux_read(&aux, LINK_DPCD_LINK_SET, set, LINK_DPCD_LINK_SET_BYTES);
	if (error != 0)
		return error;

	link->rate = set[0];
	link->lanes = (uint32_t)set[1] & LINK_DPCD_LANES_MASK;
	*enhanced = 0;
	if (((uint32_t)set[1] & LINK_DPCD_ENHANCED_BIT) != 0U)
		*enhanced = 1;

	/* A link of no lanes or of a rate the source has no code for is no link. */
	if (link->lanes != 1U && link->lanes != 2U && link->lanes != 4U)
		return EINVAL;
	rate_khz = nvrtx_dp_rate_khz(link->rate);
	if (rate_khz == 0U)
		return EINVAL;

	/* Succeeded: the sink's link is known. */
	return 0;
}

/*
 * Switches the output's link off: the resource manager is asked for no
 * lanes, at the rate the link had (the lowest when the link was not trained
 * by the driver).  A failure is logged; there is nothing more to do about it.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (r535_dp_release).
 */
void
nvrtx_dp_link_off(
	struct nvrtx_gpu *gpu,
	uint32_t index)
{
	struct nvrtx_display_state *display;
	struct nvrtx_dp_link link;
	uint8_t params[NVRTX_DISP_TRAIN_BYTES];
	uint32_t command;
	uint32_t data;
	uint32_t status;
	uint32_t train_error;
	uint32_t retry_ms;
	int error;

	display = &gpu->display;

	/* No lanes, at the link's rate. */
	link.lanes = 0U;
	link.rate = NVRTX_DP_RATE_RBR;
	if (display->dp_link_on != 0)
		link.rate = display->dp_link.rate;

	nvrtx_dp_train_words(&link, 0, &command, &data);
	nvrtx_disp_dp_train_params(params, 1U << index, command, data);
	status = 0U;
	error = link_control(gpu, NVRTX_DISP_CTL_DP_TRAIN, params, NVRTX_DISP_TRAIN_BYTES, &status);
	display->dp_link_on = 0;
	if (error != 0) {
		nvrtx_stage_mark("dp link off: output %x: the control failed (%d)", (unsigned)(1U << index), error);
		return;
	}

	nvrtx_disp_dp_train_result(params, &train_error, &retry_ms);
	if (status != 0U || train_error != 0U)
		nvrtx_stage_mark("dp link off: output %x: status %x error %x", (unsigned)(1U << index), (unsigned)status, (unsigned)train_error);
}

/*
 * Sets up the single stream of a head on a DisplayPort output: the
 * watermark and the blank symbols for the mode over the trained link, given
 * to the resource manager.
 *
 * Returns 0, ERANGE when the link cannot carry the mode, EIO when the
 * resource manager refuses the setup, or the error of the control.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (r535_sor_dp_sst)
 * and drivers/gpu/drm/nouveau/dispnv50/disp.c (nv50_sor_dp_watermark_sst).
 */
int
nvrtx_dp_stream(
	struct nvrtx_gpu *gpu,
	uint32_t head,
	uint32_t sor,
	uint32_t protocol,
	const struct nvrtx_disp_timing *timing,
	const struct nvrtx_dp_link *link)
{
	struct nvrtx_display_state *display;
	struct nvrtx_dp_stream stream;
	uint8_t params[NVRTX_DISP_STREAM_BYTES];
	uint32_t dp_link;
	uint32_t status;
	int error;

	display = &gpu->display;

	/* The watermark and the blank symbols. */
	error = nvrtx_dp_stream_compute(timing, link, display->dp_enhanced, display->dp_increased_watermark, &stream);
	if (error != 0) {
		nvrtx_stage_mark("dp stream fail: head %u sor %u: %ux%u at %u kHz does not fit rate %02x on %u lanes (%d)",
		    (unsigned)head, (unsigned)sor, (unsigned)timing->hdisplay, (unsigned)timing->vdisplay,
		    (unsigned)timing->clock_khz, (unsigned)link->rate, (unsigned)link->lanes, error);
		return error;
	}

	/* The second link of the output resource is named by its protocol. */
	dp_link = 0U;
	if (protocol == LINK_PROTOCOL_DP_B)
		dp_link = 1U;

	nvrtx_disp_dp_stream_params(params, head, sor, dp_link, display->dp_enhanced, &stream);
	error = link_control(gpu, NVRTX_DISP_CTL_DP_STREAM, params, NVRTX_DISP_STREAM_BYTES, &status);
	if (error != 0)
		return error;

	if (status != 0U) {
		nvrtx_stage_mark("dp stream fail: head %u sor %u: status %x", (unsigned)head, (unsigned)sor, (unsigned)status);
		return EIO;
	}

	/* Succeeded: the stream is set up. */
	nvrtx_stage_mark("dp stream head %u sor %u: watermark %u, blank symbols %u and %u",
	    (unsigned)head, (unsigned)sor, (unsigned)stream.watermark,
	    (unsigned)stream.hblank_symbols, (unsigned)stream.vblank_symbols);
	return 0;
}

/*
 * Reads the sink's lane status and its sink status (4 bytes from 0x202, the
 * last one's bit 0 set while the sink's receiver is in step with the
 * stream) into sink_status and says whether the first lanes are all
 * locked, equalized and aligned.
 *
 * Returns 0 for a trained link, EIO when a lane is not, or the error of the
 * AUX read.
 */
int
nvrtx_dp_check(
	struct nvrtx_gpu *gpu,
	uint32_t index,
	uint32_t lanes,
	uint8_t *sink_status)
{
	struct link_aux aux;
	int error;

	/* The AUX channel of this output. */
	aux.gpu = gpu;
	aux.display_id = 1U << index;
	aux.last_reply = 0U;
	aux.last_status = 0U;

	/* The lane status and the sink status. */
	error = link_aux_read(&aux, LINK_DPCD_LANE_STATUS, sink_status, LINK_DPCD_CHECK_BYTES);
	if (error != 0)
		return error;

	/* Whether every lane is trained and aligned. */
	error = nvrtx_dp_lanes_ok(sink_status, lanes);
	if (error == 0)
		return EIO;

	/* Succeeded: the link is trained. */
	return 0;
}

/*
 * Reads what a DisplayPort interrupt of an output asks (its receiver's
 * request): the sink count, the service vector and the lane status, in one
 * read, into *request: whether the sink answered, whether it is a branch
 * device and how many sinks it counts, whether the driver's link is up and
 * its lanes all locked.  The service vector is written back to clear it.
 *
 * Returns 0 always: a read that failed leaves request->answered clear.
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/nouveau/nouveau_dp.c
 * (nouveau_dp_irq: the service vector read and cleared, the link checked).
 */
int
nvrtx_dp_request(
	struct nvrtx_gpu *gpu,
	uint32_t index,
	struct nvrtx_disp_hotplug_request *request)
{
	struct nvrtx_display_state *display;
	struct nvrtx_dp_aux_ops ops;
	struct link_aux aux;
	uint8_t status[LINK_DPCD_IRQ_BYTES];
	int lanes;
	int error;

	display = &gpu->display;
	kern_memset(request, 0, sizeof(*request));

	/* The AUX channel of this output. */
	aux.gpu = gpu;
	aux.display_id = 1U << index;
	aux.last_reply = 0U;
	aux.last_status = 0U;

	/* A sink that does not answer is asked again later. */
	error = link_aux_read(&aux, LINK_DPCD_SINK_COUNT, status, LINK_DPCD_IRQ_BYTES);
	if (error != 0) {
		nvrtx_stage_mark("dp irq: output %x: no answer (%d, reply %u status %x)", (unsigned)aux.display_id, error,
		    (unsigned)aux.last_reply, (unsigned)aux.last_status);
		return 0;
	}

	/* The sinks counted (bits 5:0 and bit 7), and whether a branch device counts them. */
	request->answered = 1;
	request->branch = display->output_dp[index].branch;
	request->sink_count = (uint32_t)(status[0] & 0x3fU);
	if ((status[0] & 0x80U) != 0U)
		request->sink_count |= 0x40U;

	/* The service vector is cleared by writing back the bits read; a refusal leaves it to the next interrupt. */
	if (status[1] != 0U) {
		link_aux_ops(&aux, &ops);
		error = nvrtx_dp_aux_write(&ops, LINK_DPCD_SERVICE, &status[1], 1U);
		if (error != 0)
			nvrtx_stage_mark("dp irq: output %x: the service vector %02x was not cleared (%d)", (unsigned)aux.display_id, (unsigned)status[1], error);
	}

	/* The driver's link and whether its lanes are locked and aligned. */
	request->link_on = display->dp_link_on;
	lanes = nvrtx_dp_lanes_ok(&status[2], display->dp_link.lanes);
	if (lanes != 0)
		request->lanes_ok = 1;

	/* Says what the receiver asked. */
	nvrtx_stage_mark("dp irq: output %x: sinks %02x vector %02x lanes %02x %02x align %02x",
	    (unsigned)aux.display_id, (unsigned)status[0], (unsigned)status[1], (unsigned)status[2], (unsigned)status[3], (unsigned)status[4]);

	/* Succeeded: the request is read. */
	return 0;
}

/*
 * Carries one AUX transfer through the resource manager: the request goes in
 * the AUX control's record, the answer (the sink's reply type, the bytes that
 * moved) comes back in it.  A busy status is asked again after the time the
 * record names, up to three more times.
 *
 * Returns 0 when the resource manager answered, EIO when it gave a status
 * that is not an answer, or the control's error.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/disp.c (r535_dp_aux_xfer).
 */
static int
link_aux_transfer(
	void *context,
	uint32_t command,
	uint32_t address,
	uint8_t *data,
	uint32_t *length,
	uint32_t *reply)
{
	struct link_aux *aux;
	struct nvrtx_disp_aux_reply answer;
	uint8_t params[NVRTX_DISP_AUX_BYTES];
	uint32_t asked;
	uint32_t status;
	unsigned tries;
	int error;

	aux = context;
	asked = *length;
	answer.type = 0U;
	answer.length = 0U;
	answer.retry_ms = 0U;

	/* A write carries its bytes (the request code's bit 0 is the read bit); a read does not. */
	status = 0U;
	for (tries = 0U; tries <= LINK_BUSY_RETRIES; tries++) {
		nvrtx_disp_aux_params(params, aux->display_id, command, address, (command & 1U) != 0U ? NULL : data, asked);
		error = link_control(aux->gpu, NVRTX_DISP_CTL_DP_AUX, params, NVRTX_DISP_AUX_BYTES, &status);
		if (error != 0)
			return error;

		nvrtx_disp_aux_result(params, data, asked, &answer);
		if (status != LINK_STATUS_NOT_READY && status != LINK_STATUS_TIMEOUT_RETRY)
			break;

		/* Busy: waits the time the answer names, at least a millisecond. */
		if (answer.retry_ms == 0U)
			answer.retry_ms = 1U;
		if (answer.retry_ms > LINK_WAIT_RETRY_MAX_MS)
			answer.retry_ms = LINK_WAIT_RETRY_MAX_MS;
		kern_usleep_range(answer.retry_ms * 1000U, answer.retry_ms * 1000U);
	}

	aux->last_status = status;
	aux->last_reply = answer.type;

	/* A status that is not an answer. */
	if (status != 0U)
		return EIO;

	/* The sink's reply and the bytes it moved. */
	*reply = answer.type;
	*length = answer.length;
	if (*length > asked)
		*length = asked;

	/* Succeeded: the sink answered. */
	return 0;
}

/* Waits the given microseconds for the AUX code. */
static void
link_aux_pause(
	void *context,
	uint32_t microseconds)
{
	(void)context;
	kern_usleep_range(microseconds, microseconds);
}

/* Reads sink bytes and, when that fails, says so in the log with the last answer. */
static int
link_aux_read(
	struct link_aux *aux,
	uint32_t address,
	uint8_t *data,
	uint32_t length)
{
	struct nvrtx_dp_aux_ops ops;
	int error;

	link_aux_ops(aux, &ops);
	error = nvrtx_dp_aux_read(&ops, address, data, length);
	if (error != 0) {
		nvrtx_stage_mark("dp aux fail: output %x addr %x reply %u status %x",
		    (unsigned)aux->display_id, (unsigned)address, (unsigned)aux->last_reply, (unsigned)aux->last_status);
		return error;
	}

	/* Succeeded: the bytes are read. */
	return 0;
}

/* Fills the AUX operations of an output's context. */
static void
link_aux_ops(
	struct link_aux *aux,
	struct nvrtx_dp_aux_ops *ops)
{
	ops->context = aux;
	ops->transfer = link_aux_transfer;
	ops->pause_us = link_aux_pause;
}

/*
 * Puts the sink in D0 when it is not: the power register's low three bits
 * are read and, when they are not 1, written back with them set to 1 (the
 * rest of the byte kept), and a millisecond given to wake.  A failure is
 * left to the reads that follow, which report it.
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/nouveau/nouveau_dp.c
 * (nouveau_dp_probe_dpcd and the DP_SET_POWER read-modify-write).
 */
static void
link_power_on(
	struct link_aux *aux)
{
	struct nvrtx_dp_aux_ops ops;
	uint8_t power;
	int error;

	link_aux_ops(aux, &ops);

	/* The register as it is. */
	error = nvrtx_dp_aux_read(&ops, LINK_DPCD_POWER, &power, 1U);
	if (error != 0)
		return;

	/* A sink already in D0 is left alone. */
	if ((power & LINK_DPCD_POWER_MASK) == LINK_DPCD_POWER_D0)
		return;

	/* The low bits only. */
	power = (uint8_t)((power & ~LINK_DPCD_POWER_MASK) | LINK_DPCD_POWER_D0);
	error = nvrtx_dp_aux_write(&ops, LINK_DPCD_POWER, &power, 1U);
	if (error != 0)
		return;

	kern_usleep_range(LINK_WAIT_POWER_US, LINK_WAIT_POWER_US);
}

/*
 * Reads a sink's EDID over the AUX channel and, when that gives no valid
 * header, from the resource manager.  *source names the one that did.
 * Returns 0 with *length the bytes read, or the error of the last attempt.
 */
static int
link_edid(
	struct nvrtx_gpu *gpu,
	struct link_aux *aux,
	uint32_t index,
	uint8_t *edid,
	uint32_t *length,
	const char **source)
{
	struct nvrtx_dp_aux_ops ops;
	int valid;
	int error;

	link_aux_ops(aux, &ops);

	/* The AUX channel first. */
	*source = "aux";
	error = nvrtx_dp_edid_read(&ops, edid, LINK_EDID_BYTES, length);
	if (error == 0) {
		valid = link_edid_valid(edid, *length);
		if (valid != 0)
			return 0;
	}

	/* The resource manager's own read. */
	*source = "rm";
	*length = 0U;
	error = nvrtx_display_edid_rm(gpu, index, edid, LINK_EDID_BYTES, length);
	if (error != 0)
		return error;

	valid = link_edid_valid(edid, *length);
	if (valid == 0)
		return ENODATA;

	/* Succeeded: the resource manager gave an EDID. */
	return 0;
}

/* Whether the bytes begin an EDID: a block's length and its fixed 8-byte header. */
static int
link_edid_valid(
	const uint8_t *edid,
	uint32_t length)
{
	static const uint8_t header[LINK_EDID_HEADER_BYTES] = { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
	uint32_t index;

	/* A block at least. */
	if (length < GPU_EDID_BLOCK_BYTES)
		return 0;

	/* The header. */
	for (index = 0U; index < LINK_EDID_HEADER_BYTES; index++) {
		if (edid[index] != header[index])
			return 0;
	}

	/* Succeeded: it is an EDID's first block. */
	return 1;
}

/*
 * Sends a display control to the common object and returns the resource
 * manager's status; the reply is in params.  Returns the control's error.
 */
static int
link_control(
	struct nvrtx_gpu *gpu,
	uint32_t command,
	uint8_t *params,
	size_t length,
	uint32_t *status)
{
	int error;

	error = nvrtx_rm_control_status(gpu, NVRTX_DISP_CLIENT, NVRTX_DISP_COMMON, command, params, length, status);
	if (error != 0)
		return error;

	/* Succeeded: the status and the reply are the caller's. */
	return 0;
}
