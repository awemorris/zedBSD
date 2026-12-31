/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The global of an audio worklet.
 *
 * A context's audio worklet is a worker (view/worker.c) whose window is given
 * the seat of its context (webaudio/seat.h) and made an
 * AudioWorkletGlobalScope by the prelude (prelude/audio-worklet.js): it keeps
 * only the JavaScript names, and loads the modules the page's addModule()
 * asks for with import().
 *
 * The prelude's natives of this file:
 *
 * - workletImport(url, credentials): the promise of bind_host's import_worklet
 *   (credentials: 'same-origin', 'omit' or 'include').
 * - workletMade(number): the construction of the processor of the node of a
 *   number has ended, so the context's computing no longer waits for it.
 * - workletReport(exception): reports an exception a processor threw, as
 *   thrown from where it was thrown; the error hook sends it to the page.
 * - workletFrame(): the frame of the context's graph.
 * - workletRate(): the context's sample rate.
 */

#include "bind/internal.h"
#include "js/builtin.h"
#include "webaudio/graph.h"
#include "webaudio/offline.h"
#include "webaudio/seat.h"
#include "webaudio/worklet.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int audio_worklet_import(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int audio_worklet_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int audio_worklet_rate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int audio_worklet_made(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int audio_worklet_report(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int audio_worklet_text(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, struct wb_buffer *text);
static struct webaudio_context *audio_worklet_context(struct vm_realm *realm);

/* A native of the table below: its name, the arguments it takes and its function. */
struct audio_worklet_native {
	const char *name;
	unsigned length;
	vm_native function;
};

/* The natives this file adds to the prelude's (constant, as long as the program). */
static const struct audio_worklet_native audio_worklet_natives[] = {
	{ "workletImport", 2, audio_worklet_import },
	{ "workletFrame", 0, audio_worklet_frame },
	{ "workletRate", 0, audio_worklet_rate },
	{ "workletMade", 1, audio_worklet_made },
	{ "workletReport", 1, audio_worklet_report }
};

/*
 * Makes a window the global of an audio worklet, whose end of the pair is
 * move; its URLs are read against url.  The window keeps the seat.
 */
int
bind_worklet_scope(
	struct bind_window *window,
	uint64_t move,
	const char *url,
	struct webaudio_seat *seat)
{
	vm_value argument;
	size_t mark;
	int status;

	/* A worklet's global is a worker's, with a seat of its own hold. */
	window->worker = 1;
	window->worklet = 1;
	webaudio_seat_release(window->seat);
	window->seat = webaudio_seat_keep(seat);

	/* The URL the worklet's URLs are read against. */
	free(window->worker_url);
	window->worker_url = strdup(url);
	if (window->worker_url == NULL)
		return ENOMEM;

	/* The prelude's worklet hook takes the end of the pair. */
	mark = vm_pin_enter(window->realm->heap);
	argument = vm_value_number((double)move);
	vm_pin_argument(window->realm->heap, &argument);
	status = bind_worker_hook(window, "worklet", &argument, 1U);
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Adds the natives of the audio worklets to the prelude's. */
int
bind_audio_worklet_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value natives_value;
	size_t index;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* Each native, made and put on the prelude's object by its name. */
	status = 0;
	for (index = 0; status == 0 && index < sizeof(audio_worklet_natives) / sizeof(audio_worklet_natives[0]); index++) {
		status = js_builtin_function(realm, audio_worklet_natives[index].name, audio_worklet_natives[index].length,
		    audio_worklet_natives[index].function, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), audio_worklet_natives[index].name,
			    vm_value_cell(function), JS_BUILTIN_METHOD);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	/* Reports why a native could not be added. */
	return status;
}

/* workletImport(url, credentials): loads and runs the module a page's addModule() asked for. */
static int
audio_worklet_import(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_buffer url;
	struct wb_buffer mode;
	int credentials;
	int differs;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a worklet's global, whose page can load modules, takes one. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	if (!window->worklet || window->host.import_worklet == NULL)
		return vm_throw_type_error(realm, "workletImport: not an audio worklet.");

	/* The URL and the credentials, copied out of the heap. */
	wb_buffer_init(&url);
	wb_buffer_init(&mode);
	status = audio_worklet_text(realm, args, count, 0U, &url);
	if (status == 0)
		status = audio_worklet_text(realm, args, count, 1U, &mode);

	/* The page's loader, which gives the promise. */
	credentials = BIND_CREDENTIALS_SAME_ORIGIN;
	if (status == 0) {
		differs = strcmp(wb_buffer_string(&mode), "omit");
		if (differs == 0)
			credentials = BIND_CREDENTIALS_OMIT;
		differs = strcmp(wb_buffer_string(&mode), "include");
		if (differs == 0)
			credentials = BIND_CREDENTIALS_INCLUDE;
		status = window->host.import_worklet(window->host.context, window, wb_buffer_string(&url), credentials, result);
	}
	wb_buffer_release(&mode);
	wb_buffer_release(&url);
	return status;
}

/* workletFrame(): the frame the context's graph has computed to. */
static int
audio_worklet_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_context *context;
	uint64_t frame;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	frame = 0U;
	context = audio_worklet_context(realm);
	if (context != NULL)
		frame = webaudio_graph_frame(context->graph);
	*result = vm_value_number((double)frame);
	return 0;
}

/* workletRate(): the sample rate of the context. */
static int
audio_worklet_rate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_context *context;
	double rate;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	rate = 0.0;
	context = audio_worklet_context(realm);
	if (context != NULL)
		rate = context->rate;
	*result = vm_value_number(rate);
	return 0;
}

/* workletMade(number): the processor of the node of a number is there, or failed. */
static int
audio_worklet_made(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_context *context;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The node's number, which the page gave. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_to_number(realm, js_argument(args, count, 0), &number);
	if (status != 0)
		return status;
	context = audio_worklet_context(realm);
	if (context == NULL)
		return 0;

	/* The node no longer holds up the computing, which goes on if it only waited for this. */
	webaudio_worklet_made(context->graph, (uint32_t)number);
	webaudio_offline_answered(context);
	return 0;
}

/* workletReport(exception): reports what a processor threw, which the error hook sends the page. */
static int
audio_worklet_report(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);

	/* The realm still knows where the value was thrown, as the prelude caught it. */
	*result = VM_VALUE_UNDEFINED;
	bind_report_exception(bind_window_of(realm), js_argument(args, count, 0));
	return 0;
}

/* Copies an argument, as a string, into UTF-8. */
static int
audio_worklet_text(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_buffer *text)
{
	struct vm_string *string;
	int status;

	status = bind_to_string(realm, js_argument(args, count, index), &string);
	if (status != 0)
		return status;
	status = vm_string_to_utf8(string, text);
	return status;
}

/* The context of the worklet the realm's window is, or NULL when it is none. */
static struct webaudio_context *
audio_worklet_context(
	struct vm_realm *realm)
{
	struct webaudio_context *context;
	struct bind_window *window;

	window = bind_window_of(realm);
	if (window->seat == NULL)
		return NULL;
	context = webaudio_seat_context(window->seat);
	return context;
}
