/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display's service thread (the gpu-device stage): the monitor's
 * comings and goings, and the console's copy on a head the driver lit.
 *
 * The resource manager posts the display's notifications as messages on
 * the GSP's queue (a hotplug: the outputs plugged and unplugged; a
 * DisplayPort interrupt: the output whose receiver asks).  Whoever reads the
 * queue (the message drain, or a call waiting for its reply) hands them to
 * nvrtx_display_post_event(), which only ORs the outputs into the pending
 * masks and wakes the thread: it holds the GSP's lock and may not call the
 * resource manager.
 *
 * The thread takes the masks, lets a line that moved settle (100 ms), asks
 * the resource manager which outputs are connected, and acts on the output
 * it drives under the node's present lock and its lock (so no presentation
 * or mode change runs meanwhile), as the hotplug state machine decides
 * (nvrtx_disp_hotplug_decide()):
 *
 * - a monitor that went is marked gone: the display stays listed with
 *   GPU_DISPLAY_CONNECTED clear and the topology moves on; the head and its
 *   link run on, so the compositor's frames go on (unseen) and nothing
 *   waits for a head that stopped;
 * - a monitor that is there after the line moved (plugged again, or a
 *   contact that dropped for a moment) is read again (its capabilities and
 *   EDID): the same monitor keeps the mode shown, another one keeps it when
 *   it lists it, else gets its preferred mode (the node's frames grow when
 *   it lists larger modes); the link is trained again and the mode
 *   committed with the picture shown before, and the sink asked whether it
 *   takes the stream;
 * - a receiver's request (DPCD 0x200 to 0x204) is read: a converter that
 *   lost the monitor behind it is gone, one that has it again is there, a
 *   link whose lanes lost their lock is trained again;
 * - a try that failed is made again after 1 s and 2 s; then only a plug, or
 *   a request after 4 s and 8 s, starts one (a converter that keeps asking
 *   cannot train the link in a loop).
 *
 * The console's copy: on a head the driver lit or took without the
 * firmware's console, while no lease holds the display, the kernel's text
 * (kern_text_snapshot()) is drawn in RAM and the rows that changed are
 * written into the surface the head shows (at most every 100 ms; the
 * CPU's window writes slowly, so unchanged rows are not written again).  The
 * thread is woken by the text's changes and by the lease's end.  It never
 * writes to the log while it copies (a line of the log is a change of the
 * text).
 *
 * The node's stop ends the thread first (nvrtx_display_service_stop()),
 * before the device is withdrawn and the GSP stopped.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/gpu/gpu.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/text-display.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/waitq.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/sched-priority.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/nvrtx-node.h"

/*
 * How long a line that moved settles before the connection is read, the
 * least time between two copies of the console, how long the stop waits for
 * the thread (a copy and a training at most, with a margin) and its step.
 */
#define HOTPLUG_SETTLE_US		100000U
#define HOTPLUG_MIRROR_PERIOD_US	100000U
#define HOTPLUG_STOP_TIMEOUT_US		6000000U
#define HOTPLUG_STOP_STEP_US		10000U

/* How many of the resource manager's display messages are said in the log, with their bytes. */
#define HOTPLUG_EVENTS_SHOWN		64U

/* The protocols of a DisplayPort output resource (either link). */
#define HOTPLUG_PROTOCOL_DP_A		8U
#define HOTPLUG_PROTOCOL_DP_B		9U

static void hotplug_thread(void *argument);
static void hotplug_pass(struct nvrtx_node *node, uint64_t *wake_us);
static enum nvrtx_disp_hotplug_action hotplug_act(struct nvrtx_node *node, enum nvrtx_disp_hotplug_action action, int *error, int *changed);
static void hotplug_gone(struct nvrtx_node *node);
static int hotplug_there(struct nvrtx_node *node, int *changed);
static int hotplug_retrain(struct nvrtx_node *node);
static enum nvrtx_disp_hotplug_action hotplug_request(struct nvrtx_node *node, int *error, int *changed);
static int hotplug_pick_mode(struct nvrtx_node *node, const struct nvrtx_disp_timing *before, int same);
static void hotplug_console(struct nvrtx_node *node);
static void hotplug_mirror(struct nvrtx_node *node, uint64_t *wake_us);
static int hotplug_mirror_copy(struct nvrtx_node *node, uint32_t generation);
static uint32_t hotplug_index(uint32_t display_id);
static int hotplug_is_dp(const struct nvrtx_display_state *display);
static void hotplug_wake_at(uint64_t *wake_us, uint64_t at_us);

/*
 * Makes the service's lock and wait queue (display-client, before the
 * display's notifications are asked for) and sets the topology to its
 * first value.
 */
void
nvrtx_display_service_init(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;

	display = &gpu->display;

	/* The leaf lock the text's notifications, the events and the thread's sleep share. */
	spin_init(&display->service_lock, LOCK_RANK_POLL, "nvrtx display service");
	waitq_init(&display->service_queue, "nvrtx display service");

	/* The first topology. */
	__atomic_store_n(&display->topology, NVRTX_NODE_TOPOLOGY_FIRST, __ATOMIC_RELEASE);

	/* An event may wake the thread from here on (ready, published after the lock and the queue). */
	__atomic_store_n(&display->service_ready, 1, __ATOMIC_RELEASE);
}

/*
 * Takes one of the resource manager's notification messages (POST_EVENT),
 * from whoever reads the GSP's queue, holding the GSP's lock: a display
 * event's outputs are ORed into the pending masks and the service thread
 * woken; anything else is said.  The first messages are said with their
 * bytes.  Calls neither the resource manager nor a sleeping lock.
 */
void
nvrtx_display_post_event(
	struct nvrtx_gpu *gpu,
	const uint8_t *payload,
	size_t length)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_post_event event;
	uint32_t plug;
	uint32_t unplug;
	uint32_t irq;
	uint32_t shown;
	int display_event;
	int error;

	display = &gpu->display;

	/* The message, decoded. */
	error = nvrtx_disp_post_event_decode(payload, length, &event);
	if (error != 0) {
		nvrtx_stage_mark("display event: %zu bytes, not an event (%d)", length, error);
		return;
	}

	/* The first ones with the words at the data and after the fixed part's padding. */
	shown = __atomic_fetch_add(&display->events_shown, 1U, __ATOMIC_RELAXED);
	if (shown < HOTPLUG_EVENTS_SHOWN && length >= 40U) {
		nvrtx_stage_note("display event %x/%u size %u len %zu: %08x %08x | %08x %08x",
		    (unsigned)event.handle, (unsigned)event.notify, (unsigned)event.data_size, length,
		    (unsigned)nvrtx_get32(payload, 29U), (unsigned)nvrtx_get32(payload, 33U),
		    (unsigned)nvrtx_get32(payload, 32U), (unsigned)nvrtx_get32(payload, 36U));
	} else if (shown < HOTPLUG_EVENTS_SHOWN && length >= 36U) {
		nvrtx_stage_note("display event %x/%u size %u len %zu: %08x | %08x",
		    (unsigned)event.handle, (unsigned)event.notify, (unsigned)event.data_size, length,
		    (unsigned)nvrtx_get32(payload, 29U), (unsigned)nvrtx_get32(payload, 32U));
	}

	/* The outputs it names. */
	plug = 0U;
	unplug = 0U;
	irq = 0U;
	display_event = nvrtx_disp_post_event_masks(&event, &plug, &unplug, &irq);
	if (display_event == 0) {
		nvrtx_stage_mark("display event: notifier %u of object %x is not the display's", (unsigned)event.notify, (unsigned)event.handle);
		return;
	}

	/* Kept for the thread, which takes them with an exchange. */
	(void)__atomic_fetch_or(&display->pending_plug, plug, __ATOMIC_RELEASE);
	(void)__atomic_fetch_or(&display->pending_unplug, unplug, __ATOMIC_RELEASE);
	(void)__atomic_fetch_or(&display->pending_irq, irq, __ATOMIC_RELEASE);

	/* Wakes the thread (none yet before the GPU device: the thread takes them when it starts). */
	nvrtx_display_service_wake(gpu);
}

/*
 * Wakes the display's service thread: an event came, the lease ended, the
 * stop asks it to end.  Any thread context; takes only the service's leaf
 * lock.
 */
void
nvrtx_display_service_wake(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_display_state *display;
	unsigned long irq;
	int ready;

	display = &gpu->display;

	/* Nothing to wake before the lock and the queue exist. */
	ready = __atomic_load_n(&display->service_ready, __ATOMIC_ACQUIRE);
	if (ready == 0)
		return;

	/* The wake moves the queue's sequence, so a thread about to sleep does not. */
	irq = spin_lock_irqsave(&display->service_lock);

	waitq_wake_all(&display->service_queue);

	spin_unlock_irqrestore(&display->service_lock, irq);
}

/*
 * Starts the display's service thread once the GPU device is registered:
 * the driven output's monitor counts as there (takeover lit it), the
 * kernel's text is watched when the head shows the console's copy, and the
 * thread takes the events that came before it.  Returns 0 or the error of
 * the thread's creation (the display then works without hotplug).
 */
int
nvrtx_display_service_start(
	struct nvrtx_node *node)
{
	struct nvrtx_display_state *display;
	struct thread *thread;
	int error;

	display = &node->gpu->display;

	/* The monitor takeover lit is there. */
	display->sink_there = 1;
	display->hotplug.pending = NVRTX_DISP_HOTPLUG_NONE;
	display->hotplug.failures = 0U;
	display->hotplug.retry_us = 0U;

	/* The text's changes wake the thread when it keeps the console's copy. */
	if (display->mirror_ready != 0) {
		error = kern_text_observe(&display->service_observer, &display->service_lock, &display->service_queue);
		if (error == 0) {
			display->service_observing = 1;
		} else {
			nvrtx_stage_mark("gpu-device: the console's copy is not told of the text's changes (%d)", error);
		}
	}

	/* The thread. */
	__atomic_store_n(&display->service_stop, 0, __ATOMIC_RELEASE);
	error = kthread_create(hotplug_thread, node, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		nvrtx_stage_mark("gpu-device: no display service (%d); no hotplug", error);
		if (display->service_observing != 0) {
			kern_text_unobserve(&display->service_observer);
			display->service_observing = 0;
		}
		return error;
	}

	__atomic_store_n(&display->service_running, 1, __ATOMIC_RELEASE);
	kern_thread_start_detached(thread);

	/* Succeeded: the display follows its monitor. */
	nvrtx_stage_note("gpu-device display service: output %x, console copy %u", (unsigned)display->out_display_id, (unsigned)display->mirror_ready);
	return 0;
}

/*
 * Ends the display's service thread for the reboot or the shutdown, first
 * of the node's stop: the text no longer wakes it, the stop's request
 * wakes it, and the stop waits (at most 6 s) until it has ended, so it
 * calls neither the resource manager nor the GPU core after.  A thread
 * that does not end is only said; it finds the display broken once it gets
 * the node's locks.
 */
void
nvrtx_display_service_stop(
	struct nvrtx_node *node)
{
	struct nvrtx_display_state *display;
	uint64_t start;
	uint64_t waited;
	int running;

	display = &node->gpu->display;

	/* The text no longer wakes it. */
	if (display->service_observing != 0) {
		kern_text_unobserve(&display->service_observer);
		display->service_observing = 0;
	}

	/* Asks it to end, and wakes it. */
	__atomic_store_n(&display->service_stop, 1, __ATOMIC_RELEASE);
	nvrtx_display_service_wake(node->gpu);

	/* Waits until it has ended. */
	start = nvrtx_now_us();
	for (;;) {
		running = __atomic_load_n(&display->service_running, __ATOMIC_ACQUIRE);
		if (running == 0)
			break;

		waited = nvrtx_now_us() - start;
		if (waited > HOTPLUG_STOP_TIMEOUT_US) {
			nvrtx_stage_mark("unload shutdown: the display service did not end in %u ms", (unsigned)(waited / 1000U));
			break;
		}

		kern_usleep_range(HOTPLUG_STOP_STEP_US, HOTPLUG_STOP_STEP_US * 2U);
	}
}

/*
 * The service thread: a pass over the events and the console's copy, then
 * a sleep until something wakes it or the time a pass asked for (a try to
 * make again, the next copy) comes; until the stop asks it to end.
 */
static void
hotplug_thread(
	void *argument)
{
	struct nvrtx_node *node;
	struct nvrtx_display_state *display;
	unsigned long irq;
	uint64_t observed;
	uint64_t wake_us;
	uint64_t now_us;
	uint64_t deadline;
	int stopping;

	node = argument;
	display = &node->gpu->display;

	/* A pass after each wake, until the stop. */
	for (;;) {
		/* The queue's sequence before the pass, so a wake during it is not lost. */
		irq = spin_lock_irqsave(&display->service_lock);

		observed = waitq_sequence(&display->service_queue);
		stopping = __atomic_load_n(&display->service_stop, __ATOMIC_ACQUIRE);

		spin_unlock_irqrestore(&display->service_lock, irq);

		/* The stop ends the passes. */
		if (stopping != 0)
			break;

		/* The events, then the console's copy; each may ask to be woken at a time. */
		wake_us = 0U;
		hotplug_pass(node, &wake_us);
		hotplug_console(node);
		hotplug_mirror(node, &wake_us);

		/* The time asked for, in scheduler ticks (0: only a wake). */
		deadline = 0U;
		if (wake_us != 0U) {
			now_us = nvrtx_now_us();
			deadline = clock_ticks() + 1U;
			if (wake_us > now_us)
				deadline = clock_ticks() + kern_ns_to_ticks((wake_us - now_us) * 1000U) + 1U;
		}

		/* Sleeps unless the stop came meanwhile. */
		irq = spin_lock_irqsave(&display->service_lock);

		stopping = __atomic_load_n(&display->service_stop, __ATOMIC_ACQUIRE);
		if (stopping == 0)
			(void)waitq_sleep(&display->service_queue, &display->service_lock, observed, deadline, 0U);

		spin_unlock_irqrestore(&display->service_lock, irq);
	}

	/* service_running cleared tells the stop that the thread calls nothing more. */
	__atomic_store_n(&display->service_running, 0, __ATOMIC_RELEASE);
}

/*
 * One pass over the display's events: takes the pending masks, lets a
 * line that moved settle, reads which outputs are connected, decides and
 * acts on the driven output under the node's locks, records how it went,
 * and tells the GPU core of a new topology.  *wake_us is set to the time a
 * try is to be made again.
 */
static void
hotplug_pass(
	struct nvrtx_node *node,
	uint64_t *wake_us)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_hotplug_input input;
	enum nvrtx_disp_hotplug_action action;
	enum nvrtx_disp_hotplug_action acted;
	uint64_t topology;
	uint32_t plug;
	uint32_t unplug;
	uint32_t irq;
	uint32_t connected;
	int changed;
	int error;

	display = &node->gpu->display;

	/* The events since the last pass. */
	plug = __atomic_exchange_n(&display->pending_plug, 0U, __ATOMIC_ACQ_REL);
	unplug = __atomic_exchange_n(&display->pending_unplug, 0U, __ATOMIC_ACQ_REL);
	irq = __atomic_exchange_n(&display->pending_irq, 0U, __ATOMIC_ACQ_REL);

	/* Nothing came and nothing waits to be tried again. */
	if (plug == 0U && unplug == 0U && irq == 0U && display->hotplug.pending == NVRTX_DISP_HOTPLUG_NONE)
		return;

	/* A line that moved settles first, without the locks; what comes meanwhile joins the pass. */
	if (plug != 0U || unplug != 0U) {
		kern_usleep_range(HOTPLUG_SETTLE_US, HOTPLUG_SETTLE_US + HOTPLUG_STOP_STEP_US);
		plug |= __atomic_exchange_n(&display->pending_plug, 0U, __ATOMIC_ACQ_REL);
		unplug |= __atomic_exchange_n(&display->pending_unplug, 0U, __ATOMIC_ACQ_REL);
		irq |= __atomic_exchange_n(&display->pending_irq, 0U, __ATOMIC_ACQ_REL);
	}

	/* No presentation, mode change or cursor update runs while the output changes. */
	mutex_lock(&node->present_lock);
	mutex_lock(&node->lock);

	/* A display the stop or a failed flip broke is left alone. */
	if (node->broken != 0) {
		mutex_unlock(&node->lock);
		mutex_unlock(&node->present_lock);
		return;
	}

	/* Whether the driven output is connected now; a control that fails leaves the monitor as it was counted. */
	connected = 0U;
	error = nvrtx_display_connect_state(node->gpu, display->out_display_id, &connected);
	if (error != 0) {
		nvrtx_stage_mark("hotplug: the connect state failed (%d)", error);
		connected = 0U;
		if (display->sink_there != 0)
			connected = display->out_display_id;
	}

	/* The decision. */
	input.driven = display->out_display_id;
	input.plug = plug;
	input.unplug = unplug;
	input.irq = irq;
	input.connected = connected;
	input.sink_there = display->sink_there;
	input.now_us = nvrtx_now_us();
	input.lit_recently = 0;
	if (display->lit_us != 0U && input.now_us - display->lit_us < NVRTX_DISP_HOTPLUG_QUIET_US)
		input.lit_recently = 1;
	action = nvrtx_disp_hotplug_decide(&display->hotplug, &input);
	if (action != NVRTX_DISP_HOTPLUG_NONE)
		nvrtx_stage_note("hotplug: plug %x unplug %x irq %x connected %x there %d -> %s",
		    (unsigned)plug, (unsigned)unplug, (unsigned)irq, (unsigned)connected, display->sink_there, nvrtx_disp_hotplug_name(action));

	/* A request that came too soon is kept for its time. */
	if (action == NVRTX_DISP_HOTPLUG_WAIT)
		(void)__atomic_fetch_or(&display->pending_irq, irq & display->out_display_id, __ATOMIC_RELEASE);

	/* The action, and how it went. */
	changed = 0;
	error = 0;
	acted = hotplug_act(node, action, &error, &changed);
	nvrtx_disp_hotplug_done(&display->hotplug, acted, error, nvrtx_now_us());
	if (display->hotplug.pending != NVRTX_DISP_HOTPLUG_NONE || action == NVRTX_DISP_HOTPLUG_WAIT)
		hotplug_wake_at(wake_us, display->hotplug.retry_us);

	/* The driven output's connection as the resource manager says, for the log and the next pass. */
	display->connected_mask = (display->connected_mask & ~display->out_display_id) | connected;

	/* A new topology. */
	topology = 0U;
	if (changed != 0)
		topology = __atomic_add_fetch(&display->topology, 1U, __ATOMIC_ACQ_REL);

	mutex_unlock(&node->lock);
	mutex_unlock(&node->present_lock);

	/* The GPU core tells the compositor, outside the node's locks. */
	if (topology != 0U)
		drv_gpu_display_changed(node->device, topology);
}

/*
 * Performs one decided action on the driven output; the caller holds the
 * node's present lock and its lock.  *error is its result, *changed set
 * when the monitor went or came (the topology moves on).  Returns the
 * action whose result *error is (a receiver's request may turn into
 * another), for nvrtx_disp_hotplug_done().
 */
static enum nvrtx_disp_hotplug_action
hotplug_act(
	struct nvrtx_node *node,
	enum nvrtx_disp_hotplug_action action,
	int *error,
	int *changed)
{
	struct nvrtx_display_state *display;
	enum nvrtx_disp_hotplug_action acted;

	display = &node->gpu->display;
	acted = action;

	/* The monitor went. */
	if (action == NVRTX_DISP_HOTPLUG_GONE) {
		hotplug_gone(node);
		*changed = 1;
		return acted;
	}

	/* A monitor is there. */
	if (action == NVRTX_DISP_HOTPLUG_THERE) {
		*error = hotplug_there(node, changed);
		return acted;
	}

	/* The link trained again in the mode shown. */
	if (action == NVRTX_DISP_HOTPLUG_RETRAIN) {
		*error = hotplug_retrain(node);
		return acted;
	}

	/* The receiver's request. */
	if (action == NVRTX_DISP_HOTPLUG_IRQ) {
		acted = hotplug_request(node, error, changed);
		return acted;
	}

	/* Another output: only said (one display is shown). */
	if (action == NVRTX_DISP_HOTPLUG_OTHER)
		nvrtx_stage_note("hotplug: another output changed; output %x stays the one shown", (unsigned)display->out_display_id);

	/* Nothing done. */
	return acted;
}

/*
 * Marks the driven output's monitor gone: GPU_DISPLAY_CONNECTED clears and
 * the link is trained again when a monitor comes.  The head and its link
 * run on (a head that stopped would leave the compositor's flips waiting).
 */
static void
hotplug_gone(
	struct nvrtx_node *node)
{
	struct nvrtx_display_state *display;

	display = &node->gpu->display;

	/* Not there; the next light trains the link. */
	display->sink_there = 0;
	display->dp_retrain = 1;
	nvrtx_stage_note("hotplug gone: output %x; the head runs on", (unsigned)display->out_display_id);
}

/*
 * Lights the driven output again for a monitor that is there: its sink
 * read again (capabilities and EDID), the mode picked (hotplug_pick_mode()),
 * the frames grown when it lists larger modes, the surface picked, and the
 * output lit (nvrtx_scanout_relight()).  *changed is set when the monitor
 * was counted gone or another monitor came.  Returns 0, or the error of the
 * sink's read or the light (a branch device with no monitor behind it
 * leaves the monitor gone, with 0).
 */
static int
hotplug_there(
	struct nvrtx_node *node,
	int *changed)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_timing before;
	struct nvrtx_disp_surface surface;
	struct nvrtx_bo old[2];
	unsigned long irq;
	uint8_t *edid;
	uint32_t edid_length;
	uint32_t index;
	uint64_t start;
	int replaced;
	int black_frame;
	int same;
	int compared;
	int error;

	display = &node->gpu->display;
	index = hotplug_index(display->out_display_id);
	if (index >= 32U)
		return ENODEV;
	start = nvrtx_now_us();

	/* The EDID and the mode before, to tell the same monitor and to keep its mode. */
	edid = kern_malloc(GPU_DISPLAY_EDID_MAX);
	if (edid == NULL)
		return ENOMEM;
	edid_length = display->edid_length;
	kern_memcpy(edid, display->edid, edid_length);
	before = display->timing;

	/* The sink again: its capabilities and its EDID (kept as the output's). */
	error = nvrtx_display_sink(node->gpu, index);
	if (error == ENODEV) {
		kern_free(edid);
		display->timing = before;
		nvrtx_stage_note("hotplug there: output %x has no monitor behind its converter", (unsigned)display->out_display_id);
		if (display->sink_there != 0) {
			display->sink_there = 0;
			*changed = 1;
		}
		return 0;
	}
	if (error != 0) {
		kern_free(edid);
		display->timing = before;
		nvrtx_stage_mark("hotplug there: output %x: the sink was not read (%d)", (unsigned)display->out_display_id, error);
		return error;
	}

	/* The same monitor when its EDID is the same. */
	same = 0;
	if (display->edid_length == edid_length) {
		compared = kern_memcmp(edid, display->edid, edid_length);
		if (compared == 0)
			same = 1;
	}
	kern_free(edid);

	/* The mode, and the frames for the list of another monitor. */
	replaced = 0;
	kern_memset(old, 0, sizeof(old));
	error = hotplug_pick_mode(node, &before, same);
	if (error != 0)
		return error;
	if (same == 0)
		(void)nvrtx_present_frames_fit(node, old, &replaced);

	/* The picture shown before, unless it is in the frames replaced or does not fit. */
	nvrtx_present_relight_surface(node, replaced, &surface, &black_frame);

	/* The output lit again. */
	error = nvrtx_scanout_relight(node->gpu, &surface);
	if (error != 0) {
		nvrtx_stage_mark("hotplug there fail: output %x not lit (%d)", (unsigned)display->out_display_id, error);
		return error;
	}

	/* The black frame shown is not the next copy's; the frames replaced are read no more. */
	if (black_frame != 0)
		node->next ^= 1U;
	if (replaced != 0) {
		nvrtx_bo_free(node->gpu, &old[0]);
		nvrtx_bo_free(node->gpu, &old[1]);
	}

	/* The display's mode as the head has it now; the raster's frame counter starts the count's base again. */
	node->width = display->timing.hdisplay;
	node->height = display->timing.vdisplay;
	irq = spin_lock_irqsave(&node->refresh_lock);

	node->refresh_frame_valid = 0;

	spin_unlock_irqrestore(&node->refresh_lock, irq);

	/* The monitor is there; the topology moves when it was gone or is another one. */
	if (display->sink_there == 0 || same == 0)
		*changed = 1;
	display->sink_there = 1;
	display->lit_us = nvrtx_now_us();

	/* Succeeded: the output shows the picture again. */
	nvrtx_stage_note("hotplug there: output %x lit %ux%u (%s monitor) in %u ms",
	    (unsigned)display->out_display_id,
	    (unsigned)display->timing.hdisplay,
	    (unsigned)display->timing.vdisplay,
	    same != 0 ? "same" : "another",
	    (unsigned)((nvrtx_now_us() - start) / 1000U));
	return 0;
}

/*
 * Trains the driven output's link again in the mode shown, with the picture
 * shown (a DisplayPort link whose lanes lost their lock).  Returns 0 or the
 * error of the light; a TMDS output has no link to train.
 */
static int
hotplug_retrain(
	struct nvrtx_node *node)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_surface surface;
	uint64_t start;
	int dp;
	int error;

	display = &node->gpu->display;

	/* Only a DisplayPort output's link. */
	dp = hotplug_is_dp(display);
	if (dp == 0)
		return 0;

	/* The same mode and picture over a link trained again. */
	start = nvrtx_now_us();
	surface = display->shown;
	error = nvrtx_scanout_relight(node->gpu, &surface);
	if (error != 0) {
		nvrtx_stage_mark("hotplug retrain fail: output %x (%d)", (unsigned)display->out_display_id, error);
		return error;
	}

	/* Succeeded: the link carries the stream again. */
	display->lit_us = nvrtx_now_us();
	nvrtx_stage_note("hotplug retrain: output %x in %u ms", (unsigned)display->out_display_id, (unsigned)((nvrtx_now_us() - start) / 1000U));
	return 0;
}

/*
 * Reads the driven DisplayPort output's receiver's request and does what it
 * asks (nvrtx_disp_hotplug_request_verdict()): gone, there, a new training
 * or nothing; a receiver that does not answer is asked again later.
 * *error is the result and *changed set when the monitor went or came.
 * Returns the action whose result *error is.
 */
static enum nvrtx_disp_hotplug_action
hotplug_request(
	struct nvrtx_node *node,
	int *error,
	int *changed)
{
	struct nvrtx_display_state *display;
	struct nvrtx_disp_hotplug_request request;
	enum nvrtx_disp_hotplug_action verdict;
	uint32_t index;
	int dp;

	display = &node->gpu->display;
	index = hotplug_index(display->out_display_id);

	/* Only a DisplayPort output has a receiver to ask. */
	dp = hotplug_is_dp(display);
	if (dp == 0 || index >= 32U)
		return NVRTX_DISP_HOTPLUG_NONE;

	/* The request, and what it asks. */
	(void)nvrtx_dp_request(node->gpu, index, &request);
	verdict = nvrtx_disp_hotplug_request_verdict(&request, display->sink_there);
	nvrtx_stage_note("hotplug irq: output %x sinks %u lanes %d -> %s",
	    (unsigned)display->out_display_id, (unsigned)request.sink_count, request.lanes_ok, nvrtx_disp_hotplug_name(verdict));

	/* No answer: the request is asked again later. */
	if (verdict == NVRTX_DISP_HOTPLUG_WAIT) {
		*error = EIO;
		return NVRTX_DISP_HOTPLUG_IRQ;
	}

	/* The monitor behind a converter went. */
	if (verdict == NVRTX_DISP_HOTPLUG_GONE) {
		hotplug_gone(node);
		*changed = 1;
		return verdict;
	}

	/* A monitor is there again. */
	if (verdict == NVRTX_DISP_HOTPLUG_THERE) {
		*error = hotplug_there(node, changed);
		return verdict;
	}

	/* The link lost its lock. */
	if (verdict == NVRTX_DISP_HOTPLUG_RETRAIN) {
		*error = hotplug_retrain(node);
		return verdict;
	}

	/* Nothing asked of the driver. */
	return NVRTX_DISP_HOTPLUG_IRQ;
}

/*
 * Picks the mode after the sink was read again (its EDID kept made its
 * preferred timing the display's): the same monitor keeps the mode shown
 * (before); another one gets its list made again and keeps the mode shown
 * when the list has it, else gets the list's default, or its preferred
 * timing without a list.  Returns 0.
 */
static int
hotplug_pick_mode(
	struct nvrtx_node *node,
	const struct nvrtx_disp_timing *before,
	int same)
{
	struct nvrtx_display_state *display;
	uint32_t found;
	int error;

	display = &node->gpu->display;

	/* The same monitor: the mode shown. */
	if (same != 0) {
		display->timing = *before;
		return 0;
	}

	/* Another monitor: its list. */
	nvrtx_display_modes(node->gpu);

	/* The mode shown when it lists it. */
	error = gpu_modes_find(&display->modes, before->hdisplay, before->vdisplay, node->refresh_millihz, &found);
	if (error == 0) {
		display->timing = *before;
		return 0;
	}

	/* Else its list's default; without a list its preferred timing stays. */
	if (display->modes.count != 0U) {
		nvrtx_disp_first_timing_from_mode(&display->modes.modes[0], &display->timing);
		node->refresh_millihz = display->modes.modes[0].refresh_mhz;
	}

	/* Succeeded: the mode is picked. */
	return 0;
}

/*
 * Puts the mode takeover set back, with the console in it, when the GPU core
 * asked for the console and the display answered that it is coming
 * (console_surface): takes the request, does it under the node's locks,
 * and, once the head shows the console, tells the core, outside them.
 */
static void
hotplug_console(
	struct nvrtx_node *node)
{
	struct nvrtx_display_state *display;
	int shown;
	int stopping;
	int wanted;

	display = &node->gpu->display;

	/* Only a request that came since the last pass. */
	wanted = __atomic_exchange_n(&display->console_wanted, 0, __ATOMIC_ACQ_REL);
	if (wanted == 0)
		return;

	/* Under the present lock, in the order the events' pass takes the locks, unless the stop came. */
	mutex_lock(&node->present_lock);
	mutex_lock(&node->lock);

	shown = 0;
	stopping = __atomic_load_n(&display->service_stop, __ATOMIC_ACQUIRE);
	if (stopping == 0)
		shown = nvrtx_present_console_return(node);

	mutex_unlock(&node->lock);
	mutex_unlock(&node->present_lock);

	/* A lease, the stop or a failed flip leaves the question to the next time without a lease. */
	if (shown == 0) {
		kern_logf("nvrtx: display: the first mode and the console could not come back\n");
		return;
	}

	/* The core asks again and finds the console shown. */
	kern_logf_debug(KERN_LOG_CLASS_NVRTX, "nvrtx: display: the first mode and the console are back\n");
	drv_gpu_console_ready(node->device);
}

/*
 * Brings the console's copy up to date while no lease holds the display:
 * at most every 100 ms (*wake_us is set to the next time when a change
 * comes sooner), only when the kernel's text changed since the last copy.
 * Holds the node's present lock while it copies (no lease's end, which
 * shows the copy, and no stop runs meanwhile).
 */
static void
hotplug_mirror(
	struct nvrtx_node *node,
	uint64_t *wake_us)
{
	struct nvrtx_display_state *display;
	void *owner;
	uint64_t now_us;
	uint32_t generation;
	int stopping;

	display = &node->gpu->display;

	/* Only a head that shows the copy, while no lease holds it. */
	if (display->mirror_ready == 0)
		return;
	owner = __atomic_load_n(&node->owner, __ATOMIC_ACQUIRE);
	if (owner != NULL)
		return;

	/* Only text that changed. */
	generation = kern_text_generation();
	if (display->mirror_copied != 0 && generation == display->mirror_text)
		return;

	/* Not sooner than 100 ms after the last copy. */
	now_us = nvrtx_now_us();
	if (display->mirror_copied != 0 && now_us - display->mirror_last_us < HOTPLUG_MIRROR_PERIOD_US) {
		hotplug_wake_at(wake_us, display->mirror_last_us + HOTPLUG_MIRROR_PERIOD_US);
		return;
	}

	/* The copy under the present lock, unless the stop came or the display broke. */
	mutex_lock(&node->present_lock);

	stopping = __atomic_load_n(&display->service_stop, __ATOMIC_ACQUIRE);
	if (stopping == 0 && node->broken == 0)
		(void)hotplug_mirror_copy(node, generation);

	mutex_unlock(&node->present_lock);
}

/*
 * Copies the kernel's text into the console's copy: the snapshot drawn in
 * RAM (its room grown when the text's grid grew), placed on the surface
 * (nvrtx_disp_mirror_place()), and each row whose hash differs from the
 * one last written there written through the CPU's window.  A copy of
 * another size is shown in that size (the head enlarges it).  The first
 * copy says how long it took.  The caller holds the node's present lock.
 * Returns 0, or the error of the snapshot or of the RAM it needs (the copy
 * stays as it was).
 */
static int
hotplug_mirror_copy(
	struct nvrtx_node *node,
	uint32_t generation)
{
	struct nvrtx_display_state *display;
	struct kern_text_snapshot snapshot;
	struct nvrtx_disp_mirror_place place;
	volatile uint32_t *target;
	volatile uint8_t *base;
	const uint32_t *source;
	uint64_t start;
	uint64_t hash;
	size_t bytes;
	uint32_t row;
	uint32_t column;
	uint32_t written;
	int first;
	int error;

	display = &node->gpu->display;
	start = nvrtx_now_us();

	/* The text's size. */
	kern_memset(&snapshot, 0, sizeof(snapshot));
	error = kern_text_snapshot(&snapshot);
	if (error != 0)
		return error;
	if (snapshot.width == 0U || snapshot.height == 0U || snapshot.stride != snapshot.width * 4U)
		return EINVAL;

	/* The RAM it is drawn in, and the rows' hashes. */
	bytes = (size_t)snapshot.stride * snapshot.height;
	if (bytes > display->mirror_staging_bytes) {
		if (display->mirror_staging != NULL)
			kern_free(display->mirror_staging);
		display->mirror_staging_bytes = 0U;
		display->mirror_staging = kern_malloc(bytes);
		if (display->mirror_staging == NULL)
			return ENOMEM;
		display->mirror_staging_bytes = bytes;
	}
	if (display->mirror_hashes == NULL) {
		display->mirror_hashes = kern_calloc(display->mirror_height, sizeof(uint64_t));
		if (display->mirror_hashes == NULL)
			return ENOMEM;
	}

	/* The text drawn in RAM. */
	snapshot.pixels = display->mirror_staging;
	snapshot.bytes = display->mirror_staging_bytes;
	error = kern_text_snapshot(&snapshot);
	if (error != 0)
		return error;

	/* Where it goes; rows of another width are all written again. */
	nvrtx_disp_mirror_place(snapshot.width, snapshot.height, snapshot.text_bottom, display->mirror_width, display->mirror_height, &place);
	if (place.width != display->mirror_hashed_width) {
		kern_memset(display->mirror_hashes, 0, display->mirror_height * sizeof(uint64_t));
		display->mirror_hashed_width = place.width;
	}

	/* Each row that changed, through the CPU's window. */
	base = nvrtx_bo_cpu(node->gpu, &display->surface_objects[0]);
	written = 0U;
	for (row = 0U; row < place.height; row++) {
		source = display->mirror_staging + (size_t)(place.row + row) * snapshot.width + place.column;
		hash = nvrtx_disp_row_hash(source, place.width);
		if (hash == display->mirror_hashes[row])
			continue;

		target = (volatile uint32_t *)(volatile void *)(base + (uint64_t)row * display->mirror_pitch);
		for (column = 0U; column < place.width; column++)
			target[column] = source[column] | 0xff000000U;
		display->mirror_hashes[row] = hash;
		written++;
	}

	/* The writes reach the VRAM. */
	if (written != 0U)
		(void)base[0];

	/* The copy is the text of this generation. */
	first = 0;
	if (display->mirror_copied == 0)
		first = 1;
	display->mirror_text = generation;
	display->mirror_copied = 1;
	display->mirror_last_us = nvrtx_now_us();

	/* A copy of another size is shown in that size. */
	if (place.width != display->surfaces[0].width || place.height != display->surfaces[0].height)
		nvrtx_present_console_resize(node, place.width, place.height);

	/* The first copy's time, said once (the line is one more change, copied in a row or two). */
	if (first != 0)
		nvrtx_stage_note("display mirror: %ux%u of %ux%u, %u rows in %u us",
		    (unsigned)place.width, (unsigned)place.height, (unsigned)snapshot.width, (unsigned)snapshot.height,
		    (unsigned)written, (unsigned)(nvrtx_now_us() - start));

	/* Succeeded: the copy shows the text. */
	return 0;
}

/* Reports the index (the bit) of a display id with one bit, 32 for another. */
static uint32_t
hotplug_index(
	uint32_t display_id)
{
	uint32_t index;

	/* The one bit. */
	for (index = 0U; index < 32U; index++) {
		if (display_id == (1U << index))
			return index;
	}

	/* No single output. */
	return 32U;
}

/* Reports whether the driven output is a DisplayPort one. */
static int
hotplug_is_dp(
	const struct nvrtx_display_state *display)
{
	/* Either link of the output resource. */
	if (display->out_protocol == HOTPLUG_PROTOCOL_DP_A || display->out_protocol == HOTPLUG_PROTOCOL_DP_B)
		return 1;

	/* Any other protocol. */
	return 0;
}

/* Sets *wake_us to at_us when that is sooner (0 means no time yet). */
static void
hotplug_wake_at(
	uint64_t *wake_us,
	uint64_t at_us)
{
	/* The sooner of the two. */
	if (*wake_us == 0U || at_us < *wake_us)
		*wake_us = at_us;
}
