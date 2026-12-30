/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The BUSY bit of kl_process_terminal_mode, which tells the Terminal that
 * closing a tab would end a running program: an interactive shell on a
 * terminal of its own is not busy at its prompt, is busy while a command
 * runs in the foreground, and is not busy again once it ended; a shell
 * given one command (-c) is never busy.  A small Wayland server of the
 * test's own gives kl_app_open the globals it needs.
 */

#include <keiland/keiland.h>

#include <wayland-server.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct wl_display *server;
static _Atomic int server_stop;
static const struct wl_interface fake_compositor = { "wl_compositor", 4, 0, NULL, 0, NULL };
static const struct wl_interface fake_shell = { "xdg_wm_base", 1, 0, NULL, 0, NULL };
static struct kl_app *app;
static unsigned checks;
static unsigned failures;
static char output[65536];
static size_t output_length;

static void bind_nothing(struct wl_client *client, void *data, uint32_t version, uint32_t id);
static void *server_run(void *argument);
static uint64_t now_ms(void);
static void check(int good, const char *what);
static int pump(struct kl_process *process, unsigned milliseconds);
static unsigned busy(const struct kl_process *process);
static int wait_busy(struct kl_process *process, unsigned wanted, unsigned milliseconds);
static struct kl_process *start(const char *const *argv);
static void type(struct kl_process *process, const char *text);

int
main(void)
{
	const char *const shell[] = { "/bin/sh", NULL };
	const char *const command[] = { "/bin/sh", "-c", "sleep 1", NULL };
	struct kl_app_options options;
	struct kl_process *process;
	const char *socket_name;
	pthread_t thread;
	unsigned seen_busy;
	uint64_t until;

	/* The whole test must end in time. */
	alarm(20);

	/* The server, and the application on it. */
	server = wl_display_create();
	socket_name = wl_display_add_socket_auto(server);
	if (socket_name == NULL) {
		printf("terminal-busy-host-test: FAIL (no socket)\n");
		return 1;
	}
	setenv("WAYLAND_DISPLAY", socket_name, 1);
	wl_global_create(server, &fake_compositor, 4, NULL, bind_nothing);
	wl_global_create(server, &fake_shell, 1, NULL, bind_nothing);
	pthread_create(&thread, NULL, server_run, NULL);
	memset(&options, 0, sizeof(options));
	options.application = "terminal-busy-test";
	app = kl_app_open(&options);
	if (app == NULL) {
		printf("terminal-busy-host-test: FAIL (no application)\n");
		return 1;
	}

	/* An interactive shell at its prompt, with a command running, and after it. */
	process = start(shell);
	if (process != NULL) {
		type(process, "echo ready-$((40+2))\n");
		until = now_ms() + 5000U;
		while (now_ms() < until && strstr(output, "ready-42") == NULL)
			(void)pump(process, 50U);
		check(strstr(output, "ready-42") != NULL, "the shell runs");
		check(wait_busy(process, 0U, 2000U), "at the prompt: not busy");
		type(process, "sleep 3\n");
		check(wait_busy(process, KL_PROCESS_TERMINAL_BUSY, 2500U), "a command in the foreground: busy");
		check(wait_busy(process, 0U, 6000U), "the command ended: not busy");
		type(process, "exit\n");
		(void)pump(process, 300U);
		kl_process_close(process);
	}

	/* A shell running one command: the command is in the shell's own group. */
	process = start(command);
	if (process != NULL) {
		seen_busy = 0U;
		until = now_ms() + 1500U;
		while (now_ms() < until && kl_process_exit(process, NULL) == KL_PROCESS_RUNNING) {
			(void)pump(process, 50U);
			seen_busy |= busy(process);
		}
		check(seen_busy == 0U, "sh -c: never busy");
		kl_process_close(process);
	}

	/* The application and the server go. */
	kl_app_close(app);
	server_stop = 1;
	pthread_join(thread, NULL);

	/* The outcome. */
	if (failures != 0U) {
		printf("terminal-busy-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}
	printf("terminal-busy-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* A global nothing is asked of. */
static void
bind_nothing(
	struct wl_client *client,
	void *data,
	uint32_t version,
	uint32_t id)
{
	(void)client;
	(void)data;
	(void)version;
	(void)id;
}

/* The server's loop. */
static void *
server_run(
	void *argument)
{
	struct wl_event_loop *loop;

	(void)argument;
	loop = wl_display_get_event_loop(server);
	while (!server_stop) {
		wl_event_loop_dispatch(loop, 50);
		wl_display_flush_clients(server);
	}
	return NULL;
}

/* The monotonic time in milliseconds. */
static uint64_t
now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Counts a check, and says one that fails. */
static void
check(
	int good,
	const char *what)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* Runs the application a moment and keeps what the terminal showed. */
static int
pump(
	struct kl_process *process,
	unsigned milliseconds)
{
	struct kl_app_event event;
	char buffer[4096];
	size_t got;
	int status;
	int taken;

	status = kl_app_dispatch(app, (int)milliseconds);
	if (status != 0)
		return status;
	for (;;) {
		taken = kl_app_take(app, &event);
		if (!taken)
			break;
	}
	for (;;) {
		got = kl_process_read(process, KL_PROCESS_OUTPUT, buffer, sizeof(buffer));
		if (got == 0U)
			break;
		if (output_length + got < sizeof(output)) {
			memcpy(output + output_length, buffer, got);
			output_length += got;
			output[output_length] = '\0';
		}
	}
	return 0;
}

/* The BUSY bit now (0 when the modes cannot be told). */
static unsigned
busy(
	const struct kl_process *process)
{
	unsigned mode;
	int error;

	mode = 0U;
	error = kl_process_terminal_mode(process, &mode);
	if (error != 0)
		return 0U;
	return mode & KL_PROCESS_TERMINAL_BUSY;
}

/* Waits until the BUSY bit is as wanted. */
static int
wait_busy(
	struct kl_process *process,
	unsigned wanted,
	unsigned milliseconds)
{
	uint64_t until;

	until = now_ms() + milliseconds;
	for (;;) {
		(void)pump(process, 50U);
		if (busy(process) == wanted)
			return 1;
		if (now_ms() >= until)
			return 0;
	}
}

/* Starts a program on a terminal of its own, as the Terminal does. */
static struct kl_process *
start(
	const char *const *argv)
{
	const char *const environment[] = { "TERM=xterm", NULL };
	struct kl_process_options options;
	struct kl_process *process;
	int error;

	memset(&options, 0, sizeof(options));
	options.argv = argv;
	options.environment = environment;
	options.streams = KL_PROCESS_TERMINAL;
	options.columns = 80U;
	options.rows = 24U;
	error = kl_process_start(app, &options, &process);
	check(error == 0, "a program starts on a terminal");
	if (error != 0)
		return NULL;
	return process;
}

/* Types a line into the terminal. */
static void
type(
	struct kl_process *process,
	const char *text)
{
	size_t written;
	int error;

	error = kl_process_write(process, text, strlen(text), &written);
	check(error == 0 && written == strlen(text), "typed");
}
