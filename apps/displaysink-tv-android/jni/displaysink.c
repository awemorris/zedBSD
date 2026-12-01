/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DisplaySink's body, which the program's native thread (M) runs: the state
 * machine that waits for a PC, asks the user, shows the PC's screen and goes
 * back to waiting.
 *
 * The state (struct ds, displaysink.h) changes in six places only, the
 * functions that enter a state (ds_enter_*).  Each of them leaves the state it
 * comes from cleanly: it stops what that state started (the session, the
 * listening, the screen's staying on) and clears what it held (the PC's
 * credentials), so no path can leave a socket or a password behind.  The events
 * that move the machine all arrive in one queue and are handled one at a time:
 * the Activity's life (posted by Java), the window's input and size, the
 * connection's news (posted by its thread), and the clock (a tick after every
 * wait of at most 200 milliseconds).
 *
 * The device's id is made once and kept in the app's own folder, so the PC
 * recognises the device the next time it is listening.
 */

#include "apps/displaysink-tv-android/jni/displaysink.h"

#include <compat/crypto/crypto.h>
#include <compat/crypto/rand.h>

#include <android/log.h>

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The file in the app's folder that keeps the device's id (as hexadecimal text), and the length of that text. */
#define MAIN_ID_FILE		"device-id"
#define MAIN_ID_TEXT		32U

/* The longest path of a file in the app's folder, with the NUL. */
#define MAIN_PATH_MAX		512U

/* How long one wait for events is at most, in milliseconds, and how long the loop rests when the system's connection is broken, in nanoseconds. */
#define MAIN_WAIT_MS		200
#define MAIN_BROKEN_NS		100000000L

/* How long a connection to a PC may take to show its first picture and how long the error screen stays are DS_CONNECT_MS and DS_ERROR_MS (displaysink.h). */

/* The program's state (large, and needed for the whole run). */
static struct ds main_state;

static int main_setup(struct ds *ds);
static void main_device_id(struct ds *ds);
static int main_hex_value(char digit);
static uint64_t main_now_ms(void);
static int main_pixels(struct ds *ds);
static void main_draw(struct ds *ds);
static void main_event(struct ds *ds, const struct kl_app_event *event);
static void main_post(struct ds *ds, const struct kl_app_event *event);
static void main_post_name(struct ds *ds, char *text);
static void main_post_advertise_to(struct ds *ds, char *text);
static void main_post_session(struct ds *ds, const struct kl_app_event *event);
static void main_window_event(struct ds *ds, const struct kl_window_event *input);
static void main_key(struct ds *ds, const struct kl_window_event *input);
static void main_back(struct ds *ds);
static void main_select(struct ds *ds, const struct kl_window_event *input);
static void main_touch(struct ds *ds, const struct kl_window_event *input);
static void main_tick(struct ds *ds);
static void main_tick_listen(struct ds *ds, uint64_t now);
static void main_tick_confirm(struct ds *ds, uint64_t now);
static int main_sink_open(struct ds *ds, const char **why);
static void main_sink_close(struct ds *ds);
static void main_sink_update(struct ds *ds, unsigned width, unsigned height);
static void main_pending_clear(struct ds *ds);
static void main_screen_on(struct ds *ds, int on);
static void ds_set_state(struct ds *ds, enum ds_state state);
static void ds_enter_wait(struct ds *ds);
static void ds_enter_confirm(struct ds *ds, struct rdp_host_entry *target);
static void ds_enter_connecting(struct ds *ds);
static void ds_enter_session(struct ds *ds);
static void ds_enter_error(struct ds *ds, const char *text);
static void ds_enter_hidden(struct ds *ds);

/*
 * Runs the program on M until the process ends: sets up the window, then
 * handles events for ever (an Activity that goes away leaves the process, and
 * with it this loop, for the next Activity).
 */
void
displaysink_main(void)
{
	struct kl_app_event event;
	struct ds *ds;
	struct timespec rest;
	int status;
	int logged;
	int ready;
	int more;

	/* The state of the one program. */
	ds = &main_state;
	memset(ds, 0, sizeof(*ds));
	__android_log_print(ANDROID_LOG_INFO, DS_LOG_TAG, "starting, version %s", DISPSINK_VERSION);

	/* The window and everything it needs; without them there is nothing to run. */
	ready = main_setup(ds);
	if (ready == 0)
		return;

	/* Handles events for ever. */
	logged = 0;
	for (;;) {
		/* Waits for something to happen; a broken connection to the system is told once and waited out. */
		status = kl_app_dispatch(ds->app, MAIN_WAIT_MS);
		if (status < 0) {
			if (!logged)
				__android_log_print(ANDROID_LOG_ERROR, DS_LOG_TAG, "the application's dispatch failed");
			logged = 1;
			rest.tv_sec = 0;
			rest.tv_nsec = MAIN_BROKEN_NS;
			nanosleep(&rest, NULL);
		}

		/* Takes what happened, in the order it happened. */
		more = kl_app_take(ds->app, &event);
		while (more) {
			main_event(ds, &event);
			more = kl_app_take(ds->app, &event);
		}

		/* The clock's part, then the screen when something changed it. */
		main_tick(ds);
		main_draw(ds);
	}
}

/*
 * Opens the application, the window and the fonts and finds the device's id.
 * Returns 1 when the program can run, 0 when it cannot.
 */
static int
main_setup(
	struct ds *ds)
{
	struct kl_app_options app_options;
	struct kl_window_options window_options;
	int error;

	/* The read-only data in place (the fonts); a package that holds none leaves the fonts missing. */
	error = android_places_unpack(keiland_android_activity());
	if (error != 0)
		__android_log_print(ANDROID_LOG_WARN, DS_LOG_TAG, "the program's data was not unpacked (%d)", error);

	/* The application, which names the folder of the program's own files. */
	memset(&app_options, 0, sizeof(app_options));
	app_options.application = "displaysink";
	ds->app = kl_app_open(&app_options);
	if (ds->app == NULL) {
		__android_log_print(ANDROID_LOG_ERROR, DS_LOG_TAG, "the application did not open (%d)", errno);
		return 0;
	}

	/* The window, in the full screen and without the keyboard. */
	memset(&window_options, 0, sizeof(window_options));
	window_options.title = "DisplaySink";
	window_options.present = KL_PRESENT_SHM;
	ds->window = kl_app_window_create(ds->app, &window_options);
	if (ds->window == NULL) {
		__android_log_print(ANDROID_LOG_ERROR, DS_LOG_TAG, "the window did not open (%d)", errno);
		return 0;
	}

	kl_window_set_fullscreen(ds->window, 1);
	kl_window_suppress_keyboard(ds->window, 1);
	kl_window_text_input(ds->window, 0);

	/* The fonts, and the id the PC knows the device by. */
	screen_init(ds);
	main_device_id(ds);

	/* Back and the confirming key are told from the others by the key hook, which reads the state. */
	keys_install(ds);

	/* The Activity is not known to be on the screen until Java says so. */
	ds->state = DS_HIDDEN;

	/* Succeeded: the program can run. */
	return 1;
}

/*
 * Reads the device's id from the app's folder, or makes one and writes it there.
 *
 * The id is what lets a PC list the same device once; it is random and lives
 * only in this app's folder.  When the file cannot be written the id made is
 * used for this run alone.
 */
static void
main_device_id(
	struct ds *ds)
{
	char directory[MAIN_PATH_MAX];
	char path[MAIN_PATH_MAX];
	char text[DS_ID_TEXT_MAX + 1U];
	unsigned char id[NETDISP_DEVICE_ID_LEN];
	FILE *file;
	size_t got;
	size_t index;
	int high;
	int low;
	int valid;
	int error;

	/* The app's own folder. */
	error = kl_app_storage_directory(ds->app, directory, sizeof(directory));
	if (error != 0) {
		__android_log_print(ANDROID_LOG_WARN, DS_LOG_TAG, "the app's folder is not known (%d)", error);
		directory[0] = '\0';
	}

	/* The id the file keeps, when it holds a whole one. */
	valid = 0;
	snprintf(path, sizeof(path), "%s/%s", directory, MAIN_ID_FILE);
	file = NULL;
	if (directory[0] != '\0')
		file = fopen(path, "r");
	if (file != NULL) {
		got = fread(text, 1U, MAIN_ID_TEXT, file);
		fclose(file);
		if (got == MAIN_ID_TEXT)
			valid = 1;
		for (index = 0U;
		     valid && index < NETDISP_DEVICE_ID_LEN;
		     index++) {
			high = main_hex_value(text[index * 2U]);
			low = main_hex_value(text[index * 2U + 1U]);
			if (high < 0 || low < 0) {
				valid = 0;
				break;
			}
			id[index] = (unsigned char)(high * 16 + low);
		}
	}

	/* A new id, kept for the next time. */
	if (!valid) {
		error = RAND_bytes(id, (int)sizeof(id));
		if (error != 1)
			__android_log_print(ANDROID_LOG_WARN, DS_LOG_TAG, "no random id (%d)", error);
		netdisp_device_id_hex(id, text);
		file = NULL;
		if (directory[0] != '\0')
			file = fopen(path, "w");
		if (file != NULL) {
			fwrite(text, 1U, MAIN_ID_TEXT, file);
			fclose(file);
		} else {
			__android_log_print(ANDROID_LOG_WARN, DS_LOG_TAG, "the id was not written");
		}
	}

	/* The id the advertisement carries. */
	memcpy(ds->device_id, id, sizeof(id));
}

/* Reports the value of a hexadecimal digit (either case), -1 for a character that is not one. */
static int
main_hex_value(
	char digit)
{
	/* The digits, then the letters in either case. */
	if (digit >= '0' && digit <= '9')
		return digit - '0';
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;
	if (digit >= 'A' && digit <= 'F')
		return digit - 'A' + 10;

	/* Not a digit. */
	return -1;
}

/* Reports the monotonic clock in milliseconds. */
static uint64_t
main_now_ms(void)
{
	struct timespec now;

	/* The clock that does not jump. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Whole milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/*
 * Makes the picture as large as the window and remembers the size.  Returns 1
 * when there is a picture to draw in, 0 when the window has no size yet.
 */
static int
main_pixels(
	struct ds *ds)
{
	uint32_t width;
	uint32_t height;
	uint32_t *pixels;
	size_t count;

	/* The window's size. */
	kl_window_size(ds->window, &width, &height);
	if (width == 0U || height == 0U)
		return 0;

	/* A picture of that size, made larger only when it has to be. */
	count = (size_t)width * (size_t)height;
	if (count > ds->pixel_capacity) {
		pixels = realloc(ds->pixels, count * sizeof(*pixels));
		if (pixels == NULL)
			return 0;
		ds->pixels = pixels;
		ds->pixel_capacity = count;
	}
	ds->width = width;
	ds->height = height;

	/* Succeeded: the picture is ready. */
	return 1;
}

/* Draws the screen of the state and shows it, when something changed it. */
static void
main_draw(
	struct ds *ds)
{
	int ready;

	/* Only a change is drawn, and nothing while the Activity is not on the screen. */
	if (!ds->redraw)
		return;
	ds->redraw = 0;
	if (ds->state == DS_HIDDEN)
		return;

	/* A picture of the window's size. */
	ready = main_pixels(ds);
	if (ready == 0)
		return;

	/* The PC's picture in a session, else the screen of the state. */
	if (ds->state == DS_SESSION)
		session_draw(ds);
	else
		screen_draw(ds);

	/* Shows the picture. */
	(void)kl_window_present(ds->window, ds->pixels, ds->width);
}

/* Handles one event of the application's queue. */
static void
main_event(
	struct ds *ds,
	const struct kl_app_event *event)
{
	/* A post of the program's own, or the window's input. */
	if (event->kind == KL_APP_POST) {
		main_post(ds, event);
		return;
	}
	if (event->kind == KL_APP_WINDOW)
		main_window_event(ds, &event->input);
}

/* Handles a post: Java's news of the Activity and the device. */
static void
main_post(
	struct ds *ds,
	const struct kl_app_event *event)
{
	int visible;

	/* The device's name, which Java posts with its own copy. */
	if (event->code == DS_POST_NAME) {
		main_post_name(ds, (char *)event->data);
		return;
	}

	/* The Activity came onto the screen or went from it. */
	if (event->code == DS_POST_VISIBLE) {
		visible = (event->data != NULL);
		if (visible && ds->state == DS_HIDDEN)
			ds_enter_wait(ds);
		if (!visible)
			ds_enter_hidden(ds);
		return;
	}

	/* An address to advertise to besides the broadcast (a test aid), which Java posts with its own copy. */
	if (event->code == DS_POST_ADV_TO) {
		main_post_advertise_to(ds, (char *)event->data);
		return;
	}

	/* News of the session's connection, posted by its thread. */
	if (event->code == RDP_TAB_POST)
		main_post_session(ds, event);
}

/* Takes the device's name Java gave and tells the PC, when the advertisement is out. */
static void
main_post_name(
	struct ds *ds,
	char *text)
{
	/* The name, cut to what the advertisement can hold. */
	if (text == NULL)
		return;
	snprintf(ds->name, sizeof(ds->name), "%s", text);
	free(text);

	/* The advertisement says the new name from the next one, with the same key. */
	if (ds->state == DS_WAIT || ds->state == DS_CONFIRM)
		main_sink_update(ds, ds->sink_width, ds->sink_height);
	ds->redraw = 1;
}

/* Takes the address to advertise to besides the broadcast and gives it to the sink when one is open. */
static void
main_post_advertise_to(
	struct ds *ds,
	char *text)
{
	struct in_addr address;
	int status;

	/* The address, read from its text. */
	if (text == NULL)
		return;
	status = inet_pton(AF_INET, text, &address);
	free(text);
	if (status != 1)
		return;
	ds->advertise_to = address.s_addr;

	/* An advertisement that is already out goes there too. */
	if (ds->sink != NULL)
		(void)netdisp_sink_add_target(ds->sink, ds->advertise_to, NETDISP_DISCOVERY_PORT);
}

/*
 * Handles the connection's news: a first picture ends the connecting, an end of
 * the connection ends the session, and a new picture is shown.
 */
static void
main_post_session(
	struct ds *ds,
	const struct kl_app_event *event)
{
	char status[DS_TEXT_MAX];
	const char *reason;
	unsigned ready;
	int has_frame;

	/* What is new, when the post is the current session's. */
	ready = session_post(ds, event);
	if (ready == 0U)
		return;

	/* While connecting: an end is a failure to show, a first picture is the session's start. */
	if (ds->state == DS_CONNECTING) {
		if ((ready & TERMINAL_READY_EXIT) != 0U) {
			reason = session_status(ds, status, sizeof(status));
			if (reason == NULL)
				reason = "The connection ended.";
			ds_enter_error(ds, reason);
			return;
		}
		if ((ready & TERMINAL_READY_OUTPUT) != 0U) {
			has_frame = session_has_frame(ds);
			if (has_frame)
				ds_enter_session(ds);
		}
		return;
	}

	/* In a session: an end goes back to waiting, a new picture is drawn and the screen is kept on. */
	if (ds->state == DS_SESSION) {
		if ((ready & TERMINAL_READY_EXIT) != 0U) {
			ds_enter_wait(ds);
			return;
		}
		if ((ready & TERMINAL_READY_OUTPUT) != 0U) {
			ds->output_ms = main_now_ms();
			main_screen_on(ds, 1);
			ds->redraw = 1;
		}
	}
}

/* Handles an input or a change of the window. */
static void
main_window_event(
	struct ds *ds,
	const struct kl_window_event *input)
{
	uint32_t width;
	uint32_t height;

	/* A new size is told to the PC, which draws for it; a new size, scale or focus is drawn again. */
	if (input->kind == KL_WINDOW_RESIZE) {
		if (ds->state == DS_CONNECTING || ds->state == DS_SESSION) {
			kl_window_size(ds->window, &width, &height);
			session_resize(ds, width, height);
		}
		ds->redraw = 1;
		return;
	}
	if (input->kind == KL_WINDOW_SCALE || input->kind == KL_WINDOW_FOCUS) {
		ds->redraw = 1;
		return;
	}

	/* A key, and the pointer and the fingers. */
	if (input->kind == KL_WINDOW_KEY) {
		main_key(ds, input);
		return;
	}
	main_touch(ds, input);
}

/* Handles a key of the keyboard or the remote control (the key hook made Back and the confirming key private codes). */
static void
main_key(
	struct ds *ds,
	const struct kl_window_event *input)
{
	/* Back is acted on once, at its press. */
	if (input->code == DS_KEY_BACK) {
		if (input->pressed && !input->repeated)
			main_back(ds);
		return;
	}

	/* The confirming key allows a PC, and in a session is the PC's Enter. */
	if (input->code == DS_KEY_SELECT) {
		main_select(ds, input);
		return;
	}

	/* Everything else the user types goes to the PC while connecting or connected (its releases and repeats too). */
	if (ds->state == DS_CONNECTING || ds->state == DS_SESSION) {
		session_input(ds, input);
		return;
	}

	/* The question: a key is acted on once, at its press. */
	if (!input->pressed || input->repeated)
		return;

	/* Enter allows the PC that asks and Escape refuses it. */
	if (ds->state != DS_CONFIRM)
		return;
	if (input->code == DS_KEY_ENTER)
		ds_enter_connecting(ds);
	else if (input->code == DS_KEY_ESC)
		ds_enter_wait(ds);
}

/*
 * Handles Back: it refuses a PC, cancels a connection and skips an error; in a
 * session the first Back only says "again" for a few seconds (the PC never
 * sees it) and a second Back in that time disconnects.
 */
static void
main_back(
	struct ds *ds)
{
	uint64_t now;

	/* The question, the connecting and the error go back to waiting. */
	if (ds->state == DS_CONFIRM || ds->state == DS_CONNECTING || ds->state == DS_ERROR) {
		ds_enter_wait(ds);
		return;
	}

	/* Nothing else is Back's (the waiting screens leave the app by the system's own Back). */
	if (ds->state != DS_SESSION)
		return;

	/* The second Back in time disconnects. */
	now = main_now_ms();
	if (ds->back_until_ms != 0U && now < ds->back_until_ms) {
		ds_enter_wait(ds);
		return;
	}

	/* The first Back asks for another one, and says so over the picture. */
	ds->back_until_ms = now + DS_BAND_BACK_MS;
	ds->band_until_ms = ds->back_until_ms;
	snprintf(ds->band_text, sizeof(ds->band_text), "Press Back again to disconnect.");
	ds->redraw = 1;
}

/*
 * Handles the remote control's confirming key: it allows the PC that asks, and
 * in a session it is the PC's Enter, pressed and released with the key.
 */
static void
main_select(
	struct ds *ds,
	const struct kl_window_event *input)
{
	/* The question: allowed at the press. */
	if (ds->state == DS_CONFIRM) {
		if (input->pressed && !input->repeated)
			ds_enter_connecting(ds);
		return;
	}

	/* Nothing but a session has a use for it. */
	if (ds->state != DS_SESSION)
		return;

	/* The press is the PC's Enter pressed (a repeat is not pressed again). */
	if (input->pressed) {
		if (input->repeated || ds->select_down)
			return;
		session_key(ds, DS_KEY_ENTER, 1);
		ds->select_down = 1;
		return;
	}

	/* The release is the PC's Enter released, if the press was sent. */
	if (ds->select_down) {
		session_key(ds, DS_KEY_ENTER, 0);
		ds->select_down = 0;
	}
}

/* Handles the pointer and the fingers: the question's two buttons are touched or clicked at their release. */
static void
main_touch(
	struct ds *ds,
	const struct kl_window_event *input)
{
	int which;
	int x;
	int y;

	/* The pointer and the fingers are the PC's while connecting or connected. */
	if (ds->state == DS_CONNECTING || ds->state == DS_SESSION) {
		session_input(ds, input);
		return;
	}

	/* The pointer's place is kept for a button's release. */
	if (input->kind == KL_WINDOW_MOTION) {
		ds->pointer_x = (int32_t)input->x;
		ds->pointer_y = (int32_t)input->y;
		return;
	}

	/* Only the question takes touches here. */
	if (ds->state != DS_CONFIRM)
		return;

	/* Where a finger lifted or the left button was released. */
	if (input->kind == KL_WINDOW_TOUCH_UP) {
		x = (int)input->x;
		y = (int)input->y;
	} else if (input->kind == KL_WINDOW_BUTTON && !input->pressed && input->code == KL_BUTTON_LEFT) {
		x = ds->pointer_x;
		y = ds->pointer_y;
	} else {
		return;
	}

	/* The button there, if any. */
	which = screen_confirm_hit(ds, x, y);
	if (which == 1)
		ds_enter_connecting(ds);
	else if (which == 2)
		ds_enter_wait(ds);
}

/* Does what the clock asks of the state. */
static void
main_tick(
	struct ds *ds)
{
	unsigned width;
	unsigned height;
	uint64_t now;

	/* The time the state's work is judged by. */
	now = main_now_ms();

	/* The window's size is known: the waiting can start. */
	if (ds->state == DS_STARTING) {
		keiland_android_native_screen(&width, &height);
		if (width != 0U && height != 0U)
			ds_enter_wait(ds);
		return;
	}

	/* Listening for a PC. */
	if (ds->state == DS_WAIT) {
		main_tick_listen(ds, now);
		return;
	}

	/* Asking about a PC (the listening goes on). */
	if (ds->state == DS_CONFIRM) {
		main_tick_confirm(ds, now);
		return;
	}

	/* The connection's first picture did not come in time. */
	if (ds->state == DS_CONNECTING) {
		if (now >= ds->deadline_ms)
			ds_enter_error(ds, "The PC did not answer.");
		return;
	}

	/* The failure has been shown long enough. */
	if (ds->state == DS_ERROR) {
		if (now >= ds->deadline_ms)
			ds_enter_wait(ds);
		return;
	}

	/* A session: the notice goes when its time is up, and the screen is let go when the PC's picture has not changed for long. */
	if (ds->state == DS_SESSION) {
		if (ds->band_until_ms != 0U && now >= ds->band_until_ms) {
			ds->band_until_ms = 0U;
			ds->band_text[0] = '\0';
			ds->redraw = 1;
		}
		if (ds->screen_on && now - ds->output_ms >= DS_IDLE_MS)
			main_screen_on(ds, 0);
	}
}

/* The waiting's part of the tick: a changed screen size, the advertisement's turn, a PC's offer. */
static void
main_tick_listen(
	struct ds *ds,
	uint64_t now)
{
	struct rdp_host_entry target;
	unsigned width;
	unsigned height;
	int error;

	/* The window's size changed: the advertisement says the new size. */
	keiland_android_native_screen(&width, &height);
	if (width != 0U && height != 0U && (width != ds->sink_width || height != ds->sink_height))
		main_sink_update(ds, width, height);

	/* Advertises again when the interval has passed. */
	if (now - ds->advertised_ms >= NETDISP_SINK_ADV_MS) {
		netdisp_sink_advertise(ds->sink);
		ds->advertised_ms = now;
	}

	/* A PC's offer. */
	memset(&target, 0, sizeof(target));
	error = netdisp_sink_receive(ds->sink, &target);
	if (error == 0) {
		ds_enter_confirm(ds, &target);
		return;
	}
	OPENSSL_cleanse(&target, sizeof(target));
	if (error == EIO)
		ds_enter_error(ds, "The network socket failed.");
}

/* The question's part of the tick: the answer's time, the advertisement's turn, offers that are not the one asked about. */
static void
main_tick_confirm(
	struct ds *ds,
	uint64_t now)
{
	struct rdp_host_entry other;
	unsigned width;
	unsigned height;
	unsigned seconds;
	int error;

	/* No answer in time is a refusal. */
	if (now >= ds->deadline_ms) {
		ds_enter_wait(ds);
		return;
	}

	/* The window's size changed: the advertisement says the new size. */
	keiland_android_native_screen(&width, &height);
	if (width != 0U && height != 0U && (width != ds->sink_width || height != ds->sink_height))
		main_sink_update(ds, width, height);

	/* Advertises again when the interval has passed. */
	if (now - ds->advertised_ms >= NETDISP_SINK_ADV_MS) {
		netdisp_sink_advertise(ds->sink);
		ds->advertised_ms = now;
	}

	/* Another offer is read and thrown away: the user is answering the first. */
	memset(&other, 0, sizeof(other));
	error = netdisp_sink_receive(ds->sink, &other);
	OPENSSL_cleanse(&other, sizeof(other));
	if (error == EIO) {
		ds_enter_error(ds, "The network socket failed.");
		return;
	}

	/* The seconds left are shown, so the screen is drawn again when they change. */
	seconds = (unsigned)((ds->deadline_ms - now + 999U) / 1000U);
	if (seconds != ds->confirm_seconds) {
		ds->confirm_seconds = seconds;
		ds->redraw = 1;
	}
}

/*
 * Opens the sink the advertisement and the offers go through, as the device is
 * now: its name, its id and the screen's size.  Returns 0, or an error with
 * the text of what failed in *why.
 */
static int
main_sink_open(
	struct ds *ds,
	const char **why)
{
	struct netdisp_sink_options options;
	unsigned width;
	unsigned height;
	int error;

	/* What the advertisement says: the name (when Java has given one), the id and the size. */
	keiland_android_native_screen(&width, &height);
	memset(&options, 0, sizeof(options));
	if (ds->name[0] != '\0')
		options.name = ds->name;
	options.device_id = ds->device_id;
	options.width = width;
	options.height = height;
	options.scale120 = 120U;

	/* The sink. */
	error = netdisp_sink_open(&options, &ds->sink, why);
	if (error != 0)
		return error;
	ds->sink_width = width;
	ds->sink_height = height;

	/* The extra address to advertise to, when one was given. */
	if (ds->advertise_to != 0U)
		(void)netdisp_sink_add_target(ds->sink, ds->advertise_to, NETDISP_DISCOVERY_PORT);

	/* Succeeded: the device can be advertised. */
	return 0;
}

/* Closes the sink, which wipes its key. */
static void
main_sink_close(
	struct ds *ds)
{
	/* Nothing to close. */
	if (ds->sink == NULL)
		return;

	/* The socket is closed and the key forgotten. */
	netdisp_sink_close(ds->sink);
	ds->sink = NULL;
}

/* Tells the advertisement a new name and size, keeping the key so that an offer already on its way still opens. */
static void
main_sink_update(
	struct ds *ds,
	unsigned width,
	unsigned height)
{
	struct netdisp_sink_options options;
	int error;

	/* A sink to change. */
	if (ds->sink == NULL)
		return;

	/* The device as it is now. */
	memset(&options, 0, sizeof(options));
	if (ds->name[0] != '\0')
		options.name = ds->name;
	options.width = width;
	options.height = height;
	options.scale120 = 120U;

	/* The new advertisement; the old one stays when it does not encode. */
	error = netdisp_sink_update(ds->sink, &options);
	if (error != 0)
		return;
	ds->sink_width = width;
	ds->sink_height = height;
}

/* Forgets the PC that was being asked about, with the password its offer carried. */
static void
main_pending_clear(
	struct ds *ds)
{
	/* The credentials are wiped, not only dropped. */
	OPENSSL_cleanse(&ds->pending, sizeof(ds->pending));
	ds->sender[0] = '\0';
}

/* Keeps the screen on (or lets it dim) through Java, once for each change. */
static void
main_screen_on(
	struct ds *ds,
	int on)
{
	/* A change only. */
	if (ds->screen_on == on)
		return;

	/* Java sets or clears the window's flag. */
	ds->screen_on = on;
	ds_keep_screen_on(on);
}

/* Moves to a state and asks for the screen to be drawn again: the only place the state is written. */
static void
ds_set_state(
	struct ds *ds,
	enum ds_state state)
{
	/* The state, and the screen that shows it; the change is written to the system's log for whoever looks into a failure. */
	ds->state = state;
	ds->redraw = 1;
	__android_log_print(ANDROID_LOG_INFO, DS_LOG_TAG, "state %d", (int)state);
}

/*
 * Starts (or goes back to) waiting for a PC.  When the window's size is not
 * known yet, waits for that first.
 */
static void
ds_enter_wait(
	struct ds *ds)
{
	const char *why;
	unsigned width;
	unsigned height;
	int error;

	/* Whatever came before ends: a session is hung up, the screen may dim and the PC that was asked about is forgotten. */
	session_stop(ds);
	main_screen_on(ds, 0);
	main_pending_clear(ds);

	/* The size of the window decides what the advertisement says, so it is awaited. */
	keiland_android_native_screen(&width, &height);
	if (width == 0U || height == 0U) {
		main_sink_close(ds);
		ds_set_state(ds, DS_STARTING);
		return;
	}

	/* A sink, when the state before did not leave one open (the question leaves it open, so the same key goes on). */
	if (ds->sink == NULL) {
		why = NULL;
		error = main_sink_open(ds, &why);
		if (error != 0) {
			if (why == NULL)
				why = "Could not start listening.";
			ds_enter_error(ds, why);
			return;
		}
	}

	/* Waiting: the first advertisement goes out at once. */
	ds_set_state(ds, DS_WAIT);
	netdisp_sink_advertise(ds->sink);
	ds->advertised_ms = main_now_ms();
}

/*
 * Asks the user whether to allow the PC that answered.  The listening goes on
 * (the same key), so the PC's offer is not lost, and the offer's password is
 * taken into the state and wiped from the caller's copy.
 */
static void
ds_enter_confirm(
	struct ds *ds,
	struct rdp_host_entry *target)
{
	uint64_t now;

	/* The PC, kept; the caller's copy is wiped. */
	ds->pending = *target;
	OPENSSL_cleanse(target, sizeof(*target));
	snprintf(ds->sender, sizeof(ds->sender), "%s", ds->pending.host_name);

	/* The answer is due in a few seconds. */
	now = main_now_ms();
	ds->deadline_ms = now + DS_CONFIRM_MS;
	ds->confirm_seconds = DS_CONFIRM_MS / 1000U;
	ds_set_state(ds, DS_CONFIRM);
}

/*
 * Starts the connection to the PC that was allowed.  The listening ends (the
 * PC has the offer's key and needs no more advertisements), and the credentials
 * are wiped as soon as the worker has its own copy.
 */
static void
ds_enter_connecting(
	struct ds *ds)
{
	int error;

	/* The listening is closed: the key is not needed again. */
	main_sink_close(ds);

	/* The worker thread connects with the offer's credentials. */
	error = session_start(ds, &ds->pending);
	OPENSSL_cleanse(ds->pending.password, sizeof(ds->pending.password));
	if (error != 0) {
		ds_enter_error(ds, "Could not start the connection.");
		return;
	}

	/* The first picture is awaited for a limited time. */
	ds->deadline_ms = main_now_ms() + DS_CONNECT_MS;
	ds_set_state(ds, DS_CONNECTING);
}

/* The PC's first picture came: shows it, keeps the screen on and tells the user how to leave for a few seconds. */
static void
ds_enter_session(
	struct ds *ds)
{
	uint64_t now;

	/* The picture is on the screen, so the screen stays on. */
	main_screen_on(ds, 1);
	now = main_now_ms();
	ds->output_ms = now;

	/* The notice that says how to leave. */
	snprintf(ds->band_text, sizeof(ds->band_text), "Connected to %s. Press Back twice to disconnect.", ds->sender);
	ds->band_until_ms = now + DS_BAND_FIRST_MS;
	ds->back_until_ms = 0U;
	ds_set_state(ds, DS_SESSION);
}

/* Shows a failure for a few seconds; the listening is closed so that no offer is taken meanwhile. */
static void
ds_enter_error(
	struct ds *ds,
	const char *text)
{
	/* Whatever was going on ends. */
	session_stop(ds);
	main_sink_close(ds);
	main_screen_on(ds, 0);
	main_pending_clear(ds);

	/* The failure and when it goes. */
	__android_log_print(ANDROID_LOG_INFO, DS_LOG_TAG, "error: %s", text);
	snprintf(ds->error_text, sizeof(ds->error_text), "%s", text);
	ds->deadline_ms = main_now_ms() + DS_ERROR_MS;
	ds_set_state(ds, DS_ERROR);
}

/* The Activity left the screen: nothing is listened to and nothing is held. */
static void
ds_enter_hidden(
	struct ds *ds)
{
	/* Whatever was going on ends. */
	session_stop(ds);
	main_sink_close(ds);
	main_screen_on(ds, 0);
	main_pending_clear(ds);
	ds_set_state(ds, DS_HIDDEN);
}
