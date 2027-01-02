/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound volume in the glass look's system bar (ws100-p004,
 * plan/ws100/design.md section 3.4): an icon left of the network's that
 * shows the volume (a speaker with no to three waves, a cross when muted,
 * struck through and pale with no sound), and a popup under it with a
 * slider (0 to 100) and a mute switch.
 *
 * A click on the icon opens the popup; a press or drag on the slider sets
 * the volume, a press on the mute row switches it; a click elsewhere, or
 * Esc, closes it.  The wheel over the icon (or the open popup) moves the
 * volume by VOLUME_WHEEL_STEP a notch.  The keyboard's volume keys move it
 * by VOLUME_KEY_STEP a press and switch mute, whatever window has the focus.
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
#include "userland/desktop/paths.h"
#include <keiland/keiland.h>

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The evdev codes of Esc and of the volume keys. */
#define VOLUME_KEY_ESC		1U
#define VOLUME_KEY_MUTE		113U
#define VOLUME_KEY_DOWN		114U
#define VOLUME_KEY_UP		115U

/* The popup's size, padding, rows and corner radius. */
#define VOLUME_POPUP_WIDTH	280
#define VOLUME_PADDING		14
#define VOLUME_TITLE_HEIGHT	34
#define VOLUME_SLIDER_HEIGHT	34
#define VOLUME_ROW_HEIGHT	34
#define VOLUME_NOTE_HEIGHT	26
#define VOLUME_SEP_HEIGHT	9
#define VOLUME_HEADER_HEIGHT	22
#define VOLUME_ITEM_HEIGHT	30
#define VOLUME_ROWS_MAX		32U
#define VOLUME_RADIUS		12.0f
#define VOLUME_SETTINGS_COMMAND	KEILAND_BINDIR "/settings sound"

/* The Sound page's places: choosing an output at the left, or a microphone at the right. */
#define SOUND_PAGE_OUTPUT	1U
#define SOUND_PAGE_MICROPHONE	2U

/* A line of the Sound page: its words from the pane's left, as a heading's stand, and their baseline below the line's middle. */
#define SOUND_PAGE_INSET	10
#define SOUND_PAGE_BASELINE	5

/* The slider's track and knob. */
#define VOLUME_TRACK_HEIGHT	6
#define VOLUME_KNOB		18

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
 * (while a drag or a wheel leads, ahead of audiod's report), whether the
 * popup is open, where and on which output's bar it opened, where the icon
 * was drawn on each output's bar (the system bar's and each head's,
 * ws113-p015) and its size, whether the slider is dragged, whether a held
 * volume key has repeated, the time of the last send, and whether a volume
 * is waiting to be sent.
 *
 * restored is set once the preferences' volume has been applied (on the
 * first connection to audiod); an audiod reached again later gets the
 * session's volume instead.  kept, kept_value and kept_muted are what the
 * file holds as far as the compositor knows (read at the start, written at the
 * end), so that the end writes only a volume that changed.
 */
enum volume_row_kind {
	VOLUME_ROW_SEPARATOR,
	VOLUME_ROW_HEADER,
	VOLUME_ROW_OUTPUT,
	VOLUME_ROW_INPUT,
	VOLUME_ROW_SETTINGS
};

struct volume_row {
	enum volume_row_kind kind;
	uint32_t id;
	int32_t top;
	int32_t height;
	char label[KL_BACKEND_AUDIO_NAME_MAX];
};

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
	unsigned open;
	int32_t popup_x;
	int32_t popup_y;
	int32_t popup_height;
	unsigned output;
	struct kwl_plane_places icons;
	int32_t icon_width;
	int32_t icon_height;
	unsigned icon_logged;
	unsigned dragging;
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
	struct volume_row rows[VOLUME_ROWS_MAX];
	unsigned row_count;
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

static void volume_open_popup(struct kwl_server *server, unsigned slot);
static void volume_close_popup(struct kwl_server *server, const char *via);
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
static int volume_in_popup(int32_t x, int32_t y);
static unsigned volume_slider_value(int32_t x);
static int32_t volume_slider_top(void);
static int32_t volume_mute_top(void);
static void volume_build_rows(void);
static const struct volume_row *volume_row_at(int32_t y);
static void volume_draw_switch(struct kwl_server *server, struct kwl_list *command, int32_t right, int32_t middle, unsigned on, float fade);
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
	(void)kl_backend_audio_update(volume_view.audio, &changed);
	if (changed != 0U) {
		kl_backend_audio_get_state(volume_view.audio, &volume_view.state);
		server->dirty = 1;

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
		if ((changed & KL_BACKEND_AUDIO_CHANGED_VOLUME) != 0U && !volume_view.dragging && !volume_view.send_waiting) {
			volume_view.value = volume_view.state.left;
			volume_view.muted = volume_view.state.muted;
		}

		/* A connection with the volume known takes the preferences' volume, or the session's when reached again. */
		if (volume_view.state.reachable && !volume_view.applied && (changed & KL_BACKEND_AUDIO_CHANGED_VOLUME) != 0U) {
			volume_view.applied = 1U;
			volume_restore(server);
		}

		if (volume_view.open)
			volume_build_rows();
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
	float blue[4];
	float faint[4];
	unsigned icon;
	int sound;

	/* Where a click on this output's bar opens the popup (a little larger than the drawing). */
	kwl_plane_place(&volume_view.icons, server->view_output, x - 5, top);
	volume_view.icon_width = 30;
	volume_view.icon_height = KWL_GLASS_BAR - 6;
	if (!volume_view.icon_logged && server->view_output == KWL_PLANE_ANCHOR) {
		volume_view.icon_logged = 1U;
		printf("KWL VOLUME icon x=%d y=%d width=%d height=%d\n", x - 5, top + 3, volume_view.icon_width, volume_view.icon_height);
	}

	/* While the popup is open its icon on the bar it opened from has a pale back of the accent the user chose (the bar keeps its colours). */
	if (volume_view.open && volume_view.output == server->view_output) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 0.28f, blue);
		glass_draw_solid(server, command, (float)(x - 5), (float)(top + KWL_GLASS_BAR_MIDDLE - 14), (float)volume_view.icon_width, 28.0f, 7.0f, blue);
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
 * Draws the open popup under the icon: its shadow, its glass, the title
 * with the volume, the slider and the mute switch, or the reason there is
 * no sound.  It is drawn by the pass of the output whose bar opened it.
 */
void
kwl_volume_draw_popup(
	struct kwl_server *server,
	struct kwl_list *command)
{
	static const float dark[4] = { 0.12f, 0.16f, 0.24f, 1.0f };
	static const float soft[4] = { 0.34f, 0.38f, 0.46f, 1.0f };
	static const float track[4] = { 0.62f, 0.66f, 0.72f, 0.55f };
	static const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	static const float edge[4] = { 0.12f, 0.16f, 0.24f, 0.25f };
	struct glass_shape shape;
	char text[32];
	float fade;
	float fill[4];
	unsigned kept;
	int32_t left;
	int32_t width;
	int32_t top;
	int32_t knob;
	int sound;

	/* Only an open popup, on its output. */
	if (!volume_view.open)
		return;
	if (volume_view.output != server->view_output)
		return;

	/* The shadow. */
	glass_shape_init(&shape, (float)volume_view.popup_x, (float)volume_view.popup_y + 6.0f, (float)VOLUME_POPUP_WIDTH, (float)volume_view.popup_height);
	shape.quad[0] -= 40.0f;
	shape.quad[1] -= 40.0f;
	shape.quad[2] += 80.0f;
	shape.quad[3] += 80.0f;
	shape.mode = MODE_SHADOW;
	shape.radius = VOLUME_RADIUS;
	shape.soft = 18.0f;
	shape.color[0] = 0.10f;
	shape.color[1] = 0.18f;
	shape.color[2] = 0.35f;
	shape.color[3] = 0.24f;
	glass_shape_draw(server, command, &shape);

	/* The glass, as white as the network's menu. */
	glass_shape_init(&shape, (float)volume_view.popup_x, (float)volume_view.popup_y, (float)VOLUME_POPUP_WIDTH, (float)volume_view.popup_height);
	shape.mode = MODE_GLASS;
	shape.radius = VOLUME_RADIUS;
	shape.color[0] = 1.0f;
	shape.color[1] = 1.0f;
	shape.color[2] = 1.0f;
	shape.color[3] = 0.86f;
	shape.edge = 0.85f;
	glass_shape_draw(server, command, &shape);

	/* The title, and the volume at the right (Muted, or the percent). */
	left = volume_view.popup_x + VOLUME_PADDING;
	width = VOLUME_POPUP_WIDTH - 2 * VOLUME_PADDING;
	top = volume_view.popup_y + VOLUME_PADDING / 2;
	glass_draw_text(server, command, SIZE_TITLE, left, top + 22, kl_tr("Sound"), width, dark);
	sound = volume_sound();
	if (sound) {
		(void)snprintf(text, sizeof(text), "%u%%", volume_view.value);
		if (volume_view.muted)
			(void)snprintf(text, sizeof(text), "%s", kl_tr("Muted"));
		glass_draw_text(server, command, SIZE_BAR, left + width - glass_text_width(server, SIZE_BAR, text), top + 22, text, width, soft);
	}

	/* The controls are pale and do nothing without sound. */
	fade = 1.0f;
	if (!sound)
		fade = 0.35f;

	/* The slider: the track, its filled part and the knob at the volume. */
	top = volume_slider_top();
	kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, fade, fill);
	glass_draw_solid(server, command, (float)left, (float)(top + (VOLUME_SLIDER_HEIGHT - VOLUME_TRACK_HEIGHT) / 2), (float)width, (float)VOLUME_TRACK_HEIGHT, 3.0f, track);
	knob = left + (int32_t)((unsigned)(width - VOLUME_KNOB) * volume_view.value / 100U);
	kept = kwl_accent_as_is(server);
	glass_draw_solid(server, command, (float)left, (float)(top + (VOLUME_SLIDER_HEIGHT - VOLUME_TRACK_HEIGHT) / 2), (float)(knob - left + VOLUME_KNOB / 2), (float)VOLUME_TRACK_HEIGHT, 3.0f, fill);
	kwl_accent_done(server, kept);
	glass_draw_solid(server, command, (float)knob - 1.0f, (float)(top + (VOLUME_SLIDER_HEIGHT - VOLUME_KNOB) / 2) - 1.0f, (float)VOLUME_KNOB + 2.0f, (float)VOLUME_KNOB + 2.0f, (float)VOLUME_KNOB / 2.0f + 1.0f, edge);
	glass_draw_solid(server, command, (float)knob, (float)(top + (VOLUME_SLIDER_HEIGHT - VOLUME_KNOB) / 2), (float)VOLUME_KNOB, (float)VOLUME_KNOB, (float)VOLUME_KNOB / 2.0f, white);

	/* The mute row: its name and switch. */
	top = volume_mute_top();
	glass_draw_text(server, command, SIZE_BAR, left, top + 22, kl_tr("Mute"), width, dark);
	volume_draw_switch(server, command, left + width, top + VOLUME_ROW_HEIGHT / 2, volume_view.muted, fade);

	/* Without sound, the reason under the controls. */
	if (!sound) {
		top += VOLUME_ROW_HEIGHT;
		if (!volume_view.state.reachable) {
			glass_draw_text(server, command, SIZE_BAR, left, top + 18, kl_tr("Sound service is not running"), width, soft);
		} else {
			glass_draw_text(server, command, SIZE_BAR, left, top + 18, kl_tr("No sound output"), width, soft);
		}
	}

	/* Output/input endpoint rows and Sound Settings link. */
	for (unsigned i = 0U; i < volume_view.row_count; i++) {
		const struct volume_row *row = &volume_view.rows[i];
		int hovered = (server->pointer_x >= volume_view.popup_x &&
		    server->pointer_x < volume_view.popup_x + VOLUME_POPUP_WIDTH &&
		    server->pointer_y >= row->top &&
		    server->pointer_y < row->top + row->height);

		if (row->kind == VOLUME_ROW_SEPARATOR) {
			static const float sep[4] = { 0.12f, 0.16f, 0.24f, 0.12f };
			glass_draw_solid(server, command, (float)left, (float)(row->top + row->height / 2), (float)width, 1.0f, 0.0f, sep);
		} else if (row->kind == VOLUME_ROW_HEADER) {
			glass_draw_text(server, command, SIZE_BAR, left, row->top + 16, row->label, width, soft);
		} else if (row->kind == VOLUME_ROW_OUTPUT || row->kind == VOLUME_ROW_INPUT) {
			int active = (row->kind == VOLUME_ROW_OUTPUT)
			    ? (row->id == volume_view.state.output_id)
			    : (row->id == volume_view.state.input_id);
			kwl_hover_probe(server, volume_view.popup_x, row->top, VOLUME_POPUP_WIDTH, row->height);
			if (hovered) {
				static const float hover_bg[4] = { 0.12f, 0.16f, 0.24f, 0.08f };
				glass_draw_solid(server, command, (float)(left - 6), (float)row->top + 1.0f, (float)(width + 12), (float)row->height - 2.0f, 8.0f, hover_bg);
			}
			if (active) {
				float accent[4];
				kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, accent);
				kept = kwl_accent_as_is(server);
				glass_draw_text(server, command, SIZE_BAR, left + 2, row->top + 20, "\xe2\x9c\x93", 18, accent);
				kwl_accent_done(server, kept);
			}
			glass_draw_text(server, command, SIZE_BAR, left + 22, row->top + 20, row->label, width - 22, dark);
		} else if (row->kind == VOLUME_ROW_SETTINGS) {
			kwl_hover_probe(server, volume_view.popup_x, row->top, VOLUME_POPUP_WIDTH, row->height);
			if (hovered) {
				static const float hover_bg[4] = { 0.12f, 0.16f, 0.24f, 0.08f };
				glass_draw_solid(server, command, (float)(left - 6), (float)row->top + 1.0f, (float)(width + 12), (float)row->height - 2.0f, 8.0f, hover_bg);
			}
			glass_draw_text(server, command, SIZE_BAR, left + 2, row->top + 22, kl_tr("Sound Settings..."), width - 4, dark);
		}
	}
}

/*
 * Handles a pointer button for the volume: a press on the icon opens or
 * closes the popup; while it is open, a press on the slider sets the volume
 * and follows a drag, a press on the mute row switches it, and a press
 * elsewhere closes the popup.  Returns 1 when the button was the volume's.
 */
int
kwl_volume_button(
	struct kwl_server *server,
	uint32_t button,
	uint32_t state)
{
	int32_t y;
	int32_t slider;
	int32_t mute;
	int inside;
	int sound;

	/* With the popup closed, only a left press on the icon. */
	if (!volume_view.open) {
		/* A release, or another button, goes on. */
		if (state == 0U || button != KWL_BUTTON_LEFT)
			return 0;

		/* A press off the icon on the bar the pointer is on goes on. */
		inside = volume_in_icon(server->pointer_output, server->pointer_x, server->pointer_y);
		if (!inside)
			return 0;

		/* Alt+click on the pill is reserved for network details. */
		if (kwl_input_alt_held(server))
			return 0;

		/* The popup opens under that icon. */
		volume_open_popup(server, server->pointer_output);
		return 1;
	}

	/* A release ends a drag: the last volume goes, with its sound. */
	if (state == 0U) {
		if (volume_view.dragging) {
			volume_view.dragging = 0U;
			volume_set(server, volume_view.value, volume_view.muted, "slider", 1U);
		}

		/* Every release is the popup's. */
		return 1;
	}

	/* A press on the icon, on any output's bar, closes it. */
	inside = volume_in_icon(server->pointer_output, server->pointer_x, server->pointer_y);
	if (inside) {
		volume_close_popup(server, "icon");
		return 1;
	}

	/* A press outside the popup closes it and goes no further. */
	inside = volume_in_popup(server->pointer_x, server->pointer_y);
	if (!inside) {
		volume_close_popup(server, "outside");
		return 1;
	}

	/* Without another button, only left click acts. */
	if (button != KWL_BUTTON_LEFT)
		return 1;

	/* Settings item works even when no sound output is active. */
	const struct volume_row *row = volume_row_at(server->pointer_y);
	if (row != NULL && row->kind == VOLUME_ROW_SETTINGS) {
		volume_close_popup(server, "settings");
		(void)kwl_spawn(server, VOLUME_SETTINGS_COMMAND, NULL, NULL);
		return 1;
	}

	/* Without sound, the audio controls do nothing. */
	sound = volume_sound();
	if (!sound)
		return 1;

	/* Output/input endpoint selection. */
	if (row != NULL && row->kind == VOLUME_ROW_OUTPUT) {
		volume_choose(server, KL_BACKEND_AUDIO_KIND_OUTPUT, row->id);
		return 1;
	}
	if (row != NULL && row->kind == VOLUME_ROW_INPUT) {
		volume_choose(server, KL_BACKEND_AUDIO_KIND_INPUT, row->id);
		return 1;
	}

	/* The rows' tops, and where the press is. */
	y = server->pointer_y;
	slider = volume_slider_top();
	mute = volume_mute_top();

	/* The slider: the volume under the pointer, then a drag. */
	if (y >= slider && y < slider + VOLUME_SLIDER_HEIGHT) {
		volume_view.dragging = 1U;
		volume_set(server, volume_slider_value(server->pointer_x), volume_view.muted, "slider", 0U);
		return 1;
	}

	/* The mute row switches mute. */
	if (y >= mute && y < mute + VOLUME_ROW_HEIGHT) {
		volume_set(server, volume_view.value, !volume_view.muted, "mute", 1U);
		return 1;
	}

	/* Succeeded: the press was the popup's. */
	return 1;
}

/*
 * Follows the pointer while the popup is open: a drag moves the volume.
 * Returns 1 when the motion was the volume's.
 */
int
kwl_volume_motion(
	struct kwl_server *server)
{
	/* A closed popup does not follow the pointer. */
	if (!volume_view.open)
		return 0;

	/* A drag sets the volume under the pointer. */
	if (volume_view.dragging)
		volume_set(server, volume_slider_value(server->pointer_x), volume_view.muted, "slider", 0U);

	/* Succeeded: the motion was the popup's. */
	return 1;
}

/*
 * Handles a key while the popup is open: Esc closes it, and the others are
 * the popup's too.  Returns 1 when the key was the volume's.
 */
int
kwl_volume_key(
	struct kwl_server *server,
	uint32_t key,
	uint32_t state)
{
	/* A closed popup takes no key. */
	if (!volume_view.open)
		return 0;

	/* Esc, pressed, closes it and suppresses its matching release. */
	if (key == VOLUME_KEY_ESC && state != 0U) {
		volume_close_popup(server, "key");
		kwl_bar_popups_esc_suppress();
	}

	/* Succeeded: the key was the popup's. */
	return 1;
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

		/* The other position, as the popup's row and the status panel switch it. */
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
 * Moves the volume with the wheel over the icon or the open popup,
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

	/* Only over the icon, or the open popup. */
	over = volume_in_icon(server->pointer_output, server->pointer_x, server->pointer_y);
	if (!over && volume_view.open)
		over = volume_in_popup(server->pointer_x, server->pointer_y);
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
 * Gives the place on the desktop the volume's popup and its shadow cover.
 * Returns 0 when it is closed.
 */
int
kwl_volume_box(
	struct kwl_server *server,
	struct kwl_overlay_box *box)
{
	(void)server;
	memset(box, 0, sizeof(*box));
	if (!volume_view.open)
		return 0;
	kwl_overlay_box_add_shadowed(box, volume_view.popup_x, volume_view.popup_y, VOLUME_POPUP_WIDTH, (uint32_t)volume_view.popup_height, 6, 40);

	/* Succeeded: the popup's place. */
	return 1;
}

/*
 * Tells whether the popup is open (the look is not still while it is).
 */
int
kwl_volume_is_open(
	void)
{
	/* Open or not. */
	return (int)volume_view.open;
}

/*
 * Dismisses the volume popup when open.
 */
void
kwl_volume_dismiss(
	struct kwl_server *server,
	const char *via)
{
	if (!volume_view.open)
		return;
	volume_close_popup(server, via);
}

/*
 * Returns the output slot the volume popup is open on, or KWL_PLANE_SLOTS.
 */
unsigned
kwl_volume_open_output(
	void)
{
	if (!volume_view.open)
		return KWL_PLANE_SLOTS;
	return volume_view.output;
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
	/* What the popup shows. */
	*value = volume_view.value;
	*muted = volume_view.muted;
	*sound = volume_sound();
}

/*
 * Sets the volume from the status panel's slider, mute kept: a step of a
 * drag is sent at most every VOLUME_SEND_MS without a sound, a final one
 * now with the feedback sound, as the popup's slider does.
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

	/* The volume, as the popup's slider sets it. */
	volume_set(server, value, volume_view.muted, "panel-slider", final);
}

/* Switches mute from the status panel's button, as the popup's row does. */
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

/* Opens the volume popup from the status panel on the given output slot. */
void
kwl_volume_panel_open(
	struct kwl_server *server,
	unsigned slot)
{
	volume_open_popup(server, slot);
}

/* Opens the popup under the icon of an output's bar, kept on that output. */
static void
volume_open_popup(
	struct kwl_server *server,
	unsigned slot)
{
	struct kwl_plane_rect output;
	int32_t icon_x;
	int32_t top;
	int placed;
	int sound;

	/* The output and the icon's place on its bar. */
	(void)kwl_output_rect(server, slot, &output);
	placed = kwl_plane_placed(&volume_view.icons, slot, &icon_x, &top);
	if (!placed)
		return;
	kwl_bar_popups_dismiss(server, KWL_BAR_POPUP_VOLUME, "other");
	volume_view.output = slot;

	/* Its place: under the icon, its right edge not past the output's. */
	volume_view.popup_x = icon_x + volume_view.icon_width / 2 - VOLUME_POPUP_WIDTH / 2;
	if (volume_view.popup_x + VOLUME_POPUP_WIDTH > output.x + (int32_t)output.width - 8)
		volume_view.popup_x = output.x + (int32_t)output.width - 8 - VOLUME_POPUP_WIDTH;
	if (volume_view.popup_x < output.x + 8)
		volume_view.popup_x = output.x + 8;
	volume_view.popup_y = top + KWL_GLASS_BAR + 6;

	/* Its height: the title, slider, mute row, optional note, output/input rows and settings. */
	sound = volume_sound();
	volume_build_rows();

	/* Open. */
	volume_view.open = 1U;
	volume_view.dragging = 0U;
	server->dirty = 1;
	printf("KWL VOLUME popup open x=%d y=%d width=%d height=%d slider=%d mute=%d sound=%d\n", volume_view.popup_x, volume_view.popup_y, VOLUME_POPUP_WIDTH, volume_view.popup_height, volume_slider_top(), volume_mute_top(), sound);
}

/* Closes the popup. */
static void
volume_close_popup(
	struct kwl_server *server,
	const char *via)
{
	/* A drag in progress ends with its volume. */
	if (volume_view.dragging) {
		volume_view.dragging = 0U;
		volume_set(server, volume_view.value, volume_view.muted, "slider", 1U);
	}

	/* Closed. */
	volume_view.open = 0U;
	server->dirty = 1;
	printf("KWL VOLUME popup close via=%s\n", via);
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

/* Tells whether a point is on the open popup. */
static int
volume_in_popup(
	int32_t x,
	int32_t y)
{
	/* Within its rectangle. */
	if (x < volume_view.popup_x || x >= volume_view.popup_x + VOLUME_POPUP_WIDTH)
		return 0;
	if (y < volume_view.popup_y || y >= volume_view.popup_y + volume_view.popup_height)
		return 0;

	/* Succeeded: on the popup. */
	return 1;
}

/* Gives the volume at a point of the slider, 0 at the track's left end and 100 at its right. */
static unsigned
volume_slider_value(
	int32_t x)
{
	int32_t left;
	int32_t width;
	int32_t offset;

	/* The knob's centre runs from the track's left end to its right end. */
	left = volume_view.popup_x + VOLUME_PADDING + VOLUME_KNOB / 2;
	width = VOLUME_POPUP_WIDTH - 2 * VOLUME_PADDING - VOLUME_KNOB;
	offset = x - left;
	if (offset < 0)
		offset = 0;
	if (offset > width)
		offset = width;

	/* Succeeded: the percent, rounded. */
	return (unsigned)((offset * 100 + width / 2) / width);
}

/* Gives the slider's row top. */
static int32_t
volume_slider_top(
	void)
{
	/* Under the title. */
	return volume_view.popup_y + VOLUME_PADDING / 2 + VOLUME_TITLE_HEIGHT;
}

/* Gives the mute row's top. */
static int32_t
volume_mute_top(
	void)
{
	/* Under the slider. */
	return volume_slider_top() + VOLUME_SLIDER_HEIGHT;
}

static void
volume_add_row(
	enum volume_row_kind kind,
	uint32_t id,
	const char *label,
	int32_t height,
	int32_t *top)
{
	struct volume_row *row;

	if (volume_view.row_count >= VOLUME_ROWS_MAX)
		return;
	row = &volume_view.rows[volume_view.row_count++];
	row->kind = kind;
	row->id = id;
	row->top = *top;
	row->height = height;
	if (label != NULL)
		(void)snprintf(row->label, sizeof(row->label), "%s", label);
	else
		row->label[0] = '\0';
	*top += height;
}

static void
volume_add_endpoint_group(
	unsigned kind,
	enum volume_row_kind row_kind,
	const char *header,
	int32_t *top)
{
	size_t i;
	int any = 0;

	for (i = 0U; i < volume_view.endpoint_count; i++) {
		if (volume_view.endpoints[i].kind != kind)
			continue;
		if (!any) {
			volume_add_row(VOLUME_ROW_SEPARATOR, 0U, NULL, VOLUME_SEP_HEIGHT, top);
			volume_add_row(VOLUME_ROW_HEADER, 0U, header, VOLUME_HEADER_HEIGHT, top);
			any = 1;
		}
		volume_add_row(row_kind, volume_view.endpoints[i].id, volume_endpoint_name(&volume_view.endpoints[i]), VOLUME_ITEM_HEIGHT, top);
	}
}

/* Builds the dynamic rows (outputs, inputs, Sound Settings) and updates popup_height. */
static void
volume_build_rows(
	void)
{
	int32_t top;

	volume_view.row_count = 0U;
	top = volume_mute_top() + VOLUME_ROW_HEIGHT;
	if (!volume_sound())
		top += VOLUME_NOTE_HEIGHT;

	volume_add_endpoint_group(KL_BACKEND_AUDIO_KIND_OUTPUT, VOLUME_ROW_OUTPUT, kl_tr("Output"), &top);
	volume_add_endpoint_group(KL_BACKEND_AUDIO_KIND_INPUT, VOLUME_ROW_INPUT, kl_tr("Input"), &top);

	volume_add_row(VOLUME_ROW_SEPARATOR, 0U, NULL, VOLUME_SEP_HEIGHT, &top);
	volume_add_row(VOLUME_ROW_SETTINGS, 0U, NULL, VOLUME_ROW_HEIGHT, &top);

	volume_view.popup_height = top - volume_view.popup_y + VOLUME_PADDING / 2;
}

/* Returns the dynamic row at y, or NULL. */
static const struct volume_row *
volume_row_at(
	int32_t y)
{
	unsigned i;

	for (i = 0U; i < volume_view.row_count; i++) {
		const struct volume_row *row = &volume_view.rows[i];
		if (y >= row->top && y < row->top + row->height)
			return row;
	}
	return NULL;
}

/* Draws a switch, its right edge at right, on or off, faded when it cannot be used. */
static void
volume_draw_switch(
	struct kwl_server *server,
	struct kwl_list *command,
	int32_t right,
	int32_t middle,
	unsigned on,
	float fade)
{
	float pill[4] = { 0.62f, 0.66f, 0.72f, 1.0f };
	float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	unsigned kept;
	int32_t x;

	/* The pill: the accent the user chose when on, drawn as it is with its knob (ws179-p001). */
	kept = server->keep_colours;
	if (on) {
		kwl_accent_colour(server, server->dark, KWL_ACCENT_FILL, 1.0f, pill);
		kept = kwl_accent_as_is(server);
	}

	/* Faded when it cannot be used, and drawn. */
	pill[3] *= fade;
	white[3] *= fade;
	x = right - 36;
	glass_draw_solid(server, command, (float)x, (float)(middle - 10), 36.0f, 20.0f, 10.0f, pill);

	/* The knob, right when on. */
	if (on) {
		glass_draw_solid(server, command, (float)(x + 18), (float)(middle - 8), 16.0f, 16.0f, 8.0f, white);
	} else {
		glass_draw_solid(server, command, (float)(x + 2), (float)(middle - 8), 16.0f, 16.0f, 8.0f, white);
	}
	kwl_accent_done(server, kept);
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
	/* The same word as the volume's popup. */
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
