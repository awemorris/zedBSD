/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compositor's answer to the loss of the GPU.
 *
 * The kernel resets a GPU only once every open of its node is closed, so a
 * compositor that keeps its device open through a reset holds the reset
 * back until the kernel gives up on it.  The compositor therefore lets go
 * of every GPU object and open when it finds the device lost, asks
 * whether the device is back, and builds the compositor's GPU state again
 * when it is.  The clients stay connected meanwhile, so the session goes
 * on.
 *
 * This file holds the finding of a loss (a failed call that names it, or a
 * failure that the frame fences show to be one) and the state the main
 * thread follows afterwards (enum kwl_gpu_state in kwl.h):
 *
 *   RUNNING -> LOST_PENDING -> RELEASED -> PROBING -> RUNNING
 *
 * Only the main thread finds a loss and moves the state.
 */

#include "kwl.h"
#include "compose.h"

#include <stdio.h>

/*
 * Records that the GPU was lost and wakes the event loop to let go of it.
 *
 * A loss found while the state is not RUNNING is already being answered
 * and changes nothing.  site names the call that found it and result is
 * what that call reported; both are only for the log.
 */
void
kwl_gpu_lost(
	struct kwl_server *server,
	const char *site,
	VkResult result)
{
	/* The loss already being answered is not found again. */
	if (server->gpu_state != KWL_GPU_RUNNING)
		return;

	/*
	 * LOST_PENDING asks the next pass of the event loop to let go of the
	 * device; the passes before it only stop using it.
	 */
	server->gpu_state = KWL_GPU_LOST_PENDING;
	server->gpu_lost_ms = kwl_milliseconds();
	server->gpu_lost_site = site;
	server->gpu_lost_result = (int)result;
	server->gpu_lost_count++;
	printf("KWL GPU lost site=%s result=%d\n", site, (int)result);

	/* The loop may be asleep in its poll; the let-go waits for a pass. */
	kwl_thread_wake(server->wake[1]);
}

/*
 * Tells whether the frame fences show the device lost: 1 when any frame
 * slot's fence reports VK_ERROR_DEVICE_LOST, otherwise 0.
 *
 * A call that fails after the loss may report an ordinary error (the
 * wrappers of libvulkan turn a loss into the error the command lists), so
 * the fences, which always name a loss, settle what such a failure was.
 */
int
kwl_gpu_lost_confirm(
	struct kwl_compose *compose)
{
	VkResult status;
	unsigned index;

	/* Without a device nothing can be asked. */
	if (compose == NULL || compose->device == VK_NULL_HANDLE)
		return 0;

	/* Each frame slot's fence in turn. */
	for (index = 0U; index < KWL_FRAME_SLOTS; index++) {
		/* A slot with no fence made has nothing to tell. */
		if (compose->slots[index].fence == VK_NULL_HANDLE)
			continue;

		/* The fence's state, without waiting. */
		status = vkGetFenceStatus(compose->device, compose->slots[index].fence);
		if (status == VK_ERROR_DEVICE_LOST)
			return 1;
	}

	/* Succeeded: no fence names a loss. */
	return 0;
}

/*
 * Tells whether a failed call was the GPU's loss, and records the loss
 * when it was: 1 for a loss (the caller does not fail the compositor), 0
 * for any other failure.
 *
 * A call that reported VK_ERROR_DEVICE_LOST is a loss at once; any other
 * result is a loss when the frame fences say so.  A loss already
 * recorded makes every later failure a part of it.
 */
int
kwl_gpu_lost_check(
	struct kwl_server *server,
	const char *site,
	VkResult result)
{
	int confirmed;

	/* A loss being answered already explains every failure after it. */
	if (server->gpu_state != KWL_GPU_RUNNING)
		return 1;

	/* The call named the loss itself. */
	if (result == VK_ERROR_DEVICE_LOST) {
		kwl_gpu_lost(server, site, result);
		return 1;
	}

	/* Any other result is a loss only when the fences show one. */
	confirmed = kwl_gpu_lost_confirm(server->compose);
	if (confirmed) {
		kwl_gpu_lost(server, site, result);
		return 1;
	}

	/* Succeeded: the failure is not a loss. */
	return 0;
}
