/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Network Display discovery and encrypted offer receiver for mikuterm
 * (Win32, Android, and zedBSD).
 *
 * The tab is the terminal's face of Display Mode: it opens the receiving
 * side core (netdisp-sink), writes the waiting screen into the session,
 * advertises and looks for an offer every 200 ms, and ends on an offer, on
 * Esc, Ctrl+C or Ctrl+D, or when the tab closes.  The socket, the key and
 * the wire format belong to the core.
 */

#include "netdisp-tab.h"
#include "netdisp-sink.h"

#ifdef __ANDROID__
#include "apps/libkeiland/android/keiland-android.h"
#endif

#ifdef _WIN32
#include <winsock2.h>
#else
#include <unistd.h>
#endif

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int nd_check_cancel(struct mikuterm_session *session, int *out_closing);

static int
nd_wait_cancel_after_error(
	struct mikuterm_session *session,
	const char *err_msg)
{
	struct kl_socket_wait wait;
	size_t ready = 0U;
	int closing = 0;

	session_say_line(session, "\033[0m\033[?2004l\033[2J\033[H\033[?25hDisplaySink (Display Mode) -- Error");
	session_say_line(session, err_msg);
	session_say_line(session, "Press Esc or Ctrl+C to return.");
	for (;;) {
		if (nd_check_cancel(session, &closing)) {
			kl_mutex_lock(&session->lock);
			session->target_mode = 0;
			kl_mutex_unlock(&session->lock);
			session_post(session);
			return ECANCELED;
		}
		if (closing) {
			kl_mutex_lock(&session->lock);
			session->target_mode = 0;
			kl_mutex_unlock(&session->lock);
			session_post(session);
			return EPIPE;
		}
		wait.socket = NULL;
		wait.waker = session->waker;
		wait.events = KL_SOCKET_READABLE;
		wait.ready = 0U;
		(void)kl_socket_poll(&wait, 1U, 200, &ready);
	}
}

static int
nd_check_cancel(
	struct mikuterm_session *session,
	int *out_closing)
{
	int cancelled = 0;
	int closing = 0;
	size_t i;

	kl_mutex_lock(&session->lock);
	closing = session->closing || session->ended;
	for (i = 0U; i < session->input_length; i++) {
		uint8_t c = session->input[i];
		if (c == 0x1BU || c == 0x03U || c == 0x04U) {
			cancelled = 1;
			break;
		}
	}
	session->input_length = 0U;
	kl_mutex_unlock(&session->lock);

	*out_closing = closing;
	return cancelled;
}

int
netdisp_wait_and_receive(
	struct mikuterm_session *session,
	struct rdp_host_entry *out_target)
{
	struct netdisp_sink_options options;
	struct netdisp_sink *sink;
	struct netdisp_adv adv;
	struct kl_socket_wait wait;
	char host_buf[128];
	char fp[10];
	char bcast_list[192];
	char msg[256];
	const char *why;
	size_t ready;
	unsigned sw;
	unsigned sh;
	unsigned tick_ms;
	int closing;
	int status;
	int rc;
#ifdef _WIN32
	WSADATA wsa;
#endif

	if (session == NULL || out_target == NULL)
		return EINVAL;

	/* Marks the session as showing Display Mode, so the terminal draws it full screen. */
	kl_mutex_lock(&session->lock);
	session->target_mode = 1;
	kl_mutex_unlock(&session->lock);
	session_post(session);

#ifdef _WIN32
	/* Starts Winsock, which the machine's name cannot be read without. */
	status = WSAStartup(MAKEWORD(2, 2), &wsa);
	if (status != 0)
		return nd_wait_cancel_after_error(session, "WSAStartup failed.");
#endif

	/* Names the device after the machine, or mikuterm when it has no name. */
	memset(host_buf, 0, sizeof(host_buf));
	if (gethostname(host_buf, sizeof(host_buf) - 1U) != 0 || host_buf[0] == '\0')
		snprintf(host_buf, sizeof(host_buf), "mikuterm");

	/* Asks for the size of the screen, from the system where it knows it and from the session otherwise. */
	sw = 0U;
	sh = 0U;
#ifdef __ANDROID__
	keiland_android_native_screen(&sw, &sh);
#endif
	if (sw == 0U || sh == 0U) {
		kl_mutex_lock(&session->lock);
		sw = session->width;
		sh = session->height;
		kl_mutex_unlock(&session->lock);
	}

	/* Opens the receiving side with a fresh key and a random device id. */
	memset(&options, 0, sizeof(options));
	options.name = host_buf;
	options.device_id = NULL;
	options.width = sw;
	options.height = sh;
	options.scale120 = 0U;
	why = NULL;
	sink = NULL;
	status = netdisp_sink_open(&options, &sink, &why);
	if (status != 0) {
		if (why == NULL)
			why = "Failed to start Display Mode.";

		return nd_wait_cancel_after_error(session, why);
	}

	/* Writes the waiting screen: the name, the code to compare with the PC's, and where it is heard. */
	netdisp_sink_adv(sink, &adv);
	netdisp_sink_fingerprint(sink, fp);
	netdisp_sink_broadcasts(sink, bcast_list, sizeof(bcast_list));
	session_say_line(session, "\033[0m\033[?2004l\033[2J\033[H\033[?25hDisplaySink (Display Mode) -- Waiting for PC...");
	snprintf(msg, sizeof(msg), "Device: %s", adv.device_name);
	session_say_line(session, msg);
	snprintf(msg, sizeof(msg), "Verification Code: %s", fp);
	session_say_line(session, msg);
	snprintf(msg, sizeof(msg), "Broadcast: %s (UDP %u)", bcast_list, (unsigned)NETDISP_DISCOVERY_PORT);
	session_say_line(session, msg);
	session_say_line(session, "Select this device in zedBSD Settings -> Display.");
	session_say_line(session, "Press Esc or Ctrl+C to return.");

	/* Waits for an offer, advertising every NETDISP_SINK_ADV_MS and looking every 200 ms. */
	tick_ms = NETDISP_SINK_ADV_MS;
	rc = EIO;
	for (;;) {
		closing = 0;

		/* Ends the wait when the user cancels or the tab closes. */
		if (nd_check_cancel(session, &closing)) {
			rc = ECANCELED;
			break;
		}
		if (closing) {
			rc = EPIPE;
			break;
		}

		/* Advertises again when it is time. */
		if (tick_ms >= NETDISP_SINK_ADV_MS) {
			netdisp_sink_advertise(sink);
			tick_ms = 0U;
		}

		/* Looks for an offer; an offer fills the target and ends the wait. */
		status = netdisp_sink_receive(sink, out_target);
		if (status == 0) {
			rc = 0;
			break;
		}
		if (status != EAGAIN) {
			rc = EIO;
			break;
		}

		/* Sleeps until the tab is woken or 200 ms pass. */
		wait.socket = NULL;
		wait.waker = session->waker;
		wait.events = KL_SOCKET_READABLE;
		wait.ready = 0U;
		ready = 0U;
		(void)kl_socket_poll(&wait, 1U, 200, &ready);
		tick_ms += 200U;
	}

	/* Closes the receiving side, which wipes its key. */
	netdisp_sink_close(sink);

	/* Takes Display Mode off the session when no offer came. */
	if (rc != 0) {
		kl_mutex_lock(&session->lock);
		session->target_mode = 0;
		kl_mutex_unlock(&session->lock);
		session_post(session);
	}

	/* Reports the offer (0), the cancel, the close or the failure. */
	return rc;
}
