/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of an external output's failed lighting (display/outputs.c,
 * unchanged): a present whose mode cannot be lit fails with EIO, and the
 * output can be leased and presented to again, so that a client that tried
 * a mode goes back to the one it had; a second failure in a row limits
 * the output (its claims fail with ENOSPC, its presents with EIO, without a
 * lighting) until its generation moves.
 *
 * The lighting is refused at its first step, the device's wake
 * reference.  Every other function of the driver that outputs.c calls and
 * this path does not reach is left undefined at the link
 * (tests/xe-light-fail-host-test.sh builds and runs it).
 */

#include "display/outputs.h"
#include "display/native.h"
#include "image-layout.h"
#include "session.h"

#include <kern/klog.h>
#include <kern/lock.h>

#include <uapi/errno.h>
#include <uapi/gpu-display.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The mode every present asks for, and the output's generation. */
#define TEST_WIDTH	1920U
#define TEST_HEIGHT	1080U
#define TEST_REFRESH	60000U
#define TEST_GENERATION	5ULL

static struct xe_device test_device;
static struct xe_outputs test_outputs;
static int test_session;
static unsigned lightings;
static int failures;

static void check(int ok, const char *what);
static int claim(uint64_t lease);
static int present(uint64_t lease);

/* The kernel's log, dropped. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/* The kernel's diagnostic log, dropped. */
void
kern_logf_debug(
	enum kern_log_class log_class,
	const char *format,
	...)
{
	(void)log_class;
	(void)format;
}

/* One thread: the locks do nothing. */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;
	return 0UL;
}

void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long flags)
{
	(void)lock;
	(void)flags;
}

/* The frame's layout, which the refused lighting never reads. */
int
drv_xe_frame_layout(
	const struct xe_user_object *frame,
	const struct gpu_display_present *request,
	struct xe_frame_layout *layout)
{
	(void)frame;
	(void)request;
	memset(layout, 0, sizeof(*layout));
	return 0;
}

/* Every present names the first listed mode. */
int
drv_xe_connector_find(
	const struct xe_connector *connector,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_millihz,
	uint32_t *index)
{
	(void)connector;
	(void)width;
	(void)height;
	(void)refresh_millihz;
	*index = 0U;
	return 0;
}

/* The device is awake. */
int
drv_xe_display_held(
	const struct xe_device *device,
	unsigned bit)
{
	(void)device;
	(void)bit;
	return 0;
}

/* The panel's pipe is dark. */
int
drv_xe_native_lit(
	struct xe_device *device)
{
	(void)device;
	return 0;
}

/* The lighting's first step, refused: each call is a lighting tried. */
int
drv_xe_rpm_get(
	struct xe_rpm *rpm)
{
	(void)rpm;
	lightings++;
	return EIO;
}

/* No shared frame is on the plane. */
void
drv_xe_direct_free(
	struct xe_direct *direct)
{
	(void)direct;
}

/* Runs the checks. */
int
main(void)
{
	struct xe_output *output;
	struct gpu_display_release release;
	int error;

	/* One output with a sink. */
	test_device.outputs = &test_outputs;
	test_outputs.device = &test_device;
	test_outputs.ports.count = 1U;
	output = &test_outputs.output[0];
	output->outputs = &test_outputs;
	output->display_id = XE_OUTPUTS_FIRST_ID;
	output->generation = TEST_GENERATION;
	output->connected = 1U;
	output->connector.modes.count = 1U;

	/* The first failure fails the present alone. */
	error = claim(1U);
	check(error == 0, "the first claim");
	error = present(1U);
	check(error == EIO, "the first present fails with EIO");
	check(lightings == 1U, "one lighting was tried");
	check(output->limited == 0U, "one failure does not limit the output");

	/* The client goes back: a new lease, and a lighting that is tried. */
	memset(&release, 0, sizeof(release));
	release.lease = 1U;
	error = drv_xe_outputs_release(&test_device, &test_session, &release);
	check(error == 0, "the release");
	error = claim(2U);
	check(error == 0, "the claim after one failure");
	error = present(2U);
	check(error == EIO, "the second present fails with EIO");
	check(lightings == 2U, "the second lighting was tried");

	/* Two in a row: the output is limited, and nothing is lit any more. */
	check(output->limited != 0U, "two failures in a row limit the output");
	error = present(2U);
	check(error == EIO, "a present of a limited output fails");
	check(lightings == 2U, "a limited output is not lit");
	release.lease = 2U;
	error = drv_xe_outputs_release(&test_device, &test_session, &release);
	check(error == 0, "the release of a limited output");
	error = claim(3U);
	check(error == ENOSPC, "a claim of a limited output is the limit");

	/* The result. */
	if (failures != 0)
		return 1;
	printf("PASS xe light fail\n");
	return 0;
}

/* Counts and names a check that does not hold. */
static void
check(
	int ok,
	const char *what)
{
	/* One line per failed check. */
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Claims the output with a lease's number. */
static int
claim(
	uint64_t lease)
{
	struct gpu_display_claim request;
	int error;

	/* The output's present generation. */
	memset(&request, 0, sizeof(request));
	request.display_id = XE_OUTPUTS_FIRST_ID;
	request.generation = TEST_GENERATION;
	error = drv_xe_outputs_claim(&test_device, &test_session, &request, lease);
	return error;
}

/* Presents a frame of the mode in a lease. */
static int
present(
	uint64_t lease)
{
	struct gpu_display_present request;
	int error;

	/* A whole frame of the listed mode. */
	memset(&request, 0, sizeof(request));
	request.lease = lease;
	request.generation = TEST_GENERATION;
	request.width = TEST_WIDTH;
	request.height = TEST_HEIGHT;
	request.refresh_millihz = TEST_REFRESH;
	error = drv_xe_outputs_present(&test_device, &test_session, NULL, &request);
	return error;
}
