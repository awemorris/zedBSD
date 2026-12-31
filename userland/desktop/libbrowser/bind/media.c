/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HTMLMediaElement, HTMLVideoElement and HTMLAudioElement: what a script
 * sees of a <video> or an <audio>.  The interfaces here hold only
 * canPlayType and the constants; every attribute and operation else is the
 * prelude's (prelude/media.js), over a few natives:
 *
 * - mediaState reads the element's state from the host (the page's media),
 *   mediaCall asks the host for a play, a seek, a load, a rate and so on,
 *   mediaRanges, mediaCurrentSrc and mediaErrorMessage read what is more
 *   than a number, mediaType answers a media type and mediaDecoding a
 *   configuration of Media Capabilities.
 * - setMediaHook gives the one function the host's news comes to
 *   (bind_media_notify): an event to queue at the element, play() promises
 *   to settle, a MediaSource to attach.
 */

#include "bind/internal.h"
#include "base/media-type.h"
#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

/* How many numbers mediaState gives (struct bind_media's, in its order). */
#define MEDIA_STATE_COUNT	21

/* The most cues a video shows at once and code units of one cue's words that are passed to the host, and the values of one cue in mediaCaptions's list. */
#define MEDIA_CAPTIONS		32U
#define MEDIA_CAPTION_UNITS	4096U
#define MEDIA_CAPTION_VALUES	6U

/* The furthest a cue's line number goes either way. */
#define MEDIA_CAPTION_LINES	1000000.0

/*
 * The largest picture and frame rate decodingInfo calls smooth: what the
 * software decoder keeps up with on the smallest memory profile with no
 * hardware decoding (720p at 60 frames a second).
 */
#define DECODING_SMOOTH_PIXELS	(1280U * 720U)
#define DECODING_SMOOTH_RATE	60.0

/* What mediaDecoding answers: the bits of its number. */
#define DECODING_SUPPORTED	1
#define DECODING_SMOOTH		2
#define DECODING_EFFICIENT	4

/* The largest picture decodingInfo calls smooth where the hardware decodes it, at the same rate: 1080p at 60. */
#define DECODING_HARDWARE_SMOOTH_PIXELS	(1920U * 1080U)

static int media_this(struct vm_realm *realm, vm_value this_value, struct dom_element **element);
static int media_element_argument(struct vm_realm *realm, const vm_value *args, unsigned count, struct dom_element **element);
static int media_text_result(struct vm_realm *realm, const char *text, size_t length, vm_value *result);
static int media_type_check(struct vm_realm *realm, vm_value text, unsigned use, unsigned *answer, unsigned *kinds);
static int media_type_answer(struct vm_realm *realm, vm_value text, unsigned use, unsigned *answer);
static int media_native_text(struct vm_realm *realm, const vm_value *args, unsigned count, int which, vm_value *result);
static int media_native_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_ranges(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_current_src(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_error_message(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_set_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_set_frame_hook(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_policy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_native_captions(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_caption_read(struct vm_realm *realm, vm_value *list, uint32_t first, struct bind_caption *caption, struct wb_units *words, vm_value *value);
static int media_caption_number(struct vm_realm *realm, vm_value *list, uint32_t index, double low, double high, double *number, int *none, vm_value *value);
static int media_native_decoding(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int media_can_play_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The operations of HTMLMediaElement: the rest is the prelude's. */
static const struct bind_operation media_operations[] = {
	{ "canPlayType", 1, media_can_play_type },
	{ NULL, 0, NULL }
};

/* The constants of HTMLMediaElement (the network and ready states, on the interface and its prototype). */
static const struct bind_constant media_constants[] = {
	{ "NETWORK_EMPTY", 0 },
	{ "NETWORK_IDLE", 1 },
	{ "NETWORK_LOADING", 2 },
	{ "NETWORK_NO_SOURCE", 3 },
	{ "HAVE_NOTHING", 0 },
	{ "HAVE_METADATA", 1 },
	{ "HAVE_CURRENT_DATA", 2 },
	{ "HAVE_FUTURE_DATA", 3 },
	{ "HAVE_ENOUGH_DATA", 4 },
	{ NULL, 0 }
};

/* The HTMLMediaElement interface. */
const struct bind_interface bind_html_media_element_interface = {
	"HTMLMediaElement", BIND_HTML_ELEMENT, 0, NULL, NULL, media_operations, media_constants
};

/* The HTMLVideoElement interface (video elements'). */
const struct bind_interface bind_html_video_element_interface = {
	"HTMLVideoElement", BIND_HTML_MEDIA_ELEMENT, 0, NULL, NULL, NULL, NULL
};

/* The HTMLAudioElement interface (audio elements'). */
const struct bind_interface bind_html_audio_element_interface = {
	"HTMLAudioElement", BIND_HTML_MEDIA_ELEMENT, 0, NULL, NULL, NULL, NULL
};

/*
 * Adds the media natives (mediaState, mediaCall, mediaRanges,
 * mediaCurrentSrc, mediaErrorMessage, setMediaHook, setVideoFrameHook,
 * mediaType, mediaDecoding, mediaPolicy, mediaCaptions) to the object the
 * prelude is given.  Returns 0, or the error of making one.
 */
int
bind_media_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* mediaState(element): the element's numbers. */
	status = js_builtin_function(realm, "mediaState", 1, media_native_state, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaState", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* mediaCall(element, request, value): a play, a seek, a load, a rate... */
	if (status == 0)
		status = js_builtin_function(realm, "mediaCall", 3, media_native_call, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaCall", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* mediaRanges(element, which): buffered, seekable or played as start and end numbers. */
	if (status == 0)
		status = js_builtin_function(realm, "mediaRanges", 2, media_native_ranges, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaRanges", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* mediaCurrentSrc(element) and mediaErrorMessage(element): text. */
	if (status == 0)
		status = js_builtin_function(realm, "mediaCurrentSrc", 1, media_native_current_src, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaCurrentSrc", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status == 0)
		status = js_builtin_function(realm, "mediaErrorMessage", 1, media_native_error_message, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaErrorMessage", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* setMediaHook(function): the function the host's news comes to. */
	if (status == 0)
		status = js_builtin_function(realm, "setMediaHook", 1, media_native_set_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "setMediaHook", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* setVideoFrameHook(function): the function a rendering update calls for the videos' new pictures. */
	if (status == 0)
		status = js_builtin_function(realm, "setVideoFrameHook", 1, media_native_set_frame_hook, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "setVideoFrameHook", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* mediaType(type, use): the browser's answer about a media type. */
	if (status == 0)
		status = js_builtin_function(realm, "mediaType", 2, media_native_type, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaType", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* mediaDecoding(type, use, kind, width, height, framerate): whether a configuration can be decoded, and smoothly. */
	if (status == 0)
		status = js_builtin_function(realm, "mediaDecoding", 6, media_native_decoding, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaDecoding", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* mediaPolicy(element, url): whether the media-src lets a <track>'s file be had. */
	if (status == 0)
		status = js_builtin_function(realm, "mediaPolicy", 2, media_native_policy, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaPolicy", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* mediaCaptions(element, list): the cues a video shows now. */
	if (status == 0)
		status = js_builtin_function(realm, "mediaCaptions", 2, media_native_captions, NULL, &function);
	if (status == 0)
		status = js_builtin_value(realm, vm_object_of(natives_value), "mediaCaptions", vm_value_cell(function), JS_BUILTIN_METHOD);

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/*
 * Tells a media element's script side what the host saw: calls the hook the
 * prelude set with what (BIND_MEDIA_NOTIFY_*), the element and the text.
 * The hook only queues work; it runs no script of the page.  *answer is
 * what the hook returned (0 without a hook, or when it threw: the
 * exception is reported).  Returns 0, or ENOMEM.
 */
int
bind_media_notify(
	struct bind_window *window,
	struct dom_element *element,
	int what,
	const char *text,
	int *answer)
{
	struct vm_realm *realm;
	struct vm_string *string;
	vm_value arguments[3];
	vm_value returned;
	size_t mark;
	size_t slot;
	int status;

	/* No answer unless the hook gives one. */
	if (answer != NULL)
		*answer = 0;
	realm = window->realm;
	if (window->media_hook == NULL || window->detached)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	for (slot = 0; slot < 3U; slot++)
		arguments[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 3U);
	vm_pin_local(window->realm->heap, &returned);

	/* The arguments: what, the element's wrapper, and the text last (a string made now is not left across another allocation). */
	arguments[0] = vm_value_int32(what);
	status = bind_wrap(window, &element->node, &arguments[1]);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	arguments[2] = VM_VALUE_NULL;
	if (text != NULL) {
		string = vm_string_from_utf8(realm->heap, text, strlen(text));
		if (string == NULL)
			return vm_pin_return(window->realm->heap, mark, ENOMEM);
		arguments[2] = vm_value_cell((struct vm_cell *)string);
	}

	/* The call; a hook that throws, or stops by an error the engine could not report, is said and answers nothing. */
	status = vm_call(realm, vm_value_cell(window->media_hook), VM_VALUE_UNDEFINED, arguments, 3, &returned);
	if (status != 0) {
		status = bind_callback_status(window, status, "a media element");
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* A number answers. */
	if (answer != NULL && vm_value_is_number(returned))
		*answer = (int)vm_value_as_number(returned);
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Finds the element of this (a TypeError for anything else). */
static int
media_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct dom_element **element)
{
	struct dom_node *node;
	int status;

	/* The node, which must be an element. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the element. */
	*element = (struct dom_element *)node;
	return 0;
}

/* Finds the media element the first argument of a native is (a TypeError for any other). */
static int
media_element_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	struct dom_element **element)
{
	struct dom_element *found = NULL;
	int status;

	/* An element. */
	status = media_this(realm, js_argument(args, count, 0), &found);
	if (status != 0)
		return status;

	/* A <video> or an <audio>. */
	if (found->ns != DOM_NS_HTML || (found->tag != DOM_TAG_VIDEO && found->tag != DOM_TAG_AUDIO))
		return bind_throw_illegal(realm);

	/* Succeeded: the media element. */
	*element = found;
	return 0;
}

/* Makes a string value of UTF-8 text. */
static int
media_text_result(
	struct vm_realm *realm,
	const char *text,
	size_t length,
	vm_value *result)
{
	struct vm_string *string;

	/* The string. */
	string = vm_string_from_utf8(realm->heap, text, length);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell((struct vm_cell *)string);
	return 0;
}

/* Asks the browser about a type given as a script value (a string, or what turns into one) for a use; *answer is MEDIA_TYPE_*, *kinds the kinds the type says. */
static int
media_type_check(
	struct vm_realm *realm,
	vm_value text,
	unsigned use,
	unsigned *answer,
	unsigned *kinds)
{
	struct vm_string *type;
	struct wb_buffer bytes;
	int status;

	/* The type's bytes. */
	*answer = MEDIA_TYPE_NO;
	*kinds = 0U;
	status = vm_to_string(realm, text, &type);
	if (status != 0)
		return status;
	wb_buffer_init(&bytes);
	status = vm_string_to_utf8(type, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return status;
	}

	/* The answer; a type the check refuses is not playable. */
	status = wb_media_type_check(wb_buffer_string(&bytes), bytes.length, use, answer, kinds);
	wb_buffer_release(&bytes);
	if (status != 0) {
		*answer = MEDIA_TYPE_NO;
		*kinds = 0U;
	}
	return 0;
}

/* Asks the browser about a type given as a script value for a use; *answer is MEDIA_TYPE_*. */
static int
media_type_answer(
	struct vm_realm *realm,
	vm_value text,
	unsigned use,
	unsigned *answer)
{
	unsigned kinds;

	/* The answer; the kinds are not asked. */
	return media_type_check(realm, text, use, answer, &kinds);
}

/* mediaState(element): the element's state as an array of numbers (struct bind_media's fields in order). */
static int
media_native_state(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_media state;
	struct bind_window *window;
	struct dom_element *element;
	vm_value array;
	double numbers[MEDIA_STATE_COUNT];
	int index;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The element, and the host's state of it (a window without media says the defaults). */
	status = media_element_argument(realm, args, count, &element);
	if (status != 0)
		return status;
	memset(&state, 0, sizeof(state));
	state.paused = 1;
	state.duration = NAN;
	state.playback_rate = 1.0;
	state.default_playback_rate = 1.0;
	state.volume = 1.0;
	state.preserves_pitch = 1;
	window = bind_window_of(realm);
	if (window->host.media != NULL)
		(void)window->host.media(window->host.context, element, BIND_MEDIA_STATE, 0.0, &state);

	/* The numbers in the order of the structure. */
	numbers[0] = (double)state.has;
	numbers[1] = (double)state.network_state;
	numbers[2] = (double)state.ready_state;
	numbers[3] = (double)state.paused;
	numbers[4] = (double)state.ended;
	numbers[5] = (double)state.seeking;
	numbers[6] = state.current_time;
	numbers[7] = state.duration;
	numbers[8] = state.playback_rate;
	numbers[9] = state.default_playback_rate;
	numbers[10] = state.volume;
	numbers[11] = (double)state.muted;
	numbers[12] = (double)state.preserves_pitch;
	numbers[13] = (double)state.error;
	numbers[14] = (double)state.width;
	numbers[15] = (double)state.height;
	numbers[16] = (double)state.decoded;
	numbers[17] = (double)state.dropped;
	numbers[18] = (double)state.presented;
	numbers[19] = state.picture_time;
	numbers[20] = state.picture_seen;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	/* The array of them. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	array = vm_value_cell(made);
	for (index = 0; index < MEDIA_STATE_COUNT; index++) {
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32(index), vm_value_number(numbers[index]), VM_PROPERTY_DEFAULT);
		if (status != 0)
			return status;
	}
	*result = array;
	return 0;
}

/* mediaCall(element, request, value): asks the host; a refusal (ENOTSUP) is a NotSupportedError. */
static int
media_native_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_media state;
	struct bind_window *window;
	struct dom_element *element;
	double request;
	double value;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The element, the request and its value. */
	*result = VM_VALUE_UNDEFINED;
	status = media_element_argument(realm, args, count, &element);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 1), &request);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 2), &value);
	if (status != 0)
		return status;

	/* A window without media does nothing. */
	window = bind_window_of(realm);
	if (window->host.media == NULL)
		return 0;

	/* The host's answer. */
	error = window->host.media(window->host.context, element, (int)request, value, &state);
	if (error == 0)
		return 0;
	if (error == ENOMEM)
		return ENOMEM;
	if (error == ENOTSUP)
		return bind_throw_dom(realm, "NotSupportedError", "The operation is not supported.");
	return bind_throw_dom(realm, "InvalidStateError", "The element cannot do this.");
}

/* mediaRanges(element, which): the ranges as an array of start and end numbers. */
static int
media_native_ranges(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	vm_value array;
	struct wb_vector ranges;
	double which;
	double edge;
	size_t index;
	int error;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The element and which ranges. */
	status = media_element_argument(realm, args, count, &element);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 1), &which);
	if (status != 0)
		return status;

	/* The host's ranges (none without media). */
	window = bind_window_of(realm);
	wb_vector_init(&ranges, sizeof(double));
	if (window->host.media_ranges != NULL) {
		error = window->host.media_ranges(window->host.context, element, (int)which, &ranges);
		if (error != 0) {
			wb_vector_release(&ranges);
			return ENOMEM;
		}
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	/* The array of them. */
	status = bind_array_create(realm, &made);
	if (status == 0)
		array = vm_value_cell(made);
	for (index = 0; status == 0 && index < ranges.count; index++) {
		edge = *(double *)wb_vector_at(&ranges, index);
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)index), vm_value_number(edge), VM_PROPERTY_DEFAULT);
	}
	wb_vector_release(&ranges);
	if (status != 0)
		return status;
	*result = array;
	return 0;
}

/* Gives the host's text of an element (which 0: currentSrc, 1: the error's message) as a string. */
static int
media_native_text(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int which,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct wb_buffer text;
	int status;

	/* The element, and the host's text (empty when it has none). */
	status = media_element_argument(realm, args, count, &element);
	if (status != 0)
		return status;
	wb_buffer_init(&text);
	window = bind_window_of(realm);
	if (window->host.media_text != NULL) {
		status = window->host.media_text(window->host.context, element, which, &text);
		if (status != 0) {
			wb_buffer_release(&text);
			return ENOMEM;
		}
	}

	/* The string. */
	status = media_text_result(realm, text.data == NULL ? "" : wb_buffer_string(&text), text.length, result);
	wb_buffer_release(&text);
	return status;
}

/* mediaCurrentSrc(element): the URL the element chose, "" for none. */
static int
media_native_current_src(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);

	/* The host's text 0. */
	return media_native_text(realm, args, count, 0, result);
}

/* mediaErrorMessage(element): the reason of the element's error, "" for none. */
static int
media_native_error_message(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);

	/* The host's text 1. */
	return media_native_text(realm, args, count, 1, result);
}

/*
 * mediaPolicy(element, url): whether the window's media-src lets a URL be had
 * for an element (true without a policy).  A refusal is told of as the
 * policies report it.
 */
static int
media_native_policy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_csp_request request;
	struct dom_element *element;
	struct vm_string *url;
	struct wb_buffer bytes;
	int allowed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The element, and a window without a policy. */
	*result = vm_value_boolean(1);
	status = media_element_argument(realm, args, count, &element);
	if (status != 0)
		return status;
	window = bind_window_of(realm);
	if (window->csp_count == 0)
		return 0;

	/* The URL's bytes. */
	status = vm_to_string(realm, js_argument(args, count, 1), &url);
	if (status != 0)
		return status;
	wb_buffer_init(&bytes);
	status = vm_string_to_utf8(url, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return status;
	}

	/* The media-src's answer. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_MEDIA;
	request.url = wb_buffer_string(&bytes);
	allowed = 0;
	status = bind_csp_check(window, &request, &allowed, NULL);
	wb_buffer_release(&bytes);
	if (status != 0)
		return status;

	/* Succeeded: the answer is in the result. */
	*result = vm_value_boolean(allowed != 0);
	return 0;
}

/*
 * mediaCaptions(element, list): passes the cues a video shows now to the host.
 * The list is flat, MEDIA_CAPTION_VALUES a cue: words, line or null,
 * snapToLines, position or null, size and alignment.  Cues and words past the
 * most that are passed are left out.
 */
static int
media_native_captions(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_caption captions[MEDIA_CAPTIONS];
	size_t offsets[MEDIA_CAPTIONS];
	struct wb_units words;
	struct bind_window *window;
	struct dom_element *element;
	struct vm_string *atom;
	vm_value list;
	vm_value value;
	uint32_t length;
	uint32_t cues;
	uint32_t index;
	size_t mark;
	int error;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The element and the list. */
	*result = VM_VALUE_UNDEFINED;
	status = media_element_argument(realm, args, count, &element);
	if (status != 0)
		return status;
	list = js_argument(args, count, 1);
	is_object = vm_value_is_object(list);
	if (!is_object)
		return bind_throw_illegal(realm);

	/* A window without captions does nothing. */
	window = bind_window_of(realm);
	if (window->host.media_captions == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &list);
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &value);
	wb_units_init(&words);

	/* How many cues. */
	length = 0;
	cues = 0;
	atom = vm_atom_from_ascii(realm->heap, "length");
	if (atom == NULL) {
		status = ENOMEM;
		goto out;
	}
	status = vm_get(realm, list, vm_value_cell(atom), &value);
	if (status != 0)
		goto out;
	status = vm_to_uint32(realm, value, &length);
	if (status != 0)
		goto out;
	cues = length / MEDIA_CAPTION_VALUES;
	if (cues > MEDIA_CAPTIONS)
		cues = MEDIA_CAPTIONS;

	/* Each cue; its words are put after those of the ones before. */
	for (index = 0; index < cues; index++) {
		offsets[index] = words.length;
		status = media_caption_read(realm, &list, index * MEDIA_CAPTION_VALUES, &captions[index], &words, &value);
		if (status != 0)
			goto out;
	}

	/* The words stand where the buffer ended up. */
	for (index = 0; index < cues; index++)
		captions[index].units = words.data + offsets[index];
	error = window->host.media_captions(window->host.context, element, captions, cues);
	if (error != 0)
		status = error;

out:
	wb_units_release(&words);

	/* Succeeded or not: the slots go back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Reads one cue of mediaCaptions's list, from its first value, appending its words. */
static int
media_caption_read(
	struct vm_realm *realm,
	vm_value *list,
	uint32_t first,
	struct bind_caption *caption,
	struct wb_units *words,
	vm_value *value)
{
	struct vm_string *string;
	double number;
	size_t before;
	int none;
	int status;

	/* The words, as many code units as are passed. */
	before = words->length;
	status = vm_get(realm, *list, vm_value_int32((int32_t)first), value);
	if (status != 0)
		return status;
	status = vm_to_string(realm, *value, &string);
	if (status != 0)
		return status;
	status = vm_string_append_units(string, words);
	if (status != 0)
		return status;
	if (words->length - before > MEDIA_CAPTION_UNITS)
		words->length = before + MEDIA_CAPTION_UNITS;
	caption->length = words->length - before;

	/* The line (null is auto), snapToLines, the position (null is auto), the size and the alignment. */
	status = media_caption_number(realm, list, first + 1U, -MEDIA_CAPTION_LINES, MEDIA_CAPTION_LINES, &caption->line, &caption->line_auto, value);
	if (status != 0)
		return status;
	status = media_caption_number(realm, list, first + 2U, 0.0, 1.0, &number, &none, value);
	if (status != 0)
		return status;
	caption->snap = number != 0.0;
	status = media_caption_number(realm, list, first + 3U, 0.0, 100.0, &caption->position, &caption->position_auto, value);
	if (status != 0)
		return status;
	status = media_caption_number(realm, list, first + 4U, 0.0, 100.0, &caption->size, &none, value);
	if (status != 0)
		return status;
	status = media_caption_number(realm, list, first + 5U, 0.0, 2.0, &number, &none, value);
	if (status != 0)
		return status;
	caption->align = (int)number;

	/* Succeeded: the cue is read. */
	return 0;
}

/* Reads one number of mediaCaptions's list into a range; null and what is no number are none (the number is 0). */
static int
media_caption_number(
	struct vm_realm *realm,
	vm_value *list,
	uint32_t index,
	double low,
	double high,
	double *number,
	int *none,
	vm_value *value)
{
	double read;
	int status;

	/* The value. */
	*number = 0.0;
	*none = 1;
	status = vm_get(realm, *list, vm_value_int32((int32_t)index), value);
	if (status != 0)
		return status;
	if (*value == VM_VALUE_NULL)
		return 0;
	status = vm_to_number(realm, *value, &read);
	if (status != 0)
		return status;
	if (isnan(read))
		return 0;

	/* Succeeded: the number, within its range. */
	*none = 0;
	*number = fmin(fmax(read, low), high);
	return 0;
}

/* setMediaHook(function): the function bind_media_notify calls (what, element, text). */
static int
media_native_set_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);

	/* A function. */
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setMediaHook: parameter 1 is not a function.");

	/* The window keeps it (and marks it). */
	window = bind_window_of(realm);
	window->media_hook = vm_value_as_cell(hook);
	return 0;
}

/* setVideoFrameHook(function): the function a rendering update calls with its time when a video has a new picture. */
static int
media_native_set_frame_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);

	/* A function. */
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setVideoFrameHook: parameter 1 is not a function.");

	/* The window keeps it (and marks it). */
	window = bind_window_of(realm);
	window->video_frame_hook = vm_value_as_cell(hook);
	return 0;
}

/*
 * Notes that a video a script waits on has a new picture and asks for a
 * rendering update, which calls the video frame callbacks.  *seen is the
 * window's time the picture was seen at.  Returns 0, or ENOMEM.
 */
int
bind_video_frame_seen(
	struct bind_window *window,
	double *seen)
{
	int status;

	/* When it was seen, on the clock the callbacks' times are of. */
	*seen = bind_window_current_time(window);

	/* The next update tells the scripts. */
	window->video_frames = 1;
	status = bind_rendering_request(window);
	if (status != 0)
		return status;

	/* Succeeded: an update comes. */
	return 0;
}

/* mediaType(type, use): 0, 1 or 2 for a media type that cannot, may or can probably be played (use 0), or taken by Media Source Extensions (use 1). */
static int
media_native_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	unsigned answer;
	double use;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The use, and the answer. */
	status = vm_to_number(realm, js_argument(args, count, 1), &use);
	if (status != 0)
		return status;
	status = media_type_answer(realm, js_argument(args, count, 0), use == 1.0 ? MEDIA_TYPE_MSE : MEDIA_TYPE_PLAY, &answer);
	if (status != 0)
		return status;
	*result = vm_value_int32((int32_t)answer);
	return 0;
}

/*
 * mediaDecoding(type, use, kind, width, height, framerate): the bits 1 for a
 * configuration that can be decoded, 2 for one that decodes smoothly and 4
 * for one that decodes power efficiently; 0 for one that cannot be decoded.
 * A video the hardware decodes is power efficient: a WebM one (VP9, taken
 * only while the hardware decodes it) and an H.264 one within the largest
 * picture the hardware takes.  use is 1 for Media Source Extensions, else 0
 * (a file); kind is 1 for a video and 2 for an audio.
 */
static int
media_native_decoding(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double numbers[5];
	unsigned answer;
	unsigned kinds;
	unsigned kind;
	unsigned use;
	uint32_t vp9_width;
	uint32_t vp9_height;
	uint32_t h264_width;
	uint32_t h264_height;
	uint64_t pixels;
	uint64_t smooth_pixels;
	int hardware;
	int decoding;
	int index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The numbers: the use, the kind, the size and the rate. */
	for (index = 0; index < 5; index++) {
		status = vm_to_number(realm, js_argument(args, count, (unsigned)index + 1U), &numbers[index]);
		if (status != 0)
			return status;
	}
	use = numbers[0] == 1.0 ? MEDIA_TYPE_MSE : MEDIA_TYPE_PLAY;
	kind = numbers[1] == 2.0 ? MEDIA_TYPE_AUDIO : MEDIA_TYPE_VIDEO;

	/* The type's answer; only a probable type of the kind asked is decoded. */
	status = media_type_check(realm, js_argument(args, count, 0), use, &answer, &kinds);
	if (status != 0)
		return status;
	*result = vm_value_int32(0);
	if (answer != MEDIA_TYPE_PROBABLY)
		return 0;
	if ((kinds & (MEDIA_TYPE_VIDEO | MEDIA_TYPE_AUDIO)) != kind)
		return 0;
	*result = vm_value_int32(DECODING_SUPPORTED);

	/* An audio decodes smoothly. */
	if (kind == MEDIA_TYPE_AUDIO) {
		*result = vm_value_int32(DECODING_SUPPORTED | DECODING_SMOOTH);
		return 0;
	}

	/* A video, when its size is a number a size can be and no larger and no faster than the limits. */
	if (!(numbers[2] >= 0.0 && numbers[2] <= 4294967295.0))
		return 0;
	if (!(numbers[3] >= 0.0 && numbers[3] <= 4294967295.0))
		return 0;
	pixels = (uint64_t)numbers[2] * (uint64_t)numbers[3];
	decoding = DECODING_SUPPORTED;
	smooth_pixels = DECODING_SMOOTH_PIXELS;

	/* A WebM video is VP9, which the hardware decodes up to the size it reported, all of it power efficiently. */
	if ((kinds & MEDIA_TYPE_WEBM) != 0U) {
		(void)wb_media_type_vp9(&vp9_width, &vp9_height);
		if (numbers[2] > (double)vp9_width || numbers[3] > (double)vp9_height) {
			*result = vm_value_int32(0);
			return 0;
		}
		decoding |= DECODING_EFFICIENT;
		smooth_pixels = DECODING_HARDWARE_SMOOTH_PIXELS;
	} else {
		/* Any other video is H.264: the hardware's where it takes a picture of this size, else the software decoder's. */
		hardware = wb_media_type_h264_hardware(&h264_width, &h264_height);
		if (hardware != 0 &&
		    numbers[2] <= (double)h264_width &&
		    numbers[3] <= (double)h264_height) {
			decoding |= DECODING_EFFICIENT;
			smooth_pixels = DECODING_HARDWARE_SMOOTH_PIXELS;
		}
	}
	if (pixels <= smooth_pixels && numbers[4] <= DECODING_SMOOTH_RATE)
		decoding |= DECODING_SMOOTH;
	*result = vm_value_int32(decoding);

	/* Succeeded: the answer is in the result. */
	return 0;
}

/* Tells whether a type can be played (canPlayType): "", "maybe" or "probably". */
static int
media_can_play_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_element *element;
	unsigned answer;
	int status;

	/* this must be an element. */
	status = media_this(realm, this_value, &element);
	if (status != 0)
		return status;

	/* The answer for the type given (none given is the string "undefined" as a string, which is not playable). */
	status = media_type_answer(realm, js_argument(args, count, 0), MEDIA_TYPE_PLAY, &answer);
	if (status != 0)
		return status;

	/* The word. */
	if (answer == MEDIA_TYPE_PROBABLY)
		return media_text_result(realm, "probably", 8U, result);
	if (answer == MEDIA_TYPE_MAYBE)
		return media_text_result(realm, "maybe", 5U, result);
	return media_text_result(realm, "", 0U, result);
}
