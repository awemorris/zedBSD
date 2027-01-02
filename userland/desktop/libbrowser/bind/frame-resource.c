/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Loaded child owners retain actual resource metadata and collectible independent realms.
 */

#include "bind/internal.h"
#include "net/net.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void frame_follow_prepare(struct bind_window *parent, struct dom_element *element, struct bind_window *retired, struct vm_realm **follow_realm, vm_value *follow_proxy);
static void frame_follow_finish(struct dom_element *element, struct vm_realm *realm, vm_value proxy);
static struct vm_object *frame_kept_window(const struct dom_element *element);
static void frame_hand_on(struct bind_window *parent, struct dom_element *element, struct vm_realm *previous, int reached, struct vm_realm *realm);
static int frame_document_base(struct dom_document *document, struct wb_buffer *out);
static int bind_container_take(struct bind_window *made, const char *carried);
static int frame_referrer_walk(const struct bind_window *window, struct wb_buffer *out, int *policy);
static int frame_attribute_policy(const struct dom_element *element, const char *name, int form, struct wb_buffer *text);
static int frame_document_origin(struct bind_window *parent, unsigned sandbox, struct dom_document *document, const struct bind_origin *initiator, int blocked, struct bind_origin *origin);

/*
 * Copies the actual Document URL or its inherited blank fallback base (the base URL its parent had when it was made).
 */
int
bind_document_url(
	struct dom_document *document,
	int use_base,
	struct wb_buffer *out)
{
	struct bind_window *window;
	struct vm_string *url;
	int error;

	/* Loaded URLs belong to the Document; only blank resolution uses inherited metadata. */
	window = document->view;
	url = document->resource_url;
	if (use_base && window != NULL) {
		/* A blank owner retains its fallback independently of its parent's later navigation. */
		if (window->base_url != NULL)
			url = window->base_url;
	}

	/* A copy of a document has no window and keeps the base URL it took itself. */
	if (use_base && window == NULL && document->fallback_base != NULL)
		url = document->fallback_base;

	/* A frame's blank document may have been asked for with more than about:blank. */
	if (url == NULL)
		url = document->blank_url;

	/* Copy native strings without allocating VM objects or invoking script. */
	if (url != NULL) {
		error = vm_string_to_utf8(url, out);
	} else if (window != NULL && window->host.location != NULL) {
		error = window->host.location(window->host.context, BIND_LOCATION_HREF, out);
	} else {
		error = wb_buffer_append_string(out, "about:blank");
	}

	/* Report storage failure before exposing an incomplete URL. */
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the actual URL text. */
	return 0;
}

/* Gives a frame's blank document the about: URL it was asked for as: nothing is kept for about:blank itself.  0, or ENOMEM. */
int
bind_document_set_blank_url(
	struct dom_document *document,
	const char *url)
{
	struct vm_string *kept;
	int differs;

	/* about:blank is what a document without a URL says already. */
	differs = strcmp(url, "about:blank");
	if (differs == 0) {
		document->blank_url = NULL;
		return 0;
	}

	/* A copy in the document's heap. */
	kept = vm_string_from_utf8(document->heap, url, strlen(url));
	if (kept == NULL)
		return ENOMEM;
	document->blank_url = kept;
	dom_node_barrier(&document->node, kept);

	/* Succeeded: the document says the URL. */
	return 0;
}

/*
 * Writes into out the URL of the document a request made by window is sent
 * from: the window's document, or for an about:srcdoc one the document its
 * frame is in.  Nothing is written when the window has no document of a
 * known origin (NULL, opaque, or its frame's parent gone).
 */
int
bind_window_referrer_url(
	const struct bind_window *window,
	struct wb_buffer *out)
{
	return frame_referrer_walk(window, out, NULL);
}

/*
 * Gives the referrer policy of the requests window makes (a NET_REFERRER_*;
 * 0: none given): its document's, or for an about:srcdoc one that gives
 * none, that of the document its frame is in.
 */
int
bind_window_referrer_policy(
	const struct bind_window *window)
{
	struct wb_buffer scratch;
	int policy;

	policy = 0;
	wb_buffer_init(&scratch);
	(void)frame_referrer_walk(window, &scratch, &policy);
	wb_buffer_release(&scratch);
	return policy;
}

/*
 * Walks from window to the document its requests are sent from (an
 * about:srcdoc one's goes to the document its frame is in), writing that
 * document's URL into out; *policy (NULL: not wanted) is the first referrer
 * policy given on the way.
 */
static int
frame_referrer_walk(
	const struct bind_window *window,
	struct wb_buffer *out,
	int *policy)
{
	const struct bind_window *current;
	int error;

	current = window;
	if (current == NULL || current->opaque)
		return 0;
	for (;;) {
		if (policy != NULL && *policy == 0)
			*policy = bind_document_referrer_policy(current->document);
		wb_buffer_clear(out);
		error = bind_document_url(current->document, 0, out);
		if (error != 0 || !current->owned || current->frame == NULL || strncmp(wb_buffer_string(out), "about:srcdoc", 12U) != 0)
			break;
		current = current->frame->node.document->view;
		if (current == NULL || current->detached || current->opaque) {
			wb_buffer_clear(out);
			break;
		}
	}
	return error;
}

/*
 * Gives a document's referrer policy (a NET_REFERRER_*; 0: none given):
 * the last valid <meta name=referrer> of its tree once one was met (one
 * that leaves takes nothing back), otherwise what its response's
 * Referrer-Policy header set.  The meta elements are read again only after
 * one of them changed.
 */
int
bind_document_referrer_policy(
	struct dom_document *document)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct wb_buffer text;
	int policy;

	/* Nothing changed among the meta elements since they were read. */
	if (document == NULL)
		return 0;
	if (document->meta_scanned == document->meta_generation)
		return document->referrer_policy;
	document->meta_scanned = document->meta_generation;

	/* Each HTML meta named referrer in tree order; the last valid content wins. */
	wb_buffer_init(&text);
	for (walk = bind_following(&document->node, &document->node); walk != NULL; walk = bind_following(walk, &document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_META)
			continue;
		if (frame_attribute_policy(element, "name", -1, &text) != 1)
			continue;
		policy = frame_attribute_policy(element, "content", NET_REFERRER_PARSE_META, &text);
		if (policy > 0)
			document->referrer_policy = policy;
	}
	wb_buffer_release(&text);
	return document->referrer_policy;
}

/* Sets the referrer policy the document of window got from its response's headers (a NET_REFERRER_*). */
void
bind_window_set_referrer_policy(
	struct bind_window *window,
	int policy)
{
	if (window != NULL && window->document != NULL)
		window->document->referrer_policy = policy;
}

/* Keeps the Last-Modified time of the response the document of window came from, in seconds since 1970. */
void
bind_document_set_last_modified(
	struct bind_window *window,
	int64_t seconds)
{
	/* A window without a document keeps nothing. */
	if (window == NULL || window->document == NULL)
		return;

	/* The document's time is in milliseconds, as Date's. */
	window->document->last_modified = (double)seconds * 1000.0;
	window->document->last_modified_known = 1;
}

/* Sets the HTTP status code of the response the document of window came from (0: not from an HTTP response). */
void
bind_window_set_response_status(
	struct bind_window *window,
	int status)
{
	if (window != NULL)
		window->response_status = status;
}

/*
 * Gives the referrer policy an element's referrerpolicy attribute names (a
 * NET_REFERRER_*; 0: none, or not a known one, which leaves the
 * document's).
 */
int
bind_element_referrer_policy(
	const struct dom_element *element)
{
	struct wb_buffer text;
	int policy;

	wb_buffer_init(&text);
	policy = frame_attribute_policy(element, "referrerpolicy", NET_REFERRER_PARSE_TOKEN, &text);
	wb_buffer_release(&text);
	return policy < 0 ? 0 : policy;
}

/*
 * Notes the referrerpolicy an iframe has as a load of it begins.  What
 * location.ancestorOrigins of the loaded document hides is read from this
 * note, not from the attribute, which may change while the document loads.
 * A note taken at the insertion (inserted) stands for the load that follows
 * too, and that load takes none of its own.  Another element has none.
 */
void
bind_frame_container_note(
	struct dom_element *element,
	int inserted)
{
	/* Only an iframe's referrerpolicy hides anything. */
	if (element->tag != DOM_TAG_IFRAME) {
		element->child_container_policy = 0;
		element->child_container_noted = 0;
		return;
	}

	/* The load the insertion started keeps what the insertion noted. */
	if (!inserted && element->child_container_noted) {
		element->child_container_noted = 0;
		return;
	}

	/* The attribute as it is now. */
	element->child_container_policy = bind_element_referrer_policy(element);
	element->child_container_noted = inserted;
}

/*
 * Writes the origins location.ancestorOrigins shows a document of an iframe.
 *
 * The parent's origin comes first, then the list the parent's own shows,
 * each line ended by LF.  An iframe's referrerpolicy (as noted by
 * bind_frame_container_note) hides the parent as "null", and with it the
 * run of the parent's ancestors of the parent's origin: no-referrer always,
 * same-origin only when the parent is not of the child's origin.  The list
 * only tells the page; nothing is decided from it.  Returns 0 or ENOMEM.
 */
int
bind_frame_ancestor_list(
	const struct bind_window *parent,
	const struct dom_element *element,
	const struct bind_origin *child,
	struct wb_buffer *out)
{
	const struct bind_origin *own;
	const char *line;
	const char *end;
	const char *stop;
	size_t own_length;
	size_t length;
	int policy;
	int masked;
	int same;
	int error;

	/* Whether the iframe hides its parent from a document of this origin. */
	own = bind_window_origin(parent);
	policy = element->tag == DOM_TAG_IFRAME ? element->child_container_policy : 0;
	masked = 0;
	if (policy == NET_REFERRER_NO_REFERRER) {
		masked = 1;
	} else if (policy == NET_REFERRER_SAME_ORIGIN) {
		same = bind_origin_same(own, child);
		masked = !same;
	}

	/* The parent, hidden or not. */
	error = wb_buffer_append_string(out, masked ? "null" : own->text);
	if (error == 0)
		error = wb_buffer_append(out, "\n", 1);
	if (error != 0)
		return error;

	/* Then those the parent's list shows; what hid the parent hides them while they are of its origin. */
	own_length = strlen(own->text);
	line = (const char *)parent->ancestor_list.data;
	end = line;
	if (parent->ancestor_list.length != 0)
		end = line + parent->ancestor_list.length;
	while (line < end) {
		stop = memchr(line, '\n', (size_t)(end - line));
		if (stop == NULL)
			stop = end;
		length = (size_t)(stop - line);

		/* The first line of another origin ends the hiding.  Opaque origins are all "null", shown the same either way. */
		if (masked && (length != own_length || memcmp(line, own->text, length) != 0))
			masked = 0;
		if (masked)
			error = wb_buffer_append_string(out, "null");
		else
			error = wb_buffer_append(out, line, length);
		if (error == 0)
			error = wb_buffer_append(out, "\n", 1);
		if (error != 0)
			return error;
		line = stop;
		if (line < end)
			line++;
	}

	/* Succeeded: out holds the list. */
	return 0;
}

/*
 * Reads an attribute of an element as a referrer policy in a form
 * (NET_REFERRER_PARSE_*): the NET_REFERRER_* it names, 0 for none, or -1
 * when the element has no such attribute.  With form -1 it tells instead
 * whether the value is "referrer" (ASCII case ignored), 1 or 0.  text is
 * scratch.
 */
static int
frame_attribute_policy(
	const struct dom_element *element,
	const char *name,
	int form,
	struct wb_buffer *text)
{
	const struct vm_string *value;
	const char *at;
	size_t index;

	value = dom_attribute_ascii(element, name);
	if (value == NULL)
		return -1;
	wb_buffer_clear(text);
	if (vm_string_to_utf8(value, text) != 0)
		return 0;
	if (form >= 0)
		return net_referrer_policy_parse(wb_buffer_string(text), text->length, form);
	at = wb_buffer_string(text);
	if (text->length != 8U)
		return 0;
	for (index = 0; index < 8U; index++) {
		if ((at[index] | 0x20) != "referrer"[index])
			return 0;
	}
	return 1;
}

/*
 * Reports child location components from its actual owned resource URL.
 */
int
bind_frame_location(
	struct bind_window *window,
	int part,
	struct wb_buffer *out)
{
	struct wb_buffer text;
	int error;

	/* A sandboxed frame's origin is opaque. */
	if (part == BIND_LOCATION_ORIGIN && window->opaque)
		return wb_buffer_append(out, "null", 4);

	/* The document's URL, which the component is cut from (the origin too: an about: URL's is opaque, whatever the document's own is). */
	wb_buffer_init(&text);

	/* Copy this Document's URL before parsing or selecting a location component. */
	error = bind_document_url(window->document, 0, &text);
	if (error == 0)
		error = bind_location_text(wb_buffer_string(&text), part, out);
	wb_buffer_release(&text);

	/* The caller must not treat partial component text as a successful location. */
	if (error != 0)
		return error;

	/* Succeeded: the returned component describes this actual Document. */
	return 0;
}

/* Appends one part (a BIND_LOCATION_) of an address. */
int
bind_location_text(
	const char *url,
	int part,
	struct wb_buffer *out)
{
	struct net_url parsed;
	int component;
	int error;

	/* Binding and native URL component enums have independent layouts. */
	component = NET_URL_HREF;
	switch (part) {
	case BIND_LOCATION_ORIGIN:
		component = NET_URL_ORIGIN;
		break;
	case BIND_LOCATION_PROTOCOL:
		component = NET_URL_PROTOCOL;
		break;
	case BIND_LOCATION_HOST:
		component = NET_URL_HOST;
		break;
	case BIND_LOCATION_HOSTNAME:
		component = NET_URL_HOSTNAME;
		break;
	case BIND_LOCATION_PORT:
		component = NET_URL_PORT;
		break;
	case BIND_LOCATION_PATHNAME:
		component = NET_URL_PATHNAME;
		break;
	case BIND_LOCATION_SEARCH:
		component = NET_URL_SEARCH;
		break;
	case BIND_LOCATION_HASH:
		component = NET_URL_HASH;
		break;
	default:
		break;
	}

	/* A zeroed URL can be released even when parsing it fails. */
	memset(&parsed, 0, sizeof(parsed));

	/* The component of the address parsed. */
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error == 0)
		error = net_url_component(&parsed, component, out);
	net_url_release(&parsed);
	if (error != 0)
		return error;

	/* Succeeded: the part is appended. */
	return 0;
}

/*
 * Retires the context an iframe element shows (it is to show a frame of
 * another agent): its window is detached, as when it is replaced by
 * another of this agent, and the element keeps no proxy of it, but a proxy
 * its scripts were given stays the frame's window.  An iframe that shows a
 * frame of another agent already has no such context, and keeps its proxy,
 * which names the frame and not the document it shows.
 */
void
bind_frame_retire(
	struct bind_window *parent,
	struct dom_element *element)
{
	struct vm_realm *previous;
	struct vm_realm *follow_realm;
	struct bind_window *retired;
	vm_value follow_kept;
	vm_value follow_proxy;
	size_t mark;

	/* The window, if there is one, goes as a replaced one does. */
	previous = (struct vm_realm *)element->child_context;
	if (previous == NULL)
		return;

	/* Keeps the retired realm and its following proxy pinned while the window detaches. */
	mark = vm_pin_enter(parent->realm->heap);
	vm_pin_local(parent->realm->heap, &follow_kept);
	vm_pin_local(parent->realm->heap, &follow_proxy);
	follow_realm = NULL;

	/* The window the parent's scripts may hold is made ready to follow the frame. */
	retired = previous->host;
	frame_follow_prepare(parent, element, retired, &follow_realm, &follow_proxy);
	if (follow_realm != NULL)
		vm_keep(&follow_kept, follow_realm);
	element->child_context = NULL;

	/* The size its SVG document told goes with the document. */
	if (element->child_shape != NULL)
		memset(element->child_shape, 0, sizeof(*element->child_shape));

	/* A proxy the element's scripts were given goes on as the frame's window. */
	if (element->frame_window == NULL && element->frame_proxy != NULL) {
		element->frame_window = element->frame_proxy;
		dom_node_barrier(&element->node, element->frame_window);
	}

	element->frame_proxy = NULL;
	if (retired != NULL) {
		bind_window_fullscreen_gone(retired);
		retired->frame = NULL;
		retired->realm->job_target = parent->realm;
		bind_window_detach(retired);
	}
	frame_follow_finish(element, follow_realm, follow_proxy);
	vm_pin_leave(parent->realm->heap, mark);
}

/*
 * Installs a complete actual child context before retiring its previous owner.
 * The document's origin is decided first, from what it is made from, the
 * window that navigated the frame to a blank document (initiator, if any) and
 * whether it stands for a refused response (blocked), so its script never
 * runs under another origin.  The policies carried from the one that started
 * its load (policies, bind_csp_carry's lines; NULL: none were) are the
 * document's before it is published, so it is never seen under fewer; a blank
 * or srcdoc document takes its parent's too, but a navigated blank one only
 * when none were carried.  base_url, when given, is the base URL the document
 * takes in place of its parent's.  A failure publishes nothing.
 */
int
bind_frame_install(
	struct bind_window *parent,
	struct dom_element *element,
	struct dom_document *document,
	const struct bind_origin *initiator,
	int blocked,
	const char *carried,
	int (*ready)(struct bind_window *made, void *context),
	void *context,
	struct bind_window **window)
{
	struct vm_cell *roots[5];
	struct vm_heap *heap;
	struct vm_realm *realm;
	struct vm_realm *previous;
	struct bind_window *made;
	struct bind_window *retired;
	struct bind_host host;
	struct bind_origin origin;
	struct vm_realm *follow_realm;
	struct vm_object *former;
	vm_value follow_kept;
	vm_value follow_proxy;
	size_t mark;
	unsigned index;
	unsigned registered;
	int reached;
	int error;

	/* Failed construction never exposes a partially created child owner. */
	*window = NULL;

	/* The browsing context takes its name from the element when it is made. */
	bind_frame_name_start(element);

	/* Prepare root slots before any allocation can collect the parent, frame or Document. */
	heap = parent->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &follow_kept);
	vm_pin_local(heap, &follow_proxy);
	follow_realm = NULL;
	roots[0] = &parent->document->node.cell;
	roots[1] = &element->node.cell;
	roots[2] = &document->node.cell;
	roots[3] = NULL;
	roots[4] = NULL;
	registered = 0;

	/* Register each root slot before allocation; registered counts the holds to unwind. */
	error = 0;
	for (index = 0; index < 5U; index++) {
		error = vm_heap_add_root(heap, &roots[index]);
		if (error != 0)
			break;
		registered++;
	}

	/* The existing finite context bound applies to real resource navigation too. */
	if (error == 0 && parent->context_depth >= 64U)
		error = EOVERFLOW;

	/* The document's origin is decided once, now, from what it is made from; its URL changing later does not change it. */
	if (error == 0)
		error = frame_document_origin(parent, bind_frame_sandbox_made(element) | parent->sandbox, document, initiator, blocked, &origin);

	/* Create a separately collectible realm under the same tab heap and agent. */
	realm = NULL;
	made = NULL;
	if (error == 0) {
		error = vm_realm_create_managed(heap, &realm);
		if (error == 0)
			roots[3] = &realm->cell;
	}

	/* The new global takes the identity of the window scripts hold of the frame, which it may stand in for, before anything can hash it. */
	if (error == 0) {
		former = frame_kept_window(element);
		if (former != NULL)
			vm_object_adopt_identity(heap, realm->global, former);
	}

	/* Share well-known symbols while allocating independent intrinsic objects. */
	if (error == 0) {
		/* Preserve agent-wide symbol identities in the newly collectible child realm. */
		for (index = 0; index < VM_SYMBOLS; index++)
			realm->symbols[index] = parent->realm->symbols[index];

		/* Allocate the child realm's own intrinsic graph only after symbol sharing is ready. */
		error = js_install_builtins(realm);
	}

	/* The retained actual owner supplies location; Page callbacks are used only while active. */
	if (error == 0) {
		memset(&host, 0, sizeof(host));
		host.context = parent->host.context;
		host.console = parent->host.console;
		host.node_box = parent->host.node_box;
		host.layout_waiting = parent->host.layout_waiting;
		host.user_states_settle = parent->host.user_states_settle;
		host.pseudo_box = parent->host.pseudo_box;
		host.grid_tracks = parent->host.grid_tracks;
		host.node_scroll_box = parent->host.node_scroll_box;
		host.node_local_point = parent->host.node_local_point;
		host.node_svg_matrix = parent->host.node_svg_matrix;
		host.node_svg_text = parent->host.node_svg_text;
		host.intersections = parent->host.intersections;
		host.frames_note = parent->host.frames_note;
		host.node_rects = parent->host.node_rects;
		host.caret_rect = parent->host.caret_rect;
		host.position_at = parent->host.position_at;
		host.text_rects = parent->host.text_rects;
		host.selection_changed = parent->host.selection_changed;
		host.fonts_load = parent->host.fonts_load;
		host.fonts_declare = parent->host.fonts_declare;
		host.fonts_drop = parent->host.fonts_drop;
		host.fonts_state = parent->host.fonts_state;
		host.fonts_list = parent->host.fonts_list;
		host.fonts_describe = parent->host.fonts_describe;
		host.fonts_matching = parent->host.fonts_matching;
		host.fonts_watch = parent->host.fonts_watch;
		host.user_agent = parent->host.user_agent;
		host.checkpoint = parent->host.checkpoint;
		host.node_inserted = parent->host.node_inserted;
		host.style_changed = parent->host.style_changed;
		host.link_changed = parent->host.link_changed;
		host.links_before_meta = parent->host.links_before_meta;
		host.child_elements_at = parent->host.child_elements_at;
		host.child_document_size = parent->host.child_document_size;
		host.child_containers_sync = parent->host.child_containers_sync;
		host.zero_refresh = parent->host.zero_refresh;
		host.media_font_unit = parent->host.media_font_unit;
		host.child_scroll_to = parent->host.child_scroll_to;
		host.snap_place = parent->host.snap_place;
		host.scroll_rest = parent->host.scroll_rest;
		host.scroll_script = parent->host.scroll_script;
		host.pointer_capture = parent->host.pointer_capture;
		host.frame_count = parent->host.frame_count;

		/* Its rounds of timers end early as the page's do (an input waits, or the page's own thread waits for the agent). */
		host.yield = parent->host.yield;
		host.frame_removed = parent->host.frame_removed;
		host.frame = element;
		host.windows = parent->host.windows;
		host.frame_tally = parent->host.frame_tally;
		host.authenticator = parent->host.authenticator;
		host.clipboard = parent->host.clipboard;
		host.window_opener = parent->host.window_opener;
		host.before_unload = parent->host.before_unload;
		host.download = parent->host.download;
		host.saves_files = parent->host.saves_files;
		host.pdf_viewer = parent->host.pdf_viewer;
		host.program_fullscreen = parent->host.program_fullscreen;
		host.import_module = parent->host.import_module;
		host.link_sheet = parent->host.link_sheet;
		host.link_sheet_state = parent->host.link_sheet_state;
		host.import_sheet_state = parent->host.import_sheet_state;
		host.sheets_generation = parent->host.sheets_generation;
		host.sheets_came = parent->host.sheets_came;
		host.keep_styles = parent->host.keep_styles;

		/* Its transitions and animations are run by the page that lays it out, in the window's own table. */
		host.animation_time = parent->host.animation_time;
		host.animation_elapsed = parent->host.animation_elapsed;
		host.css_animations = parent->host.css_animations;
		host.view_transition_pseudo_name = parent->host.view_transition_pseudo_name;
		host.view_transition_keyframes = parent->host.view_transition_keyframes;
		host.view_transition_rules = parent->host.view_transition_rules;

		/* A frame in it has its picture held, and its view transition made, by the page too. */
		host.frame_capture = parent->host.frame_capture;
		host.frame_view_transition = parent->host.frame_view_transition;
		host.css_animation_sync = parent->host.css_animation_sync;
		host.css_animation_control = parent->host.css_animation_control;
		host.css_animation_range = parent->host.css_animation_range;
		host.css_transition_endpoints = parent->host.css_transition_endpoints;
		host.script_animation = parent->host.script_animation;
		host.script_animation_time = parent->host.script_animation_time;
		host.transition_change = parent->host.transition_change;
		host.child_motions = parent->host.child_motions;
		host.child_rendering = parent->host.child_rendering;
		host.child_animation_tick = parent->host.child_animation_tick;
		host.timeline_tick = parent->host.timeline_tick;
		host.script_timeline = parent->host.script_timeline;
		host.script_timeline_source = parent->host.script_timeline_source;
		host.child_animation_catch_up = parent->host.child_animation_catch_up;
		host.child_node_removed = parent->host.child_node_removed;

		/* A canvas measures and draws its text with the page's fonts, and the page that lays the frame out shows its changes. */
		host.text_system = parent->host.text_system;
		host.canvas_changed = parent->host.canvas_changed;
		host.canvas_spares = parent->host.canvas_spares;
		host.canvas_reclaim = parent->host.canvas_reclaim;

		/* Its images are loaded, and drawn on its canvases, by the page that shows it. */
		host.image = parent->host.image;
		host.image_current = parent->host.image_current;
		host.element_bitmap = parent->host.element_bitmap;
		host.element_vector_draw = parent->host.element_vector_draw;

		/* Its media are played by the page that shows it. */
		host.media = parent->host.media;
		host.media_ranges = parent->host.media_ranges;
		host.media_text = parent->host.media_text;
		host.sounding = parent->host.sounding;
		host.mse = parent->host.mse;
		host.media_captions = parent->host.media_captions;
		host.media_tap = parent->host.media_tap;

		/* The page that keeps the parent's focus keeps the frame's too (the focus can go into its document). */
		host.focused = parent->host.focused;
		host.focus = parent->host.focus;
		host.open_picker = parent->host.open_picker;
		host.press_extends = parent->host.press_extends;

		/* The text controls of a frame's document get their values back for an undo as the parent's do. */
		host.control_restore = parent->host.control_restore;
		host.validation_message = parent->host.validation_message;
		host.textarea_wrapped_value = parent->host.textarea_wrapped_value;

		/* A frame makes its requests through the page's host: on its own thread where frames have threads, else on the page's. */
		host.request = parent->host.request;
		host.request_cancel = parent->host.request_cancel;
		host.request_leave = parent->host.request_leave;

		/* What other threads finish for it wakes the page's thread, as for its parent. */
		host.thread_wake = parent->host.thread_wake;
		host.socket_open = parent->host.socket_open;
		host.socket_drop = parent->host.socket_drop;
		host.socket_send = parent->host.socket_send;
		host.socket_close = parent->host.socket_close;
		host.fetch_sync = parent->host.fetch_sync;
		host.request_sync = parent->host.request_sync;

		/* Its document's cookies are kept in the page's jar, for its own URL. */
		host.cookie_get = parent->host.cookie_get;
		host.cookie_set = parent->host.cookie_set;
		host.cookie_list = parent->host.cookie_list;
		host.cookie_watch = parent->host.cookie_watch;
		host.cookie_changed = parent->host.cookie_changed;
		host.cookie_changes = parent->host.cookie_changes;

		/* Its Web Storage is the page's too, the areas of its document's origin. */
		host.storage = parent->host.storage;

		/* The page sets up the parsers its scripts' streams make, as it does the parent's. */
		host.document_stream_start = parent->host.document_stream_start;

		/* And stops what its document still does once it is parsed. */
		host.stop_parser = parent->host.stop_parser;
		host.stop_loads = parent->host.stop_loads;

		/* And handles javascript: URLs for this frame and its nested iframes. */
		host.frame_script = parent->host.frame_script;
		host.frame_made = parent->host.frame_made;

		/* Where frames have threads of their own, its frames get threads too. */
		if (parent->host.frame_attach != NULL) {
			host.frame_attach = parent->host.frame_attach;
			host.frame_detach = parent->host.frame_detach;
		}

		/* Its frames of other agents are reached as the parent's are. */
		host.remote = parent->host.remote;
		host.remote_context = parent->host.remote_context;

		/* Its workers are started as the parent's are; where they cannot be, it has no Worker. */
		host.worker = parent->host.worker;
		host.worker_context = parent->host.worker_context;

		/* Its origin is the window's before any script of it runs. */
		host.origin = &origin;

		/* Construct the independently retained owner with this complete abstract host adapter, its interfaces among the old cells. */
		vm_heap_pretenure_begin(heap);
		error = bind_window_create(realm, document, &host, &made);
		vm_heap_pretenure_end(heap);
	}

	/* A frame whose window can start no worker has no Worker. */
	if (error == 0 && made->host.worker == NULL)
		error = bind_window_set_worker(made, NULL, NULL);

	/* What the document takes of the one that makes it, where no response gives it its own. */
	if (error == 0 && carried != NULL)
		error = bind_container_take(made, carried);

	/* And what its response gives it, before anything can reach it. */
	if (error == 0 && ready != NULL)
		error = ready(made, context);

	/* What location.ancestorOrigins of it shows is fixed here, from the parent as it is now. */
	if (error == 0)
		error = bind_frame_ancestor_list(parent, element, &origin, &made->ancestor_list);

	/* A window the parent's scripts hold of the document shown goes on into one the parent cannot reach. */
	previous = (struct vm_realm *)element->child_context;
	if (error == 0 && previous != NULL && !bind_window_reachable(parent, made)) {
		frame_follow_prepare(parent, element, previous->host, &follow_realm, &follow_proxy);
		if (follow_realm != NULL)
			vm_keep(&follow_kept, follow_realm);
	}

	/* Publish only after all fallible ownership initialization has succeeded. */
	if (error == 0) {
		made->parent_global = parent->realm->global;
		made->top_global = parent->top_global;
		if (made->top_global == NULL)
			made->top_global = parent->realm->global;

		/* This depth bounds descendants, while the frame edge names the owning native element. */
		made->frame = element;
		made->context_depth = parent->context_depth + 1U;

		/* Initialize the child with the parent's current viewport and time base before publication. */
		bind_window_set_viewport(made, parent->viewport_width, parent->viewport_height);
		bind_window_set_color_scheme(made, parent->dark);
		bind_window_set_window_fullscreen(made, parent->window_fullscreen);
		bind_window_set_device_scale(made, parent->device_scale);
		bind_window_set_screen(made, parent->screen_width, parent->screen_height);
		bind_window_set_time(made, parent->now);
		if (parent->background)
			bind_window_start_background(made);
		made->base_now = parent->base_now;
		made->base_ns = parent->base_ns;

		/* Saved references keep the former Document, but no timer or host callback remains active. */
		previous = (struct vm_realm *)element->child_context;

		/* The former realm is held over the change: the element lets go of it below, and its window is handed on after. */
		if (previous != NULL)
			roots[4] = &previous->cell;

		/* Whether the parent reached the former window is read before that window goes. */
		reached = 0;
		if (previous != NULL && previous->host != NULL)
			reached = bind_window_reachable(parent, previous->host);
		if (previous != NULL) {
			retired = previous->host;
			if (retired != NULL) {
				bind_window_fullscreen_gone(retired);
				retired->frame = NULL;
				retired->realm->job_target = parent->realm;
				bind_window_detach(retired);
			}
		}

		/* The size the last document told goes with it; the new one is measured before the next layout. */
		if (element->child_shape != NULL)
			memset(element->child_shape, 0, sizeof(*element->child_shape));

		/* The native element now owns the new actual global and Document pair. */
		element->child_context = &realm->cell;
		dom_node_barrier(&element->node, element->child_context);
		element->child_loaded_epoch = element->child_epoch;
		*window = made;

		/* An <object> or <embed> that shows a document is a replaced box from now on, no longer that of its fallback: it is laid out again. */
		if (element->tag != DOM_TAG_IFRAME)
			dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);

		/* The window kept of the former document now shows this one, through a proxy. */
		frame_follow_finish(element, follow_realm, follow_proxy);

		/* A document the parent reaches is the window those scripts hold from now on. */
		if (bind_window_reachable(parent, made))
			frame_hand_on(parent, element, previous, reached, realm);
	}

	/* A window made for a context that is not published is retired while its realm is still held: no window goes before it is detached. */
	if (error != 0 && made != NULL)
		bind_window_detach(made);

	/* Unwind only successfully registered temporary roots on every exit. */
	vm_pin_leave(heap, mark);

	/* Remove each registered slot in reverse order; zero means no temporary owner remains rooted. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}

	/* Report incomplete construction without publishing a half-built context. */
	if (error != 0)
		return error;

	/* Succeeded: the element owns a complete collectible child context. */
	return 0;
}

/*
 * Makes the proxy a frame's window becomes once its document is retired.
 * Only a window of a document the parent reaches is followed: only windows of
 * the parent's origin can hold that cell itself, and the proxy shows them no
 * more than the parent may see.  A failure leaves nothing prepared.
 */
static void
frame_follow_prepare(
	struct bind_window *parent,
	struct dom_element *element,
	struct bind_window *retired,
	struct vm_realm **follow_realm,
	vm_value *follow_proxy)
{
	vm_value arguments[2];
	vm_value kept_realm;
	vm_value proxy;
	int is_object;
	size_t mark;
	int status;

	/* A frame followed already, or one whose proxy the scripts were given, keeps that. */
	*follow_realm = NULL;
	*follow_proxy = VM_VALUE_UNDEFINED;
	if (retired == NULL || parent->frame_proxy_maker == NULL || element->frame_window != NULL || element->frame_proxy != NULL)
		return;

	/* Only a cell that is still the realm's window, of a document the parent reaches. */
	if (!vm_same_object_at(retired->realm->shown, retired->realm->global) || !bind_window_reachable(parent, retired))
		return;

	/* Keeps the realm, the maker's arguments, and its result pinned while the proxy is made. */
	mark = vm_pin_enter(parent->realm->heap);
	vm_pin_local(parent->realm->heap, &kept_realm);
	vm_pin_local(parent->realm->heap, &arguments[0]);
	vm_pin_local(parent->realm->heap, &arguments[1]);
	vm_pin_local(parent->realm->heap, &proxy);
	vm_keep(&kept_realm, retired->realm);

	/* The parent's prelude makes it, of the element and the window it follows. */
	status = bind_wrap(parent, &element->node, &arguments[0]);
	if (status == 0) {
		arguments[1] = vm_value_cell(vm_object_now(retired->realm->shown));
		status = vm_call(parent->realm, vm_value_cell(parent->frame_proxy_maker), VM_VALUE_UNDEFINED, arguments, 2, &proxy);
	}

	/* The load goes on without it when it cannot be made. */
	is_object = 0;
	if (status == 0 && vm_value_is_object(proxy))
		is_object = 1;
	if (is_object) {
		*follow_proxy = proxy;
		*follow_realm = retired->realm;
	}
	vm_pin_leave(parent->realm->heap, mark);
	if (status != 0)
		parent->realm->exception = VM_VALUE_UNDEFINED;
}

/*
 * Turns the retired document's window into the prepared proxy.  Without one,
 * or without memory, the old window stays the retired document's.
 */
static void
frame_follow_finish(
	struct dom_element *element,
	struct vm_realm *realm,
	vm_value proxy)
{
	int error;

	/* Nothing was prepared. */
	if (realm == NULL)
		return;

	/* The realm keeps a new global with all it held, and the old cell becomes the proxy. */
	error = vm_realm_give_over(realm, proxy);
	if (error != 0)
		return;

	/* Succeeded: what held the old window now follows the frame. */
	element->frame_window = &vm_object_now(realm->shown)->cell;
	dom_node_barrier(&element->node, element->frame_window);
}

/* Gives the window scripts hold of a frame: its following proxy, the one its element's scripts were given, or the former document's own (NULL: none). */
static struct vm_object *
frame_kept_window(
	const struct dom_element *element)
{
	const struct vm_realm *realm;

	/* The proxy the frame is followed by comes first, then the one the element keeps. */
	if (element->frame_window != NULL)
		return (struct vm_object *)element->frame_window;
	if (element->frame_proxy != NULL)
		return (struct vm_object *)element->frame_proxy;

	/* Else the window of the document shown now, if the frame shows one. */
	realm = (const struct vm_realm *)element->child_context;
	if (realm != NULL)
		return realm->shown;
	return NULL;
}

/*
 * Hands the window scripts hold of a frame on to the window of the document it
 * shows from now on, which the parent reaches: only windows of the parent's
 * origin hold those cells, and they may see the new one.  The proxy of a frame
 * of another agent is held by windows of other origins and is left alone, and
 * so is the window of a former document the parent did not reach.  Without
 * memory the old window stays the retired document's.
 */
static void
frame_hand_on(
	struct bind_window *parent,
	struct dom_element *element,
	struct vm_realm *previous,
	int reached,
	struct vm_realm *realm)
{
	struct vm_cell *held;
	int error;

	/* With no proxy, the former document's own window is what scripts hold. */
	if (element->frame_window == NULL && element->frame_proxy == NULL) {
		if (previous != NULL && reached)
			(void)vm_realm_hand_on(previous, realm->global);
		return;
	}

	/* The proxy that follows the frame, or else the element's own unless it is of a frame of another agent. */
	held = element->frame_window;
	if (held == NULL && element->frame_remote == NULL)
		held = element->frame_proxy;
	if (held == NULL)
		return;

	/* A proxy that cannot be given up goes on as it was. */
	error = vm_object_stand_for(parent->realm->heap, (struct vm_object *)held, realm->global);
	if (error != 0)
		return;

	/* Succeeded: what held the proxy holds the window, and the element keeps neither. */
	element->frame_window = NULL;
	element->frame_proxy = NULL;
}

/* Notes what a frame's document that no response makes takes of the one that holds the frame, as it is now.  Returns 0, or ENOMEM. */
int
bind_container_note(
	struct bind_window *holder,
	struct dom_element *element,
	const char *url,
	struct bind_container **out)
{
	struct bind_container *made;
	struct wb_buffer base;
	size_t length;
	int error;

	/* The holder's base URL now. */
	*out = NULL;
	wb_buffer_init(&base);
	error = frame_document_base(holder->document, &base);
	if (error != 0) {
		wb_buffer_release(&base);
		return error;
	}
	length = strlen(url);
	made = malloc(sizeof(*made) + base.length + 1U + length + 1U);
	if (made == NULL) {
		wb_buffer_release(&base);
		return ENOMEM;
	}
	memcpy(made->base, wb_buffer_string(&base), base.length + 1U);

	/* The document's own URL after it, with its end. */
	made->url = base.length + 1U;
	memcpy(made->base + made->url, url, length + 1U);
	wb_buffer_release(&base);

	/* The flags the sandbox attribute sets now, the policies the holder is under, and the one its requests are sent under (the default one is noted as such: a later one of the holder is not the document's). */
	made->sandbox = bind_frame_sandbox_flags(element);
	made->policies = holder->csp_count;
	made->referrer_policy = bind_window_referrer_policy(holder);
	if (made->referrer_policy == NET_REFERRER_DEFAULT)
		made->referrer_policy = NET_REFERRER_STRICT_ORIGIN_WHEN_CROSS_ORIGIN;
	*out = made;

	/* Succeeded: the caller owns the note. */
	return 0;
}

/* Notes, for the load an iframe's source given now starts, what its document takes.  Returns 0, or ENOMEM. */
int
bind_frame_source_note(
	struct bind_window *holder,
	struct dom_element *element)
{
	/* An earlier source's goes. */
	free(element->frame_source);
	element->frame_source = NULL;
	return bind_container_note(holder, element, "", (struct bind_container **)&element->frame_source);
}

/*
 * Gives what an iframe's insertion kept for the context of its blank document made now: NULL when nothing is kept,
 * or the context made now is not of that document (a navigation started since, or it has one already).
 */
const struct bind_container *
bind_frame_blank_kept(
	const struct dom_element *element)
{
	if (element->frame_blank == NULL || !bind_frame_blank_waits(element))
		return NULL;
	return element->frame_blank;
}

/*
 * Writes what a document no response makes takes of the one it is made from: the first policies of its policies
 * (bind_csp_carry's lines), "B <base>" and "R <referrer policy>".  base may be NULL, and referrer_policy 0: no line.
 */
int
bind_container_carry(
	const struct bind_window *from,
	size_t policies,
	const char *base,
	int referrer_policy,
	struct wb_buffer *out)
{
	int error;

	error = bind_csp_carry(from, policies, out);
	if (error == 0 && base != NULL)
		error = wb_buffer_printf(out, "B %s\n", base);
	if (error == 0 && referrer_policy != 0)
		error = wb_buffer_printf(out, "R %d\n", referrer_policy);
	return error;
}

/* Writes what a document made by a navigation a window starts now takes of it.  Returns 0, or ENOMEM. */
int
bind_container_carry_now(
	const struct bind_window *from,
	struct wb_buffer *out)
{
	struct wb_buffer base;
	int error;

	wb_buffer_init(&base);
	error = frame_document_base(from->document, &base);
	if (error == 0)
		error = bind_container_carry(from, SIZE_MAX, wb_buffer_string(&base), bind_window_referrer_policy(from), out);
	wb_buffer_release(&base);
	return error;
}

/* Gives a window what bind_container_carry wrote: its policies; and, to a blank or srcdoc document, the base URL and the referrer policy. */
static int
bind_container_take(
	struct bind_window *made,
	const char *carried)
{
	struct wb_buffer url;
	const char *line;
	const char *stop;
	int differs;
	int error;

	error = bind_csp_take(made, carried);
	if (error != 0)
		return error;

	/* A document at a URL of its own resolves against that; one at an about: URL (a blank, srcdoc or javascript: one) has none to resolve against. */
	if (made->document->resource_url != NULL) {
		wb_buffer_init(&url);
		error = vm_string_to_utf8(made->document->resource_url, &url);
		differs = 0;
		if (error == 0)
			differs = strncmp(wb_buffer_string(&url), "about:", 6U);
		wb_buffer_release(&url);
		if (error != 0)
			return error;
		if (differs != 0)
			return 0;
	}

	/* The base and the referrer policy, a line each. */
	for (line = carried; *line != '\0'; line = stop + 1) {
		stop = strchr(line, '\n');
		if (stop == NULL)
			return EINVAL;
		if (line[0] == 'B' && stop - line > 2) {
			made->base_url = vm_string_from_utf8(made->realm->heap, line + 2, (size_t)(stop - line - 2));
			if (made->base_url == NULL)
				return ENOMEM;
		} else if (line[0] == 'R') {
			made->document->referrer_policy = atoi(line + 1);
		}
	}

	/* Succeeded: the document has what it takes. */
	return 0;
}

/* Gives the sandboxing flags a frame's context made now has from its element: those kept at its insertion, if any, else its sandbox attribute's. */
unsigned
bind_frame_sandbox_made(
	struct dom_element *element)
{
	const struct bind_container *kept;

	kept = bind_frame_blank_kept(element);
	if (kept != NULL)
		return kept->sandbox;
	return bind_frame_sandbox_flags(element);
}

/*
 * Makes the origin of a frame's document made from a resource: an opaque one for a sandbox without allow-same-origin
 * or for a refused response, the origin of the window that navigated the frame to an about:blank document, the
 * parent's own for an initial about:blank or an about:srcdoc document, and the one its URL names for any other.
 */
static int
frame_document_origin(
	struct bind_window *parent,
	unsigned sandbox,
	struct dom_document *document,
	const struct bind_origin *initiator,
	int blocked,
	struct bind_origin *origin)
{
	struct wb_buffer text;
	struct net_url url;
	int error;

	/* A sandbox without allow-same-origin gives an origin no one shares. */
	if ((sandbox & BIND_SANDBOX_ORIGIN) != 0 || blocked) {
		bind_origin_opaque(origin);
		return 0;
	}

	/* A blank document a window navigated the frame to has that window's origin. */
	if (initiator != NULL) {
		*origin = *initiator;
		return 0;
	}

	/* A document made of nothing, or of a string, or an about:blank one, has its parent's origin. */
	if (document->resource_url == NULL || vm_string_equal_ascii(document->resource_url, "about:srcdoc")) {
		*origin = *bind_window_origin(parent);
		return 0;
	}
	wb_buffer_init(&text);
	memset(&url, 0, sizeof(url));
	error = vm_string_to_utf8(document->resource_url, &text);
	if (error == 0 && strncmp(wb_buffer_string(&text), "about:blank", 11U) == 0) {
		wb_buffer_release(&text);
		*origin = *bind_window_origin(parent);
		return 0;
	}

	/* The origin its URL names; a URL that does not parse gives one of its own. */
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&text), text.length, NULL, &url);
	if (error == 0) {
		error = bind_origin_of_url(&url, origin);
	} else if (error != ENOMEM) {
		bind_origin_opaque(origin);
		error = 0;
	}
	net_url_release(&url);
	wb_buffer_release(&text);
	return error;
}

/*
 * Copies a Document's base URL: its first usable <base href> resolved against
 * its fallback, or the fallback itself when the base cannot be parsed.
 */
static int
frame_document_base(
	struct dom_document *document,
	struct wb_buffer *out)
{
	struct net_url url;
	int error;

	/* The base the Document's URL reflection finds. */
	memset(&url, 0, sizeof(url));
	error = bind_reflection_base(document, &url);
	if (error == 0) {
		error = net_url_serialize(&url, 0, out);
		net_url_release(&url);
		return error;
	}

	/* Memory failure is not a fallback. */
	if (error == ENOMEM)
		return error;

	/* A fallback that is not a URL is copied as it is. */
	wb_buffer_clear(out);
	return bind_document_url(document, 1, out);
}
