/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stage A13: a change of the monitor on the firmware's output.
 *
 * The interrupt thread moves the display's topology when the console's
 * hot-plug line changes and asks the bring-up thread to act, which it
 * does between stages, after the line has settled: a monitor that went
 * away has the picture blanked and the transmitter turned off (the timing
 * generator runs on, so frames and their events go on); a monitor that
 * came has its EDID read again and the output lit again in the mode
 * shown, when it is the same monitor or one that shows that mode, else in
 * the mode the new monitor prefers, which moves the topology once more so
 * the compositor queries the display again.  Root's control request and
 * the stage itself act as if the line had read a level, which checks the
 * output's off and on without anybody at the cable.
 *
 * The driver shows one output: the timing generator, the plane and the
 * encoder's front end stay the firmware's, and only the encoder's back
 * end, its transmitter, the AUX and I2C lines and the hot-plug line move.
 * While the output's monitor is gone and another connector of the card has
 * one, the output moves to the first such connector in the board's order
 * once that monitor's EDID (and DisplayPort receiver) reads, and shows that
 * monitor's preferred mode; it stays there while that monitor is
 * connected, and a second monitor is not shown.
 *
 * It takes the node's present and display locks (when the GPU device has
 * a display) and the display's mode lock, in that order, so it never
 * runs inside a presentation or a mode set.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/waitq.h>
#include <uapi/amdrdna.h>
#include <uapi/errno.h>

#include "drivers/gpu/amdrdna/amdrdna-node.h"
#include "drivers/gpu/amdrdna/amdrdna-private.h"
#include "drivers/gpu/amdrdna/amdrdna-sink.h"

/* The levels a request acts on: the line's own, a monitor gone, a monitor there, a DisplayPort receiver's short pulse. */
#define HOTPLUG_LINE			0U
#define HOTPLUG_GONE			1U
#define HOTPLUG_THERE			2U
#define HOTPLUG_SHORT			3U

/*
 * The bits of a DisplayPort receiver's request vector the driver reads
 * (DPCD 0x201): a test request, a content protection request and the
 * sink-specific one are only said; the link and the sink count are what
 * the driver acts on.
 */
#define HOTPLUG_VECTOR_TEST		0x02U

/*
 * How long a changed line settles before it is read (100 ms), how long
 * stage A13 keeps the output dark (1 s), a step of the waits, the frames
 * the stage looks at and the longest wait for one frame.
 */
#define HOTPLUG_SETTLE_US		100000U
#define HOTPLUG_DARK_US			1000000U
#define HOTPLUG_STEP_US			1000U
#define HOTPLUG_LOOK_FRAMES		30U
#define HOTPLUG_FRAME_WAIT_US		50000U

/* How long a connector settles before it is read again (an HDMI sink's hot-plug filter is 500 ms). */
#define HOTPLUG_MOVE_RETRY_US		500000U

static int hotplug_run(struct amdrdna_device *device, unsigned asked_level);
static int hotplug_gone(struct amdrdna_device *device);
static int hotplug_there(struct amdrdna_device *device);
static int hotplug_short(struct amdrdna_device *device);
static int hotplug_retrain(struct amdrdna_device *device);
static int hotplug_move(struct amdrdna_device *device);
static int hotplug_move_read(struct amdrdna_device *device, const struct amdrdna_output_place *place);
static const char *hotplug_kind_name(unsigned kind);
static uint32_t hotplug_frames(struct amdrdna_device *device, unsigned frames);

/*
 * Stage A13: turns the output off as if the monitor went away, keeps it
 * dark a second, then reads the monitor again and lights the output again
 * in the mode shown; the frames must go on without underflow.
 *
 * Returns 0; ENOENT or ENOTSUP without a TMDS output path (stage A10
 * first); EIO when the frames stop or underflow; or the error of a step.
 */
int
amdrdna_a13_hotplug(
	struct amdrdna_device *device)
{
	uint32_t frames;
	uint32_t underflow;
	uint32_t timing_underflow;
	uint64_t dark_from;
	uint64_t dark_us;
	int error;

	/* The output off, as if the monitor went away. */
	amdrdna_mark("A13 begin");
	dark_from = amdrdna_display_now_us();
	error = hotplug_run(device, HOTPLUG_GONE);
	if (error != 0) {
		amdrdna_mark("A13 fail: the output did not go off (%d)", error);
		return error;
	}

	/* Dark for a while; the frames go on. */
	kern_usleep_range(HOTPLUG_DARK_US, HOTPLUG_DARK_US + HOTPLUG_STEP_US);
	frames = hotplug_frames(device, 2U);
	if (frames < 2U) {
		amdrdna_mark("A13 fail: the frames stopped while the output was dark");
		(void)hotplug_run(device, HOTPLUG_THERE);
		return EIO;
	}

	/* The monitor read again and the output lit again. */
	error = hotplug_run(device, HOTPLUG_THERE);
	dark_us = amdrdna_display_now_us() - dark_from;
	if (error != 0) {
		amdrdna_mark("A13 fail: the output did not come back (%d)", error);
		return error;
	}

	/* The frames and the underflow after. */
	(void)amdrdna_display_underflow(device, &timing_underflow);
	frames = hotplug_frames(device, HOTPLUG_LOOK_FRAMES);
	underflow = amdrdna_display_underflow(device, &timing_underflow);
	if (frames < HOTPLUG_LOOK_FRAMES ||
	    underflow != 0U ||
	    timing_underflow != 0U) {
		amdrdna_mark("A13 fail: frames=%u underflow=%u/%u after the output came back", (unsigned)frames, (unsigned)underflow,
		    (unsigned)timing_underflow);
		return EIO;
	}

	/* Says how it went. */
	amdrdna_mark("A13 ok output off and on %ux%u@%u.%03u dark=%llums frames=%u underflow=0/0 edid=%s modes=%u",
	    device->display.width,
	    device->display.height,
	    (unsigned)(device->display.refresh_millihz / 1000U),
	    (unsigned)(device->display.refresh_millihz % 1000U),
	    (unsigned long long)(dark_us / 1000U),
	    (unsigned)frames,
	    device->sink.edid.vendor,
	    device->sink.usable_modes);

	/* Succeeded: the output went off and came back. */
	return 0;
}

/*
 * Asks the bring-up thread to act on the console's hot-plug line (the
 * interrupt thread, after the line changed).  Nothing is asked before
 * stage A10 read the output's path, or once the machine stops.
 */
void
amdrdna_hotplug_request(
	struct amdrdna_device *device)
{
	const struct amdrdna_sink *sink;
	unsigned long irq;

	/* Only an output stage A10 read. */
	sink = amdrdna_sink_ready(device);
	if (sink == NULL)
		return;

	/*
	 * requested makes the thread act once on the line's own level (a
	 * waiting control request's level is kept).
	 */
	irq = spin_lock_irqsave(&device->state_lock);

	if (!device->stopping) {
		device->hotplug_work.requested = true;
		waitq_wake_all(&device->state_waitq);
	}

	spin_unlock_irqrestore(&device->state_lock, irq);
}

/*
 * Asks the bring-up thread to look at a DisplayPort receiver's request (the
 * interrupt thread, after a short pulse of the console's line).  Pulses that
 * come before the thread acts are served as one.
 */
void
amdrdna_hotplug_short_request(
	struct amdrdna_device *device)
{
	const struct amdrdna_sink *sink;
	unsigned long irq;

	/* Only an output stage A10 read. */
	sink = amdrdna_sink_ready(device);
	if (sink == NULL)
		return;

	/* The mark and the wake, under the state lock. */
	irq = spin_lock_irqsave(&device->state_lock);

	if (!device->stopping) {
		device->hotplug_work.short_pending = true;
		waitq_wake_all(&device->state_waitq);
	}

	spin_unlock_irqrestore(&device->state_lock, irq);
}

/*
 * Asks the bring-up thread to act as if the line read a level (root's
 * control request: HOTPLUG_GONE or HOTPLUG_THERE) and waits until it did;
 * one caller at a time.
 *
 * Returns what the thread's action returned (0, or its error); EINVAL for
 * another level; ENOENT before stage A10; ENODEV when the thread no longer
 * runs.
 */
int
amdrdna_hotplug_ask(
	struct amdrdna_device *device,
	unsigned asked_level)
{
	const struct amdrdna_sink *sink;
	unsigned long irq;
	uint64_t sequence;
	uint64_t start;
	int error;

	/* A level the request names, on an output stage A10 read. */
	if (asked_level != HOTPLUG_GONE && asked_level != HOTPLUG_THERE)
		return EINVAL;
	sink = amdrdna_sink_ready(device);
	if (sink == NULL)
		return ENOENT;

	/* One caller at a time waits for the thread. */
	mutex_lock(&device->hotplug_work.lock);

	/* Asks the thread, then waits for it to act or to stop. */
	irq = spin_lock_irqsave(&device->state_lock);

	error = 0;
	if (device->stopping || !device->thread_running) {
		error = ENODEV;
	} else {
		start = device->hotplug_work.finished;
		device->hotplug_work.requested = true;
		device->hotplug_work.asked_level = asked_level;
		waitq_wake_all(&device->state_waitq);
		while (device->hotplug_work.finished == start && !device->stopping) {
			sequence = waitq_sequence(&device->state_waitq);
			(void)waitq_sleep(&device->state_waitq, &device->state_lock, sequence, 0U, 0U);
		}
		error = ENODEV;
		if (device->hotplug_work.finished != start)
			error = device->hotplug_work.result;
	}

	spin_unlock_irqrestore(&device->state_lock, irq);

	mutex_unlock(&device->hotplug_work.lock);

	/* Reports an action that was refused or failed. */
	if (error != 0)
		return error;

	/* Succeeded: the thread acted. */
	return 0;
}

/*
 * Serves a change of the monitor on the bring-up thread, which holds the
 * device's state lock when it calls this and gets it back held; the lock
 * is let go while the action runs.  Returns the irq word of the held lock.
 */
unsigned long
amdrdna_hotplug_serve(
	struct amdrdna_device *device,
	unsigned long irq)
{
	unsigned asked_level;
	bool line;
	int error;

	/*
	 * Takes the requests and the level: the short pulses' mark goes with
	 * them (a long pulse's action reads the receiver again, which covers
	 * what a short one asks), and a short pulse alone has its own action.
	 */
	line = device->hotplug_work.requested;
	asked_level = device->hotplug_work.asked_level;
	device->hotplug_work.requested = false;
	device->hotplug_work.asked_level = HOTPLUG_LINE;
	if (!line) {
		device->hotplug_work.short_pending = false;
		device->hotplug_work.short_served++;
		asked_level = HOTPLUG_SHORT;
	} else {
		device->hotplug_work.short_pending = false;
	}

	spin_unlock_irqrestore(&device->state_lock, irq);

	/* Acts without the lock: it sleeps and runs the video BIOS. */
	error = hotplug_run(device, asked_level);

	/* Publishes the result and wakes a waiting caller (a short pulse has none). */
	irq = spin_lock_irqsave(&device->state_lock);

	if (line) {
		device->hotplug_work.result = error;
		device->hotplug_work.finished++;
		waitq_wake_all(&device->state_waitq);
	}

	/* Succeeded: the lock is held again. */
	return irq;
}

/*
 * Acts on a level: the line's own after it settled, or the one asked for;
 * under the node's present and display locks (when the GPU device has a
 * display) and the display's mode lock.  Returns 0 or the action's error.
 */
static int
hotplug_run(
	struct amdrdna_device *device,
	unsigned asked_level)
{
	struct amdrdna_node *node;
	unsigned long irq;
	bool monitor_in;
	bool present;
	int moved;
	int error;

	/* The line settles, then its level; a request names its own; a short pulse is acted on as it is. */
	if (asked_level == HOTPLUG_LINE) {
		kern_usleep_range(HOTPLUG_SETTLE_US, HOTPLUG_SETTLE_US + HOTPLUG_STEP_US);
		monitor_in = amdrdna_display_sense(device);
	} else if (asked_level == HOTPLUG_SHORT) {
		monitor_in = true;
	} else {
		monitor_in = false;
		if (asked_level == HOTPLUG_THERE)
			monitor_in = true;
	}

	/* The node's locks when the GPU device has a display: no presentation runs meanwhile. */
	node = device->node;
	if (node != NULL && node->display == 0)
		node = NULL;
	if (node != NULL) {
		mutex_lock(&node->present_lock);
		mutex_lock(&node->display_lock);
	}

	/* A stopped display is left alone. */
	error = 0;
	if (node == NULL || node->stopped == 0) {
		mutex_lock(&device->display.mode_lock);

		if (asked_level == HOTPLUG_SHORT) {
			error = hotplug_short(device);
		} else if (monitor_in) {
			error = hotplug_there(device);
		} else {
			error = hotplug_gone(device);
		}

		/* The output's monitor is not there: another connector's monitor may take the output. */
		irq = spin_lock_irqsave(&device->display.lock);
		present = device->display.connected;
		spin_unlock_irqrestore(&device->display.lock, irq);
		if (!present) {
			moved = hotplug_move(device);
			if (error == 0)
				error = moved;
		}

		mutex_unlock(&device->display.mode_lock);
	}

	if (node != NULL) {
		mutex_unlock(&node->display_lock);
		mutex_unlock(&node->present_lock);
	}

	/* Reports an action that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the output follows the monitor. */
	return 0;
}

/*
 * Moves the output to another connector's monitor, when the output's own
 * monitor is gone and another path of the board has one (its hot-plug
 * line's level).  The paths are tried in the board's order: the transmitter
 * is initialised by the video BIOS, the sink (EDID and, for DisplayPort,
 * the receiver) is read (again after 500 ms when it does not, the way an
 * HDMI sink's hot-plug settles) and only a sink that read and has a mode
 * to show takes the output; a path that does not read is left out of this
 * try.  The caller holds the node's display lock (when there is one) and
 * the display's mode lock.  The output stays dark where it was when no
 * path read.
 *
 * Returns 0 (the output moved, or there was nowhere to move to); ENOENT
 * when no other output could be read; or the error of the mode set.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (dcn10_link_encoder_hw_init: the transmitter initialised before its
 * link is used) and
 * drivers/gpu/drm/amd/display/dc/link/link_detection.c
 * (detect_link_and_local_sink: a sink is read before the link takes it).
 */
static int
hotplug_move(
	struct amdrdna_device *device)
{
	struct amdrdna_output_place place;
	struct amdrdna_timing preferred;
	struct amdrdna_display *display;
	const struct amdrdna_output_path *path;
	unsigned long irq;
	uint32_t connected;
	uint32_t tried;
	unsigned target;
	unsigned old_back;
	unsigned old_kind;
	unsigned old_line;
	unsigned front;
	unsigned tries;
	bool present;
	bool empty;
	bool dark_done;
	int read;
	int error;

	/* The output's monitor and the others' lines, as the interrupts left them. */
	display = &device->display;
	irq = spin_lock_irqsave(&display->lock);
	present = display->connected;
	connected = display->others_connected;
	spin_unlock_irqrestore(&display->lock, irq);

	/* Nowhere to move to: nothing is said. */
	tried = 0U;
	target = amdrdna_output_move_target(display->paths, display->path_count, device->gop.output, present, connected, tried);
	if (target == AMDRDNA_OUTPUT_STAY)
		return 0;

	/* Tries the paths with a monitor in the board's order. */
	dark_done = false;
	for (tries = 0U; tries < display->path_count && target != AMDRDNA_OUTPUT_STAY; tries++) {
		path = &display->paths[target];
		place.transmitter = path->connector.transmitter;
		place.kind = amdrdna_output_kind_of(path->connector.kind, true);
		place.hotplug = path->hotplug;
		place.tmds_by_edid = true;

		/* The old output dark (once), then the transmitter of the path initialised as a driver does for every output at start. */
		if (!dark_done) {
			dark_done = true;
			if (!display->output_dark) {
				error = amdrdna_mode_output(device, false);
				if (error != 0)
					amdrdna_mark("A13 move note: the output's off failed (%d)", error);
			}
		}
		error = amdrdna_mode_transmitter_init(device, path->connector.transmitter, path->connector.connector_object, path->hotplug);
		if (error != 0)
			amdrdna_mark("A13 move note: transmitter %c did not initialise (%d)", (int)('A' + path->connector.transmitter), error);

		/* Reads the sink; once more after the line settled. */
		read = hotplug_move_read(device, &place);
		if (read != 0) {
			kern_usleep_range(HOTPLUG_MOVE_RETRY_US, HOTPLUG_MOVE_RETRY_US + HOTPLUG_STEP_US);
			read = hotplug_move_read(device, &place);
		}
		if (read != 0) {
			empty = (device->sink_next.kind == AMDRDNA_OUTPUT_DP && device->sink_next.dp.branch && device->sink_next.dp.sink_count == 0U);
			if (empty && read == ENOENT) {
				amdrdna_mark("A13 move note: no display behind the converter on transmitter %c", (int)('A' + path->connector.transmitter));
			} else {
				amdrdna_mark("A13 move note: transmitter %c did not read (%d); trying the next path", (int)('A' + path->connector.transmitter), read);
			}
			tried |= 1U << target;
			target = amdrdna_output_move_target(display->paths, display->path_count, device->gop.output, present, connected, tried);
			continue;
		}

		/* A monitor that shows none of its modes here does not take the output. */
		if (!amdrdna_sink_preferred(&device->sink_next, &preferred)) {
			amdrdna_mark("A13 move note: the monitor on transmitter %c shows none of its modes here", (int)('A' + path->connector.transmitter));
			tried |= 1U << target;
			target = amdrdna_output_move_target(display->paths, display->path_count, device->gop.output, present, connected, tried);
			continue;
		}

		/* The sink read and has a mode: the output moves. */
		old_back = device->gop.output;
		old_kind = device->gop.output_kind;
		old_line = device->gop.output_hotplug;
		front = device->gop.output_front;
		amdrdna_note("A13 move: transmitter %c (%s) -> %c (%s), hot-plug line %u -> %u",
		    (int)('A' + old_back),
		    hotplug_kind_name(old_kind),
		    (int)('A' + place.transmitter),
		    hotplug_kind_name(device->sink_next.kind),
		    old_line,
		    place.hotplug);

		/* The output's place, the sink and the link (nothing is trained on the new one yet). */
		device->gop.output = place.transmitter;
		device->gop.output_kind = device->sink_next.kind;
		device->gop.output_hotplug = place.hotplug;
		device->sink_next.ready = true;
		device->sink = device->sink_next;
		display->link.good = false;
		display->link.from_firmware = false;
		display->moved = true;

		/* The hot-plug line the interrupts follow now. */
		irq = spin_lock_irqsave(&display->lock);
		display->hotplug = place.hotplug;
		display->has_hotplug = true;
		display->short_on = (device->gop.output_kind == AMDRDNA_OUTPUT_DP);
		display->connected = true;
		spin_unlock_irqrestore(&display->lock, irq);
		amdrdna_display_watch(device);

		/* The front end joins the new back end. */
		amdrdna_mode_move_encoder(device, front, old_back, device->gop.output, device->gop.output_kind);

		/* The new monitor's preferred mode; the compositor learns of the new monitor whatever the set did. */
		error = amdrdna_mode_set(device, &preferred, 0U);
		amdrdna_display_topology_move(device);
		if (error != 0) {
			amdrdna_mark("A13 move fail: the mode %ux%u was not set (%d)", preferred.width, preferred.height, error);
			return error;
		}

		/* Succeeded: the output shows the monitor of the other connector. */
		amdrdna_note("A13 move ok %ux%u@%u.%03u",
		    preferred.width,
		    preferred.height,
		    (unsigned)(preferred.refresh_millihz / 1000U),
		    (unsigned)(preferred.refresh_millihz % 1000U));
		return 0;
	}

	/* No other output could be read: the output stays dark where it was. */
	amdrdna_mark("A13 move fail: no other output could be read");
	return ENOENT;
}

/*
 * Reads the sink on a path the output may move to: 0 when it read, and a
 * DisplayPort converter has a display behind it; else the error (ENOENT
 * for a converter with none).
 */
static int
hotplug_move_read(
	struct amdrdna_device *device,
	const struct amdrdna_output_place *place)
{
	struct amdrdna_sink *next;
	int read;

	/* The sink, into the thread's own record. */
	next = &device->sink_next;
	read = amdrdna_sink_read_at(device, place, next);
	if (read != 0)
		return read;

	/* A converter with no display behind it has nothing to show. */
	if (next->kind == AMDRDNA_OUTPUT_DP && next->dp.branch && next->dp.sink_count == 0U)
		return ENOENT;

	/* Succeeded: a sink to show. */
	return 0;
}

/* Names a signal for the log. */
static const char *
hotplug_kind_name(
	unsigned kind)
{
	/* The signals the driver drives. */
	switch (kind) {
	case AMDRDNA_OUTPUT_DP:
		return "DP";
	case AMDRDNA_OUTPUT_HDMI:
		return "HDMI";
	case AMDRDNA_OUTPUT_DVI:
		return "DVI";
	default:
		break;
	}

	/* Another one. */
	return "other";
}

/*
 * Turns the output off for a monitor that went away (once: an output
 * already dark is left).  The caller holds the display's mode lock.
 */
static int
hotplug_gone(
	struct amdrdna_device *device)
{
	int error;

	/* Already dark. */
	if (device->display.output_dark) {
		amdrdna_note("A13 unplug: the output is already off");
		return 0;
	}

	/* The picture blanked and the transmitter off. */
	error = amdrdna_mode_output(device, false);
	if (error != 0) {
		amdrdna_mark("A13 unplug: the output's off failed (%d)", error);
		return error;
	}

	/* Says so. */
	amdrdna_note("A13 unplug: the output is off, the timing generator runs on");

	/* Succeeded: the output is dark. */
	return 0;
}

/*
 * Reads the monitor that came and lights the output again: in the mode
 * shown when it is the same monitor (the same EDID), one that shows that
 * mode, or one whose EDID did not read; else in the mode the new monitor
 * prefers, with the topology moved on.  The caller holds the node's
 * display lock (when there is one) and the display's mode lock.
 */
static int
hotplug_there(
	struct amdrdna_device *device)
{
	struct amdrdna_sink *next;
	struct amdrdna_timing now;
	struct amdrdna_timing preferred;
	bool same_mode;
	bool edid_changed;
	bool found;
	int compared;
	int read;
	int error;

	/* The mode shown. */
	error = amdrdna_mode_current(device, &now);
	if (error != 0)
		return error;

	/* The monitor's EDID again, into the thread's own record. */
	next = &device->sink_next;
	read = amdrdna_sink_read(device, next);

	/* A DisplayPort receiver that does not answer: a passive adapter, or a cable with nothing at its end. */
	if (device->gop.output_kind == AMDRDNA_OUTPUT_DP && (read == ENXIO || read == ETIMEDOUT)) {
		amdrdna_mark("A13 plug: no DisplayPort receiver answers (%d); a passive adapter needs a restart", read);
		return ENXIO;
	}

	/* Keeps the mode shown for the same monitor, one that shows it, or one that did not answer. */
	same_mode = true;
	edid_changed = false;
	if (read == 0) {
		compared = -1;
		if (next->edid_length == device->sink.edid_length)
			compared = kern_memcmp(next->edid_bytes, device->sink.edid_bytes, next->edid_length);
		if (compared != 0) {
			edid_changed = true;
			same_mode = amdrdna_sink_carries(next, &now);
		}

		/* The new record replaces the published one (the readers hold the node's display lock). */
		next->ready = true;
		device->sink = *next;

		/* A converter with no display behind it has nothing to light: the monitor is not there. */
		if (device->sink.dp.branch && device->sink.dp.sink_count == 0U) {
			(void)amdrdna_display_connected_set(device, false);
			amdrdna_mark("A13 plug: the converter has no display behind it; the output stays off");
			return 0;
		}

		/* A DisplayPort receiver that answered counts as a monitor that is there. */
		if (device->gop.output_kind == AMDRDNA_OUTPUT_DP)
			(void)amdrdna_display_connected_set(device, true);
	}

	/* The same mode: nothing to do on an output that is lit, else the stream and the transmitter on. */
	if (same_mode) {
		if (!device->display.output_dark) {
			/* Another monitor that shows the mode: the compositor reads its mode list again. */
			if (edid_changed)
				amdrdna_display_topology_move(device);
			amdrdna_note("A13 plug: the output is lit in %ux%u (edid=%d)", now.width, now.height, read);
			return 0;
		}
		error = amdrdna_mode_output(device, true);

		/* The compositor learns of the new monitor's modes, whatever the output did. */
		if (edid_changed)
			amdrdna_display_topology_move(device);
		if (error != 0) {
			amdrdna_mark("A13 plug: the output did not come on (%d)", error);
			return error;
		}

		/* Says that the output came on again. */
		amdrdna_note("A13 plug: the output is lit again in %ux%u@%u.%03u (edid=%d %s)",
		    now.width,
		    now.height,
		    (unsigned)(now.refresh_millihz / 1000U),
		    (unsigned)(now.refresh_millihz % 1000U),
		    read,
		    device->sink.edid.vendor);
		return 0;
	}

	/* Another monitor that does not show the mode: its preferred one, if it shows any. */
	found = amdrdna_sink_preferred(&device->sink, &preferred);
	if (!found) {
		amdrdna_mark("A13 plug: the new monitor shows none of its modes here; the output stays off");
		return ERANGE;
	}

	/* Sets the new monitor's preferred mode. */
	error = amdrdna_mode_set(device, &preferred, 0U);

	/* The compositor learns of the new mode by the topology, whatever the set did. */
	amdrdna_display_topology_move(device);
	if (error != 0) {
		amdrdna_mark("A13 plug: the new monitor's mode %ux%u was not set (%d)", preferred.width, preferred.height, error);
		return error;
	}

	/* Says which monitor is shown now. */
	amdrdna_note("A13 plug: another monitor, now %ux%u@%u.%03u",
	    preferred.width,
	    preferred.height,
	    (unsigned)(preferred.refresh_millihz / 1000U),
	    (unsigned)(preferred.refresh_millihz % 1000U));

	/* Succeeded: the output shows the new monitor's mode. */
	return 0;
}

/*
 * Acts on a DisplayPort receiver's short pulse: reads its request and
 * lane status (DPCD 0x200 to 0x205) and gives the request's bits back.  The
 * display behind a branch device that went away turns the output off and
 * one that came back is read and lit as a plug is; a link that lost its
 * lock or alignment is trained again, once (a failure waits for the
 * receiver's next request).  The caller holds the node's display lock
 * (when there is one) and the display's mode lock.
 *
 * Returns 0 (what the receiver asked is dealt with or said); or the error
 * of the step that failed.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/protocols/link_dp_irq_handler.c
 * (dc_link_handle_hpd_rx_irq, dp_should_allow_hpd_rx_irq,
 * dc_link_dp_handle_link_loss).
 */
static int
hotplug_short(
	struct amdrdna_device *device)
{
	struct amdrdna_dp_pipe port;
	struct amdrdna_dp_irq irq;
	struct amdrdna_display *display;
	struct amdrdna_dp_link *link;
	const char *verdict;
	bool branch;
	bool level;
	bool lanes_good;
	uint8_t action;
	uint8_t was;
	int check_error;
	int retrain_error;
	int error;

	/* Only a DisplayPort output that is lit or waits to be. */
	display = &device->display;
	link = &display->link;
	if (device->gop.output_kind != AMDRDNA_OUTPUT_DP)
		return 0;
	error = amdrdna_dp_pipe_of(device, &port);
	if (error != 0)
		return error;

	/* The line's level: a short pulse of a line that is down is not a receiver's request. */
	level = amdrdna_display_sense(device);
	if (!level)
		return 0;

	/* The request, its bits given back. */
	error = amdrdna_dp_irq_read(device, &port, &irq);
	if (error != 0) {
		amdrdna_mark("dp irq: the receiver does not answer (%d)", error);
		return 0;
	}

	/* The display behind a branch device is counted by the receiver, apart from the line. */
	branch = device->sink.dp.branch;
	was = device->sink.dp.sink_count;
	lanes_good = amdrdna_dp_lanes_good(irq.status, link->lanes, true);
	action = amdrdna_dp_irq_action(branch, was, irq.sink_count, irq.status[2], lanes_good, display->output_dark);
	error = 0;

	/* The display went away: the output off, the monitor not there. */
	if ((action & AMDRDNA_DP_IRQ_GONE) != 0U) {
		verdict = "gone";
		device->sink.dp.sink_count = 0U;
		if (!display->output_dark)
			error = amdrdna_mode_output(device, false);
		(void)amdrdna_display_connected_set(device, false);
	} else if (action == AMDRDNA_DP_IRQ_KEEP) {
		verdict = "keep";
	} else {
		/* A display came or changed: read and lit as a plug is. */
		verdict = "retrain";
		if ((action & AMDRDNA_DP_IRQ_READ) != 0U) {
			verdict = "there";
			error = hotplug_there(device);
			(void)amdrdna_display_connected_set(device, true);

			/* The read may have lit the output, which trained the link: asks the receiver again. */
			if ((action & AMDRDNA_DP_IRQ_RETRAIN) != 0U) {
				verdict = "there+retrain";
				check_error = amdrdna_dp_link_check(device, &port, link);
				if (error == 0)
					error = check_error;
				if (link->good)
					action &= ~AMDRDNA_DP_IRQ_RETRAIN;
			}
		}

		/* The lit link lost its lock: trained again, whatever the read did. */
		if ((action & AMDRDNA_DP_IRQ_RETRAIN) != 0U && !display->output_dark) {
			retrain_error = hotplug_retrain(device);
			if (error == 0)
				error = retrain_error;
		}
	}

	/* Says what was asked and what was done. */
	amdrdna_mark_if(error != 0,
	    "dp irq sink_count=%u vector=0x%02x%s status=%02x %02x %02x -> %s (%d)",
	    (unsigned)irq.sink_count,
	    (unsigned)irq.vector,
	    ((irq.vector & HOTPLUG_VECTOR_TEST) != 0U) ? " test-request" : "",
	    (unsigned)irq.status[0],
	    (unsigned)irq.status[1],
	    (unsigned)irq.status[2],
	    verdict,
	    error);

	/* Reports a step that failed; the receiver's next request tries again. */
	if (error != 0)
		return error;

	/* Succeeded: the request is dealt with. */
	return 0;
}

/*
 * Trains a link the receiver reported out of lock again: the output turned
 * off and on in the mode shown.  Counts the trainings it caused.
 */
static int
hotplug_retrain(
	struct amdrdna_device *device)
{
	struct amdrdna_dp_link *link;
	uint32_t before;
	int error;

	/* The link the display keeps, and how often it was trained. */
	link = &device->display.link;
	before = link->trainings;

	/* The output off, then on again: the link trained and the stream started. */
	error = amdrdna_mode_output(device, false);
	if (error == 0)
		error = amdrdna_mode_output(device, true);

	/* The trainings the retrain made. */
	link->retrains += link->trainings - before;

	/* Reports a retrain that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the link trained again. */
	return 0;
}

/* Waits for frames of the console's timing generator (at most 50 ms each); reports how many passed. */
static uint32_t
hotplug_frames(
	struct amdrdna_device *device,
	unsigned frames)
{
	uint32_t first;
	uint32_t now;
	uint32_t passed;
	unsigned waited;

	/* The frame counter until it moved on that far (a 24-bit counter). */
	first = amdrdna_display_frame_count(device);
	passed = 0U;
	for (waited = 0U; waited < HOTPLUG_FRAME_WAIT_US * frames; waited += HOTPLUG_STEP_US) {
		now = amdrdna_display_frame_count(device);
		passed = (now - first) & 0x00ffffffU;
		if (passed >= frames)
			break;
		kern_usleep_range(HOTPLUG_STEP_US, HOTPLUG_STEP_US * 2U);
	}

	/* Succeeded: the frames that passed. */
	return passed;
}
