/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the output does after a result of its swapchain (output-fault.c):
 * a present, an acquire or the first frame of a new mode or display goes
 * on, opens the output again, or ends the compositor.
 *
 * An output whose display went (VK_ERROR_SURFACE_LOST_KHR or
 * VK_ERROR_OUT_OF_DATE_KHR) is opened again, at once the first time; a
 * display that loses every frame would be opened without end, so a loss
 * after another within KWL_OUTPUT_WINDOW_MS waits a few refreshes, twice as
 * long each time, at most KWL_OUTPUT_LOSS_WAIT_MS.  So is one whose display
 * refused a frame as in use (VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: the output
 * could not record the frame), but that one may refuse every frame, so the
 * refusals are counted over a window of time (a present queued after an
 * opening does not say the frame was shown, so it resets nothing):
 * KWL_OUTPUT_REFUSALS of them within KWL_OUTPUT_WINDOW_MS end the
 * compositor, and an opening after another within the window waits a few
 * refreshes.
 *
 * Nothing here knows the server or the display, so the host tests run it
 * alone.
 */

#ifndef KWL_OUTPUT_FAULT_H
#define KWL_OUTPUT_FAULT_H

#include <stdint.h>

#include <vulkan/vulkan.h>

/* The refusals as in use within the window that end the compositor, and the window. */
#define KWL_OUTPUT_REFUSALS	3U
#define KWL_OUTPUT_WINDOW_MS	10000U

/* The refreshes an opening waits after another within the window, and the refresh taken when none is known (mHz). */
#define KWL_OUTPUT_WAIT_FRAMES	4U
#define KWL_OUTPUT_DEFAULT_MHZ	60000U

/* The longest wait before opening again after a loss (ms). */
#define KWL_OUTPUT_LOSS_WAIT_MS	1000U

/* What the output does after a result. */
enum kwl_output_next {
	KWL_OUTPUT_GOES_ON,
	KWL_OUTPUT_REOPEN,
	KWL_OUTPUT_END
};

/*
 * The refusals as in use of late, the newest first (refused of them are
 * set, at most one fewer than end the compositor), the losses of the display
 * in a run (losses of them, the last at lost_ms, the run broken by a window
 * without one), and the earliest time the output is opened again
 * (kwl_milliseconds' clock).  All zero at the start.
 */
struct kwl_output_fault {
	uint64_t refused_ms[KWL_OUTPUT_REFUSALS - 1U];
	unsigned refused;
	uint64_t lost_ms;
	unsigned losses;
	uint64_t reopen_at_ms;
};

enum kwl_output_next kwl_output_after(struct kwl_output_fault *fault, VkResult result, unsigned given_up, uint64_t now_ms, uint32_t refresh_mhz);

#endif
