/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Linux seat implementation for the IKVF desktop build.
 *
 * libvulkan opens /dev/gpu0 directly without any DRM primary node, so the
 * direct seat opens no graphics node and opens evdev input paths directly.
 * The logind seat is unsupported and explicitly refuses with ENODEV (never
 * ENOTSUP, which the compositor treats as a seatless system and continues).
 */

#include "apps/keiland/linux/backend/seat-linux.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

/*
 * Opens the direct seat without opening a graphics primary node.
 */
int
linux_direct_seat_open(
	void)
{
	/* Succeeded: libvulkan opens /dev/gpu0 directly. */
	return 0;
}

/*
 * Closes the direct seat.
 */
void
linux_direct_seat_close(
	void)
{
	/* Succeeded: the direct seat holds no primary descriptor. */
	return;
}

/*
 * Opens one nonblocking evdev input descriptor directly by path.
 */
int
linux_direct_device_open(
	const char *path)
{
	int descriptor;

	/* Refuses a missing device path. */
	if (path == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Opens the input node read-only, nonblocking and close-on-exec. */
	descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return -1;

	/* Succeeded: the caller owns this descriptor. */
	return descriptor;
}

/*
 * Closes one input descriptor previously opened by the direct seat.
 */
void
linux_direct_device_close(
	int descriptor)
{
	/* Releases valid descriptors and ignores sentinel values. */
	if (descriptor >= 0)
		(void)close(descriptor);

	/* Succeeded: this input descriptor is no longer owned. */
	return;
}

/*
 * Reports that the direct seat holds no primary descriptor.
 */
int
linux_direct_drm_fd(
	void)
{
	/* Succeeded: no primary descriptor is owned by this seat. */
	return -1;
}

/*
 * Reports that the direct seat has no primary device path.
 */
const char *
linux_direct_drm_path(
	void)
{
	/* Succeeded: no primary path is associated with this seat. */
	return "";
}

/*
 * Refuses the logind seat with ENODEV so startup fails rather than running
 * without input or virtual terminal ownership.
 */
int
linux_logind_seat_open(
	struct kl_backend *backend)
{
	(void)backend;

	/* Explains how to start the IKVF build before failing startup. */
	(void)fprintf(stderr, "wayland: logind seat is not supported in this build; run with KEILAND_SEAT=direct\n");

	/* Fails with ENODEV instead of ENOTSUP so the compositor aborts startup. */
	return ENODEV;
}

/*
 * Closes the unsupported logind seat.
 */
void
linux_logind_seat_close(
	void)
{
	/* Succeeded: the logind seat holds no state. */
	return;
}

/*
 * Refuses input device opens through the unsupported logind seat.
 */
int
linux_logind_device_open(
	const char *path)
{
	(void)path;

	/* Fails because logind leases are not implemented here. */
	errno = ENODEV;
	return -1;
}

/*
 * Ignores input device closes for the unsupported logind seat.
 */
void
linux_logind_device_close(
	int descriptor)
{
	(void)descriptor;

	/* Succeeded: no logind lease is tracked. */
	return;
}

/*
 * Reports that the unsupported logind seat holds no primary descriptor.
 */
int
linux_logind_drm_fd(
	void)
{
	/* Succeeded: no primary descriptor is owned. */
	return -1;
}

/*
 * Reports that the unsupported logind seat has no primary device path.
 */
const char *
linux_logind_drm_path(
	void)
{
	/* Succeeded: no primary path is owned. */
	return "";
}

/*
 * Reports that the unsupported logind seat is not paused.
 */
int
linux_logind_seat_paused(
	void)
{
	/* Succeeded: no logind session is active or paused. */
	return 0;
}

/*
 * Reports that the unsupported logind seat has no bus descriptor to poll.
 */
int
linux_logind_poll_fd(
	void)
{
	/* Succeeded: no bus descriptor exists. */
	return -1;
}

/*
 * Fails message dispatch for the unsupported logind seat.
 */
int
linux_logind_dispatch(
	struct kl_backend *backend)
{
	(void)backend;

	/* Fails because no logind bus connection exists. */
	return ENODEV;
}

/*
 * Reports that no revoked descriptor is retained by the unsupported logind seat.
 */
int
linux_logind_device_revoked(
	int descriptor)
{
	(void)descriptor;

	/* Succeeded: no logind device lease is retained. */
	return 0;
}

/*
 * Ignores deferred descriptor release notifications for the unsupported logind seat.
 */
void
linux_logind_device_let_go(
	int descriptor)
{
	(void)descriptor;

	/* Succeeded: no deferred logind action exists. */
	return;
}

/*
 * Ignores pause completion notifications for the unsupported logind seat.
 */
void
linux_logind_paused_done(
	void)
{
	/* Succeeded: no cooperative logind pause exists. */
	return;
}
