/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The external outputs of an xe node (see outputs.h).
 *
 * Every external port the VBT names is an output from the start, with no
 * sink until the hotplug thread sees one.  The thread reads the ports'
 * live status every XE_OUTPUTS_POLL_MS; a status read twice in a row is
 * the port's state.  A port whose state changed is probed with the DC
 * states held off: a Type-C port is connected for the probe (the PICA's
 * well and the TCSS, which its AUX channel needs) and let go again after
 * it, a DisplayPort sink answers its capabilities and EDID over AUX, an
 * HDMI or DVI sink its EDID on the DDC.  A port that is live but whose
 * sink did not answer is probed again for a few polls, since a Type-C
 * port's alternate mode may not be ready when its pins are.  When the
 * output had or has a sink its generation moves, and so does the device's
 * event sequence; the GPU framework is told after the mutex is let go.
 *
 * Lighting an output is the lease holder's first frame, in the order the
 * hardware takes it (Linux's hsw_crtc_enable() with
 * mtl_ddi_pre_enable_dp() or intel_ddi_pre_enable_hdmi() and
 * intel_ddi_enable_hdmi()): the DC states held off for as long as it is
 * lit, the Type-C port connected with the lanes the link needs, the
 * PUnit's power demand raised, the display buffer split for two pipes,
 * pipe B's power well, then for DisplayPort the AUX power, the sink woken,
 * the PHY's PLL, the transcoder clock, the DDI function selected, pattern
 * 1, the swing, the DDI buffer and the link trained (a lower link tried
 * when training fails), the normal pattern, the timings and M/N, the
 * plane and the transcoder; for HDMI and DVI the PHY's PLL, the clock,
 * the AVI InfoFrame, the timings, the plane, the transcoder, the sink's
 * scrambling, the swing and the DDI buffer.  Each step done is recorded,
 * and turning dark undoes exactly those, in reverse (Linux's
 * intel_ddi_post_disable()): a failed lighting leaves nothing on.  A
 * lighting that failed limits the output until its generation moves, so
 * the lease holder does not try it again and again.
 *
 * The output lights on a black buffer, and every frame, the first too,
 * waits for the flip before it to latch.  A shared frame the plane can
 * read where it lies is bound (native.c's slots, as the panel's: linear
 * rows straight into the GGTT, Tile4 through a display page table) and
 * flipped to, and that flip is waited for, so the frame shown before may
 * be drawn into again; any other frame, and a shared one that does not
 * suit the plane, is copied by the CPU into the buffer the plane does not
 * show and the flip to it is armed.  Both take effect at the next
 * vertical blank.  The shared frames are given back when the output goes
 * dark.
 *
 * Pipe B's first plane has watermarks for either layout of a frame (a Tile4
 * frame fetches in other bursts and may need more than linear rows: an
 * underrun shows as a torn or flickering picture) when they fit its part of
 * the display buffer; else for linear rows alone, and a Tile4 frame is then
 * copied instead of scanned out where it lies
 * (drv_xe_outputs_tile4_scanout()).
 */

#include "outputs.h"
#include "de-regs.h"
#include "gmbus.h"
#include "hdmi.h"
#include "native.h"
#include "overlay.h"
#include "power-well.h"
#include "../image-layout.h"
#include "../session.h"
#include <kern/kcrt.h>

#include <drivers/gpu/gpu.h>
#include <drivers/gpu/gpu-display.h>
#include <drivers/gpu/gpu-scanout.h>
#include <drivers/pci/pci.h>
#include <kern/clock.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/sched.h>
#include <kern/thread.h>

#include <uapi/errno.h>
#include <uapi/gpu-display.h>
#include <uapi/gpu-scanout.h>

/* How often the hotplug thread reads the live status, in milliseconds. */
#define XE_OUTPUTS_POLL_MS		500U

/* How many polls a live port whose sink did not answer is probed again. */
#define XE_OUTPUTS_RETRIES		4U

/* How many lightings in a row fail before the output is limited until its generation moves. */
#define XE_OUTPUTS_LIGHT_FAILURES	2U

/* How many links training is tried on before the lighting fails. */
#define XE_OUTPUTS_LINK_TRIES		4U

/* How long a flip may take to latch, and how often the live surface is read, in milliseconds. */
#define XE_OUTPUTS_LATCH_MS		1000U
#define XE_OUTPUTS_POLL_LATCH_MS	1U

/* The longest a wait or a refresh waits in one call, in nanoseconds. */
#define XE_OUTPUTS_WAIT_MAX_NS		1000000000ULL

/* Nanoseconds in a millisecond, and microseconds in a millisecond. */
#define XE_OUTPUTS_NS_MS		1000000ULL
#define XE_OUTPUTS_US_MS		1000U

/* The largest frame an output takes from a session (64 MiB, as the panel's). */
#define XE_OUTPUTS_MAX_FRAME_BYTES	(64ULL << 20)

/* The alignment of a frame's rows, and of a shared frame's start the plane reads where it lies (a page). */
#define XE_OUTPUTS_ALIGN		128U
#define XE_OUTPUTS_PAGE_BYTES		4096U

/* The bytes of a pixel, and the lanes of a TMDS link. */
#define XE_OUTPUTS_PIXEL_BYTES		4U
#define XE_OUTPUTS_TMDS_LANES		4U

/*
 * The highest 8b/10b DisplayPort rate the PHYs drive (HBR3), and the
 * PLLs a display always runs besides the PHYs' (the CD clock's).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pmdemand.c
 * (intel_pmdemand_atomic_check(): the PLLs are the active non Type-C
 * PHYs plus one for the CD clock).
 */
#define XE_OUTPUTS_HBR3_KHZ		810000U
#define XE_OUTPUTS_CDCLK_PLLS		1U

/*
 * What the panel's pipe takes of the power demand: one pipe and the PHY
 * of its port, which is not a Type-C one.
 */
#define XE_OUTPUTS_PANEL_PHYS		1U

/* The pipes and display buffer slices two pipes need. */
#define XE_OUTPUTS_PIPES		2U
#define XE_OUTPUTS_DBUFS		4U

/* The panel's planes 2 to 5 of pipe A, which the overlay's picture may be on and which a lighting finds off. */
#define XE_OUTPUTS_OVERLAY_FIRST	2U
#define XE_OUTPUTS_OVERLAY_LAST		5U

static void xe_outputs_thread(void *argument);
static int xe_outputs_poll_step(struct xe_outputs *outputs, int *moved_out);
static void xe_outputs_thread_park(struct xe_outputs *outputs, unsigned runtime);
static void xe_outputs_runtime_poll(struct xe_outputs *outputs);
static void xe_outputs_thread_unpark(struct xe_outputs *outputs);
static int xe_outputs_change(struct xe_outputs *outputs, struct xe_output *output, unsigned live);
static int xe_outputs_probe(struct xe_outputs *outputs, struct xe_output *output);
static int xe_outputs_light(struct xe_outputs *outputs, struct xe_output *output, uint32_t mode_index);
static int xe_outputs_show(struct xe_outputs *outputs, struct xe_output *output, struct xe_user_object *frame, const struct xe_frame_layout *layout, uint32_t flags);
static void xe_outputs_way(struct xe_outputs *outputs, struct xe_output *output, unsigned way, const char *why);
static int xe_outputs_light_dp(struct xe_outputs *outputs, struct xe_output *output);
static int xe_outputs_light_tmds(struct xe_outputs *outputs, struct xe_output *output);
static int xe_outputs_phy_on(struct xe_outputs *outputs, struct xe_output *output, unsigned signal, uint32_t clock_khz, unsigned lanes);
static void xe_outputs_plane_on(struct xe_outputs *outputs);
static void xe_outputs_off(struct xe_outputs *outputs);
static int xe_outputs_frames(struct xe_outputs *outputs);
static void xe_outputs_frames_free(struct xe_outputs *outputs);
static void xe_outputs_copy(struct xe_outputs *outputs, unsigned index, const struct xe_user_object *frame, const struct xe_frame_layout *layout);
static int xe_outputs_wait_latch(struct xe_outputs *outputs, struct xe_output *output, uint64_t timeout_ms);
static struct xe_output *xe_outputs_find(struct xe_outputs *outputs, uint32_t display_id);
static struct xe_output *xe_outputs_leased(struct xe_outputs *outputs, void *session, uint64_t lease);
static void xe_outputs_end_lease(struct xe_outputs *outputs, struct xe_output *output);
static int xe_outputs_other_claimed(const struct xe_outputs *outputs, const struct xe_output *output);
static uint64_t xe_outputs_advance(struct xe_outputs *outputs);
static void xe_outputs_tell(struct xe_outputs *outputs, uint64_t sequence);
static void xe_outputs_largest(const struct xe_connector *connector, uint32_t *width, uint32_t *height);
static const char *xe_outputs_signal_name(unsigned signal);
static int xe_outputs_dpcd(void *context, int write, uint32_t address, uint8_t *data, unsigned count);
static int xe_outputs_pattern(void *context, unsigned pattern);
static int xe_outputs_levels(void *context, const uint8_t *lane_set, unsigned lanes);
static void xe_outputs_delay(void *context, unsigned microseconds);
static int xe_outputs_aux_edid(void *context, unsigned block, uint8_t *bytes);
static int xe_outputs_ddc_edid(void *context, unsigned block, uint8_t *bytes);

/*
 * The source's side of a DisplayPort output's link, for the sink's probe
 * and the training: the DPCD over the output's AUX channel, the patterns
 * of transcoder B, the swing of the output's PHY, and sleeps.  The
 * context is the output.  The table never changes.
 */
static const struct xe_dp_train_ops xe_outputs_dp_ops = {
	xe_outputs_dpcd,
	xe_outputs_pattern,
	xe_outputs_levels,
	xe_outputs_delay
};

/*
 * Lists the external outputs from the VBT and starts the hotplug thread.
 *
 * The outputs need the display engine the native display took over (its
 * power wells, DMC and DC states): without it there are none.  A device
 * whose VBT names no external port has none either, and its event
 * sequence stays 1.
 */
int
drv_xe_outputs_init(
	struct xe_device *device)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	struct xe_de *de;
	struct thread *thread;
	unsigned index;
	uint32_t cdclk_khz;
	int native;
	int error;

	/* Outputs made already are the answer. */
	if (device->outputs != NULL)
		return 0;

	/* The display engine the native display drives. */
	native = drv_xe_native_ready(device);
	if (!native)
		return ENOTSUP;
	de = drv_xe_native_de(device);
	if (de == NULL)
		return ENOTSUP;

	/* The outputs light pipe B, which a panel on another pipe than A may hold. */
	if (device->memory.planes[0].pipe != 0U) {
		kern_logf("xe: outputs: the panel is on pipe %c; no external outputs\n", 'A' + (int)device->memory.planes[0].pipe);
		return ENOTSUP;
	}

	/* Allocates the outputs. */
	outputs = kern_calloc(1U, sizeof(*outputs));
	if (outputs == NULL)
		return ENOMEM;

	/* The device, its display engine, the locks, the thread's queue, and the first event sequence. */
	outputs->device = device;
	outputs->de = de;
	outputs->direct.device = device;
	outputs->cdclk_floor_khz = drv_xe_native_cdclk_floor(device);
	(void)mutex_init(&outputs->lock, LOCK_RANK_DEVICE, "xe outputs");
	(void)mutex_init(&outputs->publish_lock, LOCK_RANK_DEVICE, "xe outputs publish");
	spin_init(&outputs->lease_lock, LOCK_RANK_DEVICE, "xe outputs lease");
	spin_init(&outputs->sequence_lock, LOCK_RANK_DEVICE, "xe outputs sequence");
	spin_init(&outputs->thread_lock, LOCK_RANK_DEVICE, "xe outputs thread");
	waitq_init(&outputs->thread_queue, "xe outputs");
	outputs->sequence = 1U;

	/* The ports the VBT names; none is no output. */
	error = drv_xe_ports_read(device, &outputs->ports);
	if (error != 0 || outputs->ports.count == 0U) {
		kern_free(outputs);
		return 0;
	}

	/* The PICA's power well every Type-C port shares. */
	outputs->pica.de = de;
	outputs->pica.users = 0U;

	/* One output per port: its display ID, the first generation, its Type-C ownership and AUX channel. */
	for (index = 0U; index < outputs->ports.count; index++) {
		output = &outputs->output[index];
		output->outputs = outputs;
		output->port = &outputs->ports.port[index];
		output->index = index;
		output->display_id = XE_OUTPUTS_FIRST_ID + index;
		output->generation = 1U;

		/* A Type-C port is owned before its lanes and AUX channel are used. */
		if (output->port->tc != XE_PORT_NO_TC) {
			drv_xe_tc_init(&output->tc, de, &outputs->pica, output->port);
			output->has_tc = 1U;
		}

		/* A port with an AUX channel reaches a DisplayPort sink. */
		if (output->port->aux != XE_PORT_NO_AUX) {
			error = drv_xe_aux_init(&output->aux, de, output->port->aux);
			if (error == 0)
				output->has_aux = 1U;
		}
	}

	/* The live status needs the ports' hotplug detection. */
	drv_xe_de_dc_off_get(de, XE_DC_OUTPUTS_START);
	drv_xe_ports_detect_enable(de, &outputs->ports);
	drv_xe_de_dc_off_put(de, XE_DC_OUTPUTS_START);

	/* The CD clock the modes are limited by, for the log. */
	cdclk_khz = outputs->cdclk_floor_khz;

	/* The device has the outputs from here on, so the thread's first poll finds them. */
	device->outputs = outputs;

	/* The thread counts as running from here on, so the stop always waits for it to leave. */
	outputs->running = 1U;
	error = kthread_create(xe_outputs_thread, outputs, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		kern_logf("xe: outputs: the hotplug thread could not be made: %d; no external outputs\n", error);
		outputs->running = 0U;
		device->outputs = NULL;
		kern_free(outputs);
		return error;
	}

	/* The thread reclaims itself when it leaves. */
	thread->detached = 1U;
	thread_start(thread);

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: outputs: %u external port(s), displays %u to %u; lit only for a lease holder's frames; CD clock %u kHz (modes to %u kHz)\n",
			outputs->ports.count,
			XE_OUTPUTS_FIRST_ID,
			XE_OUTPUTS_FIRST_ID + outputs->ports.count - 1U,
			cdclk_khz,
			2U * cdclk_khz);

	/* Succeeded: the outputs are listed and watched. */
	return 0;
}

/*
 * Stops the hotplug thread, turns the lit output dark and forgets the
 * outputs.
 *
 * The node is withdrawn already, so no display operation runs any more.
 */
void
drv_xe_outputs_fini(
	struct xe_device *device)
{
	struct xe_outputs *outputs;
	uint64_t observed;
	unsigned long irq;
	unsigned index;

	/* A device without outputs has nothing to stop. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	/* Asks the thread to leave and waits until it has. */
	irq = spin_lock_irqsave(&outputs->thread_lock);

	outputs->stop = 1U;
	waitq_wake_all(&outputs->thread_queue);

	/* Sleeps until the thread reports that it has left its loop. */
	while (outputs->running != 0U) {
		observed = waitq_sequence(&outputs->thread_queue);
		(void)waitq_sleep(&outputs->thread_queue, &outputs->thread_lock, observed, 0U, 0U);
	}

	spin_unlock_irqrestore(&outputs->thread_lock, irq);

	/* The lit output goes dark, every lease ends, and no Type-C port stays owned. */
	mutex_lock(&outputs->lock);

	xe_outputs_off(outputs);
	for (index = 0U; index < outputs->ports.count; index++) {
		if (outputs->output[index].owner != NULL)
			xe_outputs_end_lease(outputs, &outputs->output[index]);
		if (outputs->output[index].has_tc)
			drv_xe_tc_disconnect(&outputs->output[index].tc);
	}

	mutex_unlock(&outputs->lock);

	/* Forgets the outputs. */
	device->outputs = NULL;
	kern_free(outputs);
}

/*
 * Tells the outputs the GPU framework's handle of the node.
 *
 * The node's publication calls it after the registration, and its
 * withdrawal with NULL before the unregistration: the publish mutex
 * keeps a change being told from using a handle the withdrawal is
 * freeing.
 */
void
drv_xe_outputs_publish(
	struct xe_device *device,
	struct drv_gpu_device *gpu)
{
	struct xe_outputs *outputs;

	/* A device without outputs has no changes to tell. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	/* The handle the next change is told through. */
	mutex_lock(&outputs->publish_lock);

	outputs->gpu = gpu;

	mutex_unlock(&outputs->publish_lock);
}

/*
 * Moves the device's display event sequence on for a change of the
 * panel's display and tells the GPU framework.  Called without the
 * bootfb's lease mutex.
 */
void
drv_xe_outputs_panel_changed(
	struct xe_device *device)
{
	struct xe_outputs *outputs;
	uint64_t sequence;

	/* A device without outputs has no event sequence to move. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	/* The next sequence, under the outputs' mutex like the poll's. */
	mutex_lock(&outputs->lock);

	sequence = xe_outputs_advance(outputs);

	mutex_unlock(&outputs->lock);

	/* The hotplug registrations and the pollers hear of it. */
	xe_outputs_tell(outputs, sequence);
}

/*
 * Reports how many external outputs the node lists.
 */
unsigned
drv_xe_outputs_count(
	const struct xe_device *device)
{
	/* A device without outputs lists none. */
	if (device->outputs == NULL)
		return 0U;

	/* Succeeded: one per port, connected or not. */
	return device->outputs->ports.count;
}

/*
 * Reports whether pipe B's first plane scans a Tile4 frame out where it
 * lies on watermarks made for it: no lit output's plane has words for
 * linear rows alone (outputs.h).
 */
bool
drv_xe_outputs_tile4_scanout(
	struct xe_device *device)
{
	/* Without outputs no external plane limits the layouts. */
	if (device->outputs == NULL)
		return true;

	/* The words the latest lighting made. */
	return __atomic_load_n(&device->outputs->linear_only, __ATOMIC_RELAXED) == 0U;
}

/*
 * Reports the device's display event sequence; any context, no sleep.
 */
uint64_t
drv_xe_outputs_sequence(
	struct xe_device *device)
{
	struct xe_outputs *outputs;
	unsigned long irq;
	uint64_t sequence;

	/* A device without outputs has only its first topology. */
	outputs = device->outputs;
	if (outputs == NULL)
		return 1U;

	/* The sequence now. */
	irq = spin_lock_irqsave(&outputs->sequence_lock);

	sequence = outputs->sequence;

	spin_unlock_irqrestore(&outputs->sequence_lock, irq);

	/* Succeeded: the sequence is sampled. */
	return sequence;
}

/*
 * Reports nonzero when a session holds a lease of an external output with
 * that value: the lease values of the panel and of the outputs come from
 * one counter, so a value names one display.  It looks under the lease
 * lock alone, so a panel's request never waits for an external output's
 * lighting or latch.
 */
int
drv_xe_outputs_holds(
	struct xe_device *device,
	void *session,
	uint64_t lease)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	unsigned long irq;

	/* A device without outputs leases none. */
	outputs = device->outputs;
	if (outputs == NULL)
		return 0;

	/* Looks the lease up under the lease lock. */
	irq = spin_lock_irqsave(&outputs->lease_lock);

	output = xe_outputs_leased(outputs, session, lease);

	spin_unlock_irqrestore(&outputs->lease_lock, irq);

	/* An output with that holder and value. */
	if (output == NULL)
		return 0;

	/* Succeeded: the lease is an external output's. */
	return 1;
}

/*
 * Ends every lease of the external outputs a closing session still holds;
 * the lit one goes dark.
 */
void
drv_xe_outputs_session_close(
	struct xe_device *device,
	void *session)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	unsigned index;

	/* A device without outputs leases none. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	/* Each output the session holds. */
	mutex_lock(&outputs->lock);

	for (index = 0U; index < outputs->ports.count; index++) {
		output = &outputs->output[index];
		if (output->owner != session)
			continue;
		kern_logf("xe: outputs: display %u: the lease owner closed without releasing it\n", output->display_id);
		xe_outputs_end_lease(outputs, output);
	}

	mutex_unlock(&outputs->lock);
}

/*
 * Looks at every port's live status once and takes the changes in.
 *
 * A port whose state changed is probed again; a live port whose sink did
 * not answer is probed again while it has polls left.  The event sequence
 * moves once for all the outputs whose generation moved, inside the mutex
 * so a query never sees a new generation with an old sequence, and the
 * GPU framework is told after the mutex is let go.
 */
void
drv_xe_outputs_poll(
	struct xe_outputs *outputs)
{
	int moved;

	/* One look; a sleep's hold is a poll that does nothing. */
	(void)xe_outputs_poll_step(outputs, &moved);
}

/*
 * One look at every port's live status, as the poll takes it.  Returns 0
 * with *moved 1 when an output's topology changed (the sequence moved and
 * the GPU framework was told), or EBUSY with nothing looked at while a
 * sleep holds the outputs.
 */
static int
xe_outputs_poll_step(
	struct xe_outputs *outputs,
	int *moved_out)
{
	struct xe_output *output;
	unsigned live[XE_PORTS_MAX];
	unsigned changed;
	unsigned index;
	uint64_t sequence;
	int topology;
	int moved;
	int error;

	*moved_out = 0;

	/* Reads and filters the live status of every port, and takes each change in. */
	mutex_lock(&outputs->lock);

	/* A sleep holds the outputs: no port is looked at (the thread is parked, so this is for a poll that began before). */
	if (drv_xe_display_held(outputs->device, XE_HOLD_OUTPUTS)) {
		mutex_unlock(&outputs->lock);
		return EBUSY;
	}

	drv_xe_ports_live(outputs->de, &outputs->ports, live);
	changed = drv_xe_ports_debounce(&outputs->debounce, live, outputs->ports.count);
	moved = 0;
	for (index = 0U; index < outputs->ports.count; index++) {
		output = &outputs->output[index];

		/* A port whose state changed: probed again, the generation moved when a sink came or went. */
		if ((changed & (1U << index)) != 0U) {
			topology = xe_outputs_change(outputs, output, outputs->debounce.state[index]);
			if (topology)
				moved = 1;
			continue;
		}

		/* A live port without a sink that has polls left is probed again. */
		if (output->live == 0U || output->connected || output->retries == 0U)
			continue;
		output->retries--;
		error = xe_outputs_probe(outputs, output);
		if (error != 0)
			continue;

		/* The sink answered at last: a new topology of the output. */
		output->connected = 1U;
		output->retries = 0U;
		output->generation++;
		output->failures = 0U;
		output->limited = 0U;
		moved = 1;
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: outputs: display %u: %s sink with %u mode(s) after a retry, generation %llu\n",
				output->display_id,
				xe_outputs_signal_name(output->connector.signal),
				(unsigned)output->connector.modes.count,
				(unsigned long long)output->generation);
	}

	/* One new sequence for the poll's changes. */
	sequence = 0U;
	if (moved)
		sequence = xe_outputs_advance(outputs);

	mutex_unlock(&outputs->lock);

	/* The hotplug registrations and the pollers hear of a new sequence. */
	if (moved)
		xe_outputs_tell(outputs, sequence);

	/* Succeeded: whether a topology changed. */
	*moved_out = moved;
	return 0;
}

/*
 * Describes an external output (the display query operation for the
 * ordinals after the panel's): its connection, the flags, one plane in
 * BGRA or RGBA, its modes' sizes, the sink's physical size and the
 * output's key.
 */
int
drv_xe_outputs_query(
	struct xe_device *device,
	uint32_t index,
	struct gpu_display_info *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	const struct xe_connector *connector;
	const struct gpu_display_timing *current;
	struct drv_pci_address address;
	char port_name[16];
	unsigned limited;
	unsigned lit;
	int other;

	/* Only the listed outputs exist. */
	outputs = device->outputs;
	if (outputs == NULL || index >= outputs->ports.count)
		return EINVAL;
	output = &outputs->output[index];
	connector = &output->connector;

	/* Samples the output under the mutex. */
	mutex_lock(&outputs->lock);

	/* Limited by its own failed lighting, or while another external output is claimed. */
	limited = output->limited;
	other = xe_outputs_other_claimed(outputs, output);
	if (other)
		limited = 1U;
	lit = 0U;
	if (outputs->lit == output && (outputs->steps & XE_LIT_PIPE) != 0U)
		lit = 1U;

	/* The output, its generation and its flags. */
	request->display_id = output->display_id;
	request->generation = output->generation;
	request->flags = drv_xe_outputs_flags(output->connected, limited, lit);

	/* One plane, the two packed formats, and the largest frame taken. */
	request->plane_count = 1U;
	request->formats = GPU_DISPLAY_FORMAT_BGRA8888 | GPU_DISPLAY_FORMAT_RGBA8888;
	request->max_frame_bytes = XE_OUTPUTS_MAX_FRAME_BYTES;

	/* No sink: no size. */
	request->current_width = 0U;
	request->current_height = 0U;
	request->preferred_width = 0U;
	request->preferred_height = 0U;
	request->max_width = 0U;
	request->max_height = 0U;
	request->refresh_millihz = 0U;
	request->physical_width_mm = 0U;
	request->physical_height_mm = 0U;

	/* A sink: the lit mode or the default one as current, the default as preferred, the largest, its physical size. */
	if (output->connected && connector->modes.count != 0U) {
		current = &connector->modes.modes[0];
		if (lit)
			current = &outputs->timing;
		request->current_width = current->h_active;
		request->current_height = current->v_active;
		request->refresh_millihz = current->refresh_mhz;
		request->preferred_width = connector->modes.modes[0].h_active;
		request->preferred_height = connector->modes.modes[0].v_active;
		xe_outputs_largest(connector, &request->max_width, &request->max_height);
		request->physical_width_mm = connector->edid.width_mm;
		request->physical_height_mm = connector->edid.height_mm;
	}

	mutex_unlock(&outputs->lock);

	/* The output's key: the GPU's place, the port's kind and name. */
	drv_pci_device_address(device->pci, &address);
	drv_xe_outputs_port_name(output->port, port_name, sizeof(port_name));
	kern_snprintf(request->name,
		      sizeof(request->name),
		      "zedbsd-port-v1:pci:%04x:%02x:%02x.%x:%s",
		      (unsigned)address.segment,
		      (unsigned)address.bus,
		      (unsigned)address.device,
		      (unsigned)address.function,
		      port_name);

	/* Succeeded: the output is described. */
	return 0;
}

/*
 * Enumerates or checks a mode of an external output (the display mode
 * operation): the modes the probe listed, the default first; an output
 * without a sink lists none.
 */
int
drv_xe_outputs_mode(
	struct xe_device *device,
	struct gpu_display_mode *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	const struct gpu_display_timing *timing;
	uint32_t index;
	uint32_t count;
	int error;

	/* Only a listed output of its current generation. */
	outputs = device->outputs;
	if (outputs == NULL)
		return ENOENT;
	output = xe_outputs_find(outputs, request->display_id);
	if (output == NULL)
		return ENOENT;

	/* Reads the modes under the mutex. */
	mutex_lock(&outputs->lock);

	if (request->generation != output->generation) {
		mutex_unlock(&outputs->lock);
		return ESTALE;
	}

	/* The modes listed: none without a sink. */
	count = 0U;
	if (output->connected)
		count = output->connector.modes.count;

	/* Enumeration: the listed mode at the index. */
	if (request->operation == GPU_DISPLAY_MODE_ENUMERATE) {
		request->count = count;
		error = 0;
		if (request->index != GPU_DISPLAY_COUNT_ONLY) {
			if (request->index >= count) {
				error = EINVAL;
			} else {
				timing = &output->connector.modes.modes[request->index];
				request->width = timing->h_active;
				request->height = timing->v_active;
				request->refresh_millihz = timing->refresh_mhz;
			}
		}
		mutex_unlock(&outputs->lock);
		return error;
	}

	/* Validation: a listed mode of that size, at its rate or the first of that size for rate 0. */
	error = EINVAL;
	if (count != 0U && request->width != 0U && request->height != 0U)
		error = drv_xe_connector_find(&output->connector, request->width, request->height, request->refresh_millihz, &index);
	if (error == 0)
		request->refresh_millihz = output->connector.modes.modes[index].refresh_mhz;

	mutex_unlock(&outputs->lock);

	/* A mode not listed is refused. */
	if (error != 0) {
		kern_logf("xe: outputs: display %u: mode %ux%u@%u mHz is not listed\n",
		    output->display_id,
		    request->width,
		    request->height,
		    request->refresh_millihz);
		return EINVAL;
	}

	/* Succeeded: a present of the mode switches to it. */
	return 0;
}

/*
 * Copies an external output's EDID as its generation keeps it (the
 * display EDID operation); an output without a sink has none (length 0).
 */
int
drv_xe_outputs_edid(
	struct xe_device *device,
	struct gpu_display_edid *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	uint32_t length;

	/* Only a listed output of its current generation. */
	outputs = device->outputs;
	if (outputs == NULL)
		return ENOENT;
	output = xe_outputs_find(outputs, request->display_id);
	if (output == NULL)
		return ENOENT;

	/* Copies the EDID under the mutex. */
	mutex_lock(&outputs->lock);

	if (request->generation != output->generation) {
		mutex_unlock(&outputs->lock);
		return ESTALE;
	}

	/* The whole blocks kept, at most what the request holds. */
	length = 0U;
	if (output->connected)
		length = output->connector.edid_length;
	request->total = length;
	if (length > GPU_DISPLAY_EDID_MAX)
		length = GPU_DISPLAY_EDID_MAX;
	request->length = length;
	if (length != 0U)
		kern_memcpy(request->data, output->connector.edid_bytes, length);

	mutex_unlock(&outputs->lock);

	/* Succeeded: the EDID is copied. */
	return 0;
}

/*
 * Gives a session the lease of an external output (the display claim
 * operation for displays after the panel).
 *
 * Nothing is written: the first frame lights the output.  The lease is
 * the output's alone, apart from the panel's; one external output is
 * claimed at a time, since one is lit at a time.
 */
int
drv_xe_outputs_claim(
	struct xe_device *device,
	void *session,
	struct gpu_display_claim *request,
	uint64_t lease)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	unsigned long irq;
	int other;

	/* Only plane 0 of a listed output. */
	outputs = device->outputs;
	if (outputs == NULL)
		return ENOENT;
	output = xe_outputs_find(outputs, request->display_id);
	if (output == NULL)
		return ENOENT;
	if (request->plane_index != 0U)
		return EINVAL;

	/* Takes the lease under the mutex, as the output's state allows. */
	mutex_lock(&outputs->lock);

	/* Another generation is stale. */
	if (request->generation != output->generation) {
		mutex_unlock(&outputs->lock);
		return ESTALE;
	}

	/* An output without a sink cannot be shown on. */
	if (!output->connected) {
		mutex_unlock(&outputs->lock);
		return ENXIO;
	}

	/* A leased output is busy. */
	if (output->owner != NULL) {
		mutex_unlock(&outputs->lock);
		return EBUSY;
	}

	/* A limited output, or another claimed, is the limit of the outputs shown at once. */
	other = xe_outputs_other_claimed(outputs, output);
	if (output->limited || other) {
		mutex_unlock(&outputs->lock);
		return ENOSPC;
	}

	/* The session holds the lease with no presentation yet. */
	irq = spin_lock_irqsave(&outputs->lease_lock);

	output->owner = session;
	output->lease = lease;

	spin_unlock_irqrestore(&outputs->lease_lock, irq);

	output->lease_start = output->sequence;
	output->present_tick = 0U;
	request->lease = lease;

	mutex_unlock(&outputs->lock);

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: outputs: display %u: lease %llu claimed; dark until its first frame\n",
			output->display_id,
			(unsigned long long)lease);

	/* Succeeded: the session holds the output. */
	return 0;
}

/*
 * Ends a lease of an external output (the display release operation);
 * the lit output goes dark before this returns.
 */
int
drv_xe_outputs_release(
	struct xe_device *device,
	void *session,
	const struct gpu_display_release *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;

	/* A device without outputs leases none. */
	outputs = device->outputs;
	if (outputs == NULL)
		return EINVAL;

	/* Ends the lease under the mutex, only for its holder. */
	mutex_lock(&outputs->lock);

	output = xe_outputs_leased(outputs, session, request->lease);
	if (output == NULL) {
		mutex_unlock(&outputs->lock);
		return EINVAL;
	}

	xe_outputs_end_lease(outputs, output);

	mutex_unlock(&outputs->lock);

	/* Succeeded: the output is free and dark. */
	return 0;
}

/*
 * Shows a frame of the leased external output (the display present
 * operation).
 *
 * The frame's size and rate pick a listed mode.  The first frame lights
 * the output in that mode; a frame of another mode turns the output dark
 * and lights it in the new one (and back in the old one when that fails,
 * the present failing); any other frame waits for the flip before it to
 * latch, is copied into the buffer the plane does not show, and the flip
 * to that buffer is armed.  The frame is adopted at the next vertical
 * blank.
 */
int
drv_xe_outputs_present(
	struct xe_device *device,
	void *session,
	struct xe_user_object *frame,
	struct gpu_display_present *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	struct xe_frame_layout layout;
	uint32_t index;
	uint32_t old_index;
	int error;

	/* A device without outputs leases none. */
	outputs = device->outputs;
	if (outputs == NULL)
		return EINVAL;

	/* Where the frame lies: linear rows as presented, or the Tile4 image its export recorded. */
	error = drv_xe_frame_layout(frame, request, &layout);
	if (error != 0)
		return error;

	/* Checks the lease and shows the frame under the mutex. */
	mutex_lock(&outputs->lock);

	/* Only the lease holder presents. */
	output = xe_outputs_leased(outputs, session, request->lease);
	if (output == NULL) {
		mutex_unlock(&outputs->lock);
		return EINVAL;
	}

	/* Only the output's current generation. */
	if (request->generation != output->generation) {
		mutex_unlock(&outputs->lock);
		return ESTALE;
	}

	/* An output without a sink shows nothing. */
	if (!output->connected) {
		mutex_unlock(&outputs->lock);
		return ENXIO;
	}

	/* An output whose lightings failed is not lit again until its generation moves. */
	if (output->limited) {
		mutex_unlock(&outputs->lock);
		return EIO;
	}

	/* The listed mode of the frame's size and rate. */
	error = drv_xe_connector_find(&output->connector, request->width, request->height, request->refresh_millihz, &index);
	if (error != 0) {
		mutex_unlock(&outputs->lock);
		kern_logf("xe: outputs: display %u: a frame of %ux%u@%u mHz names no listed mode\n",
		    output->display_id,
		    request->width,
		    request->height,
		    request->refresh_millihz);
		return EINVAL;
	}

	/* A sleep holds the outputs: nothing is lit or shown, and the frame counts as presented (the next one after the wake lights the output). */
	if (drv_xe_display_held(device, XE_HOLD_OUTPUTS)) {
		output->sequence++;
		output->present_tick = clock_ticks();
		request->sequence = output->sequence;

		mutex_unlock(&outputs->lock);

		return 0;
	}

	if (outputs->lit != NULL && outputs->lit != output) {
		/* Another output is lit (its lease is ending): one at a time. */
		mutex_unlock(&outputs->lock);
		return EBUSY;
	} else if (outputs->lit != output) {
		/*
		 * The first frame lights the output on a black buffer.  One
		 * failure may be the mode's: a client that tried another mode
		 * leases the output again and presents the mode it had.  The
		 * second failure in a row limits the output.
		 */
		error = xe_outputs_light(outputs, output, index);
		if (error != 0) {
			output->failures++;
			if (output->failures >= XE_OUTPUTS_LIGHT_FAILURES)
				output->limited = 1U;
			mutex_unlock(&outputs->lock);
			return EIO;
		}
		output->failures = 0U;
	} else if (index != outputs->mode_index) {
		/* Another mode: dark, then lit in the new mode, or back in the old one. */
		old_index = outputs->mode_index;
		kern_logf_debug(KERN_LOG_CLASS_XE,
				"xe: outputs: display %u: the mode changes to %ux%u@%u mHz\n",
				output->display_id,
				request->width,
				request->height,
				request->refresh_millihz);
		xe_outputs_off(outputs);
		error = xe_outputs_light(outputs, output, index);
		if (error != 0) {
			error = xe_outputs_light(outputs, output, old_index);
			if (error != 0)
				output->limited = 1U;
			mutex_unlock(&outputs->lock);
			return EIO;
		}
	}

	/* The frame on the plane: where it lies when it can be, else copied. */
	error = xe_outputs_show(outputs, output, frame, &layout, request->flags);
	if (error != 0) {
		mutex_unlock(&outputs->lock);
		return error;
	}

	/* The frame is armed: the sequence advances. */
	output->sequence++;
	output->present_tick = clock_ticks();
	request->sequence = output->sequence;

	mutex_unlock(&outputs->lock);

	/* Succeeded: the frame shows from the next vertical blank. */
	return 0;
}

/*
 * Waits until the newest flip of the leased external output latched (the
 * display wait operation), at most a second.
 */
int
drv_xe_outputs_wait(
	struct xe_device *device,
	void *session,
	struct gpu_display_wait *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	uint64_t timeout_ns;
	uint64_t timeout_ms;
	int error;

	/* A device without outputs leases none. */
	outputs = device->outputs;
	if (outputs == NULL)
		return EINVAL;

	/* The time the wait may take, in whole milliseconds. */
	timeout_ns = request->timeout_ns;
	if (timeout_ns > XE_OUTPUTS_WAIT_MAX_NS)
		timeout_ns = XE_OUTPUTS_WAIT_MAX_NS;
	timeout_ms = (timeout_ns + XE_OUTPUTS_NS_MS - 1U) / XE_OUTPUTS_NS_MS;

	/* Reads the lease and waits under the mutex. */
	mutex_lock(&outputs->lock);

	/* Only the lease holder waits, and only for a sequence it presented. */
	output = xe_outputs_leased(outputs, session, request->lease);
	if (output == NULL || request->sequence > output->sequence) {
		mutex_unlock(&outputs->lock);
		return EINVAL;
	}

	/* Nothing has been presented in this lease yet. */
	if (output->sequence == output->lease_start) {
		mutex_unlock(&outputs->lock);
		return EAGAIN;
	}

	/* A sleep holds the outputs: the frames it took were not shown, and the newest counts as adopted. */
	if (drv_xe_display_held(device, XE_HOLD_OUTPUTS)) {
		request->completed_sequence = output->sequence;
		request->present_time_ns = kern_ticks_to_ns(output->present_tick);
		request->generation = output->generation;

		mutex_unlock(&outputs->lock);

		return 0;
	}

	/* An output that went dark (its sink went) adopts nothing. */
	if (outputs->lit != output) {
		mutex_unlock(&outputs->lock);
		return ENXIO;
	}

	/* The newest flip's latch: not yet is EAGAIN without a wait, ETIMEDOUT after one. */
	error = xe_outputs_wait_latch(outputs, output, timeout_ms);
	if (error != 0) {
		mutex_unlock(&outputs->lock);
		if (request->timeout_ns == 0U)
			return EAGAIN;
		return ETIMEDOUT;
	}

	/* The newest sequence, the tick its latch was seen at, and the generation. */
	request->completed_sequence = output->sequence;
	request->present_time_ns = kern_ticks_to_ns(output->present_tick);
	request->generation = output->generation;

	mutex_unlock(&outputs->lock);

	/* Succeeded: the sequence has been adopted. */
	return 0;
}

/*
 * Answers a power change of an external output (the display power
 * operation): the outputs have no power control.
 */
int
drv_xe_outputs_power(
	struct xe_device *device,
	void *session,
	const struct gpu_display_power *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	uint64_t generation;

	UNUSED_PARAMETER(session);

	/* Only a listed output. */
	outputs = device->outputs;
	if (outputs == NULL)
		return ENOENT;
	output = xe_outputs_find(outputs, request->display_id);
	if (output == NULL)
		return ENOENT;

	/* Samples the generation under the mutex. */
	mutex_lock(&outputs->lock);

	generation = output->generation;

	mutex_unlock(&outputs->lock);

	/* Another generation is stale. */
	if (request->generation != generation)
		return ESTALE;

	/* Succeeded in refusing: no power control. */
	return EOPNOTSUPP;
}

/*
 * Reports the refresh boundaries of an external output (the display
 * refresh operation): pipe B's frame counter while the output is lit.  A
 * dark output makes no boundary: a zero cursor is answered with the count
 * so far, any other times out.
 */
int
drv_xe_outputs_refresh(
	struct xe_device *device,
	struct gpu_display_refresh *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	uint64_t timeout_ns;
	uint64_t deadline;
	uint64_t generation;
	uint64_t count;
	uint64_t now;
	uint32_t counter;
	int lit;

	/* Only a listed output. */
	outputs = device->outputs;
	if (outputs == NULL)
		return ENOENT;
	output = xe_outputs_find(outputs, request->display_id);
	if (output == NULL)
		return ENOENT;

	/* Looks at the frame counter until it passes the cursor or the time runs out. */
	timeout_ns = request->timeout_ns;
	if (timeout_ns > XE_OUTPUTS_WAIT_MAX_NS)
		timeout_ns = XE_OUTPUTS_WAIT_MAX_NS;
	deadline = clock_ticks() + kern_ns_to_ticks(timeout_ns);
	for (;;) {
		/* The count now: the lit output's counter read, a dark one's kept. */
		mutex_lock(&outputs->lock);

		generation = output->generation;
		lit = 0;
		if (outputs->lit == output && (outputs->steps & XE_LIT_PIPE) != 0U && !drv_xe_display_held(device, XE_HOLD_OUTPUTS))
			lit = 1;
		if (lit) {
			counter = drv_xe_pipe_frame(outputs->de);
			outputs->refresh_count = drv_xe_outputs_count_advance(outputs->refresh_count, &outputs->frame_last, counter);
		}
		count = outputs->refresh_count;

		mutex_unlock(&outputs->lock);

		/* Another generation is stale. */
		if (request->generation != 0U && request->generation != generation)
			return ESTALE;

		/* A count above the cursor (any count for a zero cursor) is the answer. */
		if (request->cursor == 0U || (lit && count > request->cursor)) {
			request->sequence = count;
			request->time_ns = kern_ticks_to_ns(clock_ticks());
			request->flags = 0U;
			return 0;
		}

		/* A dark output makes no boundary. */
		if (!lit)
			return ETIMEDOUT;

		/* The time ran out before the next boundary. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps a little before looking again. */
		sched_sleep(now + kern_ms_to_ticks(XE_OUTPUTS_POLL_LATCH_MS));
	}
}

/*
 * Answers the scanout constraints of an external output: shared frames
 * the plane scans out where they lie, or copied ones; BGRA or RGBA; rows
 * on 128 bytes, a shared frame starting on a page; any placement.
 */
int
drv_xe_outputs_constraints(
	struct xe_device *device,
	struct gpu_scanout_constraints *request)
{
	struct xe_outputs *outputs;
	struct xe_output *output;
	uint64_t generation;

	/* Only a listed output of its current generation. */
	outputs = device->outputs;
	if (outputs == NULL)
		return ENOENT;
	output = xe_outputs_find(outputs, request->display_id);
	if (output == NULL)
		return ENOENT;

	/* Samples the generation under the mutex. */
	mutex_lock(&outputs->lock);

	generation = output->generation;

	mutex_unlock(&outputs->lock);

	/* Another generation is stale. */
	if (request->generation != generation)
		return ESTALE;

	/* A shared frame is flipped to where it lies, starting on a page; any other is copied. */
	request->flags = GPU_SCANOUT_SHARED | GPU_SCANOUT_COPY;
	request->formats = GPU_DISPLAY_FORMAT_BGRA8888 | GPU_DISPLAY_FORMAT_RGBA8888;
	request->stride_alignment = XE_OUTPUTS_ALIGN;
	request->offset_alignment = XE_OUTPUTS_PAGE_BYTES;
	request->placement = 0U;
	request->max_dma_address = 0U;

	/* Succeeded: the constraints are filled in. */
	return 0;
}

/*
 * Works out what the source drives on a DisplayPort port.
 */
void
drv_xe_outputs_source(
	const struct xe_port *port,
	unsigned tc_lanes,
	struct xe_dp_source *source)
{
	/* Four lanes, fewer when the Type-C pin assignment gives fewer. */
	source->max_lanes = XE_DP_LANES_MAX;
	if (tc_lanes != 0U && tc_lanes < source->max_lanes)
		source->max_lanes = tc_lanes;

	/* Fewer when the VBT says so. */
	if (port->max_lanes != 0U && port->max_lanes < source->max_lanes)
		source->max_lanes = port->max_lanes;

	/* HBR3, lower when the VBT says so. */
	source->max_rate_khz = XE_OUTPUTS_HBR3_KHZ;
	if (port->max_link_khz != 0U && port->max_link_khz < source->max_rate_khz)
		source->max_rate_khz = port->max_link_khz;
}

/*
 * Works out the power demand of the panel and one external output.
 *
 * The demand only raises the PUnit's words, so the counts are the least
 * the two pipes need: the panel's PHY and, unless the external port is a
 * Type-C one (which the demand does not count), its PHY, with a PLL each
 * and the CD clock's.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_pmdemand.c
 * (intel_pmdemand_update_max_ddiclk(): the highest port clock in MHz,
 * rounded up; intel_pmdemand_update_active_non_tc_phys(): the PHYs that
 * are not Type-C ones).
 */
void
drv_xe_outputs_demand(
	const struct xe_port *port,
	uint32_t port_clock_khz,
	struct xe_pmdemand *demand)
{
	/* Two pipes on the display buffer's slices. */
	demand->pipes = XE_OUTPUTS_PIPES;
	demand->dbufs = XE_OUTPUTS_DBUFS;

	/* The panel's PHY, and the external one unless it is a Type-C PHY; a PLL each and the CD clock's. */
	demand->phys = XE_OUTPUTS_PANEL_PHYS;
	if (port->tc == XE_PORT_NO_TC)
		demand->phys++;
	demand->plls = demand->phys + XE_OUTPUTS_CDCLK_PLLS;

	/* The port's clock in MHz, rounded up, and the voltage it needs. */
	demand->ddiclk_mhz = (port_clock_khz + 999U) / 1000U;
	demand->voltage = drv_xe_pipe_ddi_voltage(port_clock_khz);
}

/*
 * Reports an external output's flags.
 */
uint32_t
drv_xe_outputs_flags(
	unsigned connected,
	unsigned limited,
	unsigned lit)
{
	uint32_t flags;

	/* Every output presents whole frames in order. */
	flags = GPU_DISPLAY_FIFO;

	/* Without a sink nothing more holds. */
	if (!connected)
		return flags;

	/* A sink: connected, shared frames scanned out where they lie, and a present of another listed mode switches to it. */
	flags |= GPU_DISPLAY_CONNECTED | GPU_DISPLAY_BLOB | GPU_DISPLAY_ATOMIC_MODE_PRESENT;

	/* Limited while it cannot be lit now. */
	if (limited)
		flags |= GPU_DISPLAY_LIMITED;

	/* Lit: a frame on it, and pipe B's frame counter as its refresh boundaries. */
	if (lit)
		flags |= GPU_DISPLAY_ACTIVE | GPU_DISPLAY_REFRESH_COUNTER;

	/* Succeeded: the flags. */
	return flags;
}

/*
 * Writes a port's kind and name for the output's key: "dp" for a port
 * that carries DisplayPort, else "hdmi"; A or B, or TC1 to TC4.
 */
void
drv_xe_outputs_port_name(
	const struct xe_port *port,
	char *name,
	size_t size)
{
	const char *kind;

	/* The kind the port's connector carries, which a sink does not change. */
	kind = "hdmi";
	if ((port->signals & XE_SIGNAL_DP) != 0U)
		kind = "dp";

	/* The port: A and B, then the Type-C ports. */
	if (port->ddi >= XE_PORT_TC1) {
		kern_snprintf(name, size, "%s:TC%u", kind, port->ddi - XE_PORT_TC1 + 1U);
		return;
	}

	/* Succeeded: a port by its letter. */
	kern_snprintf(name, size, "%s:%c", kind, (int)('A' + port->ddi));
}

/*
 * Advances the refresh count by the frames the counter moved.
 *
 * The 32-bit counter wraps; the difference taken in 32 bits counts the
 * frames across a wrap.
 */
uint64_t
drv_xe_outputs_count_advance(
	uint64_t count,
	uint32_t *last,
	uint32_t counter)
{
	uint32_t frames;

	/* The frames since the last read. */
	frames = counter - *last;
	*last = counter;

	/* Succeeded: the count moved on by them. */
	return count + frames;
}

/*
 * Runs the hotplug thread: a poll, then a sleep of XE_OUTPUTS_POLL_MS, until
 * the outputs stop.  At the head of each round, before it polls, a park
 * asked for stops it there (parked set) until the park ends or the stop; it
 * polls at once when the park ends, and a park asked for during its sleep
 * ends the sleep.
 */
static void
xe_outputs_thread(
	void *argument)
{
	struct xe_outputs *outputs;
	uint64_t deadline;
	uint64_t observed;
	uint64_t now;
	unsigned long irq;
	unsigned stop;

	outputs = argument;

	/* Polls, then sleeps until the next poll or the stop. */
	for (;;) {
		/* A park stops the thread here, before it looks at a port, and tells the one that asked. */
		irq = spin_lock_irqsave(&outputs->thread_lock);

		while (outputs->park != 0U && outputs->stop == 0U) {
			outputs->parked = 1U;
			waitq_wake_all(&outputs->thread_queue);

			/* A runtime sleep's park looks at the ports now and then; any other park sleeps until it ends. */
			deadline = 0U;
			if (outputs->runtime != 0U) {
				if (outputs->runtime_due == 0U)
					outputs->runtime_due = clock_ticks() + kern_ms_to_ticks(XE_OUTPUTS_RUNTIME_POLL_MS);
				deadline = outputs->runtime_due;
			}

			/* The look is due: the thread gives the lock back, wakes the device for it and parks again (or goes on when the wake ended the park). */
			if (deadline != 0U && clock_ticks() >= deadline) {
				outputs->runtime_due = 0U;

				spin_unlock_irqrestore(&outputs->thread_lock, irq);

				xe_outputs_runtime_poll(outputs);

				irq = spin_lock_irqsave(&outputs->thread_lock);

				continue;
			}

			observed = waitq_sequence(&outputs->thread_queue);
			(void)waitq_sleep(&outputs->thread_queue, &outputs->thread_lock, observed, deadline, 0U);
		}
		outputs->parked = 0U;
		stop = outputs->stop;

		spin_unlock_irqrestore(&outputs->thread_lock, irq);

		/* A stop ends the polls. */
		if (stop != 0U)
			break;

		drv_xe_outputs_poll(outputs);

		/* Sleeps until the next poll is due, unless asked to stop or to park. */
		irq = spin_lock_irqsave(&outputs->thread_lock);

		deadline = clock_ticks() + kern_ms_to_ticks(XE_OUTPUTS_POLL_MS);
		while (outputs->stop == 0U && outputs->park == 0U) {
			now = clock_ticks();
			if (now >= deadline)
				break;
			observed = waitq_sequence(&outputs->thread_queue);
			(void)waitq_sleep(&outputs->thread_queue, &outputs->thread_lock, observed, deadline, 0U);
		}
		stop = outputs->stop;

		spin_unlock_irqrestore(&outputs->thread_lock, irq);

		/* A stop ends the polls. */
		if (stop != 0U)
			break;
	}

	/* Reports that the thread has left, so the stop goes on. */
	irq = spin_lock_irqsave(&outputs->thread_lock);

	outputs->running = 0U;
	waitq_wake_all(&outputs->thread_queue);

	spin_unlock_irqrestore(&outputs->thread_lock, irq);
}

/*
 * One look at the ports of a device in the runtime sleep: the device is
 * woken (a get, which the resume's unpark answers by ending the thread's
 * park), the ports are looked at twice (a change tells the sessions as a
 * poll does), and the device is given back, so it sleeps again after its
 * delay.  Called by the hotplug thread, with no lock held.
 */
static void
xe_outputs_runtime_poll(
	struct xe_outputs *outputs)
{
	struct xe_device *device;
	int changed;
	int error;

	device = outputs->device;

	/* Wakes the device. */
	error = drv_xe_rpm_get(&device->rpm);
	if (error != 0) {
		kern_logf("xe: outputs: the device could not wake for the periodic look at the ports: %d\n", error);
		return;
	}

	/* Looks at the ports; the device is awake until the look is over. */
	changed = 0;
	(void)drv_xe_outputs_poll_once(outputs, &changed);
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: outputs: periodic look at the ports while the device sleeps: %s\n", (changed != 0) ? "a change" : "no change");

	/* The device may sleep again after its delay. */
	drv_xe_rpm_put(&device->rpm);
}

/*
 * Takes a port's new state in: a lit output goes dark, the port is probed
 * again (when live), and the generation moves when a sink came, went or
 * was replaced.  The caller holds the mutex.  Reports nonzero when the
 * generation moved.
 */
static int
xe_outputs_change(
	struct xe_outputs *outputs,
	struct xe_output *output,
	unsigned live)
{
	unsigned had_sink;
	int error;

	/* Whether a sink was there before the change. */
	had_sink = output->connected;

	/* Whatever the port shows now, a lit output goes dark: its sink went or was replaced. */
	if (outputs->lit == output) {
		kern_logf("xe: outputs: display %u: the port changed while lit; it goes dark\n", output->display_id);
		xe_outputs_off(outputs);
	}

	/* The new state, no sink until the probe finds one. */
	output->live = live;
	output->connected = 0U;
	output->retries = 0U;

	/* A live port is probed; one whose sink did not answer is probed again later, unless it is Thunderbolt or names no mode. */
	if (live != 0U) {
		error = xe_outputs_probe(outputs, output);
		if (error == 0) {
			output->connected = 1U;
		} else if (error != ENOTSUP && error != ENOENT) {
			output->retries = XE_OUTPUTS_RETRIES;
		}

		/* A probe that failed is for everyone; an answered one only for a reader of the diagnostics. */
		if (error != 0) {
			kern_logf("xe: outputs: display %u: live 0x%x, %s sink (%d), %u mode(s)\n",
			    output->display_id,
			    live,
			    xe_outputs_signal_name(output->connector.signal),
			    error,
			    (unsigned)output->connector.modes.count);
		} else {
			kern_logf_debug(KERN_LOG_CLASS_XE,
					"xe: outputs: display %u: live 0x%x, %s sink (%d), %u mode(s)\n",
					output->display_id,
					live,
					xe_outputs_signal_name(output->connector.signal),
					error,
					(unsigned)output->connector.modes.count);
		}
	}

	/* No sink before or after: the topology stays. */
	if (!had_sink && !output->connected)
		return 0;

	/* A new topology of the output: its generation moves and its limit is lifted. */
	output->generation++;
	output->failures = 0U;
	output->limited = 0U;
	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: outputs: display %u: %s, generation %llu\n",
			output->display_id,
			(output->connected != 0U) ? "connected" : "disconnected",
			(unsigned long long)output->generation);

	/* Succeeded: the generation moved. */
	return 1;
}

/*
 * Probes the sink on a live port, with the DC states held off: a Type-C
 * port connected (for one lane) and let go again unless the output is
 * lit, a DisplayPort sink over AUX, else an HDMI or DVI sink on the DDC.
 * The modes are limited by twice the present CD clock.  The caller holds
 * the mutex.  Returns 0 with the connector, or the reason there is no
 * sink: ENXIO, ENOTSUP for Thunderbolt, ENOENT for no listed mode,
 * ETIMEDOUT.
 */
static int
xe_outputs_probe(
	struct xe_outputs *outputs,
	struct xe_output *output)
{
	const struct xe_port *port;
	struct xe_dp_source source;
	uint32_t pixel_max_khz;
	unsigned tc_lanes;
	int error;

	port = output->port;

	/* A probe starts from no sink, so a failed one keeps no old EDID. */
	kern_memset(&output->connector, 0, sizeof(output->connector));

	/* The DC states stay off while the AUX channel and the DDC are used. */
	drv_xe_de_dc_off_get(outputs->de, XE_DC_PROBE);

	/* A Type-C port is owned first (its AUX channel needs the PICA); its pin assignment bounds the lanes. */
	tc_lanes = 0U;
	if (output->has_tc) {
		error = drv_xe_tc_connect(&output->tc, output->live, 1U);
		if (error != 0) {
			drv_xe_de_dc_off_put(outputs->de, XE_DC_PROBE);
			return error;
		}
		tc_lanes = output->tc.max_lanes;
	}

	/*
	 * The highest pixel clock the base CD clock carries: the overlay may run
	 * the clock higher for a while but never lower, so a mode that the base
	 * carries is carried at every moment, and one it does not is not offered.
	 */
	pixel_max_khz = 2U * outputs->cdclk_floor_khz;

	/* A DisplayPort sink answers its capabilities over AUX. */
	error = ENXIO;
	if ((port->signals & XE_SIGNAL_DP) != 0U && output->has_aux) {
		drv_xe_outputs_source(port, tc_lanes, &source);
		drv_xe_aux_power(&output->aux, 1);
		error = drv_xe_connector_probe_dp(&output->connector,
						  port,
						  &xe_outputs_dp_ops,
						  output,
						  xe_outputs_aux_edid,
						  output,
						  &source,
						  pixel_max_khz);
		drv_xe_aux_power(&output->aux, 0);
	}

	/* Without one, an HDMI or DVI sink answers its EDID on the DDC. */
	if (error == ENXIO &&
	    (port->signals & (XE_SIGNAL_HDMI | XE_SIGNAL_DVI)) != 0U &&
	    port->ddc_pin != XE_PORT_NO_DDC) {
		error = drv_xe_connector_probe_tmds(&output->connector,
						    port,
						    xe_outputs_ddc_edid,
						    output,
						    pixel_max_khz);
	}

	/* A dark Type-C port is let go again; the lighting connects it for its lanes. */
	if (output->has_tc && outputs->lit != output)
		drv_xe_tc_disconnect(&output->tc);

	drv_xe_de_dc_off_put(outputs->de, XE_DC_PROBE);

	/* Succeeded or not, the probe's answer. */
	return error;
}

/*
 * Lights an output in a listed mode: the buffers made (black), then the
 * steps every output takes and those of its signal, the plane on the
 * first buffer.  The caller holds the mutex and no output is lit; it
 * shows the frame next.  Returns 0 with the output lit, or the failing
 * step's error with everything done undone.  The caller also holds the
 * panel's lease mutex (the overlay's yield, and the copy of a Tile4 frame
 * before the display buffer's split, write and wait on the native
 * display's planes).
 */
static int
xe_outputs_light(
	struct xe_outputs *outputs,
	struct xe_output *output,
	uint32_t mode_index)
{
	struct xe_connector *connector;
	struct xe_pmdemand demand;
	uint32_t words[XE_NATIVE_WM_WORDS];
	const uint32_t *plane_words;
	uint32_t clock_khz;
	uint32_t control;
	unsigned lanes;
	unsigned plane;
	int pipe_a_lit;
	int still_on;
	int error;

	connector = &output->connector;

	/* Whether the panel's pipe is lit: a cold power off took its well away. */
	pipe_a_lit = drv_xe_native_lit(outputs->device);

	/*
	 * The output is lit from here on, nothing done yet, in the mode asked.
	 * The overlay reads lit without the mutex, so a commit after the
	 * store sees an output lit and answers that it has no overlay.
	 */
	__atomic_store_n(&outputs->lit, output, __ATOMIC_RELEASE);
	outputs->steps = 0U;
	outputs->mode_index = mode_index;
	outputs->timing = connector->modes.modes[mode_index];

	/*
	 * A lit output keeps the device awake.  The caller's entry holds a
	 * user, so this one is taken without waiting (the user the entry
	 * gives back is the entry's own).
	 */
	error = drv_xe_rpm_get(&outputs->device->rpm);
	if (error != 0) {
		error = EIO;
		goto fail;
	}
	outputs->steps |= XE_LIT_USER;

	/*
	 * The panel's overlay picture is taken off the planes before the
	 * display buffer is split for two pipes.  The caller holds the panel's
	 * lease mutex, because this writes and waits on the native display's
	 * planes.
	 */
	drv_xe_overlay_yield(outputs->device);

	/*
	 * Looks for an overlay plane the picture could not be taken off.
	 * Without an overlay the firmware's planes are not looked at, nor
	 * while the panel is off (its pipe's well is down: a read of a plane
	 * with no power may read all ones, and the yield left none on).
	 */
	still_on = 0;
	if (outputs->device->overlay != NULL && pipe_a_lit) {
		/* Reads the control of each of the planes 2 to 5. */
		for (plane = XE_OUTPUTS_OVERLAY_FIRST;
		     plane <= XE_OUTPUTS_OVERLAY_LAST;
		     plane++) {
			control = drv_xe_de_read(outputs->de, XE_DE_PLANE_CONTROL + XE_DE_PLANE_AT(0U, plane));
			if ((control & XE_DE_PLANE_ENABLE) != 0U)
				still_on = 1;
		}
	}

	/* A plane still on reads buffers the split would take away, so the output stays dark. */
	if (still_on) {
		kern_logf("xe: outputs: XXX the panel's overlay planes are still on; display %u is not lit\n", output->display_id);
		error = EIO;
		goto fail;
	}

	/* The port clock and lanes: DisplayPort's lowest link that carries the mode, or TMDS at the pixel clock on four lanes. */
	if (connector->signal == XE_CONNECTOR_DP) {
		error = drv_xe_connector_dp_link(connector, &outputs->timing, &outputs->link);
		if (error != 0)
			goto fail;
		clock_khz = outputs->link.rate_khz;
		lanes = outputs->link.lanes;
	} else {
		clock_khz = outputs->timing.pixel_khz;
		lanes = XE_OUTPUTS_TMDS_LANES;
	}

	/* The buffers, black until a frame is copied into one (the plane starts on the first). */
	outputs->rgbx = 0;
	error = xe_outputs_frames(outputs);
	if (error != 0)
		goto fail;
	outputs->steps |= XE_LIT_FRAMES;

	/* The DC states stay off while the output is lit. */
	drv_xe_de_dc_off_get(outputs->de, XE_DC_LIT);
	outputs->steps |= XE_LIT_DC_OFF;

	/* A Type-C port is owned for the lanes the link needs. */
	if (output->has_tc) {
		error = drv_xe_tc_connect(&output->tc, output->live, lanes);
		if (error != 0)
			goto fail;
		outputs->steps |= XE_LIT_TC;
	}

	/* The PUnit is told of the second pipe, its PHY and its clock before any of them runs. */
	drv_xe_outputs_demand(output->port, clock_khz, &demand);
	outputs->steps |= XE_LIT_PMDEMAND;
	error = drv_xe_pipe_pmdemand_raise(outputs->de, &demand, outputs->pmdemand_saved);
	if (error != 0)
		goto fail;

	/*
	 * The panel's first plane readied for its half: its words for either
	 * layout when they fit, else a Tile4 frame it shows copied first
	 * (native.h).  Then the display buffer split for two pipes, pipe A's
	 * planes kept in their half; the panel's switch does not write the
	 * first plane meanwhile.
	 */
	plane_words = NULL;
	if (pipe_a_lit && drv_xe_native_split_words(outputs->device, words))
		plane_words = words;
	drv_xe_native_plane_hold(outputs->device);
	error = drv_xe_pipe_dbuf_begin(outputs->de, &outputs->split, pipe_a_lit, plane_words);
	drv_xe_native_plane_release(outputs->device);
	if (error != 0)
		goto fail;
	outputs->steps |= XE_LIT_DBUF;

	/* Pipe B's power well. */
	outputs->steps |= XE_LIT_POWER;
	error = drv_xe_pipe_power(outputs->de, 1);
	if (error != 0)
		goto fail;

	/* The port, the link and the pipe, as the signal takes them. */
	if (connector->signal == XE_CONNECTOR_DP) {
		error = xe_outputs_light_dp(outputs, output);
	} else {
		error = xe_outputs_light_tmds(outputs, output);
	}
	if (error != 0)
		goto fail;

	/* Pipe B's frame counter as it starts counting the output's refresh boundaries. */
	outputs->frame_last = drv_xe_pipe_frame(outputs->de);

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: outputs: display %u lit on pipe B: %ux%u@%u mHz, %s, port clock %u kHz, %u lane(s)\n",
			output->display_id,
			outputs->timing.h_active,
			outputs->timing.v_active,
			outputs->timing.refresh_mhz,
			xe_outputs_signal_name(connector->signal),
			(unsigned)outputs->pll.clock_khz,
			lanes);

	/* Succeeded: the output shows the frame. */
	return 0;

fail:
	kern_logf("xe: outputs: display %u could not be lit in %ux%u@%u mHz (steps 0x%x): %d\n",
	    output->display_id,
	    outputs->timing.h_active,
	    outputs->timing.v_active,
	    outputs->timing.refresh_mhz,
	    outputs->steps,
	    error);
	xe_outputs_off(outputs);
	return error;
}

/*
 * Lights a DisplayPort output's port, link and pipe: the AUX power, the
 * sink woken, then on each link tried the PHY's PLL, the transcoder
 * clock, the DDI function selected, pattern 1, the swing and the DDI
 * buffer, and the training (a failed one steps back to the PHY on a
 * lower link); the normal pattern, the sink's training ended, the
 * timings and M/N, the plane and the transcoder.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (mtl_ddi_pre_enable_dp(),
 * mtl_ddi_prepare_link_retrain(), intel_ddi_enable()) and
 * intel_display.c (hsw_crtc_enable()).
 */
static int
xe_outputs_light_dp(
	struct xe_outputs *outputs,
	struct xe_output *output)
{
	struct xe_connector *connector;
	struct xe_dp_m_n m_n;
	const struct xe_port *port;
	uint32_t function;
	unsigned tries;
	int error;

	connector = &output->connector;
	port = output->port;

	/* The AUX channel's power, for the sink's DPCD. */
	drv_xe_aux_power(&output->aux, 1);
	outputs->steps |= XE_LIT_AUX;

	/* The sink woken; it is put to sleep again when the output goes dark. */
	error = drv_xe_dp_sink_power(&xe_outputs_dp_ops, output, 1);
	outputs->steps |= XE_LIT_SINK;
	if (error != 0)
		kern_logf("xe: outputs: display %u: the sink did not take D0: %d\n", output->display_id, error);

	/* Each link tried, the lowest that carries the mode first. */
	for (tries = 0U;; tries++) {
		/* The PHY's PLL at the link rate, on the link's lanes. */
		error = xe_outputs_phy_on(outputs, output, XE_CX0_DP, outputs->link.rate_khz, outputs->link.lanes);
		if (error != 0)
			return error;

		/* The port's clock to transcoder B, and the transcoder's DDI function pointing at the port. */
		drv_xe_pipe_clock(outputs->de, port->ddi, 1);
		outputs->steps |= XE_LIT_CLOCK;
		function = drv_xe_pipe_ddi_function(port->ddi, XE_PIPE_DP, outputs->link.lanes, outputs->timing.flags, 0);
		drv_xe_pipe_ddi_select(outputs->de, function);

		/* Pattern 1, the lowest swing, then the DDI buffer. */
		drv_xe_pipe_dp_pattern(outputs->de, XE_DP_PATTERN_1, connector->sink.enhanced_framing);
		kern_memset(outputs->lane_set, 0, sizeof(outputs->lane_set));
		error = drv_xe_cx0_levels(&output->phy, &outputs->pll, outputs->lane_set, outputs->link.lanes);
		if (error != 0)
			return error;
		outputs->steps |= XE_LIT_BUFFER;
		error = drv_xe_pipe_buffer_on(outputs->de, port->ddi, outputs->link.lanes, port->lane_reversal);
		if (error != 0)
			return error;

		/* The training; anything but a failed one ends the tries. */
		error = drv_xe_dp_train(&xe_outputs_dp_ops, output, &connector->sink, &outputs->link, outputs->lane_set);
		if (error == 0)
			break;
		if (error != EIO)
			return error;

		/* A failed training steps back to before the PHY. */
		drv_xe_pipe_buffer_off(outputs->de, port->ddi);
		outputs->steps &= ~XE_LIT_BUFFER;
		drv_xe_pipe_clock(outputs->de, port->ddi, 0);
		outputs->steps &= ~XE_LIT_CLOCK;
		drv_xe_cx0_disable(&output->phy);
		outputs->steps &= ~XE_LIT_PHY;

		/* No more tries, or no lower link that carries the mode. */
		if (tries + 1U >= XE_OUTPUTS_LINK_TRIES)
			return EIO;
		error = drv_xe_dp_link_fallback(&connector->sink, &connector->source, outputs->timing.pixel_khz, XE_DP_BPP, &outputs->link);
		if (error != 0)
			return EIO;
		kern_logf("xe: outputs: display %u: training failed; trying %u kHz on %u lane(s)\n",
		    output->display_id,
		    (unsigned)outputs->link.rate_khz,
		    outputs->link.lanes);
	}

	/* The stream's pixels in place of the pattern, and the sink's training ended. */
	drv_xe_pipe_dp_pattern(outputs->de, XE_DP_PATTERN_NORMAL, connector->sink.enhanced_framing);
	error = drv_xe_dp_train_end(&xe_outputs_dp_ops, output);
	if (error != 0)
		kern_logf("xe: outputs: display %u: the sink's training could not be ended: %d\n", output->display_id, error);

	/* The timings and the stream's M/N on the link. */
	drv_xe_dp_m_n(XE_DP_BPP, outputs->link.lanes, outputs->timing.pixel_khz, outputs->link.rate_khz, &m_n);
	drv_xe_pipe_configure(outputs->de, &outputs->timing, &m_n);

	/* The plane on the first buffer, which holds the frame. */
	xe_outputs_plane_on(outputs);

	/* The transcoder with its DDI function enabled; the pipe runs. */
	function = drv_xe_pipe_ddi_function(port->ddi, XE_PIPE_DP, outputs->link.lanes, outputs->timing.flags, 0);
	outputs->steps |= XE_LIT_PIPE;
	error = drv_xe_pipe_enable(outputs->de, function);
	if (error != 0)
		return error;

	/* Succeeded: the stream runs. */
	return 0;
}

/*
 * Lights an HDMI or DVI output's port and pipe: the PHY's PLL at the
 * TMDS clock, the transcoder clock, the AVI InfoFrame for an HDMI sink,
 * the timings, the plane, the transcoder, the sink's scrambling and
 * clock ratio over SCDC, the swing and the DDI buffer on four lanes.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (intel_ddi_pre_enable_hdmi(),
 * intel_ddi_enable_hdmi(): the sink's scrambling before the buffer) and
 * intel_display.c (hsw_crtc_enable()).
 */
static int
xe_outputs_light_tmds(
	struct xe_outputs *outputs,
	struct xe_output *output)
{
	struct xe_connector *connector;
	const struct xe_port *port;
	uint32_t function;
	unsigned signal;
	int hdmi;
	int scrambling;
	int error;

	connector = &output->connector;
	port = output->port;

	/* An HDMI sink takes the InfoFrame and the scrambling; a DVI sink neither. */
	hdmi = 0;
	if (connector->signal == XE_CONNECTOR_HDMI)
		hdmi = 1;
	scrambling = 0;
	if (hdmi)
		scrambling = drv_xe_hdmi_scrambles(outputs->timing.pixel_khz);

	/* The PHY's PLL at the TMDS clock (the pixel clock at 8 bits a colour), on four lanes. */
	error = xe_outputs_phy_on(outputs, output, XE_CX0_HDMI, outputs->timing.pixel_khz, XE_OUTPUTS_TMDS_LANES);
	if (error != 0)
		return error;

	/* The port's clock to transcoder B. */
	drv_xe_pipe_clock(outputs->de, port->ddi, 1);
	outputs->steps |= XE_LIT_CLOCK;

	/* The AVI InfoFrame on transcoder B's data island. */
	if (hdmi) {
		drv_xe_hdmi_avi(outputs->de, XE_PIPE_EXTERNAL, 1);
		outputs->steps |= XE_LIT_AVI;
	}

	/* The timings, no M/N, and the plane on the first buffer. */
	drv_xe_pipe_configure(outputs->de, &outputs->timing, NULL);
	xe_outputs_plane_on(outputs);

	/* The transcoder with its DDI function enabled; the pipe runs. */
	signal = XE_PIPE_DVI;
	if (hdmi)
		signal = XE_PIPE_HDMI;
	function = drv_xe_pipe_ddi_function(port->ddi, signal, XE_OUTPUTS_TMDS_LANES, outputs->timing.flags, scrambling);
	outputs->steps |= XE_LIT_PIPE;
	error = drv_xe_pipe_enable(outputs->de, function);
	if (error != 0)
		return error;

	/* A sink with SCDC is told the scrambling and clock ratio before the signal starts; one that needs them must take them. */
	if (hdmi && connector->edid.scdc != 0U) {
		outputs->steps |= XE_LIT_SCDC;
		error = drv_xe_hdmi_scdc_set(outputs->de, port->ddc_pin, scrambling);
		if (error != 0) {
			kern_logf("xe: outputs: display %u: the sink's SCDC could not be set: %d\n", output->display_id, error);
			if (scrambling)
				return error;
		}
	}

	/* The swing, then the DDI buffer on four lanes. */
	kern_memset(outputs->lane_set, 0, sizeof(outputs->lane_set));
	error = drv_xe_cx0_levels(&output->phy, &outputs->pll, outputs->lane_set, XE_OUTPUTS_TMDS_LANES);
	if (error != 0)
		return error;
	outputs->steps |= XE_LIT_BUFFER;
	error = drv_xe_pipe_buffer_on(outputs->de, port->ddi, XE_OUTPUTS_TMDS_LANES, port->lane_reversal);
	if (error != 0)
		return error;

	/* Succeeded: the signal runs. */
	return 0;
}

/*
 * Prepares the output's PHY and enables its PLL for a signal at a port
 * clock on some lanes: the lanes the display owns (one PHY lane in
 * DisplayPort alternate mode on two lanes), the reversal, whether the
 * Type-C port is a fixed connector's or in alternate mode.  Returns 0, or
 * EINVAL for a clock the PHY cannot make, or the PHY's error.
 */
static int
xe_outputs_phy_on(
	struct xe_outputs *outputs,
	struct xe_output *output,
	unsigned signal,
	uint32_t clock_khz,
	unsigned lanes)
{
	unsigned owned;
	int error;

	/* The PHY lanes the display owns. */
	owned = XE_CX0_BOTH_LANES;
	if (output->has_tc)
		owned = drv_xe_tc_owned_lanes(&output->tc);

	/* The port's PHY. */
	error = drv_xe_cx0_init(&output->phy, outputs->de, output->port->ddi, owned, output->port->lane_reversal);
	if (error != 0)
		return error;

	/* A Type-C port's mode, which the PHY's lanes and calibration follow. */
	if (output->has_tc) {
		if (output->tc.mode == XE_TC_LEGACY)
			output->phy.legacy = 1U;
		if (output->tc.mode == XE_TC_DP_ALT)
			output->phy.dp_alt = 1U;
	}

	/* The PLL's settings for the clock. */
	error = drv_xe_cx0_pll_find(output->phy.c10, signal, clock_khz, &outputs->pll);
	if (error != 0) {
		kern_logf("xe: outputs: display %u: the PHY makes no %u kHz clock\n", output->display_id, (unsigned)clock_khz);
		return error;
	}

	/* The PLL on; a half-done enable is disabled when the output goes dark. */
	outputs->steps |= XE_LIT_PHY;
	error = drv_xe_cx0_enable(&output->phy, &outputs->pll, lanes);
	if (error != 0)
		return error;

	/* Succeeded: the port clock runs. */
	return 0;
}

/*
 * Shows a frame on the lit output once the flip before has latched (so
 * the buffer or the shared frame it left is no longer read).  A shared
 * frame the plane reads where it lies (linear, or Tile4 through a display
 * page table) is bound and flipped to, and the flip is waited for, so the
 * frame shown before may be drawn into again when this returns; any
 * other frame is copied by the CPU into the buffer the plane does not
 * show and the flip to it is armed.  The caller holds the mutex.
 * Returns 0, or EIO when a flip does not latch.
 */
static int
xe_outputs_show(
	struct xe_outputs *outputs,
	struct xe_output *output,
	struct xe_user_object *frame,
	const struct xe_frame_layout *layout,
	uint32_t flags)
{
	const char *refusal;
	uint32_t surface;
	uint32_t stride_field;
	int direct;
	int rgbx;
	int error;

	/* The plane takes the frame's byte order. */
	rgbx = 0;
	if (layout->format == GPU_PIXEL_RGBA8888)
		rgbx = 1;

	/* The buffer or frame the flip before left is free once that flip has latched. */
	error = xe_outputs_wait_latch(outputs, output, XE_OUTPUTS_LATCH_MS);
	if (error != 0) {
		kern_logf("xe: outputs: display %u: XXX the flip before did not latch in %u ms\n",
		    output->display_id,
		    XE_OUTPUTS_LATCH_MS);
		return EIO;
	}

	/* A Tile4 frame is scanned out where it lies only on watermarks made for either layout; on linear rows' it is copied. */
	direct = (flags & GPU_DISPLAY_PRESENT_BLOB) != 0U;
	if (direct && layout->tile4 != 0 && outputs->linear_only != 0U) {
		direct = 0;
		xe_outputs_way(outputs, output, 2U, "the plane's watermarks are for linear rows");
	}

	/* A shared frame the plane reads where it lies is scanned out directly. */
	if (direct) {
		error = drv_xe_direct_frame(&outputs->direct,
					    frame,
					    layout,
					    outputs->timing.h_active,
					    outputs->timing.v_active,
					    outputs->armed_surface,
					    &surface,
					    &refusal);
		if (error == 0) {
			/* The flip to it, in its layout, waited for. */
			stride_field = drv_xe_native_stride_field(layout->stride, layout->tile4);
			drv_xe_pipe_flip_surface(outputs->de, surface, stride_field, rgbx, layout->tile4);
			outputs->armed_surface = surface & XE_DE_PLANE_SURFACE_MASK;
			outputs->armed_latched = 0U;
			outputs->rgbx = rgbx;
			xe_outputs_way(outputs, output, 1U, "");
			error = xe_outputs_wait_latch(outputs, output, XE_OUTPUTS_LATCH_MS);
			if (error != 0) {
				kern_logf("xe: outputs: display %u: XXX a direct flip did not latch in %u ms\n",
				    output->display_id,
				    XE_OUTPUTS_LATCH_MS);
				return EIO;
			}

			/* Succeeded: the frame is on the screen. */
			return 0;
		}
		xe_outputs_way(outputs, output, 2U, refusal);
	}

	/* Any other frame into the back buffer, and the flip to it armed. */
	xe_outputs_copy(outputs, outputs->back, frame, layout);
	surface = (uint32_t)outputs->buffers[outputs->back].ggtt_address;
	drv_xe_pipe_flip_surface(outputs->de, surface, outputs->buffer_stride / XE_DE_PLANE_LINEAR_UNIT, rgbx, 0);
	outputs->armed_surface = surface & XE_DE_PLANE_SURFACE_MASK;
	outputs->armed_latched = 0U;
	outputs->rgbx = rgbx;
	outputs->back ^= 1U;

	/* Succeeded: the frame shows from the next vertical blank. */
	return 0;
}

/*
 * Logs which way the frames go when it changes: 1 scanned out where they
 * lie, 2 copied (with why a shared frame was not).
 */
static void
xe_outputs_way(
	struct xe_outputs *outputs,
	struct xe_output *output,
	unsigned way,
	const char *why)
{
	/* The same way as the frame before says nothing new. */
	if (outputs->way == way)
		return;
	outputs->way = way;

	/* Says the new way. */
	if (way == 1U) {
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: outputs: display %u: frames are scanned out where they lie\n", output->display_id);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_XE, "xe: outputs: display %u: frames are copied (%s)\n", output->display_id, why);
	}
}

/*
 * Points pipe B's plane at the first buffer, black, with its watermarks
 * for the mode.  The first buffer is the armed one, and the second is the
 * next to be written.
 */
static void
xe_outputs_plane_on(
	struct xe_outputs *outputs)
{
	uint32_t surface;
	int either;

	/* The plane on the first buffer, in the frame's byte order, on watermarks for either layout when they fit its part. */
	surface = (uint32_t)outputs->buffers[0].ggtt_address;
	either = drv_xe_pipe_plane(outputs->de, &outputs->timing, surface, outputs->buffer_stride, outputs->rgbx);
	outputs->steps |= XE_LIT_PLANE;

	/* Words for linear rows alone: Tile4 frames are copied while this output is lit. */
	__atomic_store_n(&outputs->linear_only, either == 0 ? 1U : 0U, __ATOMIC_RELAXED);
	if (either == 0)
		kern_logf("xe: outputs: the first plane's watermarks for either layout do not fit its part in %ux%u; frames in Tile4 are copied\n", outputs->timing.h_active, outputs->timing.v_active);

	/* The first buffer armed, its latch not yet seen; the second is the back one. */
	outputs->armed_surface = surface & XE_DE_PLANE_SURFACE_MASK;
	outputs->armed_latched = 0U;
	outputs->back = 1U;
}

/*
 * Turns the lit output dark, undoing the steps done in reverse: the
 * plane off, the sink's scrambling off, the transcoder off, the
 * InfoFrame off, the sink put to sleep, the DDI buffer off, the clock
 * deselected, the PLL off, the AUX power, pipe B's well, the display
 * buffer's slices, the power demand put back, the Type-C port let go,
 * the DC states let in, the shared frames and the buffers given back.
 * The caller holds the
 * mutex.  Nothing when no output is lit.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (intel_disable_ddi_hdmi(),
 * intel_ddi_post_disable_hdmi_or_sst(), intel_ddi_post_disable_dp():
 * the sink to D3 before the buffer, intel_ddi_post_disable_hdmi()).
 */
static void
xe_outputs_off(
	struct xe_outputs *outputs)
{
	struct xe_output *output;
	unsigned steps;

	/* No output is lit. */
	output = outputs->lit;
	if (output == NULL)
		return;
	steps = outputs->steps;

	/* The plane and the sink's scrambling, then the transcoder and its InfoFrame. */
	if ((steps & XE_LIT_PLANE) != 0U)
		drv_xe_pipe_plane_off(outputs->de);
	if ((steps & XE_LIT_SCDC) != 0U)
		(void)drv_xe_hdmi_scdc_set(outputs->de, output->port->ddc_pin, 0);
	if ((steps & XE_LIT_PIPE) != 0U)
		drv_xe_pipe_disable(outputs->de);
	if ((steps & XE_LIT_AVI) != 0U)
		drv_xe_hdmi_avi(outputs->de, XE_PIPE_EXTERNAL, 0);

	/* The DisplayPort sink asleep before its port stops, so it sees no lost link. */
	if ((steps & XE_LIT_SINK) != 0U)
		(void)drv_xe_dp_sink_power(&xe_outputs_dp_ops, output, 0);

	/* The port: its buffer, the clock, the PLL, the AUX power. */
	if ((steps & XE_LIT_BUFFER) != 0U)
		drv_xe_pipe_buffer_off(outputs->de, output->port->ddi);
	if ((steps & XE_LIT_CLOCK) != 0U)
		drv_xe_pipe_clock(outputs->de, output->port->ddi, 0);
	if ((steps & XE_LIT_PHY) != 0U)
		drv_xe_cx0_disable(&output->phy);
	if ((steps & XE_LIT_AUX) != 0U)
		drv_xe_aux_power(&output->aux, 0);

	/* What the second pipe took of the display: its well, its slices, its power demand. */
	if ((steps & XE_LIT_POWER) != 0U)
		(void)drv_xe_pipe_power(outputs->de, 0);
	if ((steps & XE_LIT_DBUF) != 0U) {
		drv_xe_native_plane_hold(outputs->device);
		drv_xe_pipe_dbuf_end(outputs->de, &outputs->split);
		drv_xe_native_plane_release(outputs->device);
	}
	if ((steps & XE_LIT_PMDEMAND) != 0U)
		drv_xe_pipe_pmdemand_restore(outputs->de, outputs->pmdemand_saved);

	/* The Type-C port, the DC states, and the buffers the plane no longer reads. */
	if ((steps & XE_LIT_TC) != 0U)
		drv_xe_tc_disconnect(&output->tc);
	if ((steps & XE_LIT_DC_OFF) != 0U)
		drv_xe_de_dc_off_put(outputs->de, XE_DC_LIT);
	drv_xe_direct_free(&outputs->direct);
	if ((steps & XE_LIT_FRAMES) != 0U)
		xe_outputs_frames_free(outputs);

	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: outputs: display %u is dark\n", output->display_id);

	/* No output is lit; the overlay reads this without the mutex. */
	__atomic_store_n(&outputs->lit, NULL, __ATOMIC_RELEASE);
	outputs->steps = 0U;
	outputs->armed_surface = 0U;
	outputs->armed_latched = 0U;
	outputs->way = 0U;
	__atomic_store_n(&outputs->linear_only, 0U, __ATOMIC_RELAXED);

	/* The output's user of the device goes with it, the last thing: nothing is lit, so the device may sleep. */
	if ((steps & XE_LIT_USER) != 0U)
		drv_xe_rpm_put(&outputs->device->rpm);
}

/*
 * Makes the two buffers of the mode's size in system memory, rows of whole
 * 64-byte units, written back and bound into the GGTT with the uncached
 * attribute the display reads through.  Returns 0, or the object's error
 * with whatever was made given back.
 */
static int
xe_outputs_frames(
	struct xe_outputs *outputs)
{
	struct xe_device *device;
	uint64_t bytes;
	unsigned pat_index;
	unsigned index;
	int error;

	device = outputs->device;

	/* Rows of whole 64-byte units, and the attribute the display reads through. */
	outputs->buffer_stride = (outputs->timing.h_active * XE_OUTPUTS_PIXEL_BYTES + XE_DE_PLANE_LINEAR_UNIT - 1U) & ~(XE_DE_PLANE_LINEAR_UNIT - 1U);
	bytes = (uint64_t)outputs->buffer_stride * outputs->timing.v_active;
	pat_index = device->gts[XE_GT_PRIMARY].graphics->pat_kernel_uncached;

	/* Each buffer: made, written back, bound. */
	for (index = 0U; index < 2U; index++) {
		kern_memset(&outputs->buffers[index], 0, sizeof(outputs->buffers[index]));
		error = drv_xe_object_create(device, bytes, &outputs->buffers[index]);
		if (error != 0) {
			kern_logf("xe: outputs: no memory for a %ux%u buffer: %d\n", outputs->timing.h_active, outputs->timing.v_active, error);
			xe_outputs_frames_free(outputs);
			return error;
		}
		drv_xe_cpu_flush(outputs->buffers[index].buffer.address, (size_t)outputs->buffers[index].bytes);
		error = drv_xe_object_bind(device, &outputs->buffers[index], pat_index);
		if (error != 0) {
			kern_logf("xe: outputs: a buffer could not be bound: %d\n", error);
			xe_outputs_frames_free(outputs);
			return error;
		}
	}

	/* Succeeded: the buffers are ready. */
	return 0;
}

/* Gives both buffers back (unbound first); a buffer never made is skipped. */
static void
xe_outputs_frames_free(
	struct xe_outputs *outputs)
{
	unsigned index;

	/* Each buffer. */
	for (index = 0U; index < 2U; index++)
		drv_xe_object_destroy(outputs->device, &outputs->buffers[index]);
}

/*
 * Copies a frame's rows into a buffer: a linear frame's rows whole, a
 * Tile4 frame's in runs of 16 bytes gathered from its tiles, the part
 * both have; then the buffer's lines are written back (the display does
 * not snoop the CPU's caches).  Lines the GPU wrote without snooping are
 * dropped first.  The caller holds the mutex.
 */
static void
xe_outputs_copy(
	struct xe_outputs *outputs,
	unsigned index,
	const struct xe_user_object *frame,
	const struct xe_frame_layout *layout)
{
	const uint8_t *start;
	uint8_t *buffer;
	uint8_t *row_start;
	uint64_t span;
	uint32_t copy_width;
	uint32_t copy_height;
	uint32_t row_bytes;
	uint32_t run;
	uint32_t row;
	uint32_t x;

	/* The part both have. */
	copy_width = layout->width;
	if (copy_width > outputs->timing.h_active)
		copy_width = outputs->timing.h_active;
	copy_height = layout->height;
	if (copy_height > outputs->timing.v_active)
		copy_height = outputs->timing.v_active;
	row_bytes = copy_width * XE_OUTPUTS_PIXEL_BYTES;

	/* The frame's bytes the copy reads: its rows, or its rows of tiles. */
	start = (const uint8_t *)frame->address + layout->offset;
	span = (uint64_t)layout->stride * copy_height;
	if (layout->tile4)
		span = (uint64_t)layout->stride * xe_image_align(copy_height, XE_TILE4_ROWS);

	/* The frame's lines the GPU wrote without snooping are dropped first. */
	if (frame->write_combine != 0U)
		drv_xe_cpu_flush(start, (size_t)span);

	/* Every row, top to bottom. */
	buffer = outputs->buffers[index].buffer.address;
	for (row = 0U; row < copy_height; row++) {
		row_start = buffer + (size_t)row * outputs->buffer_stride;

		/* A linear row goes whole. */
		if (!layout->tile4) {
			kern_memcpy(row_start, start + (size_t)row * layout->stride, (size_t)row_bytes);
			continue;
		}

		/* A Tile4 row goes in runs of 16 bytes, each from its place in the tiles. */
		for (x = 0U; x < row_bytes; x += XE_TILE4_RUN_BYTES) {
			run = row_bytes - x;
			if (run > XE_TILE4_RUN_BYTES)
				run = XE_TILE4_RUN_BYTES;
			kern_memcpy(row_start + x, start + xe_tile4_offset(layout->stride, x, row), (size_t)run);
		}
	}

	/* The buffer's lines written back for the display. */
	drv_xe_cpu_flush(buffer, (size_t)outputs->buffer_stride * copy_height);
}

/*
 * Waits until the armed surface is the plane's live one, reading it every
 * millisecond for at most timeout_ms (once for zero); the tick the latch
 * was seen at is the output's presentation time.  The caller holds the
 * mutex and the output is lit.  Returns 0, or ETIMEDOUT.
 */
static int
xe_outputs_wait_latch(
	struct xe_outputs *outputs,
	struct xe_output *output,
	uint64_t timeout_ms)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t live;

	/* A latch already seen needs no read. */
	if (outputs->armed_latched != 0U)
		return 0;

	/* Reads the live surface until it is the armed one or the time runs out. */
	deadline = clock_ticks() + kern_ms_to_ticks(timeout_ms);
	for (;;) {
		/* The armed surface live is the latch. */
		live = drv_xe_pipe_live(outputs->de);
		if (live == outputs->armed_surface) {
			outputs->armed_latched = 1U;
			output->present_tick = clock_ticks();
			return 0;
		}

		/* The time ran out. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps a little before reading again. */
		sched_sleep(now + kern_ms_to_ticks(XE_OUTPUTS_POLL_LATCH_MS));
	}
}

/* Finds an output by its display ID (NULL for one not listed); the list never changes. */
static struct xe_output *
xe_outputs_find(
	struct xe_outputs *outputs,
	uint32_t display_id)
{
	uint32_t index;

	/* An ID before the first output's is not an output's. */
	if (display_id < XE_OUTPUTS_FIRST_ID)
		return NULL;

	/* An ID past the last output's is not an output's. */
	index = display_id - XE_OUTPUTS_FIRST_ID;
	if (index >= outputs->ports.count)
		return NULL;

	/* Succeeded: the output. */
	return &outputs->output[index];
}

/* Finds the output a session holds a lease of with that value (NULL for none); the caller holds the mutex. */
static struct xe_output *
xe_outputs_leased(
	struct xe_outputs *outputs,
	void *session,
	uint64_t lease)
{
	struct xe_output *output;
	unsigned index;

	/* A free output is no one's, and a zero lease names none. */
	if (session == NULL || lease == 0U)
		return NULL;

	/* Each output with that holder and value. */
	for (index = 0U; index < outputs->ports.count; index++) {
		output = &outputs->output[index];
		if (output->owner == session && output->lease == lease)
			return output;
	}

	/* No output has that lease. */
	return NULL;
}

/* Ends an output's lease; a lit output goes dark first.  The caller holds the mutex. */
static void
xe_outputs_end_lease(
	struct xe_outputs *outputs,
	struct xe_output *output)
{
	unsigned long irq;

	/* The lit output goes dark. */
	if (outputs->lit == output)
		xe_outputs_off(outputs);

	kern_logf_debug(KERN_LOG_CLASS_XE,
			"xe: outputs: display %u: lease %llu released after %llu frame(s)\n",
			output->display_id,
			(unsigned long long)output->lease,
			(unsigned long long)(output->sequence - output->lease_start));

	/* The output is free. */
	irq = spin_lock_irqsave(&outputs->lease_lock);

	output->owner = NULL;
	output->lease = 0U;

	spin_unlock_irqrestore(&outputs->lease_lock, irq);
}

/* Reports nonzero when an external output other than this one is claimed; the caller holds the mutex. */
static int
xe_outputs_other_claimed(
	const struct xe_outputs *outputs,
	const struct xe_output *output)
{
	unsigned index;

	/* Each other output with a holder. */
	for (index = 0U; index < outputs->ports.count; index++) {
		if (&outputs->output[index] == output)
			continue;
		if (outputs->output[index].owner != NULL)
			return 1;
	}

	/* No other output is claimed. */
	return 0;
}

/* Moves the device's event sequence on and reports the new one; the caller holds the mutex. */
static uint64_t
xe_outputs_advance(
	struct xe_outputs *outputs)
{
	unsigned long irq;
	uint64_t sequence;

	/* The next sequence, which the events operation reports from now on. */
	irq = spin_lock_irqsave(&outputs->sequence_lock);

	outputs->sequence++;
	sequence = outputs->sequence;

	spin_unlock_irqrestore(&outputs->sequence_lock, irq);

	/* Succeeded: the new sequence. */
	return sequence;
}

/*
 * Tells the GPU framework of a new event sequence: the hotplug
 * registrations it passed are signaled and the pollers woken.  Called
 * without the mutex and the sequence lock; the publish mutex keeps the
 * handle alive meanwhile.
 */
static void
xe_outputs_tell(
	struct xe_outputs *outputs,
	uint64_t sequence)
{
	/* The node's handle, or only the pollers before publication. */
	mutex_lock(&outputs->publish_lock);

	drv_gpu_display_changed(outputs->gpu, sequence);

	mutex_unlock(&outputs->publish_lock);
}

/* Reports the largest size among a connector's modes. */
static void
xe_outputs_largest(
	const struct xe_connector *connector,
	uint32_t *width,
	uint32_t *height)
{
	uint64_t largest;
	uint64_t pixels;
	uint32_t index;

	/* The mode with the most pixels, the first of them. */
	*width = 0U;
	*height = 0U;
	largest = 0U;
	for (index = 0U; index < connector->modes.count; index++) {
		pixels = (uint64_t)connector->modes.modes[index].h_active * connector->modes.modes[index].v_active;
		if (pixels <= largest)
			continue;
		largest = pixels;
		*width = connector->modes.modes[index].h_active;
		*height = connector->modes.modes[index].v_active;
	}
}

/* Reports a probed signal's name, for the log. */
static const char *
xe_outputs_signal_name(
	unsigned signal)
{
	/* Each signal a probe can find. */
	switch (signal) {
	case XE_CONNECTOR_DP:
		return "DisplayPort";
	case XE_CONNECTOR_HDMI:
		return "HDMI";
	case XE_CONNECTOR_DVI:
		return "DVI";
	default:
		return "no";
	}
}

/* Reads or writes the sink's DPCD over the output's AUX channel (the link's dpcd). */
static int
xe_outputs_dpcd(
	void *context,
	int write,
	uint32_t address,
	uint8_t *data,
	unsigned count)
{
	struct xe_output *output;

	output = context;

	/* Succeeded or not, the transfer's answer. */
	return drv_xe_aux_dpcd(&output->aux, write, address, data, count);
}

/* Sets the pattern transcoder B sends (the link's pattern). */
static int
xe_outputs_pattern(
	void *context,
	unsigned pattern)
{
	struct xe_output *output;

	output = context;

	/* The pattern, with the sink's framing. */
	drv_xe_pipe_dp_pattern(output->outputs->de, pattern, output->connector.sink.enhanced_framing);

	/* Succeeded: the port sends it. */
	return 0;
}

/* Sets each lane's swing and pre-emphasis on the output's PHY (the link's levels). */
static int
xe_outputs_levels(
	void *context,
	const uint8_t *lane_set,
	unsigned lanes)
{
	struct xe_output *output;

	output = context;

	/* Succeeded or not, the PHY's answer. */
	return drv_xe_cx0_levels(&output->phy, &output->outputs->pll, lane_set, lanes);
}

/* Waits at least a number of microseconds, in whole scheduler ticks (the link's delay_us). */
static void
xe_outputs_delay(
	void *context,
	unsigned microseconds)
{
	uint64_t ticks;

	UNUSED_PARAMETER(context);

	/* At least one tick. */
	ticks = kern_ms_to_ticks((microseconds + XE_OUTPUTS_US_MS - 1U) / XE_OUTPUTS_US_MS);
	if (ticks == 0U)
		ticks = 1U;
	sched_sleep(clock_ticks() + ticks);
}

/* Reads an EDID block over the output's AUX channel. */
static int
xe_outputs_aux_edid(
	void *context,
	unsigned block,
	uint8_t *bytes)
{
	struct xe_output *output;

	output = context;

	/* Succeeded or not, the transfer's answer. */
	return drv_xe_aux_edid_block(&output->aux, block, bytes);
}

/* Reads an EDID block on the output's DDC pin. */
static int
xe_outputs_ddc_edid(
	void *context,
	unsigned block,
	uint8_t *bytes)
{
	struct xe_output *output;

	output = context;

	/* Succeeded or not, the transfer's answer. */
	return drv_xe_gmbus_edid_block(output->outputs->de, output->port->ddc_pin, block, bytes);
}

/*
 * ==== The sleep and the runtime sleep (outputs.h) ====
 */

/* Holds the outputs' mutex for the native display. */
void
drv_xe_outputs_lock(
	struct xe_device *device)
{
	struct xe_outputs *outputs;

	/* A device without outputs has no mutex to hold. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	mutex_lock(&outputs->lock);
}

/* Lets the outputs' mutex go. */
void
drv_xe_outputs_unlock(
	struct xe_device *device)
{
	struct xe_outputs *outputs;

	/* A device without outputs has no mutex to let go. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	mutex_unlock(&outputs->lock);
}

/*
 * Rests the external outputs for a system sleep: the entries are held, the
 * hotplug thread parked, and the lit output turned dark.
 *
 * The hold is set under the mutex, so an entry that began before it has
 * finished, and every later one sees it.  The thread is waited for without
 * the mutex: it may be inside a poll that wants the mutex, and only a
 * thread that has left the poll reaches the head of its loop to park.
 */
void
drv_xe_outputs_sleep(
	struct xe_device *device)
{
	struct xe_outputs *outputs;

	/* A device without outputs has nothing to rest. */
	outputs = device->outputs;
	if (outputs == NULL)
		return;

	/* The entries are held from here on. */
	mutex_lock(&outputs->lock);

	(void)__atomic_fetch_or(&device->display_quiesced, XE_HOLD_OUTPUTS, __ATOMIC_SEQ_CST);

	mutex_unlock(&outputs->lock);

	/* Asks the thread to stop at the head of its loop and waits until it has, without the mutex. */
	xe_outputs_thread_park(outputs, 0U);

	/* The lit output goes dark as a release does it; its lease and buffers stay, and the wake moves the sequence on for it. */
	mutex_lock(&outputs->lock);

	if (outputs->lit != NULL) {
		xe_outputs_off(outputs);
		outputs->sleep_lit = 1U;
	}

	mutex_unlock(&outputs->lock);
}

/*
 * Wakes the external outputs after a system sleep: the ports' hotplug
 * detection is enabled, the hold ends, and the sequence moves on when the
 * sleep turned an output dark, so a session draws again and presents.
 *
 * The poll is not called here: it takes the mutex, and one status read
 * does not settle a change.  The thread polls at the head of its loop as
 * soon as it is unparked.
 */
int
drv_xe_outputs_wake(
	struct xe_device *device)
{
	struct xe_outputs *outputs;
	uint64_t sequence;
	int moved;

	/* A device without outputs has nothing to wake. */
	outputs = device->outputs;
	if (outputs == NULL)
		return 0;

	/* The detection, the hold's end, and the sequence for an output the sleep turned dark. */
	mutex_lock(&outputs->lock);

	drv_xe_ports_detect_enable(outputs->de, &outputs->ports);
	(void)__atomic_fetch_and(&device->display_quiesced, ~(unsigned)XE_HOLD_OUTPUTS, __ATOMIC_SEQ_CST);

	moved = 0;
	sequence = 0U;
	if (outputs->sleep_lit != 0U) {
		outputs->sleep_lit = 0U;
		sequence = xe_outputs_advance(outputs);
		moved = 1;
	}

	mutex_unlock(&outputs->lock);

	/* The hotplug registrations and the pollers hear of a new sequence, as a poll tells it. */
	if (moved)
		xe_outputs_tell(outputs, sequence);

	/* The thread polls at once. */
	xe_outputs_thread_unpark(outputs);

	/* Succeeded: nothing is lit, the next frame lights. */
	return 0;
}

/*
 * Asks the hotplug thread to stop at the head of its loop, before it
 * polls, and waits until it has (or has left), without the mutex.
 */
static void
xe_outputs_thread_park(
	struct xe_outputs *outputs,
	unsigned runtime)
{
	uint64_t observed;
	unsigned long irq;

	irq = spin_lock_irqsave(&outputs->thread_lock);

	outputs->park = 1U;
	outputs->runtime = runtime;
	outputs->runtime_due = 0U;
	waitq_wake_all(&outputs->thread_queue);
	while (outputs->parked == 0U && outputs->running != 0U && outputs->stop == 0U) {
		observed = waitq_sequence(&outputs->thread_queue);
		(void)waitq_sleep(&outputs->thread_queue, &outputs->thread_lock, observed, 0U, 0U);
	}

	spin_unlock_irqrestore(&outputs->thread_lock, irq);
}

/* Lets the parked hotplug thread go; it polls at the head of its loop at once. */
static void
xe_outputs_thread_unpark(
	struct xe_outputs *outputs)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&outputs->thread_lock);

	outputs->park = 0U;
	outputs->runtime = 0U;
	outputs->runtime_due = 0U;
	waitq_wake_all(&outputs->thread_queue);

	spin_unlock_irqrestore(&outputs->thread_lock, irq);
}

/*
 * Turns every lit external output off as a release does, under the
 * mutex.  The lease, its buffers and the sequence stay: the next frame
 * lights.  The steps of the turning off do not report an error, so the
 * result is 0.
 */
int
drv_xe_outputs_dark_all(
	struct xe_device *device)
{
	struct xe_outputs *outputs;

	/* A device without outputs has nothing lit. */
	outputs = device->outputs;
	if (outputs == NULL)
		return 0;

	mutex_lock(&outputs->lock);

	xe_outputs_off(outputs);

	mutex_unlock(&outputs->lock);

	/* Succeeded: every output is dark. */
	return 0;
}

/*
 * Looks at every port twice in one call, XE_OUTPUTS_POLL_MS apart, so the
 * debounce settles a change as the thread's two polls do.  A sleep that
 * holds the outputs is EBUSY (before the second look, too).
 */
int
drv_xe_outputs_poll_once(
	struct xe_outputs *outputs,
	int *changed)
{
	int moved;
	int again;
	int error;

	*changed = 0;

	/* The first look. */
	error = xe_outputs_poll_step(outputs, &moved);
	if (error != 0)
		return error;

	/* The second look, after the poll's period. */
	sched_sleep(clock_ticks() + kern_ms_to_ticks(XE_OUTPUTS_POLL_MS));
	error = xe_outputs_poll_step(outputs, &again);
	if (error != 0) {
		/* A hold that came between the looks: what the first look took in is still reported. */
		*changed = (moved != 0);
		return error;
	}

	/* Succeeded: whether either look took a change in. */
	if (moved != 0 || again != 0)
		*changed = 1;
	return 0;
}

/*
 * Parks the display for the runtime sleep: the hotplug thread stops
 * (the outputs are not held), the Type-C ports are let go, and the power
 * demand is lowered under the mutex.
 */
void
drv_xe_display_runtime_park(
	struct xe_device *device)
{
	struct xe_outputs *outputs;

	outputs = device->outputs;

	/* Without outputs only the power demand is lowered. */
	if (outputs == NULL) {
		drv_xe_native_demand_lower(device);
		return;
	}

	/* The thread stops without the mutex, then the ports go (under the mutex, in tc.c). */
	xe_outputs_thread_park(outputs, 1U);
	drv_xe_tc_sleep(device);

	mutex_lock(&outputs->lock);

	drv_xe_native_demand_lower(device);

	mutex_unlock(&outputs->lock);
}

/*
 * Unparks the display after the runtime sleep: the power demand is raised
 * back before anything else touches the display (an external output's
 * lighting waits for the device to be awake), the detection is enabled,
 * the ports are read again, and the thread is let go.
 */
void
drv_xe_display_runtime_unpark(
	struct xe_device *device)
{
	struct xe_outputs *outputs;
	int error;

	outputs = device->outputs;

	/* Without outputs only the power demand is raised. */
	if (outputs == NULL) {
		error = drv_xe_native_demand_restore(device);
		if (error != 0)
			kern_logf("xe: outputs: the power demand was not raised back: %d\n", error);
		return;
	}

	mutex_lock(&outputs->lock);

	error = drv_xe_native_demand_restore(device);
	if (error != 0)
		kern_logf("xe: outputs: the power demand was not raised back: %d\n", error);
	drv_xe_ports_detect_enable(outputs->de, &outputs->ports);

	mutex_unlock(&outputs->lock);

	/* The ports are read again, nothing is lit; the thread polls at once. */
	drv_xe_tc_wake(device);
	xe_outputs_thread_unpark(outputs);
}
