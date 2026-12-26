/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of fido2_run_helper when the device helper exits immediately
 * after sending a silent probe line: with SIGPIPE ignored, writing the
 * probe verdict back on the closed pipe must report EPIPE instead of
 * terminating the parent process.
 */

#include "userland/base/passkey-fido2/fido2.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int probe_called;

static int
accept_probe(
	void *context,
	const struct fido2_message *message)
{
	(void)context;
	(void)message;
	probe_called++;

	/* Give the child a brief moment to close its read end before write(). */
	(void)usleep(20000);
	return 1;
}

/* Stand-in device helper: sends one probe line and exits before reading the verdict. */
void
fido2_helper(
	struct fido2_devices *devices,
	const struct fido2_job *job,
	int pipe_in,
	int pipe_out,
	uid_t uid,
	gid_t gid)
{
	static const char line[] = "probe 01 02 03\n";

	(void)devices;
	(void)job;
	(void)uid;
	(void)gid;
	(void)write(pipe_out, line, sizeof(line) - 1U);
	(void)close(pipe_in);
	(void)close(pipe_out);
	_exit(0);
}

/* Minimal libpasskey stand-ins needed by device.c and wire.c. */
int
pk_os_list(
	struct pk_os_device *devices,
	size_t capacity,
	size_t *count)
{
	(void)devices;
	(void)capacity;
	*count = 0U;
	return 0;
}

int
pk_os_open(
	struct pk_os_hid *handle,
	const char *path,
	int grab,
	struct pk_hid_io *io)
{
	(void)handle;
	(void)path;
	(void)grab;
	(void)io;
	return ENODEV;
}

void
pk_os_close(
	struct pk_os_hid *handle)
{
	(void)handle;
}

int
pk_os_list_slots(
	struct pk_os_device *devices,
	size_t capacity,
	size_t *count)
{
	(void)devices;
	(void)capacity;
	*count = 0U;
	return 0;
}

int
pk_os_card_attach(
	struct pk_os_card *card,
	const char *path)
{
	(void)card;
	(void)path;
	return ENODEV;
}

void
pk_os_card_close(
	struct pk_os_card *card)
{
	(void)card;
}

int
pk_crypto_sha256(
	const struct pk_crypto_part *parts,
	size_t count,
	uint8_t *hash)
{
	(void)parts;
	(void)count;
	memset(hash, 0, 32U);
	return 0;
}

void
pk_crypto_wipe(
	void *buffer,
	size_t size)
{
	memset(buffer, 0, size);
}

int
main(void)
{
	struct fido2_devices devices;
	struct fido2_job job;
	struct fido2_message message;
	int error;

	/* Mirror main_setup(): ignore SIGPIPE so write() on a closed pipe returns EPIPE. */
	(void)signal(SIGPIPE, SIG_IGN);
	memset(&devices, 0, sizeof(devices));
	memset(&job, 0, sizeof(job));
	memset(&message, 0, sizeof(message));
	job.kind = FIDO2_JOB_ASSERT;
	job.probe_check = accept_probe;
	error = fido2_run_helper(&devices, &job, 79, 79, &message);
	if (probe_called != 1 || error != EPIPE) {
		printf("passkey-fido2-probe-pipe-host-test: FAIL (probe_called=%d error=%d)\n", probe_called, error);
		return 1;
	}
	printf("passkey-fido2-probe-pipe-host-test: PASS\n");
	return 0;
}
