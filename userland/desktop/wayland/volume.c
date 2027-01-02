/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound volume in the glass look's system bar: an icon left of the
 * network's that shows the volume (a speaker with no to three waves, a cross
 * when muted, struck through and pale with no sound).
 *
 * The volume's slider and mute button are in the system indicator's popup
 * (status-panel.c).  The wheel over the icon moves the volume by
 * VOLUME_WHEEL_STEP a notch.  The keyboard's volume keys move it by
 * VOLUME_KEY_STEP a press and switch mute, whatever window has the focus.
 * A wheel notch, a key's press, the end of a drag or of a key's repeat, and
 * switching mute off each play audiod's short feedback sound once; the
 * steps of a drag or a repeat play none (BUG-170, 2026-10-04 user: once,
 * when the slider is let go).
 *
 * During a session audiod alone holds the volume: the system bar and
 * Settings' Sound page both set it there and follow what it reports, and
 * nothing is written to a file while the user changes it (BUG-161,
 * ws100-p012; 2026-10-03 user: no I/O for each change, keep it at the end
 * of the session).  The user's preferences (sound.volume, sound.muted) are
 * read once, when audiod is first reached, and applied; the volume is
 * written back once, when the session ends (Log Out, or the compositor told to
 * stop), and only when it differs from what the file holds.  A volume
 * changed after a power cut or a crash is lost, which the user accepted.
 *
 * The Sound page of the system indicator's popup (kwl_status_sound_page) is
 * here too, with this state: the outputs at the left and the microphones at
 * the right, each chosen by a press, and the volume's slider and mute button
 * in the page's head.
 *
 * All of it goes through libkeiland-backend (kl_backend_audio_*, ws131-p004):
 * The compositor never speaks audiod's protocol, and nothing here waits for it.
 * The kept volume is the compositor's settings store's (settings.c, WS135):
 * the store gives the volume the file held, takes audiod's volume as the
 * session's, and writes it at the session's end.  A client's set of the
 * volume (kl_system_settings_v1) comes here as kwl_volume_request.
 */

#include "glass.h"
#include "titlebar.h"
#include "notify-view.h"
#include "settings-store.h"
#include "status-page.h"
#include <keiland/keiland.h>

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The evdev codes of the volume keys. */
#define VOLUME_KEY_MUTE		113U
#define VOLUME_KEY_DOWN		114U
#define VOLUME_KEY_UP		115U

/* The Sound page's places: choosing an output at the left, or a microphone at the right. */
#define SOUND_PAGE_OUTPUT	1U
#define SOUND_PAGE_MICROPHONE	2U

/* A line of the Sound page: its words from the pane's left, as a heading's stand, and their baseline below the line's middle. */
#define SOUND_PAGE_INSET	10
#define SOUND_PAGE_BASELINE	5

/* The wheel: percent a notch (kwl_seat_axis counts notches, as evdev's wheel does). */
#define VOLUME_WHEEL_STEP	5

/* The volume keys: percent a press, or a repeat while one is held. */
#define VOLUME_KEY_STEP		5

/* How often a drag sends the volume, in milliseconds. */
#define VOLUME_SEND_MS		50U

/* The preferences' keys. */
#define VOLUME_KEY_VOLUME	"sound.volume"
#define VOLUME_KEY_MUTED	"sound.muted"
#define VOLUME_KEY_OUTPUT	"sound.output"
#define VOLUME_KEY_INPUT	"sound.input"
#define VOLUME_KEY_FORMAT	"sound.format"

/*
 * The volume's side of the system bar: audiod's link in libkeiland (made
 * on the desktop's first tick), what it last reported, the volume shown
 * (while a drag or a wheel leads, ahead of audiod's report), where the icon
 * was drawn on each output's bar (the system bar's and each head's) and its
 * size, whether a held volume key has repeated, the time of the last send,
 * and whether a volume is waiting to be sent.
 *
 * restored is set once the preferences' volume has been applied (on the
 * first connection to audiod); an audiod reached again later gets the
 * session's volume instead.  kept, kept_value and kept_muted are what the
 * file holds as far as the compositor knows (read at the start, written at the
 * end), so that the end writes only a volume that changed.
 */
struct volume_view {
	struct kl_backend_audio *audio;
	unsigned opened;
	struct kl_backend_audio_state state;
	struct kl_backend_audio_endpoint endpoints[KL_BACKEND_AUDIO_ENDPOINTS_MAX];
	size_t endpoint_count;
	struct kl_backend_audio_format formats[KL_BACKEND_AUDIO_FORMATS_MAX];
	size_t format_count;
	unsigned value;
	unsigned muted;
	struct kwl_plane_places icons;
	int32_t icon_width;
	int32_t icon_height;
	unsigned icon_logged;
	unsigned key_repeated;
	uint64_t sent_ms;
	unsigned send_waiting;
	unsigned applied;
	unsigned restored;
	unsigned route_restored;
	unsigned format_restored;
	unsigned kept;
	unsigned kept_value;
	unsigned kept_muted;
	char kept_output[KL_BACKEND_AUDIO_KEY_MAX];
	char kept_input[KL_BACKEND_AUDIO_KEY_MAX];
	char kept_format[32];
	unsigned route_failed;		/* the last choice of an endpoint could not be asked; the Sound page says so */
};

/*
 * The one view of the volume.  Only the event loop's thread touches it (the
 * ticks, the drawing, the input).
 */
static struct volume_view volume_view;

/*
 * The timer of a volume a drag held back (send_waiting): armed for
 * VOLUME_SEND_MS after the last send, when the volume shown is sent;
 * disarmed by a send.  Readied by the first hold; only the event loop's
 * thread touches it.
 */
static struct kwl_timer volume_send_timer;

static void volume_set(struct kwl_server *server, unsigned value, unsigned muted, const char *via, unsigned final);
static void volume_send(struct kwl_server *server);
static void volume_send_fired(void *context, struct kwl_timer *timer);
static void volume_restore(struct kwl_server *server);
static void volume_restore_route(struct kwl_server *server);
static void volume_fallback_route(void);
static void volume_restore_format(struct kwl_server *server);
static const char *volume_endpoint_key(uint32_t id);
static uint32_t volume_endpoint_id(const char *key, unsigned kind);
static int volume_sound(void);
static void volume_tell_silent(struct kwl_server *server);
static int volume_in_icon(unsigned slot, int32_t x, int32_t y);
static void volume_choose(struct kwl_server *server, unsigned kind, uint32_t id);
static const char *sound_page_title(void);
static void sound_page_layout(struct kwl_server *server, unsigned pane, int32_t width, struct kwl_status_list *list);
static void sound_page_draw(struct kwl_server *server, struct kwl_list *command, unsigned pane, const struct kwl_status_area *area, const struct kwl_status_list *list);
static void sound_page_act(struct kwl_server *server, const struct kwl_status_item *item, int32_t x);
static void sound_page_opened(struct kwl_server *server);
static void sound_page_head(struct kwl_server *server, struct kwl_status_head *head);
static void sound_page_head_act(struct kwl_server *server);
static void sound_page_head_slide(struct kwl_server *server, unsigned value, unsigned final);
static unsigned sound_page_kind(unsigned pane);
static int32_t sound_page_rows_top(unsigned pane);
static void sound_page_draw_line(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_area *area, int32_t y, const char *text, const float *colour);
static const struct kl_backend_audio_endpoint *sound_page_endpoint(unsigned kind, uint32_t id);
static const char *volume_endpoint_name(const struct kl_backend_audio_endpoint *endpoint);

/* The Sound page of the system indicator's popup (status-panel.c): the outputs at the left, the microphones at the right, the volume in the head. */
const struct kwl_status_page_ops kwl_status_sound_page = {
	"sound",
	"sound",
	KWL_STATUS_HALF,
	1U,
	sound_page_title,
	sound_page_layout,
	sound_page_draw,
	sound_page_act,
	NULL,
	NULL,
	NULL,
	sound_page_opened,
	NULL,
	sound_page_head,
	sound_page_head_act,
	sound_page_head_slide
};

/*
 * Reads what audiod has reported since the last tick (a volume a drag held
 * back is sent on its timer).  The link is made on the desktop's first
 * tick.
 */
void
kwl_volume_tick(
	struct kwl_server *server)
{
	unsigned changed;
	unsigned bar_changed;
	int sound_before;
	int sound;

	/* The link, once (the backend connects to audiod when it can). */
	if (!volume_view.opened) {
		volume_view.opened = 1U;
		volume_view.audio = kl_backend_audio_open();
		volume_view.value = 100U;
	}

	/* No link could be made (no memory): the icon says there is no sound. */
	if (volume_view.audio == NULL)
		return;

	/* What arrived. */
	sound_before = volume_sound();
	(void)kl_backend_audio_update(volume_view.audio, &changed);
	if (changed != 0U) {
		kl_backend_audio_get_state(volume_view.audio, &volume_view.state);

		/* A new list or route, or the service come or gone, ends a failed choice's words. */
		if ((changed & (KL_BACKEND_AUDIO_CHANGED_REACHABLE | KL_BACKEND_AUDIO_CHANGED_ENDPOINTS | KL_BACKEND_AUDIO_CHANGED_ROUTE)) != 0U)
			volume_view.route_failed = 0U;

		/* audiod reached or lost: the volume is given once per connection. */
		if ((changed & KL_BACKEND_AUDIO_CHANGED_REACHABLE) != 0U) {
			printf("KWL VOLUME reachable=%u device=%u\n", volume_view.state.reachable, volume_view.state.device);
			if (!volume_view.state.reachable) {
				volume_view.applied = 0U;
				volume_view.route_restored = 0U;
				volume_view.format_restored = 0U;
				volume_view.endpoint_count = 0U;
				volume_view.format_count = 0U;
			}
		}

		/* Endpoints updated: keep local copy and restore saved route once. */
		if ((changed & KL_BACKEND_AUDIO_CHANGED_ENDPOINTS) != 0U) {
			volume_view.endpoint_count = kl_backend_audio_get_endpoints(
			    volume_view.audio, volume_view.endpoints, KL_BACKEND_AUDIO_ENDPOINTS_MAX);
			if (volume_view.state.reachable && !volume_view.route_restored) {
				volume_view.route_restored = 1U;
				volume_restore_route(server);
			}
		}

		/* If the active media output was lost, fall back to an available speaker/output. */
		if (volume_view.state.reachable && volume_view.route_restored &&
		    volume_view.state.output_id == 0U &&
		    (changed & (KL_BACKEND_AUDIO_CHANGED_ENDPOINTS | KL_BACKEND_AUDIO_CHANGED_ROUTE)) != 0U) {
			volume_fallback_route();
		}

		/* Formats updated: keep local copy and restore saved format once. */
		if ((changed & KL_BACKEND_AUDIO_CHANGED_FORMATS) != 0U) {
			volume_view.format_count = kl_backend_audio_get_formats(
			    volume_view.audio, volume_view.formats, KL_BACKEND_AUDIO_FORMATS_MAX);
			if (volume_view.state.reachable && !volume_view.format_restored) {
				volume_view.format_restored = 1U;
				volume_restore_format(server);
			}
		}

		/* A report shows the volume, unless a drag or a wheel leads. */
		if ((changed & KL_BACKEND_AUDIO_CHANGED_VOLUME) != 0U && !volume_view.send_waiting) {
			volume_view.value = volume_view.state.left;
			volume_view.muted = volume_view.state.muted;
		}

		/* A connection with the volume known takes the preferences' volume, or the session's when reached again. */
		if (volume_view.state.reachable && !volume_view.applied && (changed & KL_BACKEND_AUDIO_CHANGED_VOLUME) != 0U) {
			volume_view.applied = 1U;
			volume_restore(server);
		}

		/* The bar's icon draws the frame again; a new list, route or format alone only the popup's pages that name them. */
		sound = volume_sound();
		bar_changed = changed & ~(KL_BACKEND_AUDIO_CHANGED_ENDPOINTS | KL_BACKEND_AUDIO_CHANGED_ROUTE | KL_BACKEND_AUDIO_CHANGED_FORMATS);
		if (bar_changed != 0U || sound != sound_before) {
			server->dirty = 1;
		} else {
			kwl_status_panel_damage_page(server, KWL_STATUS_CONTROLS);
			kwl_status_panel_damage_page(server, KWL_STATUS_SOUND);
		}
	}
}

/*
 * Stops following audiod at the compositor's end (after the volume is
 * kept): its connection's thread ends.
 */
void
kwl_volume_close(
	struct kwl_server *server)
{
	UNUSED_PARAMETER(server);

	/* Only an open one. */
	if (volume_view.audio == NULL)
		return;
	kl_backend_audio_close(volume_view.audio);
	volume_view.audio = NULL;
}

/*
 * Writes the session's volume to the preferences, once, when the session
 * ends (Log Out, or the compositor told to stop; BUG-161).  Nothing is written
 * when the file already holds it, or without preferences (the login
 * screen) or before the volume was known.
 */
void
kwl_volume_keep(
	struct kwl_server *server,
	const char *why)
{
	unsigned value;
	unsigned muted;
	int sound;
	char text[16];

	/* Without the settings (the login screen), or before audiod ever reported, there is nothing to keep. */
	if (server->settings == NULL || !volume_view.restored)
		return;

	/* audiod's volume when there is sound (without a device it says 0), else the last one shown. */
	value = volume_view.value;
	muted = volume_view.muted;
	sound = volume_sound();
	if (sound) {
		value = volume_view.state.left;
		muted = volume_view.state.muted;
	}

	/* What the file holds already is not written again. */
	if (volume_view.kept && value == volume_view.kept_value && muted == volume_view.kept_muted) {
		printf("KWL VOLUME kept value=%u muted=%u why=%s write=0\n", value, muted, why);
		return;
	}

	/* Hands the volume to the store, which writes it as the session ends (settings.c). */
	(void)snprintf(text, sizeof(text), "%u", value);
	kwl_settings_store_report(server->settings, VOLUME_KEY_VOLUME, text);

	/* Hands the mute to the store the same way. */
	(void)snprintf(text, sizeof(text), "%u", muted);
	kwl_settings_store_report(server->settings, VOLUME_KEY_MUTED, text);

	/*
	 * Remembers what the store now holds, so that a later keep with the
	 * same volume writes nothing again.
	 */
	volume_view.kept = 1U;
	volume_view.kept_value = value;
	volume_view.kept_muted = muted;

	/* Also persist active output/input endpoint keys if changed. */
	if (volume_view.state.reachable) {
		const char *out_key = volume_endpoint_key(volume_view.state.output_id);
		const char *in_key = volume_endpoint_key(volume_view.state.input_id);
		if (out_key != NULL && strcmp(out_key, volume_view.kept_output) != 0) {
			kwl_settings_store_report(server->settings, VOLUME_KEY_OUTPUT, out_key);
			(void)snprintf(volume_view.kept_output, sizeof(volume_view.kept_output), "%s", out_key);
		}
		if (in_key != NULL && strcmp(in_key, volume_view.kept_input) != 0) {
			kwl_settings_store_report(server->settings, VOLUME_KEY_INPUT, in_key);
			(void)snprintf(volume_view.kept_input, sizeof(volume_view.kept_input), "%s", in_key);
		}
		if (volume_view.state.format != 0U && volume_view.state.rate != 0U) {
			char fmt_text[32];

			(void)snprintf(fmt_text, sizeof(fmt_text), "%u:%u:%u",
			    volume_view.state.format, volume_view.state.channels, volume_view.state.rate);
			if (strcmp(fmt_text, volume_view.kept_format) != 0) {
				kwl_settings_store_report(server->settings, VOLUME_KEY_FORMAT, fmt_text);
				(void)snprintf(volume_view.kept_format, sizeof(volume_view.kept_format), "%s", fmt_text);
			}
		}
	}

	/* Logs the keep for the tests; handing it to the store cannot fail, so the error is always 0. */
	printf("KWL VOLUME kept value=%u muted=%u why=%s write=1 error=%d\n", value, muted, why, 0);
}

/*
 * Reports the volume for the settings (settings.c, WS135): whether the
 * session's volume is known (audiod was reached and given the kept
 * volume), whether there is sound, and audiod's volume and mute.
 */
void
kwl_volume_report(
	unsigned *restored,
	unsigned *available,
	unsigned *value,
	unsigned *muted)
{
	int sound;

	/* Known once audiod took the kept volume. */
	*restored = volume_view.restored;

	/* Sound: audiod reached, with a device. */
	sound = volume_sound();
	*available = 0U;
	if (sound)
		*available = 1U;

	/* audiod's volume when it is reached, else the last one shown. */
	*value = volume_view.value;
	*muted = volume_view.muted;
	if (volume_view.state.reachable) {
		*value = volume_view.state.left;
		*muted = volume_view.state.muted;
	}
}

/*
 * Sets the volume a client asked for (kl_system_settings_v1, WS135): shown
 * and sent to audiod, without the feedback sound (the client plays its
 * own).  Returns 0, EBUSY before audiod took the kept volume (the start's
 * volume must not be overtaken), or ENODEV without sound.
 */
int
kwl_volume_request(
	struct kwl_server *server,
	unsigned value,
	unsigned muted)
{
	/* No link, or audiod not reached. */
	if (volume_view.audio == NULL || !volume_view.state.reachable)
		return ENODEV;

	/* The kept volume goes to audiod first. */
	if (!volume_view.restored)
		return EBUSY;

	/* Shows the asked volume and sends it to audiod. */
	volume_view.value = value;
	volume_view.muted = muted;
	volume_send(server);
	server->dirty = 1;

	/* Logs the set for the tests. */
	printf("KWL VOLUME set value=%u muted=%u via=settings final=1 at_ms=%llu\n", value, muted, (unsigned long long)kwl_milliseconds());

	/* Succeeded: audiod has the volume (its report comes back to the settings). */
	return 0;
}

/*
 * Sets both channels' volume a client asked for (kl_system_audio_v1, WS131
 * p010): the left shown in the system bar, both sent to the sound service,
 * without the feedback sound.  Returns 0, EBUSY before the service took
 * the kept volume, ENODEV without sound, or the error of sending.
 */
int
kwl_volume_request_channels(
	struct kwl_server *server,
	unsigned left,
	unsigned right,
	unsigned muted)
{
	int error;

	/* No link, or the service not reached. */
	if (volume_view.audio == NULL || !volume_view.state.reachable)
		return ENODEV;

	/* The kept volume goes to the service first. */
	if (!volume_view.restored)
		return EBUSY;

	/* Shown (the bar shows the left channel) and sent now; a drag's send held back is overtaken. */
	volume_view.value = left;
	volume_view.muted = muted;
	volume_view.send_waiting = 0U;
	volume_view.sent_ms = kwl_milliseconds();
	server->dirty = 1;
	error = kl_backend_audio_set_volume(volume_view.audio, left, right, muted);
	printf("KWL VOLUME set left=%u right=%u muted=%u via=system error=%d\n", left, right, muted, error);
	if (error != 0)
		return error;

	/* Succeeded: the service has the volume (its report comes back as the state). */
	return 0;
}

/*
 * Plays the short feedback sound a client asked for (kl_system_audio_v1).
 * Returns 0, ENODEV without sound, or the error of sending.
 */
int
kwl_volume_feedback(
	void)
{
	int error;

	/* No link, or the service not reached. */
	if (volume_view.audio == NULL || !volume_view.state.reachable)
		return ENODEV;

	/* The sound, at the device volume. */
	error = kl_backend_audio_feedback(volume_view.audio);
	if (error != 0)
		return error;

	/* Succeeded: the service plays it. */
	return 0;
}

/*
 * Copies the sound service's state as last reported (all zero before the
 * link: not reached).
 */
void
kwl_volume_audio_state(
	struct kl_backend_audio_state *state)
{
	/* The state last read. */
	*state = volume_view.state;
}

/*
 * Copies the sound service's endpoints as last reported, up to capacity.
 */
size_t
kwl_volume_audio_endpoints(
	struct kl_backend_audio_endpoint *endpoints,
	size_t capacity)
{
	size_t count;

	if (endpoints == NULL)
		return 0U;
	count = volume_view.endpoint_count;
	if (count > capacity)
		count = capacity;
	if (count > 0U)
		memcpy(endpoints, volume_view.endpoints, count * sizeof(endpoints[0]));
	return count;
}

/*
 * Gives the name of the chosen media output.  Returns 0, or ENOENT with an
 * empty text when no output is chosen or the service does not list it.
 */
int
kwl_volume_output_name(
	char *text,
	size_t size)
{
	const struct kl_backend_audio_endpoint *endpoint;
	size_t index;

	/* The text is empty unless the output is found. */
	if (size > 0U)
		text[0] = '\0';

	/* No output is chosen. */
	if (volume_view.state.output_id == 0U)
		return ENOENT;

	/* Looks for the output with the chosen number; an input may share it. */
	for (index = 0U; index < volume_view.endpoint_count; index++) {
		endpoint = &volume_view.endpoints[index];
		if (endpoint->kind == KL_BACKEND_AUDIO_KIND_OUTPUT && endpoint->id == volume_view.state.output_id)
			break;
	}

	/* The service does not list it. */
	if (index == volume_view.endpoint_count)
		return ENOENT;

	/* Copies its name. */
	(void)snprintf(text, size, "%s", volume_endpoint_name(&volume_view.endpoints[index]));

	/* Succeeded: the chosen output is named. */
	return 0;
}

/*
 * Sets the active media output and input endpoints a client asked for.
 */
int
kwl_volume_request_route(
	struct kwl_server *server,
	uint32_t output_id,
	uint32_t input_id)
{
	int error;

	UNUSED_PARAMETER(server);
	if (volume_view.audio == NULL || !volume_view.state.reachable)
		return ENODEV;
	error = kl_backend_audio_set_route(volume_view.audio, output_id, input_id);
	if (error != 0)
		return error;
	return 0;
}

/*
 * Copies the hardware formats supported by the active audio device.
 */
size_t
kwl_volume_audio_formats(
	struct kl_backend_audio_format *formats,
	size_t capacity)
{
	size_t count;

	if (formats == NULL)
		return 0U;
	count = volume_view.format_count;
	if (count > capacity)
		count = capacity;
	if (count > 0U)
		memcpy(formats, volume_view.formats, count * sizeof(formats[0]));
	return count;
}

/*
 * Switches the active /dev/dspN hardware format a client asked for.
 */
int
kwl_volume_request_format(
	struct kwl_server *server,
	uint32_t format,
	uint32_t channels,
	uint32_t rate)
{
	UNUSED_PARAMETER(server);
	if (volume_view.audio == NULL || !volume_view.state.reachable)
		return ENODEV;
	return kl_backend_audio_set_format(volume_view.audio, format, channels, rate);
}

/*
 * Draws the volume's icon at x (its left edge) in a bar whose top is at
 * top, in the bar's ink: the system bar's, or a head's on the output the
 * pass draws (ws113-p015).
 */
void
kwl_volume_draw_icon(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t x,
	int32_t top,
	const float *ink)
{
	float faint[4];
	unsigned icon;
	int sound;

	/* Where the wheel moves the volume on this output's bar (a little larger than the drawing). */
	kwl_plane_place(&volume_view.icons, server->view_output, x - 5, top);
	volume_view.icon_width = 30;
	volume_view.icon_height = KWL_GLASS_BAR - 6;
	if (!volume_view.icon_logged && server->view_output == KWL_PLANE_ANCHOR) {
		volume_view.icon_logged = 1U;
		printf("KWL VOLUME icon x=%d y=%d width=%d height=%d\n", x - 5, top + 3, volume_view.icon_width, volume_view.icon_height);
	}

	/* No sound: a pale speaker, struck through. */
	sound = volume_sound();
	if (!sound) {
		memcpy(faint, ink, sizeof(faint));
		faint[3] *= 0.35f;
		glass_draw_icon(server, command, GLASS_ICON_VOLUME_0, x, top + KWL_GLASS_BAR_MIDDLE - 10, 20U, faint);
		glass_draw_solid(server, command, (float)(x + 1), (float)(top + KWL_GLASS_BAR_MIDDLE - 1), 18.0f, 2.0f, 1.0f, ink);
		return;
	}

	/* Muted, or as many waves as the volume is loud. */
	icon = GLASS_ICON_VOLUME_MUTED;
	if (!volume_view.muted) {
		icon = GLASS_ICON_VOLUME_3;
		if (volume_view.value <= 66U)
			icon = GLASS_ICON_VOLUME_2;
		if (volume_view.value <= 33U)
			icon = GLASS_ICON_VOLUME_1;
		if (volume_view.value == 0U)
			icon = GLASS_ICON_VOLUME_0;
	}

	/* The icon. */
	glass_draw_icon(server, command, icon, x, top + KWL_GLASS_BAR_MIDDLE - 10, 20U, ink);
}

/*
 * Handles the volume keys, before any window or the lock screen hears
 * them: Mute switches mute, Volume Up and Down move the volume by
 * VOLUME_KEY_STEP and switch mute off.  A press plays the feedback sound;
 * a key's repeats move the volume without it, and its release then plays
 * it once at the volume reached.  Returns 1 when the key is a volume key,
 * which then goes no further (without sound a press says so, and on the
 * login screen it does nothing).
 */
int
kwl_volume_media_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	const char *via;
	int32_t value;
	unsigned muted;
	unsigned final;
	int sound;
	int secret;

	/* Only the three volume keys. */
	if (key != VOLUME_KEY_MUTE && key != VOLUME_KEY_DOWN && key != VOLUME_KEY_UP)
		return 0;

	/* The login screen's volume is not the user's to set, and without sound there is none: the key goes no further. */
	sound = volume_sound();
	if (server->greeter || !sound) {
		/* The press is logged, the repeats and the release are not; nothing while a secret is typed (input-secret.c). */
		secret = kwl_input_secret(server);
		if (state == 1U && !secret)
			printf("KWL VOLUME key=%u ignored greeter=%d sound=%d\n", key, server->greeter, sound);

		/* A press in a session is answered with why nothing is heard. */
		if (state == 1U && !server->greeter && !server->locked)
			volume_tell_silent(server);
		return 1;
	}

	/* A release ends a repeat with the sound, once, at the volume reached. */
	if (state == 0U) {
		/* Only after a repeat: a press has already played it. */
		if (volume_view.key_repeated) {
			volume_view.key_repeated = 0U;
			volume_set(server, volume_view.value, volume_view.muted, "key-release", 1U);
		}
		return 1;
	}

	/* Mute switches on its press, and its repeats do nothing. */
	if (key == VOLUME_KEY_MUTE) {
		/* A repeat of the held key. */
		if (state != 1U)
			return 1;

		/* The other position, as the status panel switches it. */
		muted = 1U;
		if (volume_view.muted)
			muted = 0U;
		volume_set(server, volume_view.value, muted, "key-mute", 1U);
		return 1;
	}

	/* A step down or up within 0..100. */
	value = (int32_t)volume_view.value;
	if (key == VOLUME_KEY_DOWN) {
		value -= VOLUME_KEY_STEP;
		via = "key-down";
	} else {
		value += VOLUME_KEY_STEP;
		via = "key-up";
	}
	if (value < 0)
		value = 0;
	if (value > 100)
		value = 100;

	/* A press is final, with the sound; a repeat is a step without it, as a drag's is. */
	final = 1U;
	volume_view.key_repeated = 0U;
	if (state != 1U) {
		final = 0U;
		volume_view.key_repeated = 1U;
	}

	/* The new volume, shown and sent; a step brings the sound back from mute. */
	volume_set(server, (unsigned)value, 0U, via, final);

	/* Succeeded: the key was the volume's. */
	return 1;
}

/*
 * Moves the volume with the wheel over the icon,
 * VOLUME_WHEEL_STEP a notch (up louder).  Returns 1 when the wheel was the
 * volume's.
 */
int
kwl_volume_axis(
	struct kwl_server *server,
	int32_t vertical,
	int32_t horizontal)
{
	int32_t notches;
	int32_t value;
	int over;
	int sound;

	UNUSED_PARAMETER(horizontal);

	/* Only over the icon. */
	over = volume_in_icon(server->pointer_output, server->pointer_x, server->pointer_y);
	if (!over)
		return 0;

	/* Without sound the wheel does nothing, and goes no further. */
	sound = volume_sound();
	if (!sound || vertical == 0)
		return 1;

	/* The notches; down (positive, in Wayland's direction) is quieter. */
	notches = vertical;

	/* The new volume within 0..100. */
	value = (int32_t)volume_view.value - notches * VOLUME_WHEEL_STEP;
	if (value < 0)
		value = 0;
	if (value > 100)
		value = 100;
	volume_set(server, (unsigned)value, volume_view.muted, "wheel", 1U);

	/* Succeeded: the wheel was the volume's. */
	return 1;
}

/*
 * Gives the status panel the volume, whether it is muted and whether there
 * is sound to set (status-panel.c, WS192).
 */
void
kwl_volume_panel_state(
	unsigned *value,
	unsigned *muted,
	int *sound)
{
	/* What the bar shows. */
	*value = volume_view.value;
	*muted = volume_view.muted;
	*sound = volume_sound();
}

/*
 * Sets the volume from the status panel's slider, mute kept: a step of a
 * drag is sent at most every VOLUME_SEND_MS without a sound, a final one
 * now with the feedback sound.
 */
void
kwl_volume_panel_slide(
	struct kwl_server *server,
	unsigned value,
	unsigned final)
{
	int sound;

	/* Without sound there is nothing to set. */
	sound = volume_sound();
	if (!sound)
		return;

	/* The volume, mute kept. */
	volume_set(server, value, volume_view.muted, "panel-slider", final);
}

/* Switches mute from the status panel's button. */
void
kwl_volume_panel_mute(
	struct kwl_server *server)
{
	unsigned muted;
	int sound;

	/* Without sound there is nothing to switch. */
	sound = volume_sound();
	if (!sound)
		return;

	/* The other position. */
	muted = 1U;
	if (volume_view.muted)
		muted = 0U;
	volume_set(server, volume_view.value, muted, "panel-mute", 1U);
}

/*
 * Shows and sends a volume: a drag's steps are sent at most every
 * VOLUME_SEND_MS and play no sound; a final one (a wheel notch, the end of a
 * drag, mute) is sent now and plays the feedback sound once, except that
 * switching mute on plays nothing (BUG-170).
 */
static void
volume_set(
	struct kwl_server *server,
	unsigned value,
	unsigned muted,
	const char *via,
	unsigned final)
{
	uint64_t now;
	int secret;

	/* Nothing to do when nothing changes, except at a drag's end. */
	if (value == volume_view.value && muted == volume_view.muted && !final)
		return;

	/* Shown at once. */
	volume_view.value = value;
	volume_view.muted = muted;
	volume_view.send_waiting = 1U;
	server->dirty = 1;
	secret = kwl_input_secret(server);
	if (!secret)
		printf("KWL VOLUME set value=%u muted=%u via=%s final=%u at_ms=%llu\n", value, muted, via, final, (unsigned long long)kwl_milliseconds());

	/* Sent now when final, or when a drag's wait is over (audiod holds it; nothing is written); else on the timer. */
	now = kwl_milliseconds();
	if (final || now - volume_view.sent_ms >= VOLUME_SEND_MS) {
		volume_send(server);
	} else {
		if (volume_send_timer.fire == NULL)
			kwl_timer_init(&volume_send_timer, "volume-send", volume_send_fired);
		kwl_timer_set(server, &volume_send_timer, volume_view.sent_ms + VOLUME_SEND_MS);
	}

	/* A drag's steps and switching mute on play no sound. */
	if (!final || muted)
		return;

	/* The sound, once for the final volume, at that volume. */
	(void)kl_backend_audio_feedback(volume_view.audio);
	if (!secret)
		printf("KWL VOLUME feedback at_ms=%llu via=%s\n", (unsigned long long)now, via);
}

/* Sends the volume shown to audiod. */
static void
volume_send(
	struct kwl_server *server)
{
	int error;

	/* Nothing waits to be sent any more. */
	volume_view.send_waiting = 0U;
	kwl_timer_set(server, &volume_send_timer, UINT64_MAX);

	/* The request; one that cannot go is logged and dropped (the next report shows audiod's). */
	volume_view.sent_ms = kwl_milliseconds();
	error = kl_backend_audio_set_volume(volume_view.audio, volume_view.value, volume_view.value, volume_view.muted);
	if (error != 0)
		printf("KWL VOLUME send errno=%d\n", error);
}

/*
 * Gives a newly reached audiod its volume: the preferences' on the first
 * connection of the session (the volume kept at the end of the last one),
 * the session's on a later one (an audiod that came back).
 */
static void
volume_restore(
	struct kwl_server *server)
{
	int value;
	int muted;
	int error;

	/* audiod came back: it gets the volume the session had. */
	if (volume_view.restored) {
		if (volume_view.value != volume_view.state.left || volume_view.muted != volume_view.state.muted) {
			volume_send(server);
			printf("KWL VOLUME restored value=%u muted=%u from=session\n", volume_view.value, volume_view.muted);
		}
		return;
	}
	volume_view.restored = 1U;

	/* Without the settings (the login screen), audiod's volume stays. */
	if (server->settings == NULL)
		return;

	/* Takes the volume the file kept; without a kept volume, audiod's stays. */
	error = kwl_settings_kept(server, VOLUME_KEY_VOLUME, &value);
	if (error != 0)
		return;

	/* Takes the kept mute, which stays off when the file holds none. */
	muted = 0;
	(void)kwl_settings_kept(server, VOLUME_KEY_MUTED, &muted);

	/* What the file holds, so that the end writes only a change. */
	volume_view.kept = 1U;
	volume_view.kept_value = (unsigned)value;
	volume_view.kept_muted = (unsigned)muted;

	/* The same as audiod's: nothing to send. */
	if ((unsigned)value == volume_view.state.left && (unsigned)muted == volume_view.state.muted)
		return;

	/* Shown and sent, without a sound. */
	volume_view.value = (unsigned)value;
	volume_view.muted = (unsigned)muted;
	volume_send(server);
	server->dirty = 1;
	printf("KWL VOLUME preferences value=%d muted=%d\n", value, muted);
}

/* Finds an endpoint's key by id, or NULL if not found. */
static const char *
volume_endpoint_key(
	uint32_t id)
{
	size_t i;

	if (id == 0U)
		return NULL;
	for (i = 0U; i < volume_view.endpoint_count; i++) {
		if (volume_view.endpoints[i].id == id)
			return volume_view.endpoints[i].key;
	}
	return NULL;
}

/* Finds an endpoint's id by key and kind, or 0 if not found. */
static uint32_t
volume_endpoint_id(
	const char *key,
	unsigned kind)
{
	size_t i;

	if (key == NULL || key[0] == '\0')
		return 0U;
	for (i = 0U; i < volume_view.endpoint_count; i++) {
		if (volume_view.endpoints[i].kind == kind &&
		    strcmp(volume_view.endpoints[i].key, key) == 0)
			return volume_view.endpoints[i].id;
	}
	return 0U;
}

/* Restores saved output/input endpoints from settings when audiod connects. */
static void
volume_restore_route(
	struct kwl_server *server)
{
	struct kwl_settings_entry *out_entry;
	struct kwl_settings_entry *in_entry;
	uint32_t out_id;
	uint32_t in_id;

	if (server->settings == NULL)
		return;

	out_id = 0U;
	in_id = 0U;
	out_entry = kwl_settings_store_find(server->settings, VOLUME_KEY_OUTPUT);
	if (out_entry != NULL && out_entry->start_chosen && out_entry->start[0] != '\0') {
		(void)snprintf(volume_view.kept_output, sizeof(volume_view.kept_output), "%.*s",
		    (int)(sizeof(volume_view.kept_output) - 1U), out_entry->start);
		out_id = volume_endpoint_id(out_entry->start, KL_BACKEND_AUDIO_KIND_OUTPUT);
	}
	in_entry = kwl_settings_store_find(server->settings, VOLUME_KEY_INPUT);
	if (in_entry != NULL && in_entry->start_chosen && in_entry->start[0] != '\0') {
		(void)snprintf(volume_view.kept_input, sizeof(volume_view.kept_input), "%.*s",
		    (int)(sizeof(volume_view.kept_input) - 1U), in_entry->start);
		in_id = volume_endpoint_id(in_entry->start, KL_BACKEND_AUDIO_KIND_INPUT);
	}
	if (out_id != 0U || in_id != 0U) {
		if (out_id == 0U)
			out_id = volume_view.state.output_id;
		if (in_id == 0U)
			in_id = volume_view.state.input_id;
		(void)kl_backend_audio_set_route(volume_view.audio, out_id, in_id);
	}
}

/* Selects a fallback output endpoint when the current media output is lost. */
static void
volume_fallback_route(
	void)
{
	uint32_t out_id;
	size_t i;

	out_id = volume_endpoint_id(volume_view.kept_output, KL_BACKEND_AUDIO_KIND_OUTPUT);
	if (out_id == 0U)
		out_id = volume_endpoint_id("dev:dsp0:out", KL_BACKEND_AUDIO_KIND_OUTPUT);
	if (out_id == 0U) {
		for (i = 0U; i < volume_view.endpoint_count; i++) {
			if (volume_view.endpoints[i].kind == KL_BACKEND_AUDIO_KIND_OUTPUT) {
				out_id = volume_view.endpoints[i].id;
				break;
			}
		}
	}
	if (out_id != 0U)
		(void)kl_backend_audio_set_route(volume_view.audio, out_id, volume_view.state.input_id);
}

/* Restores saved hardware format from settings when audiod connects. */
static void
volume_restore_format(
	struct kwl_server *server)
{
	struct kwl_settings_entry *entry;
	unsigned format;
	unsigned channels;
	unsigned rate;
	size_t i;

	if (server->settings == NULL)
		return;
	entry = kwl_settings_store_find(server->settings, VOLUME_KEY_FORMAT);
	if (entry == NULL || !entry->start_chosen || entry->start[0] == '\0')
		return;
	(void)snprintf(volume_view.kept_format, sizeof(volume_view.kept_format), "%.*s",
	    (int)(sizeof(volume_view.kept_format) - 1U), entry->start);
	if (sscanf(entry->start, "%u:%u:%u", &format, &channels, &rate) != 3)
		return;
	for (i = 0U; i < volume_view.format_count; i++) {
		if (volume_view.formats[i].format == format &&
		    volume_view.formats[i].channels == channels &&
		    volume_view.formats[i].rate == rate) {
			(void)kl_backend_audio_set_format(volume_view.audio, format, channels, rate);
			break;
		}
	}
}

/* Tells whether there is sound: audiod reached, with a device. */
static int
volume_sound(
	void)
{
	/* audiod, and its device. */
	if (!volume_view.state.reachable)
		return 0;
	if (!volume_view.state.device)
		return 0;

	/* Succeeded: there is sound. */
	return 1;
}

/* Says that there is no sound, and why, in one notification: pressed again, the last one stays while it shows and is replaced after. */
static void
volume_tell_silent(
	struct kwl_server *server)
{
	static uint32_t told;
	const struct kwl_notification *item;
	const char *why;

	/* The last one is still to be read, or goes for the new one. */
	item = kwl_notify_find(kwl_notify_model(), told);
	if (item != NULL) {
		if (item->where != KWL_NOTIFY_LOGGED)
			return;
		(void)kwl_notify_dismiss_id(server, told);
	}

	/* Why: no service, or a service without a device. */
	why = kl_tr("No sound output");
	if (!volume_view.state.reachable)
		why = kl_tr("Sound service is not running");
	told = kwl_notify_system_post(server, kl_tr("Sound"), why, 0U, NULL);
}

/* Tells whether a point is on the icon's area in an output's bar. */
static int
volume_in_icon(
	unsigned slot,
	int32_t x,
	int32_t y)
{
	int32_t icon_x;
	int32_t top;
	int placed;

	/* Not drawn on that output's bar yet. */
	placed = kwl_plane_placed(&volume_view.icons, slot, &icon_x, &top);
	if (!placed)
		return 0;

	/* Within its rectangle, a little in from the bar's top and bottom. */
	if (x < icon_x || x >= icon_x + volume_view.icon_width)
		return 0;
	if (y < top + 3 || y >= top + 3 + volume_view.icon_height)
		return 0;

	/* Succeeded: on the icon. */
	return 1;
}

/* Sends a volume a drag held back once VOLUME_SEND_MS passed since the last send. */
static void
volume_send_fired(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;

	UNUSED_PARAMETER(timer);

	/* Only a volume still held back, with the link. */
	server = context;
	if (!volume_view.send_waiting || volume_view.audio == NULL)
		return;

	/* Sent. */
	volume_send(server);
}

/*
 * Asks the service to use an endpoint for its direction, the other one kept.
 * The chosen mark follows the service's answer; a request that cannot go is
 * logged and said on the Sound page.
 */
static void
volume_choose(
	struct kwl_server *server,
	unsigned kind,
	uint32_t id)
{
	uint32_t output_id;
	uint32_t input_id;
	int error;

	/* The chosen direction takes the endpoint; the other keeps its own. */
	output_id = volume_view.state.output_id;
	input_id = volume_view.state.input_id;
	if (kind == KL_BACKEND_AUDIO_KIND_OUTPUT) {
		output_id = id;
	} else {
		input_id = id;
	}

	/* The request; one that cannot go changes nothing. */
	volume_view.route_failed = 0U;
	error = kl_backend_audio_set_route(volume_view.audio, output_id, input_id);
	if (error != 0) {
		volume_view.route_failed = 1U;
		printf("KWL VOLUME route errno=%d\n", error);
	}

	/* Drawn with the words, or without the last ones. */
	server->dirty = 1;
}

/* Gives the Sound page's title. */
static const char *
sound_page_title(void)
{
	/* The word of the sound. */
	return kl_tr("Sound");
}

/* Lists the places of a pane of the Sound page: a row for each endpoint of its kind, in the service's order. */
static void
sound_page_layout(
	struct kwl_server *server,
	unsigned pane,
	int32_t width,
	struct kwl_status_list *list)
{
	const struct kl_backend_audio_endpoint *endpoint;
	const char *name;
	unsigned action;
	unsigned kind;
	size_t index;
	int32_t y;
	int sound;
	int error;

	UNUSED_PARAMETER(server);

	/* The left pane's places choose an output, the right one's a microphone. */
	kind = sound_page_kind(pane);
	action = SOUND_PAGE_OUTPUT;
	name = "output";
	if (kind == KL_BACKEND_AUDIO_KIND_INPUT) {
		action = SOUND_PAGE_MICROPHONE;
		name = "microphone";
	}

	/* A row for each, under the pane's lines. */
	y = sound_page_rows_top(pane);
	for (index = 0U; index < volume_view.endpoint_count; index++) {
		endpoint = &volume_view.endpoints[index];

		/* The other side's endpoints are not listed here. */
		if (endpoint->kind != kind)
			continue;

		/* Its place; a full list takes no more. */
		error = kwl_status_list_add(list, action, endpoint->id, name, 0, y, width, KWL_STATUS_ROW);
		if (error != 0)
			break;
		y += KWL_STATUS_ROW;
	}

	/* A pane with no row says so on a line, unless the left one already says why there is no sound. */
	sound = volume_sound();
	if (list->count == 0U && (pane != 0U || sound))
		y += KWL_STATUS_ROW;

	/* Succeeded: as tall as its lines and rows. */
	list->height = y;
}

/* Draws a pane of the Sound page: its heading, the lines about the sound, and its rows. */
static void
sound_page_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	unsigned pane,
	const struct kwl_status_area *area,
	const struct kwl_status_list *list)
{
	const struct kl_backend_audio_endpoint *endpoint;
	const struct kwl_status_item *item;
	struct kwl_status_row row;
	const char *heading;
	const char *none;
	uint32_t chosen;
	unsigned icon;
	unsigned kind;
	unsigned index;
	int32_t y;
	int sound;

	/* What the side is called, what it says with nothing to list, what it marks and its icon. */
	kind = sound_page_kind(pane);
	if (kind == KL_BACKEND_AUDIO_KIND_OUTPUT) {
		heading = kl_tr("Output Device");
		none = kl_tr("No output");
		chosen = volume_view.state.output_id;
		icon = GLASS_ICON_VOLUME_2;
	} else {
		heading = kl_tr("Microphone");
		none = kl_tr("No microphone");
		chosen = volume_view.state.input_id;
		icon = GLASS_ICON_MICROPHONE;
	}

	/* The heading. */
	kwl_status_draw_heading(server, command, area, 0, heading);

	/* The left pane says why there is no sound. */
	sound = volume_sound();
	y = KWL_STATUS_HEADING;
	if (pane == 0U && !sound) {
		if (!volume_view.state.reachable) {
			sound_page_draw_line(server, command, area, y, kl_tr("Sound service is not running"), kwl_status_soft);
		} else {
			sound_page_draw_line(server, command, area, y, kl_tr("No sound output"), kwl_status_soft);
		}
		y += KWL_STATUS_ROW;
	}

	/* Under that, that a choice failed. */
	if (pane == 0U && volume_view.route_failed)
		sound_page_draw_line(server, command, area, y, kl_tr("The request failed."), kwl_status_warning);

	/* Nothing to list, unless the left pane said why already. */
	if (list->count == 0U && (pane != 0U || sound))
		sound_page_draw_line(server, command, area, sound_page_rows_top(pane), none, kwl_status_soft);

	/* Each row: the endpoint's name, or its key when it has none, and the check on the one in use. */
	for (index = 0U; index < list->count; index++) {
		item = &list->items[index];

		/* A place whose endpoint went since the layout draws nothing. */
		endpoint = sound_page_endpoint(kind, item->index);
		if (endpoint == NULL)
			continue;

		/* The row: the side's icon, or a headset's for an output that is one, and the endpoint's name. */
		memset(&row, 0, sizeof(row));
		row.icon = icon;
		if (kind == KL_BACKEND_AUDIO_KIND_OUTPUT &&
		    (endpoint->endpoint_class == KL_BACKEND_AUDIO_CLASS_HEADSET_MEDIA ||
		     endpoint->endpoint_class == KL_BACKEND_AUDIO_CLASS_HEADSET_VOICE))
			row.icon = GLASS_ICON_HEADPHONES;
		row.mark = GLASS_ICON_COUNT;
		row.name = volume_endpoint_name(endpoint);

		/* The one in use carries the check. */
		if (endpoint->id == chosen)
			row.chosen = 1U;
		kwl_status_draw_row(server, command, area, &item->rect, &row);
	}
}

/* Takes a press let go on a row: the endpoint is used, when it is still listed. */
static void
sound_page_act(
	struct kwl_server *server,
	const struct kwl_status_item *item,
	int32_t x)
{
	const struct kl_backend_audio_endpoint *endpoint;
	unsigned kind;

	UNUSED_PARAMETER(x);

	/* Nothing to ask without the link. */
	if (volume_view.audio == NULL)
		return;

	/* The side the row stands on. */
	kind = KL_BACKEND_AUDIO_KIND_OUTPUT;
	if (item->action == SOUND_PAGE_MICROPHONE)
		kind = KL_BACKEND_AUDIO_KIND_INPUT;

	/* The list may have changed since the press: the endpoint must still be there. */
	endpoint = sound_page_endpoint(kind, item->index);
	if (endpoint == NULL)
		return;

	/* Chosen, also without sound: an endpoint given up for another must be able to come back. */
	volume_choose(server, kind, item->index);
}

/* The page comes: an earlier showing's failed choice is not said again. */
static void
sound_page_opened(
	struct kwl_server *server)
{
	UNUSED_PARAMETER(server);

	/* Forgotten. */
	volume_view.route_failed = 0U;
}

/* Gives the head's slider: the volume and mute shown, usable while there is sound. */
static void
sound_page_head(
	struct kwl_server *server,
	struct kwl_status_head *head)
{
	int sound;

	UNUSED_PARAMETER(server);

	/* The volume as the rest of the desktop shows it. */
	head->kind = KWL_STATUS_HEAD_SLIDER;
	head->value = volume_view.value;
	head->muted = volume_view.muted;

	/* Faint and without effect when there is no sound. */
	sound = volume_sound();
	head->usable = 0U;
	if (sound)
		head->usable = 1U;
}

/* Mutes or unmutes from the head's button. */
static void
sound_page_head_act(
	struct kwl_server *server)
{
	/* A new thing asked ends the words about the last choice. */
	volume_view.route_failed = 0U;
	kwl_volume_panel_mute(server);
}

/* Sets the volume from the head's slider, a step of a drag or its end. */
static void
sound_page_head_slide(
	struct kwl_server *server,
	unsigned value,
	unsigned final)
{
	/* A new thing asked ends the words about the last choice. */
	volume_view.route_failed = 0U;
	kwl_volume_panel_slide(server, value, final);
}

/* Gives the kind of endpoint a pane lists: outputs at the left, inputs at the right. */
static unsigned
sound_page_kind(
	unsigned pane)
{
	/* The left one. */
	if (pane == 0U)
		return KL_BACKEND_AUDIO_KIND_OUTPUT;

	/* Succeeded: the right one. */
	return KL_BACKEND_AUDIO_KIND_INPUT;
}

/* Gives where a pane's rows start: under the heading and, on the left, under the lines about the sound. */
static int32_t
sound_page_rows_top(
	unsigned pane)
{
	int32_t y;
	int sound;

	/* Under the heading. */
	y = KWL_STATUS_HEADING;
	if (pane != 0U)
		return y;

	/* The line that says why there is no sound. */
	sound = volume_sound();
	if (!sound)
		y += KWL_STATUS_ROW;

	/* The line that says a choice failed. */
	if (volume_view.route_failed)
		y += KWL_STATUS_ROW;

	/* Succeeded: the first row's place. */
	return y;
}

/* Draws one line of words at a height of a pane's contents, cut at the pane. */
static void
sound_page_draw_line(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_status_area *area,
	int32_t y,
	const char *text,
	const float *colour)
{
	int32_t baseline;

	/* The words in the middle of the line. */
	baseline = area->y + y + KWL_STATUS_ROW / 2 + SOUND_PAGE_BASELINE;
	glass_draw_text(server, command, SIZE_BAR, area->x + SOUND_PAGE_INSET, baseline, text, area->width - 2 * SOUND_PAGE_INSET, colour);
}

/* Finds the endpoint of a kind with a number as the service lists it now, or NULL; an output and an input may share a number. */
static const struct kl_backend_audio_endpoint *
sound_page_endpoint(
	unsigned kind,
	uint32_t id)
{
	size_t index;

	/* Looks through the list for that kind and number. */
	for (index = 0U; index < volume_view.endpoint_count; index++) {
		if (volume_view.endpoints[index].kind == kind && volume_view.endpoints[index].id == id)
			return &volume_view.endpoints[index];
	}

	/* It is not listed. */
	return NULL;
}

/*
 * Gives an endpoint's name as it is shown: the service's own names of the
 * built-in ones in the user's language, a device's as it is, its key when it
 * has none.
 */
static const char *
volume_endpoint_name(
	const struct kl_backend_audio_endpoint *endpoint)
{
	int differs;

	/* Without a name, the key. */
	if (endpoint->name[0] == '\0')
		return endpoint->key;

	/* The service names the built-in ones by these fixed words. */
	differs = strcmp(endpoint->name, "Speaker");
	if (differs == 0)
		return kl_tr("Speaker");
	differs = strcmp(endpoint->name, "Microphone");
	if (differs == 0)
		return kl_tr("Microphone");

	/* A device's own name. */
	return endpoint->name;
}
