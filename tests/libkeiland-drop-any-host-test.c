/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for a window that accepts a drag of any type (KL_DROP_ANY) in
 * clipboard.c: what the offer is answered, what the window hears, and that
 * the names of the offer's types go with the offer.
 */

#include "userland/desktop/libkeiland/ui/clipboard.c"

#include <stdio.h>

#ifndef KL_DROP_ANY
#define KL_DROP_ANY 8U
#endif

/* The type a page's own drag offers. */
#define TYPE_WEB	"application/x-keiland-web-data"

/* How many inputs a case records, and the longest type name kept. */
#define EVENTS		16U
#define NAME_ROOM	64U

static struct kl_window window;
static struct kl_window_event events[EVENTS];
static unsigned event_count;
static unsigned accept_count;
static unsigned destroy_count;
static char accept_name[NAME_ROOM];
static char surface_token;
static char offer_tokens[2];

static void case_begin(unsigned types);
static void case_end(void);
static struct wl_data_offer *drag_in(unsigned which, const char *const *types, unsigned count);
static int expect(int holds, const char *what);
static int case_own_type_accepted(void);
static int case_own_type_refused(void);
static int case_text_beside_own(void);
static int case_any_alone_on_text(void);
static int case_no_type_and_unknown_bit(void);
static int case_names_leave(void);
static int case_names_replaced(void);
static int case_names_closed(void);
static int case_names_kept_for_drop(void);

/* Supplies the clock the pipe reading asks for. */
uint64_t
keiui_clock_ms(void)
{
	/* No case waits. */
	return 0U;
}

/* Keeps the place as it came. */
double
keiui_window_pixels(
	const struct kl_window *target,
	double units)
{
	(void)target;
	return units;
}

/* Stubs shared-memory buffer teardown retained by drag-icon cleanup. */
void
keiui_shm_free(
	struct keiui_shm_buffer *buffer)
{
	(void)buffer;
}

/* Records an input of the window. */
struct kl_window_event *
keiui_window_push(
	struct kl_window *target,
	unsigned kind)
{
	struct kl_window_event *event;

	/* A full record drops it. */
	(void)target;
	if (event_count == EVENTS)
		return NULL;

	/* The next one, of the kind. */
	event = &events[event_count];
	event_count++;
	memset(event, 0, sizeof(*event));
	event->kind = kind;
	return event;
}

/* Converts the fixed-point units of a drag's place. */
double
wl_fixed_to_double(
	wl_fixed_t fixed)
{
	return (double)fixed / 256.0;
}

/* Stubs surface destruction retained by drag-icon cleanup. */
void
wl_surface_destroy(
	struct wl_surface *object)
{
	(void)object;
}

/* Stubs data-offer listener registration retained by device listener. */
int
wl_data_offer_add_listener(
	struct wl_data_offer *wl_data_offer,
	const struct wl_data_offer_listener *listener,
	void *data)
{
	(void)wl_data_offer;
	(void)listener;
	(void)data;
	return 0;
}

/* Records an offer's acceptance and the type's name, "(none)" for none. */
void
wl_data_offer_accept(
	struct wl_data_offer *wl_data_offer,
	uint32_t serial,
	const char *mime_type)
{
	const char *name;

	/* The last name, and how many answers were sent. */
	(void)wl_data_offer;
	(void)serial;
	name = mime_type;
	if (name == NULL)
		name = "(none)";
	(void)snprintf(accept_name, sizeof(accept_name), "%s", name);
	accept_count++;
}

/* Counts the offers destroyed. */
void
wl_data_offer_destroy(
	struct wl_data_offer *wl_data_offer)
{
	(void)wl_data_offer;
	destroy_count++;
}

/* Stubs data-offer action selection retained by drag answer handler. */
void
wl_data_offer_set_actions(
	struct wl_data_offer *wl_data_offer,
	uint32_t dnd_actions,
	uint32_t preferred_action)
{
	(void)wl_data_offer;
	(void)dnd_actions;
	(void)preferred_action;
}

/* Stubs the end of a drop. */
void
wl_data_offer_finish(
	struct wl_data_offer *wl_data_offer)
{
	(void)wl_data_offer;
}

/* Stubs the reading of an offer, which no case reaches. */
void
wl_data_offer_receive(
	struct wl_data_offer *wl_data_offer,
	const char *mime_type,
	int32_t fd)
{
	(void)wl_data_offer;
	(void)mime_type;
	(void)fd;
}

/* Stubs the data device's release at the window's close. */
void
wl_data_device_release(
	struct wl_data_device *wl_data_device)
{
	(void)wl_data_device;
}

/* Stubs the destruction of a paste's question at the window's close. */
void
wl_callback_destroy(
	struct wl_callback *wl_callback)
{
	(void)wl_callback;
}

/* Stubs the data device manager's destruction at the window's close. */
void
wl_data_device_manager_destroy(
	struct wl_data_device_manager *wl_data_device_manager)
{
	(void)wl_data_device_manager;
}

/* Stubs data-source destruction retained by source listener callbacks. */
void
wl_data_source_destroy(
	struct wl_data_source *wl_data_source)
{
	(void)wl_data_source;
}

/* Stubs Wayland display flushing retained by drag answer handler. */
int
wl_display_flush(
	struct wl_display *display)
{
	(void)display;
	return 0;
}

/* Gives the data device manager's version. */
uint32_t
wl_proxy_get_version(
	struct wl_proxy *proxy)
{
	(void)proxy;
	return 3U;
}

/*
 * Runs the cases and reports pass or fail.
 */
int
main(void)
{
	static int (*const cases[])(void) = {
		case_own_type_accepted,
		case_own_type_refused,
		case_text_beside_own,
		case_any_alone_on_text,
		case_no_type_and_unknown_bit,
		case_names_leave,
		case_names_replaced,
		case_names_closed,
		case_names_kept_for_drop
	};
	unsigned index;
	unsigned count;
	unsigned failed;
	int ok;

	/* Each case. */
	failed = 0U;
	count = (unsigned)(sizeof(cases) / sizeof(cases[0]));
	for (index = 0U; index < count; index++) {
		ok = cases[index]();
		if (!ok)
			failed++;
	}

	/* Reports the summary line and exits with failure if any case failed. */
	if (failed != 0U) {
		printf("libkeiland-drop-any: FAIL (%u of %u cases)\n", failed, count);
		return 1;
	}

	/* Succeeded: all cases passed. */
	printf("libkeiland-drop-any: PASS (%u cases)\n", count);
	return 0;
}

/* A window of its own record that accepts the types, with nothing heard yet. */
static void
case_begin(
	unsigned types)
{
	int error;

	/* The window and its record. */
	memset(&window, 0, sizeof(window));
	window.data = &window.own_data;
	window.own_data.window = &window;
	window.surface = (struct wl_surface *)&surface_token;

	/* What it takes. */
	error = kl_window_accept_drops(&window, types);
	(void)expect(error == 0, "the types are accepted");

	/* Nothing heard yet. */
	event_count = 0U;
	accept_count = 0U;
	destroy_count = 0U;
	accept_name[0] = '\0';
}

/* Closes the window, which frees every name it or its record holds. */
static void
case_end(void)
{
	keiui_clipboard_close(&window);
}

/* A drag with the types comes over the window at (1, 2); returns its offer. */
static struct wl_data_offer *
drag_in(
	unsigned which,
	const char *const *types,
	unsigned count)
{
	struct wl_data_offer *offer;
	unsigned index;

	/* The offer and each of its types. */
	offer = (struct wl_data_offer *)&offer_tokens[which];
	clipboard_offer(&window.own_data, NULL, offer);
	for (index = 0U; index < count; index++)
		clipboard_type(&window.own_data, offer, types[index]);

	/* Its enter. */
	clipboard_enter(&window.own_data, NULL, 1U, window.surface, 256, 512, offer);
	return offer;
}

/* Reports what does not hold; returns whether it does. */
static int
expect(
	int holds,
	const char *what)
{
	if (!holds)
		fprintf(stderr, "expected: %s\n", what);
	return holds;
}

/* A drag of the page's own type alone, on a window that takes any. */
static int
case_own_type_accepted(void)
{
	static const char *const types[] = { TYPE_WEB };
	char *data;
	size_t length;
	unsigned type;
	int error;
	int same;
	int ok;

	/* The enter is told and the offer accepted by its type's name. */
	case_begin(KL_DROP_ANY | KL_DROP_TEXT);
	(void)drag_in(0U, types, 1U);
	ok = expect(event_count == 1U, "one input at the enter");
	ok &= expect(events[0].kind == KL_WINDOW_DROP_ENTER, "the input is the enter");
	ok &= expect(events[0].code == KL_DROP_ANY, "the enter's code is ANY");
	ok &= expect(events[0].x == 1.0, "the enter's x");
	ok &= expect(events[0].y == 2.0, "the enter's y");
	ok &= expect(accept_count == 1U, "one accept at the enter");
	same = strcmp(accept_name, TYPE_WEB);
	ok &= expect(same == 0, "the accept names the type");

	/* The application takes nothing here, then a move. */
	kl_window_answer_drop(&window, 0U, 0U);
	same = strcmp(accept_name, "(none)");
	ok &= expect(same == 0, "a refusal accepts no type");
	kl_window_answer_drop(&window, KL_DND_MOVE, KL_DND_MOVE);
	same = strcmp(accept_name, TYPE_WEB);
	ok &= expect(same == 0, "a move accepts the type again");

	/* The drop is told as ANY and has nothing to read. */
	clipboard_drop(&window.own_data, NULL);
	ok &= expect(event_count == 2U, "one input at the drop");
	ok &= expect(events[1].kind == KL_WINDOW_DROP, "the input is the drop");
	ok &= expect(events[1].code == KL_DROP_ANY, "the drop's code is ANY");
	error = kl_window_receive_drop(&window, &data, &length, &type);
	ok &= expect(error == ENOENT, "nothing is read");
	ok &= expect(type == 0U, "the type read is 0");
	ok &= expect(data == NULL, "no data is given");
	case_end();
	return ok;
}

/* The same drag on a window that did not say it takes any type. */
static int
case_own_type_refused(void)
{
	static const char *const types[] = { TYPE_WEB };
	int same;
	int ok;

	/* Refused, the offer destroyed, the window told nothing. */
	case_begin(KL_DROP_TEXT);
	(void)drag_in(0U, types, 1U);
	ok = expect(event_count == 0U, "no input");
	same = strcmp(accept_name, "(none)");
	ok &= expect(same == 0, "no type is accepted");
	ok &= expect(destroy_count == 1U, "the offer is destroyed once");
	ok &= expect(window.drop_name_count == 0U, "no name is kept");
	case_end();
	return ok;
}

/* A drag of text beside the page's own type: read as text, as before. */
static int
case_text_beside_own(void)
{
	static const char *const types[] = {
		TYPE_WEB,
		"text/plain",
		"text/plain;charset=utf-8"
	};
	int same;
	int ok;

	/* Both bits at the enter, the text's type accepted, text at the drop. */
	case_begin(KL_DROP_ANY | KL_DROP_TEXT);
	(void)drag_in(0U, types, 3U);
	ok = expect(event_count == 1U, "one input at the enter");
	ok &= expect(events[0].code == (KL_DROP_ANY | KL_DROP_TEXT), "the enter's code is ANY and TEXT");
	same = strcmp(accept_name, "text/plain;charset=utf-8");
	ok &= expect(same == 0, "the accept names the UTF-8 text");
	clipboard_drop(&window.own_data, NULL);
	ok &= expect(events[1].code == KL_DROP_TEXT, "the drop's code is TEXT");
	case_end();
	return ok;
}

/* A drag of text on a window that takes any type and no other. */
static int
case_any_alone_on_text(void)
{
	static const char *const types[] = { "text/plain" };
	char *data;
	size_t length;
	unsigned type;
	int error;
	int same;
	int ok;

	/* ANY alone, and nothing to read. */
	case_begin(KL_DROP_ANY);
	(void)drag_in(0U, types, 1U);
	ok = expect(event_count == 1U, "one input at the enter");
	ok &= expect(events[0].code == KL_DROP_ANY, "the enter's code is ANY");
	same = strcmp(accept_name, "text/plain");
	ok &= expect(same == 0, "the accept names the first type");
	clipboard_drop(&window.own_data, NULL);
	error = kl_window_receive_drop(&window, &data, &length, &type);
	ok &= expect(error == ENOENT, "nothing is read");
	case_end();
	return ok;
}

/* An offer without a type, and a bit that is not known. */
static int
case_no_type_and_unknown_bit(void)
{
	int error;
	int ok;

	/* No name to accept: refused even by a window that takes any. */
	case_begin(KL_DROP_ANY);
	(void)drag_in(0U, NULL, 0U);
	ok = expect(event_count == 0U, "no input");
	ok &= expect(destroy_count == 1U, "the offer is destroyed once");

	/* The unknown bit changes nothing. */
	error = kl_window_accept_drops(&window, 16U);
	ok &= expect(error == EINVAL, "an unknown bit is refused");
	ok &= expect(window.drop_types == KL_DROP_ANY, "the types stay");
	case_end();
	return ok;
}

/* The names go when the drag leaves. */
static int
case_names_leave(void)
{
	static const char *const types[] = { TYPE_WEB, "text/plain" };
	int ok;

	/* Held over the window, freed at the leave. */
	case_begin(KL_DROP_ANY);
	(void)drag_in(0U, types, 2U);
	ok = expect(window.drop_name_count == 2U, "both names are held");
	ok &= expect(window.own_data.pending_type_count == 0U, "the record holds none");
	clipboard_leave(&window.own_data, NULL);
	ok &= expect(window.drop_name_count == 0U, "no name after the leave");
	case_end();
	return ok;
}

/* A second enter frees the first one's names; the end of the drop frees the second's. */
static int
case_names_replaced(void)
{
	static const char *const first[] = { TYPE_WEB, "text/plain" };
	static const char *const second[] = { TYPE_WEB };
	int ok;

	/* Two enters without a leave. */
	case_begin(KL_DROP_ANY);
	(void)drag_in(0U, first, 2U);
	(void)drag_in(1U, second, 1U);
	ok = expect(window.drop_name_count == 1U, "the second drag's name is held");
	kl_window_finish_drop(&window, KL_DND_COPY);
	ok &= expect(window.drop_name_count == 0U, "no name after the finish");
	case_end();
	return ok;
}

/* The names go when the window closes. */
static int
case_names_closed(void)
{
	static const char *const types[] = { TYPE_WEB };
	int ok;

	/* Closed with the drag over it. */
	case_begin(KL_DROP_ANY);
	(void)drag_in(0U, types, 1U);
	ok = expect(window.drop_name_count == 1U, "the name is held");
	case_end();
	ok &= expect(window.drop_name_count == 0U, "no name after the close");
	return ok;
}

/* A leave after the drop keeps the offer and its names until the finish. */
static int
case_names_kept_for_drop(void)
{
	static const char *const types[] = { TYPE_WEB };
	int ok;

	/* Dropped, left, finished. */
	case_begin(KL_DROP_ANY);
	(void)drag_in(0U, types, 1U);
	clipboard_drop(&window.own_data, NULL);
	clipboard_leave(&window.own_data, NULL);
	ok = expect(window.drop_name_count == 1U, "the name waits with the drop");
	kl_window_finish_drop(&window, 0U);
	ok &= expect(window.drop_name_count == 0U, "no name after the drop is given up");
	case_end();
	return ok;
}
