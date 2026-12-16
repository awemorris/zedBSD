/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display core's decisions about the text console.
 *
 * The first image a client flips to a display moves the text console off
 * the boot framebuffer.  When no client holds a display any more, the core
 * gives the console back, but only if the drivers agree that the boot
 * framebuffer is shown again as it was and nothing else uses its memory.
 * This file holds the counting and the choices of that, with no lock, no
 * log and no kernel call, so the host can run them; gpu.c holds the lock
 * around one state, makes the calls and logs.
 */

#ifndef KERN_DRIVERS_GPU_GPU_CONSOLE_H
#define KERN_DRIVERS_GPU_GPU_CONSOLE_H

#include <limits.h>
#include <stdint.h>
#include <drivers/kapi/text-display.h>
#include <drivers/kapi/platform.h>
#include <drivers/gpu/gpu-display.h>

/* The console's place (gpu_console_state.console). */
#define GPU_CONSOLE_DRAWING	0U	/* draws on the display */
#define GPU_CONSOLE_LEFT	1U	/* a flip moved it off; it may come back */
#define GPU_CONSOLE_GONE	2U	/* off for the rest of the boot */

/* The flips (drv_gpu_console_flip). */
#define GPU_CONSOLE_FLIP_LEASED		1U	/* GPU_DISPLAY_PRESENT, _PRESENT_SYNC, _COMMIT */
#define GPU_CONSOLE_FLIP_UNLEASED	2U	/* GPU_PRESENT (no lease, venus) */

/* What the walk decided (drv_gpu_console_verdict), and the reasons logged once. */
#define GPU_CONSOLE_RESTART		0U
#define GPU_CONSOLE_STAY_NO_BOOT	1U	/* no boot framebuffer was handed over */
#define GPU_CONSOLE_STAY_NO_OP		2U	/* a display device has no console_surface */
#define GPU_CONSOLE_STAY_BUSY		3U	/* a device answered EBUSY or another error, or is offline or being reset */
#define GPU_CONSOLE_STAY_NOBODY		4U	/* every device answered ENODEV */
#define GPU_CONSOLE_STAY_AMBIGUOUS	5U	/* more than one device answered 0 */
#define GPU_CONSOLE_STAY_MISMATCH	6U	/* the surface answered is not the boot framebuffer */
#define GPU_CONSOLE_STAY_TOO_MANY	7U	/* more display devices than the walk holds */
#define GPU_CONSOLE_STAY_RESTART	8U	/* the console's restart failed */
#define GPU_CONSOLE_STAY_WAIT		11U	/* a device answered EINPROGRESS: it is bringing the boot framebuffer back and will call drv_gpu_console_ready(); not logged */

/* More reasons logged once, beside the STAY_* above (drv_gpu_console_log_once). */
#define GPU_CONSOLE_LOG_UNDERFLOW	9U	/* more leases ended than were counted */
#define GPU_CONSOLE_LOG_NO_WORKER	10U	/* the thread that returns the console could not be made */

/* The most display devices one walk asks. */
#define GPU_CONSOLE_DEVICES_MAX		8U

/* What drv_gpu_console_due() answers when no return is waiting. */
#define GPU_CONSOLE_NOT_DUE		UINT64_MAX

/*
 * The display core's record of where the console stands and when it may
 * come back.
 *
 * There is one for the system.  The core's console mutex protects it,
 * except that console is also read with an acquire load on the flip fast
 * path, so every store to it is a release store.  It lives for the whole
 * boot.
 */
struct gpu_console_state {
	/* Display leases in the system, reserved claims included. */
	unsigned leases;

	/* A GPU_CONSOLE_* place. */
	unsigned console;

	/* Whether a return is due at zero_tick plus the delay. */
	unsigned pending;

	/* When the leases last fell to zero. */
	uint64_t zero_tick;

	/* The reasons logged so far, one bit each. */
	uint32_t logged;

	/* 1 once a give found fewer leases than it gave back. */
	unsigned underflow;
};

/*
 * One display device's answer to "is the boot framebuffer yours and shown
 * again as it was".
 *
 * The core fills one per device in the walk and hands the array to
 * drv_gpu_console_verdict().
 */
struct gpu_console_answer {
	/* The device's number, for the log. */
	unsigned number;

	/* 0 when the device has no console_surface. */
	unsigned has_op;

	/* The answer: 0, ENODEV, EINPROGRESS, EBUSY or another error (EBUSY for a device offline or being reset). */
	int error;

	/* The screen the device scans out now, filled when error is 0. */
	struct kern_boot_framebuffer surface;
};

/*
 * drv_gpu_console_answer() and drv_gpu_console_within(), the helpers a
 * display driver calls to answer the console_surface operation, are declared
 * for the drivers in <drivers/gpu/gpu-display.h>.
 */
int drv_gpu_console_reserve(struct gpu_console_state *state);
int drv_gpu_console_give(struct gpu_console_state *state, unsigned count, uint64_t now);
int drv_gpu_console_flip(struct gpu_console_state *state, unsigned kind);
void drv_gpu_console_left(struct gpu_console_state *state, int error);
uint64_t drv_gpu_console_due(const struct gpu_console_state *state, uint64_t now, uint64_t delay);
int drv_gpu_console_poke(struct gpu_console_state *state);
int drv_gpu_console_can_return(const struct gpu_console_state *state);
int drv_gpu_console_askable(unsigned online, unsigned recovering);
unsigned drv_gpu_console_verdict(const struct gpu_console_answer *answers, unsigned count,
				 const struct kern_boot_framebuffer *boot, unsigned *chosen);
void drv_gpu_console_returned(struct gpu_console_state *state, int error);
int drv_gpu_console_log_once(struct gpu_console_state *state, unsigned reason);

#endif
