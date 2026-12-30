/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the system bar's recording mark: the module
 * (userland/desktop/wayland/recording-bar.c) with a fake state of the sound
 * service and a fake clock, and the backend's side of the counts
 * (backend/zedbsd/audio-zedbsd.c) against a fake audiod on a socket.
 *
 * The expected values are worked out by hand from the rules: a mark shows
 * while its count is above 0 and for one second after; the sound's dot is
 * left of the microphone; a slot is 34 wide and a mark's square 20; the
 * bar's middle is 22 below its top.
 *
 * Built and run by tests/wayland-recording-bar-host-test.sh, with the
 * backend's socket path set to the relative name audiod.sock; the program
 * takes the directory to make it in.
 */

#include "kwl.h"
#include "glass.h"

#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/base/audiod/protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* How long the check waits for the backend's thread, in milliseconds. */
#define WAIT_MS		5000

/* The most solid shapes a drawing of the marks is kept of. */
#define SOLIDS_MAX	8U

/* One solid shape the module drew. */
struct solid {
	float x;
	float y;
	float width;
	float height;
	float radius;
	float color[4];
};

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

/* The fake sound service's state, which the module reads. */
static struct kl_backend_audio_state fake_state;

/* The time the module last asked a pass at. */
static uint64_t wake_at;

/* The solid shapes of the last drawing. */
static struct solid solids[SOLIDS_MAX];
static unsigned solid_count;

static void check_int(long long got, long long want, const char *name);
static void check_float(float got, float want, const char *name);
static void tick(struct kwl_server *server, unsigned captures, unsigned monitors, uint64_t now);
static void draw_marks(void);
static void case_module(void);
static void case_backend(const char *directory);
static int accept_client(int listener);
static uint32_t read_subscription(int client);
static void send_welcome(int client, uint32_t version);
static void send_recording(int client, uint32_t captures, uint32_t monitors);
static int wait_recording(struct kl_backend_audio *audio, unsigned captures, unsigned monitors);

/* The module reads the fake state. */
void
kwl_volume_audio_state(
	struct kl_backend_audio_state *state)
{
	*state = fake_state;
}

/* The module's timer is only recorded. */
void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	wake_at = at_ms;
}

/* A shape drawn is kept for the check. */
void
glass_draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	struct solid *solid;

	(void)server;
	(void)command;

	/* More than the marks can take is a failure of its own. */
	if (solid_count >= SOLIDS_MAX) {
		failures++;
		return;
	}

	solid = &solids[solid_count++];
	solid->x = x;
	solid->y = y;
	solid->width = width;
	solid->height = height;
	solid->radius = radius;
	memcpy(solid->color, color, sizeof(solid->color));
}

int
main(
	int argc,
	char **argv)
{
	/* The directory of the fake audiod's socket. */
	if (argc != 2) {
		printf("usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}

	case_module();
	case_backend(argv[1]);

	printf("recording-bar host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/* Records the check that a number is the wanted one. */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL: %s: got %lld, want %lld\n", name, got, want);
}

/* Records the check that a place or a colour is the wanted one. */
static void
check_float(
	float got,
	float want,
	const char *name)
{
	checks++;
	if (got > want - 0.01f && got < want + 0.01f)
		return;

	failures++;
	printf("FAIL: %s: got %f, want %f\n", name, (double)got, (double)want);
}

/* Gives the module the counts and lets it tick at a time, the server clean before. */
static void
tick(
	struct kwl_server *server,
	unsigned captures,
	unsigned monitors,
	uint64_t now)
{
	fake_state.captures = captures;
	fake_state.monitors = monitors;
	server->dirty = 0;
	kwl_recording_bar_tick(server, now);
}

/* Draws the marks with the first square at x 100 on a bar at the top. */
static void
draw_marks(
	void)
{
	static struct kwl_server server;

	solid_count = 0U;
	kwl_recording_bar_draw(&server, NULL, 100, 0);
}

/* The marks show, hold for a second, and take their slots. */
static void
case_module(
	void)
{
	static struct kwl_server server;

	/* Nothing recorded: no slot, no frame asked, no timer, nothing drawn. */
	tick(&server, 0U, 0U, 1000U);
	check_int(kwl_recording_bar_width(), 0, "idle width");
	check_int(kwl_recording_bar_state(), 0, "idle state");
	check_int(server.dirty, 0, "idle dirty");
	check_int((long long)wake_at, (long long)UINT64_MAX, "idle no timer");
	draw_marks();
	check_int(solid_count, 0, "idle draws nothing");

	/* A microphone's stream: one slot at once, in the next frame. */
	tick(&server, 1U, 0U, 2000U);
	check_int(kwl_recording_bar_width(), 1, "mic width");
	check_int(kwl_recording_bar_state(), KWL_RECORDING_MICROPHONE, "mic state");
	check_int(server.dirty, 1, "mic asks a frame");

	/* The orange microphone centred at x 110: the body 7 by 11 from y 22 - 15.6 / 2 = 14.2, the stem and the base under it. */
	draw_marks();
	check_int(solid_count, 3, "mic shapes");
	check_float(solids[0].x, 106.5f, "mic body x");
	check_float(solids[0].y, 14.2f, "mic body y");
	check_float(solids[0].width, 7.0f, "mic body width");
	check_float(solids[0].height, 11.0f, "mic body height");
	check_float(solids[0].radius, 3.5f, "mic body radius");
	check_float(solids[0].color[0], 232.0f / 255.0f, "mic red part of #E8710A");
	check_float(solids[0].color[1], 113.0f / 255.0f, "mic green part");
	check_float(solids[0].color[2], 10.0f / 255.0f, "mic blue part");
	check_float(solids[1].x, 109.2f, "mic stem x");
	check_float(solids[1].y, 25.2f, "mic stem y");
	check_float(solids[1].height, 3.0f, "mic stem height");
	check_float(solids[2].x, 106.0f, "mic base x");
	check_float(solids[2].y, 28.2f, "mic base y");
	check_float(solids[2].width, 8.0f, "mic base width");

	/* Still running: nothing changes. */
	tick(&server, 2U, 0U, 3000U);
	check_int(server.dirty, 0, "same marks ask no frame");

	/* Stopped at 5000: it stays until 6000, with a pass asked then. */
	tick(&server, 0U, 0U, 5000U);
	check_int(kwl_recording_bar_width(), 1, "held width");
	check_int(server.dirty, 0, "held asks no frame");
	check_int((long long)wake_at, 6000, "held timer");
	tick(&server, 0U, 0U, 5999U);
	check_int(kwl_recording_bar_width(), 1, "held just before the end");
	tick(&server, 0U, 0U, 6000U);
	check_int(kwl_recording_bar_width(), 0, "gone after the hold");
	check_int(server.dirty, 1, "going asks a frame");
	check_int((long long)wake_at, (long long)UINT64_MAX, "no timer after it went");

	/* A stream of 1 ms is seen for a second. */
	tick(&server, 1U, 0U, 10000U);
	tick(&server, 0U, 0U, 10001U);
	tick(&server, 0U, 0U, 11000U);
	check_int(kwl_recording_bar_width(), 1, "short recording held");

	/* Started again during the hold: the hold is over, a new one begins at the next stop. */
	tick(&server, 1U, 0U, 11000U);
	tick(&server, 1U, 0U, 15000U);
	check_int(kwl_recording_bar_width(), 1, "restarted shows");
	tick(&server, 0U, 0U, 20000U);
	check_int((long long)wake_at, 21000, "restarted holds anew");
	tick(&server, 0U, 0U, 21000U);
	check_int(kwl_recording_bar_width(), 0, "restarted gone");

	/* Both: two slots, the red dot left of the microphone. */
	tick(&server, 2U, 1U, 25000U);
	check_int(kwl_recording_bar_width(), 2, "both width");
	check_int(kwl_recording_bar_state(), KWL_RECORDING_MICROPHONE | KWL_RECORDING_SOUND, "both state");
	draw_marks();
	check_int(solid_count, 4, "both shapes");
	check_float(solids[0].x, 105.0f, "dot x");
	check_float(solids[0].y, 17.0f, "dot y");
	check_float(solids[0].width, 10.0f, "dot width");
	check_float(solids[0].height, 10.0f, "dot height");
	check_float(solids[0].radius, 5.0f, "dot round");
	check_float(solids[0].color[0], 217.0f / 255.0f, "dot red part of #D93025");
	check_float(solids[0].color[1], 48.0f / 255.0f, "dot green part");
	check_float(solids[0].color[2], 37.0f / 255.0f, "dot blue part");
	check_float(solids[1].x, 140.5f, "mic body x in the second slot");

	/* Each holds on its own: the sound stops at 30000, the microphone at 30400. */
	tick(&server, 2U, 0U, 30000U);
	check_int((long long)wake_at, 31000, "the sound's hold");
	tick(&server, 0U, 0U, 30400U);
	check_int((long long)wake_at, 31000, "the earlier end is waited for");
	tick(&server, 0U, 0U, 31000U);
	check_int(kwl_recording_bar_state(), KWL_RECORDING_MICROPHONE, "the sound went first");
	check_int(kwl_recording_bar_width(), 1, "one slot left");
	check_int((long long)wake_at, 31400, "then the microphone's end");
	tick(&server, 0U, 0U, 31400U);
	check_int(kwl_recording_bar_state(), 0, "both gone");

	/* A monitor alone: the dot takes the first square. */
	tick(&server, 0U, 3U, 40000U);
	check_int(kwl_recording_bar_width(), 1, "monitor width");
	draw_marks();
	check_int(solid_count, 1, "monitor shape");
	check_float(solids[0].x, 105.0f, "lone dot x");

	/* The service goes away: its counts are 0, and the mark goes after the hold. */
	fake_state.reachable = 0U;
	tick(&server, 0U, 0U, 50000U);
	tick(&server, 0U, 0U, 51000U);
	check_int(kwl_recording_bar_width(), 0, "gone with the service");
}

/* The backend keeps the counts audiod tells, and none once audiod is gone. */
static void
case_backend(
	const char *directory)
{
	struct kl_backend_audio *audio;
	struct kl_backend_audio_state state;
	struct sockaddr_un address;
	uint32_t mask;
	int listener;
	int client;
	int error;

	/* The fake audiod's socket, the backend's relative name in the directory. */
	error = chdir(directory);
	check_int(error, 0, "chdir");
	(void)unlink("audiod.sock");
	listener = socket(AF_UNIX, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	(void)snprintf(address.sun_path, sizeof(address.sun_path), "%s", "audiod.sock");
	error = bind(listener, (struct sockaddr *)&address, sizeof(address));
	check_int(error, 0, "bind");
	error = listen(listener, 4);
	check_int(error, 0, "listen");

	/* The backend connects, says version 3 and asks for the recordings. */
	audio = kl_backend_audio_open();
	check_int(audio != NULL, 1, "open");
	client = accept_client(listener);
	mask = read_subscription(client);
	check_int((mask & AUDIOD_SUBSCRIBE_RECORDING) != 0U, 1, "subscribes to the recordings");
	send_welcome(client, AUDIOD_PROTOCOL_VERSION_3);

	/* The counts as audiod tells them. */
	send_recording(client, 1U, 0U);
	check_int(wait_recording(audio, 1U, 0U), 1, "one microphone stream told");
	send_recording(client, 2U, 1U);
	check_int(wait_recording(audio, 2U, 1U), 1, "both told");

	/* audiod dies: the counts are 0, and the change is said. */
	(void)close(client);
	check_int(wait_recording(audio, 0U, 0U), 1, "counts cleared with the connection");
	kl_backend_audio_get_state(audio, &state);
	check_int(state.reachable, 0, "not reachable");

	/* An older audiod (version 2) tells nothing: the counts stay 0. */
	client = accept_client(listener);
	(void)read_subscription(client);
	send_welcome(client, AUDIOD_PROTOCOL_VERSION_2);
	(void)usleep(200000U);
	check_int(wait_recording(audio, 0U, 0U), 0, "an older audiod changes no count");
	kl_backend_audio_get_state(audio, &state);
	check_int(state.captures + state.monitors, 0, "an older audiod counts nothing");

	kl_backend_audio_close(audio);
	(void)close(client);
	(void)close(listener);
	(void)unlink("audiod.sock");
}

/* Accepts the backend's connection, or -1 after the wait. */
static int
accept_client(
	int listener)
{
	struct pollfd wait;
	int ready;

	wait.fd = listener;
	wait.events = POLLIN;
	wait.revents = 0;
	ready = poll(&wait, 1U, WAIT_MS);
	if (ready <= 0) {
		check_int(ready, 1, "the backend connects");
		return -1;
	}

	return accept(listener, NULL, NULL);
}

/* Reads HELLO and SUBSCRIBE, checks the version said, and gives the mask. */
static uint32_t
read_subscription(
	int client)
{
	struct audiod_hello hello;
	struct audiod_subscribe subscribe;
	ssize_t count;

	count = recv(client, &hello, sizeof(hello), MSG_WAITALL);
	check_int(count, sizeof(hello), "HELLO read");
	check_int(hello.version, AUDIOD_PROTOCOL_VERSION_3, "HELLO says version 3");
	count = recv(client, &subscribe, sizeof(subscribe), MSG_WAITALL);
	check_int(count, sizeof(subscribe), "SUBSCRIBE read");
	check_int(subscribe.header.type, AUDIOD_SUBSCRIBE, "SUBSCRIBE type");

	return subscribe.mask;
}

/* Sends WELCOME with a version and a device. */
static void
send_welcome(
	int client,
	uint32_t version)
{
	struct audiod_welcome welcome;

	memset(&welcome, 0, sizeof(welcome));
	welcome.header.type = AUDIOD_WELCOME;
	welcome.header.length = sizeof(welcome);
	welcome.version = version;
	welcome.device = 1U;
	(void)send(client, &welcome, sizeof(welcome), MSG_NOSIGNAL);
}

/* Sends RECORDING_INFO. */
static void
send_recording(
	int client,
	uint32_t captures,
	uint32_t monitors)
{
	struct audiod_recording_info info;

	memset(&info, 0, sizeof(info));
	info.header.type = AUDIOD_RECORDING_INFO;
	info.header.length = sizeof(info);
	info.captures = captures;
	info.monitors = monitors;
	(void)send(client, &info, sizeof(info), MSG_NOSIGNAL);
}

/*
 * Updates the backend until a change of the recordings gives these counts
 * (1), or the wait ends without one (0).
 */
static int
wait_recording(
	struct kl_backend_audio *audio,
	unsigned captures,
	unsigned monitors)
{
	struct kl_backend_audio_state state;
	unsigned changed;
	int waited;

	for (waited = 0; waited < WAIT_MS; waited += 10) {
		changed = 0U;
		(void)kl_backend_audio_update(audio, &changed);
		if ((changed & KL_BACKEND_AUDIO_CHANGED_RECORDING) != 0U) {
			kl_backend_audio_get_state(audio, &state);
			if (state.captures == captures && state.monitors == monitors)
				return 1;
		}
		(void)usleep(10000U);
	}

	return 0;
}
