/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the environment the compositor's started programs get
 * (kwl_spawn and kwl_spawn_lent in userland/desktop/wayland/spawn.c): that
 * a command and the lent-descriptor program (the input method) are told
 * the device the compositor draws on (ZEDBSD_VULKAN_DEVICE) when the
 * server has one, that a value the compositor itself runs under is
 * replaced, and that nothing is set (the compositor's own value is kept)
 * when the server has none.
 *
 * The file I/O thread's submit is replaced by one that keeps the job and
 * does not start anything; the job's environment is what is checked.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -fsanitize=address,undefined \
 *    tests/wayland-spawn-device-host-test.c -o <out> && <out>
 */

#include "userland/desktop/wayland/spawn.c"

#include <stdio.h>

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The job the last submit kept. */
static struct spawn_job *kept;

int
kwl_activation_issue(struct kwl_server *server, const char *command, const char *source, char *token, size_t size)
{
	(void)server;
	(void)command;
	(void)source;
	(void)token;
	(void)size;
	return -1;
}

int
kwl_io_file_submit(struct kwl_server *server, struct kwl_lane_job *lane, const struct kwl_lane_ops *ops, uint64_t flags)
{
	(void)server;
	(void)ops;
	(void)flags;
	kept = (struct spawn_job *)lane;
	return 0;
}

static void check(int condition, const char *name);
static const char *find(const struct spawn_job *job, const char *name);
static void release(void);
static void case_command_with_device(void);
static void case_command_without_device(void);
static void case_lent_with_device(void);
static void case_lent_without_device(void);

/* Gives back the job the last submit kept. */
static void
release(void)
{
	if (kept != NULL) {
		if (kept->lent >= 0)
			close(kept->lent);
		spawn_strings_free(kept->arguments);
		spawn_strings_free(kept->environment);
		free(kept->path);
		free(kept);
		kept = NULL;
	}
	return;
}

/* Finds the value of a variable (the text after "name=") in a job's environment; NULL when it has none. */
static const char *
find(
	const struct spawn_job *job,
	const char *name)
{
	size_t length;
	size_t index;

	length = strlen(name);
	for (index = 0U; job->environment[index] != NULL; index++) {
		if (strncmp(job->environment[index], name, length) == 0 && job->environment[index][length] == '=')
			return job->environment[index] + length + 1U;
	}
	return NULL;
}

/* Counts one check and names it when it does not hold. */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
	return;
}

static void
case_command_with_device(void)
{
	static struct kwl_server server;
	const char *value;

	/* The compositor's own value is replaced by the device it draws on. */
	setenv("ZEDBSD_VULKAN_DEVICE", "ghci", 1);
	memset(&server, 0, sizeof(server));
	snprintf(server.socket_path, sizeof(server.socket_path), "/run/x/wayland-0");
	snprintf(server.client_device, sizeof(server.client_device), "NVIDIA RTX");
	check(kwl_spawn(&server, "true", NULL, NULL) == 0, "command: asked");
	check(kept != NULL, "command: job kept");
	value = find(kept, "ZEDBSD_VULKAN_DEVICE");
	check(value != NULL && strcmp(value, "NVIDIA RTX") == 0, "command: device told");
	check(find(kept, "WAYLAND_DISPLAY") != NULL, "command: display set");
	release();
	return;
}

static void
case_command_without_device(void)
{
	static struct kwl_server server;
	const char *value;

	/* Nothing is told: what the compositor runs under stays. */
	setenv("ZEDBSD_VULKAN_DEVICE", "keep", 1);
	memset(&server, 0, sizeof(server));
	snprintf(server.socket_path, sizeof(server.socket_path), "/run/x/wayland-0");
	check(kwl_spawn(&server, "true", NULL, NULL) == 0, "command, none: asked");
	value = find(kept, "ZEDBSD_VULKAN_DEVICE");
	check(value != NULL && strcmp(value, "keep") == 0, "command, none: kept as it was");
	release();
	unsetenv("ZEDBSD_VULKAN_DEVICE");
	check(kwl_spawn(&server, "true", NULL, NULL) == 0, "command, unset: asked");
	check(find(kept, "ZEDBSD_VULKAN_DEVICE") == NULL, "command, unset: not set");
	release();
	return;
}

static void
case_lent_with_device(void)
{
	static struct kwl_server server;
	const char *value;
	int descriptor;

	/* The lent-descriptor program is told as well, and gets its descriptor's number. */
	setenv("ZEDBSD_VULKAN_DEVICE", "ghci", 1);
	memset(&server, 0, sizeof(server));
	snprintf(server.client_device, sizeof(server.client_device), "NVIDIA RTX");
	descriptor = open("/dev/null", O_RDONLY);
	check(descriptor >= 0, "lent: descriptor");
	check(kwl_spawn_lent(&server, "/bin/true", "arg", "WAYLAND_SOCKET", descriptor, NULL, NULL) == 0, "lent: asked");
	value = find(kept, "ZEDBSD_VULKAN_DEVICE");
	check(value != NULL && strcmp(value, "NVIDIA RTX") == 0, "lent: device told");
	check(find(kept, "WAYLAND_SOCKET") != NULL, "lent: socket number set");
	check(find(kept, "WAYLAND_DISPLAY") == NULL, "lent: no display");
	release();
	return;
}

static void
case_lent_without_device(void)
{
	static struct kwl_server server;
	const char *value;
	int descriptor;

	/* Nothing is told: the compositor's own value stays. */
	setenv("ZEDBSD_VULKAN_DEVICE", "keep", 1);
	memset(&server, 0, sizeof(server));
	descriptor = open("/dev/null", O_RDONLY);
	check(kwl_spawn_lent(&server, "/bin/true", "arg", "WAYLAND_SOCKET", descriptor, NULL, NULL) == 0, "lent, none: asked");
	value = find(kept, "ZEDBSD_VULKAN_DEVICE");
	check(value != NULL && strcmp(value, "keep") == 0, "lent, none: kept as it was");
	check(find(kept, "WAYLAND_SOCKET") != NULL, "lent, none: socket number set");
	release();
	return;
}

int
main(void)
{
	case_command_with_device();
	case_command_without_device();
	case_lent_with_device();
	case_lent_without_device();
	printf("wayland-spawn-device-host-test: %u checks, %u failures\n", checks, failures);
	return failures == 0U ? 0 : 1;
}
