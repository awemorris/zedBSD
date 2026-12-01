/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DisplaySink's body on Android and what its files tell one another.
 *
 * The app turns the device into a display for a PC on the network.  It is one
 * window of libkeiland's Android layer and a small state machine run by the
 * program's native thread (M): it waits for a PC (the advertisement of
 * netdisp-sink), asks the user whether to allow the PC that answered, then
 * shows the PC's screen (the RDP client of mikuterm's RDP tab) until the PC
 * or the user ends it.  What the user sees outside the PC's own screen is
 * drawn by screen.c, the PC's session is session.c's, and keys.c tells the
 * Back and the confirming keys of a remote control from the others.
 *
 * Everything below runs on M.  The Java side and the connection's threads
 * only post events for M (keiland_post_app, kl_app_post), so the state
 * changes in one thread and in the order the events were queued.
 */

#ifndef DISPLAYSINK_H
#define DISPLAYSINK_H

#include "apps/libkeiland/android/keiland-android.h"

#include "apps/mikuterm-common/netdisp-sink.h"
#include "apps/mikuterm-common/rdp-hosts.h"
#include "apps/mikuterm-common/rdp-tab.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/* The tag the program's lines carry in the system's log. */
#define DS_LOG_TAG		"displaysink"

/* The codes of the posts the Java side makes with keiland_post_app. */
#define DS_POST_NAME		0x64730001U
#define DS_POST_VISIBLE		0x64730002U
#define DS_POST_ADV_TO		0x64730003U

/*
 * The keys the key hook turns the remote control's Back and its confirming keys
 * into (evdev's KEY_BACK and KEY_SELECT; they are never sent to the PC).
 */
#define DS_KEY_BACK		158U
#define DS_KEY_SELECT		353U

/* The evdev codes sent to the PC for the confirming key: KEY_ENTER. */
#define DS_KEY_ENTER		28U

/* The evdev code of KEY_ESC, which confirms nothing and denies a confirmation. */
#define DS_KEY_ESC		1U

/* How long a connection is asked about, how long it may take to show the first picture, and how long an error stays, in milliseconds. */
#define DS_CONFIRM_MS		10000U
#define DS_CONNECT_MS		30000U
#define DS_ERROR_MS		5000U

/* How long the screen stays on when the PC's picture does not change, in milliseconds. */
#define DS_IDLE_MS		300000U

/* How long the first notice of a session stays, and how long the notice after one Back, in milliseconds. */
#define DS_BAND_FIRST_MS	4000U
#define DS_BAND_BACK_MS		3000U

/* The longest device name kept (the advertisement keeps 63 bytes of it) and the longest notice or error text, with the NUL. */
#define DS_NAME_MAX		64U
#define DS_TEXT_MAX		256U

/* The longest list of addresses the screen shows, with the NUL. */
#define DS_ADDRESS_MAX		128U

/* How long the device's id is in text (hexadecimal), with the NUL. */
#define DS_ID_TEXT_MAX		33U

/*
 * What the app is doing, which is also what the screen shows.
 *
 * HIDDEN: the Activity is not on the screen and nothing is listened to.
 * STARTING: on the screen but the window's size is not known yet.
 * WAIT: advertising and listening for a PC.  CONFIRM: a PC answered and the
 * user is asked.  CONNECTING: allowed, the first picture is awaited.
 * SESSION: the PC's picture is shown.  ERROR: a failure is shown for a few
 * seconds.
 */
enum ds_state {
	DS_HIDDEN,
	DS_STARTING,
	DS_WAIT,
	DS_CONFIRM,
	DS_CONNECTING,
	DS_SESSION,
	DS_ERROR
};

/*
 * The whole state of the app: one instance for the process.
 *
 * Only M reads and writes it (the key hook reads state and nothing else of
 * it, also on M).  The window and the fonts live as long as the process; the
 * sink lives while the app listens (it is closed in every state but WAIT and
 * CONFIRM, and in CONNECTING only until the PC's connection starts); the tab
 * lives from the connection's start to its stop.
 */
struct ds {
	/* The application, its one window, and the fonts the screens are written with. */
	struct kl_app *app;
	struct kl_window *window;
	struct kl_text text;
	int have_text;

	/* The picture the screens are drawn into, as large as the window, and whether it must be drawn again. */
	uint32_t *pixels;
	size_t pixel_capacity;
	uint32_t width;
	uint32_t height;
	int redraw;

	/* What the app is doing, and when the state's time runs out (milliseconds of the monotonic clock). */
	enum ds_state state;
	uint64_t deadline_ms;

	/* The text of the last failure, shown in ERROR. */
	char error_text[DS_TEXT_MAX];

	/* How the PC knows the device: its name (empty until Java tells it), its id, and an extra address to advertise to (network order, 0 for none). */
	char name[DS_NAME_MAX];
	uint8_t device_id[NETDISP_DEVICE_ID_LEN];
	uint32_t advertise_to;

	/* The listening: the sink, when the advertisement was last sent, and the size the advertisement says. */
	struct netdisp_sink *sink;
	uint64_t advertised_ms;
	unsigned sink_width;
	unsigned sink_height;

	/* The PC that answered and waits for the user's answer, its address as the screens show it, and the seconds of the answer's time shown last. */
	struct rdp_host_entry pending;
	char sender[DS_ADDRESS_MAX];
	unsigned confirm_seconds;

	/* The PC's session: its tab, the number its posts carry, and when its picture last changed. */
	struct rdp_tab *tab;
	uint32_t post_id;
	uint64_t output_ms;
	int screen_on;

	/* The notice over the picture and when it goes; until when a second Back disconnects (0: none asked yet); the confirming key's press that was sent to the PC and not yet released. */
	char band_text[DS_TEXT_MAX];
	uint64_t band_until_ms;
	uint64_t back_until_ms;
	int select_down;

	/* The pointer's last place, which a button or the wheel is given. */
	int32_t pointer_x;
	int32_t pointer_y;
};

/* The program's body (displaysink.c): runs on M and does not return. */
void displaysink_main(void);

/* Keeps the screen on (on is not 0) or lets it dim, through Java (bridge-jni.c). */
void ds_keep_screen_on(int on);

/* The fonts and the screens (screen.c). */
void screen_init(struct ds *ds);
void screen_draw(struct ds *ds);
void screen_overlay(struct ds *ds, const char *text);
int screen_confirm_hit(const struct ds *ds, int x, int y);

/* The PC's session (session.c). */
int session_start(struct ds *ds, const struct rdp_host_entry *target);
unsigned session_post(struct ds *ds, const struct kl_app_event *event);
int session_has_frame(struct ds *ds);
const char *session_status(struct ds *ds, char *buffer, size_t size);
void session_draw(struct ds *ds);
void session_input(struct ds *ds, const struct kl_window_event *event);
void session_resize(struct ds *ds, unsigned width, unsigned height);
void session_key(struct ds *ds, uint32_t code, int pressed);
void session_stop(struct ds *ds);

/* The key hook (keys.c): installed once, reads the state it is given. */
void keys_install(const struct ds *ds);

#endif
