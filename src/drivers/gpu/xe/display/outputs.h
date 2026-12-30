/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The external outputs of an xe node (outputs.c).
 *
 * The node's first display is the built-in panel the firmware lit
 * (bootfb.c and native.c).  Every external port the VBT names (ports.h)
 * is one more display, listed whether or not a monitor is connected:
 * display 2 is the first port, display 3 the second, and so on.  A
 * thread looks at the ports' hotplug live status twice a second; a port
 * whose connection changed is probed (connector.h) and its display gets
 * a new generation, and the device's display event sequence moves.
 *
 * The driver never lights an external output by itself.  A claim of one
 * writes no hardware; the lease holder's first frame lights it on pipe B
 * (pipe.h) beside the panel on pipe A, its release, the session's end,
 * an unplug or the device's stop turn it dark again.  One external
 * output is lit at a time: while one is claimed, the others are limited.
 *
 * A shared frame the plane can read where it lies is flipped to directly
 * (linear, or Tile4 through a display page table), as on the panel; any
 * other frame is copied by the CPU into the one of two buffers the plane
 * does not show.  Either flip takes effect at the next vertical blank.  A
 * frame of another listed mode changes the mode first.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_OUTPUTS_H
#define DRIVERS_GPU_XE_DISPLAY_OUTPUTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "connector.h"
#include "dp-aux.h"
#include "cx0.h"
#include "dp.h"
#include "native.h"
#include "pipe.h"
#include "ports.h"
#include "tc.h"
#include "../xe.h"

#include <kern/lock.h>
#include <kern/waitq.h>

struct drv_gpu_device;
struct gpu_display_claim;
struct gpu_display_edid;
struct gpu_display_info;
struct gpu_display_mode;
struct gpu_display_power;
struct gpu_display_present;
struct gpu_display_refresh;
struct gpu_display_release;
struct gpu_display_wait;
struct gpu_scanout_constraints;
struct xe_frame_layout;
struct xe_user_object;

/* The display ID of the first external output; the panel is display 1. */
#define XE_OUTPUTS_FIRST_ID		2U

/*
 * The steps of lighting an external output, one bit each, so the turning
 * off undoes exactly the steps that were done: the frames' buffers, the
 * DC states held off, the Type-C port connected, the power demand raised,
 * the display buffer split, pipe B's power well, the AUX channel's power,
 * the PHY's PLL, the transcoder clock, the DDI buffer, the DisplayPort
 * sink woken (it is put to sleep again), the AVI InfoFrame, the
 * transcoder, the plane, and the sink's scrambling over SCDC.  The first
 * step of all is the output's user of the device's runtime power
 * management (rpm.h): a lit output keeps the device awake.
 */
#define XE_LIT_FRAMES			0x0001U
#define XE_LIT_DC_OFF			0x0002U
#define XE_LIT_TC			0x0004U
#define XE_LIT_PMDEMAND			0x0008U
#define XE_LIT_DBUF			0x0010U
#define XE_LIT_POWER			0x0020U
#define XE_LIT_AUX			0x0040U
#define XE_LIT_PHY			0x0080U
#define XE_LIT_CLOCK			0x0100U
#define XE_LIT_BUFFER			0x0200U
#define XE_LIT_SINK			0x0400U
#define XE_LIT_AVI			0x0800U
#define XE_LIT_PIPE			0x1000U
#define XE_LIT_PLANE			0x2000U
#define XE_LIT_SCDC			0x4000U
#define XE_LIT_USER			0x8000U

struct xe_outputs;

/*
 * One external output: a port the VBT names, what the latest probe found
 * on it, and its lease.
 *
 * Made with the outputs and kept until the device stops.  Everything in
 * it changes only under the outputs' mutex.
 */
struct xe_output {
	/* The outputs it belongs to, its port and the port's index. */
	struct xe_outputs *outputs;
	const struct xe_port *port;
	unsigned index;

	/* Its display ID (XE_OUTPUTS_FIRST_ID + index) and the generation of its topology, from 1. */
	uint32_t display_id;
	uint64_t generation;

	/*
	 * What the port shows: the debounced live status (XE_LIVE_*), whether
	 * the probe found a sink with modes, the polls left to probe a port
	 * that is live but answered nothing, the lightings that failed one
	 * after another, and whether they limit the output until its
	 * generation moves.
	 */
	unsigned live;
	unsigned connected;
	unsigned retries;
	unsigned failures;
	unsigned limited;

	/* The sink the probe found (its EDID and modes). */
	struct xe_connector connector;

	/* The Type-C port's ownership and the AUX channel, when the port has them, and its PHY while lit. */
	unsigned has_tc;
	struct xe_tc tc;
	unsigned has_aux;
	struct xe_aux aux;
	struct xe_cx0 phy;

	/*
	 * The lease: its holder (NULL while free), its value, the number of
	 * the output's newest presentation (0 before the first of the boot; a
	 * claim does not reset it), the number before the lease's first
	 * presentation, and the tick that presentation was armed or seen
	 * latched at.
	 */
	void *owner;
	uint64_t lease;
	uint64_t sequence;
	uint64_t lease_start;
	uint64_t present_tick;
};

/*
 * The external outputs of one device and the one of them that is lit.
 *
 * Made by drv_xe_outputs_init() once the native display is ready and
 * kept until the device stops.  The mutex serializes the probes, the
 * leases and everything lit; the lease lock also guards the leases'
 * holders and values, for a look that must not wait for a lighting or a
 * latch; the sequence lock alone guards the event
 * sequence, which the events operation reads in any context; the
 * publish mutex guards the GPU framework's handle across a publication;
 * the thread lock guards the thread's stop.
 */
struct xe_outputs {
	/* The device and its display engine (the native display's). */
	struct xe_device *device;
	struct xe_de *de;

	/* The ports the VBT names, their debounce, the PICA every Type-C port shares, and one output each. */
	struct xe_ports ports;
	struct xe_ports_debounce debounce;
	struct xe_pica pica;
	struct xe_output output[XE_PORTS_MAX];

	/* Serializes the probes, the leases and the lit output. */
	struct mutex lock;

	/*
	 * Guards the leases' holders and values for drv_xe_outputs_holds(),
	 * which the panel's requests ask without waiting for the mutex; they
	 * change under both.
	 */
	struct spinlock lease_lock;

	/* The device's display event sequence, from 1, never wrapping. */
	struct spinlock sequence_lock;
	uint64_t sequence;

	/* The GPU framework's handle of the node, NULL before publication and after withdrawal. */
	struct mutex publish_lock;
	struct drv_gpu_device *gpu;

	/* The hotplug thread: asked to stop, and running until it has left. */
	struct spinlock thread_lock;
	struct wait_queue thread_queue;
	unsigned stop;
	unsigned running;

	/*
	 * The hotplug thread's park (under the thread lock): park asks it to
	 * stop at the head of its loop, before it polls; parked is nonzero
	 * while it sleeps there, until park is 0 or stop.
	 */
	unsigned park;
	unsigned parked;

	/*
	 * Nonzero (under the thread lock) while the park is the runtime
	 * sleep's: the parked thread then looks at the ports once every
	 * XE_OUTPUTS_RUNTIME_POLL_MS, waking the device for it, and runtime_due
	 * is when (a tick of clock_ticks(); 0 before the park began its first
	 * wait).
	 */
	unsigned runtime;
	uint64_t runtime_due;

	/* Nonzero when the sleep turned a lit output off (under the mutex); the wake moves the sequence on for it. */
	unsigned sleep_lit;

	/*
	 * The CD clock (kHz) the modes are limited by, twice it the highest
	 * pixel clock: drv_xe_native_cdclk_floor(), read once at the start.
	 * The clock may run above it while the overlay needs it, never below.
	 */
	uint32_t cdclk_floor_khz;

	/*
	 * The lit output (NULL while all are dark), the steps done
	 * (XE_LIT_*), its mode (the connector's index and timing), the
	 * DisplayPort link, the PHY's PLL and the lanes' training settings.
	 */
	struct xe_output *lit;
	unsigned steps;
	uint32_t mode_index;
	struct gpu_display_timing timing;
	struct xe_dp_link link;
	struct xe_cx0_pll pll;
	uint8_t lane_set[XE_DP_LANES_MAX];

	/* The power demand words before the raise, and what the display buffer's split did. */
	uint32_t pmdemand_saved[2];
	struct xe_dbuf_split split;

	/*
	 * Nonzero while the lit output's first plane has watermarks for linear
	 * rows alone: those for either layout (XE_PLANES_EITHER) did not fit
	 * its part of the display buffer at its lighting or its latest mode
	 * change.  0 while all are dark.  Written under the mutex;
	 * drv_xe_outputs_tile4_scanout() reads it without a lock.
	 */
	unsigned linear_only;

	/*
	 * The two buffers the plane flips between, their stride, the one it
	 * does not show, the byte order of the frame last copied (R in the
	 * low byte when nonzero), the surface last armed and whether its
	 * latch was seen.
	 */
	struct xe_object buffers[2];
	uint32_t buffer_stride;
	unsigned back;
	int rgbx;
	uint32_t armed_surface;
	unsigned armed_latched;

	/* The shared frames pipe B's plane scans out where they lie, and the way the last frame went (1 direct, 2 copied). */
	struct xe_direct direct;
	unsigned way;

	/* Pipe B's refresh boundaries counted to 64 bits, and the frame counter last read. */
	uint64_t refresh_count;
	uint32_t frame_last;
};

/*
 * ==== The device (bootfb.c, node.c and the thread call these) ====
 */

/*
 * Lists the external outputs from the VBT and starts the hotplug thread,
 * once the native display is ready.  Returns 0 (possibly with no output),
 * ENOTSUP without the native display, ENOMEM, or the thread's error.
 */
int
drv_xe_outputs_init(
	struct xe_device *device);

/* Stops the thread, turns the lit output dark and forgets the outputs. */
void
drv_xe_outputs_fini(
	struct xe_device *device);

/* Tells the outputs the GPU framework's handle of the node (NULL before it is withdrawn). */
void
drv_xe_outputs_publish(
	struct xe_device *device,
	struct drv_gpu_device *gpu);

/* Reports how many external outputs the node lists (0 without them). */
unsigned
drv_xe_outputs_count(
	const struct xe_device *device);

/*
 * Reports whether pipe B's first plane scans a Tile4 frame out where it
 * lies on watermarks made for it.  Every lighting of an external output
 * and every mode change computes the first plane's words for either
 * layout first (drv_xe_planes_wm() with XE_PLANES_EITHER: field by field
 * the larger of linear rows' and Tile4's, for the mode's active width and
 * pixel rate); words that do not fit the plane's part of the display
 * buffer (slices 2 and 3: level 0 not held, or the SAGV level not held
 * while the pipe has a SAGV block time) leave the plane on words for
 * linear rows alone, log one line and set linear_only.  So the answer is
 * false while the lit output's plane has words for linear rows alone, and
 * true otherwise: while an output is lit on words for either layout, and
 * while all are dark (it then says what the next lighting tries; a mode
 * whose words do not fit makes it false from that lighting until the
 * output goes dark or changes to a mode whose words fit).  Without
 * outputs (no native display, or no port the VBT names) true: no external
 * plane limits the layouts, and drv_xe_native_tile4_scanout() answers for
 * the panel.
 *
 * Touches no register, takes no lock and does not sleep; any context.
 * It is a plain read of linear_only, written under the outputs' mutex, so
 * an answer may be one lighting old.  While the device sleeps (a system
 * sleep turns the lit output dark; the runtime sleep, in D3hot with its
 * runtime PM state SUSPENDED, has every output dark) the kept word is
 * read: nothing is woken and no runtime PM reference is taken for it.  The
 * caller keeps the device, as for drv_xe_outputs_count().
 */
bool
drv_xe_outputs_tile4_scanout(
	struct xe_device *device);

/* Reports the device's display event sequence (1 without outputs); any context. */
uint64_t
drv_xe_outputs_sequence(
	struct xe_device *device);

/*
 * Moves the device's display event sequence on for a change of the
 * panel's display (its extent or generation) and tells the GPU framework,
 * as a change of an output does.  Called without the outputs' locks.
 * Without outputs the sequence stays 1 and nothing is told.
 */
void
drv_xe_outputs_panel_changed(
	struct xe_device *device);

/* Reports nonzero when a session holds a lease of an external output with that value. */
int
drv_xe_outputs_holds(
	struct xe_device *device,
	void *session,
	uint64_t lease);

/* Ends every lease of the external outputs a closing session still holds. */
void
drv_xe_outputs_session_close(
	struct xe_device *device,
	void *session);

/*
 * Looks at every port's live status once and takes the changes in: a
 * port that came or went is probed, its generation moves, and the event
 * sequence moves with the GPU framework told.  The thread calls it every
 * XE_OUTPUTS_POLL_MS.
 */
void
drv_xe_outputs_poll(
	struct xe_outputs *outputs);

/*
 * ==== The display operations of the external outputs (bootfb.c) ====
 */

/* Describes external output index (0 for display 2).  Returns 0, or EINVAL past the last. */
int
drv_xe_outputs_query(
	struct xe_device *device,
	uint32_t index,
	struct gpu_display_info *request);

/* Enumerates or checks a mode of an external output.  Returns 0, ENOENT, ESTALE or EINVAL. */
int
drv_xe_outputs_mode(
	struct xe_device *device,
	struct gpu_display_mode *request);

/* Copies an external output's EDID as its generation keeps it.  Returns 0, ENOENT or ESTALE. */
int
drv_xe_outputs_edid(
	struct xe_device *device,
	struct gpu_display_edid *request);

/*
 * Gives a session the lease of an external output, with the value the
 * caller chose (unique in the device); no hardware is written.  Returns
 * 0, ENOENT, ESTALE, EINVAL for a plane other than 0, ENXIO without a
 * sink, EBUSY while leased, or ENOSPC while another is claimed or the
 * output is limited.
 */
int
drv_xe_outputs_claim(
	struct xe_device *device,
	void *session,
	struct gpu_display_claim *request,
	uint64_t lease);

/* Ends a lease of an external output; a lit output goes dark.  Returns 0, or EINVAL. */
int
drv_xe_outputs_release(
	struct xe_device *device,
	void *session,
	const struct gpu_display_release *request);

/*
 * Shows a frame on the leased external output: its first frame lights
 * it, a frame of another listed mode changes the mode; a shared frame is
 * flipped to where it lies when the plane can read it there, any other is
 * copied and flipped to.  Returns 0 with the sequence once the flip is
 * armed, EINVAL, ESTALE, ENXIO without a sink, EBUSY while another
 * output is still lit, or EIO when the output cannot be lit or a flip
 * does not latch.
 */
int
drv_xe_outputs_present(
	struct xe_device *device,
	void *session,
	struct xe_user_object *frame,
	struct gpu_display_present *request);

/* Waits until the newest flip of the leased external output latched.  Returns 0, EINVAL, EAGAIN, ETIMEDOUT or ENXIO. */
int
drv_xe_outputs_wait(
	struct xe_device *device,
	void *session,
	struct gpu_display_wait *request);

/* Refuses a power change of an external output, which has no power control.  Returns ENOENT, ESTALE or EOPNOTSUPP. */
int
drv_xe_outputs_power(
	struct xe_device *device,
	void *session,
	const struct gpu_display_power *request);

/* Reports the refresh boundaries of a lit external output.  Returns 0, ENOENT, ESTALE or ETIMEDOUT. */
int
drv_xe_outputs_refresh(
	struct xe_device *device,
	struct gpu_display_refresh *request);

/* Answers the scanout constraints of an external output: shared or copied frames.  Returns 0, ENOENT or ESTALE. */
int
drv_xe_outputs_constraints(
	struct xe_device *device,
	struct gpu_scanout_constraints *request);

/*
 * ==== The sleep and the runtime sleep ====
 */

/*
 * Holds and lets go the outputs' mutex for the native display (its cold
 * power off and on, and its wake's core state written back), which takes
 * it under the lease mutex.  Without outputs both do nothing.  May sleep.
 */
void
drv_xe_outputs_lock(
	struct xe_device *device);
void
drv_xe_outputs_unlock(
	struct xe_device *device);

/*
 * Rests the external outputs for a system sleep: under the mutex the
 * outputs are marked held (XE_HOLD_OUTPUTS) and the mutex let go; the
 * hotplug thread is parked (park set, the thread woken, parked waited for
 * without the mutex); then under the mutex the lit output is turned off
 * as a release turns it off (its direct frames and copies given back, the
 * XE_DC_LIT holder put) and sleep_lit set when one was.  Leases and their
 * buffers stay; no surface is kept.  While held, a presentation lights
 * nothing and succeeds (the sequence moves), a wait succeeds, a refresh
 * has no boundary and a poll does nothing.  Without outputs nothing is
 * done.  May sleep.
 */
void
drv_xe_outputs_sleep(
	struct xe_device *device);

/*
 * Wakes the external outputs after a system sleep (after the native
 * display's wake): under the mutex the ports' hotplug detection is
 * enabled, the hold is cleared and, when sleep_lit was set, it is cleared
 * and the sequence moved on; the mutex is let go, the GPU framework told
 * when the sequence moved, and the hotplug thread unparked (it polls at
 * the head of its loop at once).  Nothing is lit (the next presentation
 * lights).  drv_xe_outputs_poll() is not called.  Returns 0 (an int so
 * the resume's calls have one form); without outputs 0.  May sleep.
 */
int
drv_xe_outputs_wake(
	struct xe_device *device);

/*
 * Turns every lit external output off as a release does (the leases and
 * their buffers kept).  Returns 0, or the first error of a step (the rest
 * still done).  Without outputs 0.  May sleep.
 */
int
drv_xe_outputs_dark_all(
	struct xe_device *device);

/*
 * Looks at every port's live status twice, XE_OUTPUTS_POLL_MS apart, and
 * takes a change in as drv_xe_outputs_poll() does, in one call (the
 * runtime sleep's poll).  *changed is 1 when an output came or went, else
 * 0.  Returns 0, or EBUSY while the outputs are held for a system sleep.
 * May sleep.
 */
int
drv_xe_outputs_poll_once(
	struct xe_outputs *outputs,
	int *changed);

/* How often the thread of a device in the runtime sleep looks at the ports, in milliseconds. */
#define XE_OUTPUTS_RUNTIME_POLL_MS	10000U

/*
 * Parks the display for the runtime sleep: precondition, the panel is off
 * (its power off) and every external output is dark.  The hotplug thread
 * is parked (no hold is set: a presentation to an external output wakes
 * the device first), the Type-C ports are let go (drv_xe_tc_sleep()), and
 * under the outputs' mutex the power demand is lowered
 * (drv_xe_native_demand_lower()).  Without outputs only the power demand
 * is lowered.  While parked, the thread wakes the device every
 * XE_OUTPUTS_RUNTIME_POLL_MS (a get of the runtime power management), looks
 * at the ports once (drv_xe_outputs_poll_once()) and gives the device back.
 * May sleep.
 */
void
drv_xe_display_runtime_park(
	struct xe_device *device);

/*
 * Unparks the display after the runtime sleep: under the outputs' mutex
 * the power demand is raised back (drv_xe_native_demand_restore(); its
 * timeout is a line), the Type-C ports are read again (drv_xe_tc_wake()),
 * the hotplug detection enabled, and the hotplug thread unparked.  Nothing
 * is lit.  May sleep.
 */
void
drv_xe_display_runtime_unpark(
	struct xe_device *device);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Works out what the source drives on a DisplayPort port: the most
 * lanes (4, the Type-C pin assignment's when tc_lanes is not 0, the
 * VBT's) and the highest rate (HBR3, or the VBT's lower one).
 */
void
drv_xe_outputs_source(
	const struct xe_port *port,
	unsigned tc_lanes,
	struct xe_dp_source *source);

/*
 * Works out the power demand of the panel and one external output on a
 * port at a port clock in kHz: two pipes, the display buffer's slices,
 * the PHYs that are not Type-C ones and their PLLs with the CD clock's,
 * the DDI clock in MHz and its voltage.
 */
void
drv_xe_outputs_demand(
	const struct xe_port *port,
	uint32_t port_clock_khz,
	struct xe_pmdemand *demand);

/*
 * Reports an external output's flags (GPU_DISPLAY_*): connected, FIFO,
 * shared frames and mode-changing presents; limited, active and counting refresh
 * boundaries as the facts say.
 */
uint32_t
drv_xe_outputs_flags(
	unsigned connected,
	unsigned limited,
	unsigned lit);

/* Writes a port's kind and name for the output's key ("dp:TC1", "hdmi:B"). */
void
drv_xe_outputs_port_name(
	const struct xe_port *port,
	char *name,
	size_t size);

/* Advances the 64-bit refresh count by the frames the 32-bit counter moved since last, and keeps the counter in *last. */
uint64_t
drv_xe_outputs_count_advance(
	uint64_t count,
	uint32_t *last,
	uint32_t counter);

#endif /* DRIVERS_GPU_XE_DISPLAY_OUTPUTS_H */
