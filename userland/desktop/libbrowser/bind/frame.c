/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Initial about:blank HTML iframe contexts share their tab's heap and agent,
 * with separate realms, globals and Documents. A connected element retains
 * its collectible child; removal retires nested contexts synchronously.
 */

#include "bind/internal.h"
#include "net/net.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Bounds synchronous recursive retirement through nested child Documents. */
#define FRAME_MAX_DEPTH 64U

/* The most frames a page may have, in all its agents (fewer where the address space is small). */
#define FRAME_TALLY_MAX_64 1000U
#define FRAME_TALLY_MAX_32 100U

/* The room a page's heap must still have for a frame more to get a context: its own window and what the page goes on to make. */
#define FRAME_HEAP_ROOM_64 ((size_t)64U * 1024U * 1024U)
#define FRAME_HEAP_ROOM_32 ((size_t)16U * 1024U * 1024U)

/* The calling thread's runner (bind_set_thread_runner): NULL on a page's own thread. */
static PORTABLE_THREAD_LOCAL void *frame_runner;

static int frame_src_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int frame_src_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int frame_srcdoc_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int frame_srcdoc_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int frame_svg_document(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
static int frame_document(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int frame_global(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Synchronous child accessors create only an initial, verified blank context. */
static const struct bind_attribute frame_attributes[] = {
	{ "src", frame_src_get, frame_src_set },
	{ "srcdoc", frame_srcdoc_get, frame_srcdoc_set },
	{ "contentDocument", frame_document, NULL },
	{ "contentWindow", frame_global, NULL },
	{ "name", bind_iframe_name_get, bind_iframe_name_set },
	{ "frameBorder", bind_iframe_frame_border_get, bind_iframe_frame_border_set },
	{ "scrolling", bind_iframe_scrolling_get, bind_iframe_scrolling_set },
	{ "width", bind_iframe_width_get, bind_iframe_width_set },
	{ "height", bind_iframe_height_get, bind_iframe_height_set },
	{ "allow", bind_iframe_allow_get, bind_iframe_allow_set },
	{ "loading", bind_iframe_loading_get, bind_iframe_loading_set },
	{ "allowFullscreen", bind_iframe_allow_fullscreen_get, bind_iframe_allow_fullscreen_set },
	{ "align", bind_iframe_align_get, bind_iframe_align_set },
	{ "marginWidth", bind_iframe_margin_width_get, bind_iframe_margin_width_set },
	{ "marginHeight", bind_iframe_margin_height_get, bind_iframe_margin_height_set },
	{ "longDesc", bind_iframe_long_desc_get, bind_iframe_long_desc_set },
	{ "sandbox", bind_sandbox_list_get, bind_sandbox_list_set },
	{ NULL, NULL, NULL }
};

/* SVG access reports only a current actual SVG resource owner. */
static const struct bind_operation frame_operations[] = {
	{ "getSVGDocument", 0, frame_svg_document },
	{ NULL, 0, NULL }
};

/* HTML iframes retain the ordinary HTMLElement properties and methods. */
const struct bind_interface bind_html_iframe_element_interface = {
	"HTMLIFrameElement", BIND_HTML_ELEMENT, 0, NULL, frame_attributes, frame_operations, NULL
};

static int frame_loaded_document(struct vm_realm *realm, vm_value receiver, int tag, int svg, vm_value *result);
static int frame_context(struct vm_realm *realm, vm_value this_value, struct bind_window **window);
static int frame_create(struct vm_realm *caller, struct bind_window *parent, struct dom_element *element, struct bind_window **window);
static int frame_tree(struct dom_document *document);
static int frame_window_this(struct vm_realm *realm, vm_value this_value, struct bind_window **window);
static int frame_view_valid(vm_value value, struct bind_window *target);
static int frame_view_refused(struct vm_realm *realm);
static int frame_find_in(struct bind_window *source, struct bind_window *window, struct vm_string *name, struct bind_window *skip, unsigned depth, struct bind_frame_found *found);
static void frame_removed(struct dom_document *document, struct dom_node *node);
static void frame_remove_subtree(struct dom_node *root, int connected);
static void frame_forget(struct dom_element *element);
static void frame_drop_context(struct dom_element *element);
static int frame_is_shown(const struct dom_node *node);
static void frame_select_chosen(struct dom_document *document, struct dom_element *select);
static int frame_history_forget(struct dom_element *element);
static int frame_focus_leaves(struct dom_node *root, int with_root);
static int frame_unload_gather(struct dom_node *root, int with_root, struct bind_window ***list, size_t *count, size_t *capacity, unsigned depth);
static void frame_mark_background(struct bind_window *window, int background, unsigned depth);
static int frame_windows_apply(struct bind_window *window, int what, int persisted);
static int frame_remote_relative(struct bind_window *asker, struct bind_window *root, int top, vm_value *result);

/* The sandbox tokens and the flags each clears. */
static const struct {
	const char *token;
	unsigned clears;
} frame_sandbox_tokens[] = {
	{ "allow-popups", BIND_SANDBOX_POPUPS },
	{ "allow-top-navigation", BIND_SANDBOX_TOP | BIND_SANDBOX_TOP_USER },
	{ "allow-top-navigation-by-user-activation", BIND_SANDBOX_TOP_USER },
	{ "allow-same-origin", BIND_SANDBOX_ORIGIN },
	{ "allow-forms", BIND_SANDBOX_FORMS },
	{ "allow-scripts", BIND_SANDBOX_SCRIPTS },
	{ "allow-popups-to-escape-sandbox", BIND_SANDBOX_ESCAPE },
	{ "allow-modals", BIND_SANDBOX_MODALS },
	{ "allow-downloads", BIND_SANDBOX_DOWNLOADS },
};

/* Tells whether length bytes of text are the lowercase token, ASCII case-insensitively. */
static int
frame_token_equal(
	const char *text,
	const char *token,
	size_t length)
{
	size_t index;
	char c;

	for (index = 0; index < length; index++) {
		c = text[index];
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
		if (c != token[index])
			return 0;
	}
	return 1;
}

/*
 * Gives the sandboxing flags a list of sandbox tokens sets (a sandbox attribute's value, or a policy's sandbox
 * directive's): all but those its tokens (ASCII whitespace separated, ASCII case-insensitive) allow.
 */
unsigned
bind_sandbox_tokens_flags(
	const char *text,
	size_t length)
{
	const char *at;
	const char *end;
	size_t token;
	size_t index;
	unsigned flags;

	/* The text is read by its length: a NUL is a character of a token like any other, and so spoils it. */
	flags = BIND_SANDBOX_ALL;
	at = text;
	end = text + length;
	for (;;) {
		while (at < end && (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\f' || *at == '\r'))
			at++;
		if (at >= end)
			break;
		token = 0;
		while (at + token < end && at[token] != ' ' && at[token] != '\t' && at[token] != '\n' && at[token] != '\f' &&
		    at[token] != '\r')
			token++;
		for (index = 0; index < sizeof(frame_sandbox_tokens) / sizeof(frame_sandbox_tokens[0]); index++) {
			if (strlen(frame_sandbox_tokens[index].token) == token && frame_token_equal(at, frame_sandbox_tokens[index].token, token))
				flags &= ~frame_sandbox_tokens[index].clears;
		}
		at += token;
	}
	return flags;
}

/* Gives the sandboxing flags a frame element's sandbox attribute sets: none without the attribute. */
unsigned
bind_frame_sandbox_flags(
	struct dom_element *element)
{
	struct vm_string *sandbox;
	struct wb_buffer text;
	unsigned flags;

	sandbox = dom_attribute_ascii(element, "sandbox");
	if (sandbox == NULL)
		return 0;

	/* A value that cannot be read allows nothing. */
	flags = BIND_SANDBOX_ALL;
	wb_buffer_init(&text);
	if (vm_string_to_utf8(sandbox, &text) == 0)
		flags = bind_sandbox_tokens_flags(wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
	return flags;
}

/*
 * Gives how a window sees another: the other's global, or (when the two are not of the same origin: of different
 * origins, or either with an opaque one) the restricted view the viewer's prelude makes of it, which has postMessage
 * and little else.
 */
int
bind_window_view(
	struct vm_realm *realm,
	struct bind_window *viewer,
	struct bind_window *target,
	vm_value *result)
{
	struct bind_window *owner;
	struct vm_realm *call_realm;
	vm_value argument;
	size_t mark;
	int status;

	/* Nothing is shown unless a rule below shows it: the target's own global goes only to a window that may reach it. */
	*result = VM_VALUE_NULL;
	if (viewer == target) {
		*result = vm_value_cell(target->realm->shown);
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);

	/*
	 * A frame whose document its parent cannot reach (of another origin, or of an opaque one) is seen through the one
	 * proxy its element has, which shows postMessage and little else and stays the same as the frame goes from one
	 * document to another.  The element keeps the proxy until it leaves its document, so that a released element or
	 * proxy keeps no frame's document alive.  A frame the parent reaches is seen as its own global: that global belongs
	 * to the frame's own realm, and outlives the parent's (an embedding may destroy the parent's realm while a script of
	 * the frame, or the embedding, still holds it).
	 */
	owner = target->frame != NULL ? target->frame->node.document->view : NULL;
	if (owner != NULL && !owner->detached && owner->frame_proxy_maker != NULL && bind_window_reachable(viewer, owner) &&
	    !bind_window_reachable(owner, target)) {
		/* A window the element's scripts kept goes on following the frame. */
		if (target->frame->frame_window != NULL) {
			*result = vm_value_cell(target->frame->frame_window);
			return vm_pin_return(realm->heap, mark, 0);
		}

		/* Else the element's one proxy, once it is made. */
		if (target->frame->frame_proxy != NULL) {
			*result = vm_value_cell(target->frame->frame_proxy);
			return vm_pin_return(realm->heap, mark, 0);
		}
		status = bind_wrap(owner, &target->frame->node, &argument);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		call_realm = owner->realm;
		status = vm_call(call_realm, vm_value_cell(owner->frame_proxy_maker), VM_VALUE_UNDEFINED, &argument, 1, result);
		if (status == VM_THROWN) {
			/* The maker failed: the window is not shown, and the call of the script that asked fails. */
			call_realm->exception = VM_VALUE_UNDEFINED;
			*result = VM_VALUE_NULL;
			status = frame_view_refused(realm);
			return vm_pin_return(realm->heap, mark, status);
		}
		if (status == 0 && !frame_view_valid(*result, target)) {
			*result = VM_VALUE_NULL;
			status = frame_view_refused(realm);
			return vm_pin_return(realm->heap, mark, status);
		}
		if (status != 0) {
			*result = VM_VALUE_NULL;
			return vm_pin_return(realm->heap, mark, status);
		}
		target->frame->frame_proxy = vm_value_as_cell(*result);
		dom_node_barrier(&target->frame->node, target->frame->frame_proxy);
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* A window of another origin (or of an opaque one) is seen only through a restricted view. */
	if (bind_window_reachable(viewer, target)) {
		*result = vm_value_cell(target->realm->shown);
		return vm_pin_return(realm->heap, mark, 0);
	}
	if (viewer->window_wrapper == NULL) {
		status = frame_view_refused(realm);
		return vm_pin_return(realm->heap, mark, status);
	}
	call_realm = viewer->realm;
	argument = vm_value_cell(target->realm->shown);
	status = vm_call(call_realm, vm_value_cell(viewer->window_wrapper), VM_VALUE_UNDEFINED, &argument, 1, result);
	if (status == VM_THROWN) {
		call_realm->exception = VM_VALUE_UNDEFINED;
		*result = VM_VALUE_NULL;
		status = frame_view_refused(realm);
		return vm_pin_return(realm->heap, mark, status);
	}
	if (status == 0 && !frame_view_valid(*result, target)) {
		*result = VM_VALUE_NULL;
		status = frame_view_refused(realm);
		return vm_pin_return(realm->heap, mark, status);
	}
	if (status != 0)
		*result = VM_VALUE_NULL;
	return vm_pin_return(realm->heap, mark, status);
}

/* Tells whether what a view maker gave is an object other than the target's own global. */
static int
frame_view_valid(
	vm_value value,
	struct bind_window *target)
{
	return vm_value_is_object(value) && !vm_same_object(value, vm_value_cell(target->realm->shown));
}

/* Throws what a script sees when its window may not be shown the other (in the realm of the script that asked). */
static int
frame_view_refused(
	struct vm_realm *realm)
{
	return bind_throw_dom(realm, "SecurityError", "A frame may not reach into a cross-origin frame.");
}

/*
 * Tells whether one window's scripts may reach another's objects: when their documents have the same origin (a
 * sandboxed frame without allow-same-origin has one of its own, which only its copies share), or are the same window.
 * Windows of local files keep the file profile of one tab and reach each other.
 */
int
bind_window_reachable(
	struct bind_window *viewer,
	struct bind_window *target)
{
	/* A window reaches itself. */
	if (viewer == target)
		return 1;

	/* The others, when their origins are the same. */
	return bind_origin_same(&viewer->origin, &target->origin);
}

/*
 * Tells whether a document of a URL in a frame of a window is of another
 * agent than the window's: both have a web origin and the two differ (the
 * windows that reach each other are of one agent; an opaque origin's frame
 * keeps the restricted view of the window's agent).
 */
int
bind_frame_foreign(
	struct bind_window *parent,
	const char *location,
	size_t length)
{
	struct wb_buffer other;
	struct net_url url;
	int foreign;
	int error;

	/* Only a web origin is another's. */
	if (parent->origin.kind != BIND_ORIGIN_TUPLE)
		return 0;

	/* The URL's origin. */
	wb_buffer_init(&other);
	memset(&url, 0, sizeof(url));
	error = net_url_parse(location, length, NULL, &url);
	if (error == 0)
		error = net_url_component(&url, NET_URL_ORIGIN, &other);
	foreign = 0;
	if (error == 0 && strstr(wb_buffer_string(&other), "://") != NULL && strcmp(parent->origin.text, wb_buffer_string(&other)) != 0)
		foreign = 1;

	/* The copies are released on either outcome. */
	net_url_release(&url);
	wb_buffer_release(&other);
	return foreign;
}

/*
 * Gives a frame element's browsing context its target name (window.name):
 * the name attribute as it is when the context is made.  A later change of
 * the attribute does not rename it, and a name already set stays.
 */
void
bind_frame_name_start(
	struct dom_element *element)
{
	if (element->frame_named)
		return;
	element->frame_name = dom_attribute_ascii(element, "name");
	dom_node_barrier(&element->node, element->frame_name);
	element->frame_named = 1;
}

/*
 * Reports an object's actual loaded Document without creating a blank context.
 */
int
bind_object_document(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The native branded helper finds only connected current resource owners. */
	error = frame_loaded_document(realm, receiver, DOM_TAG_OBJECT, 0, result);
	if (error != 0)
		return error;

	/* Succeeded: the actual loaded Document or null is available. */
	return 0;
}

/*
 * Reports the window of an <object>'s child document, as its parent sees it
 * (the restricted view for one of another origin, as an iframe's
 * contentWindow is), or null when the object shows no document.
 */
int
bind_object_window(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct bind_window *parent;
	struct bind_window *window;
	struct vm_realm *child;
	int connected;
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver must be an HTML object element. */
	*result = VM_VALUE_NULL;
	error = bind_this_node(realm, receiver, &node);
	if (error != 0)
		return error;
	element = node->type == DOM_ELEMENT ? (struct dom_element *)node : NULL;
	if (element == NULL || element->ns != DOM_NS_HTML || element->tag != DOM_TAG_OBJECT) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Only a connected object of a live document shows one. */
	parent = node->document->view;
	if (parent == NULL || parent->detached)
		return 0;
	connected = dom_is_connected(node);
	if (!connected)
		return 0;
	child = (struct vm_realm *)element->child_context;
	if (child == NULL)
		return 0;
	window = child->host;
	if (window == NULL || window->detached)
		return 0;

	/* The same view an iframe gives of its window. */
	error = bind_window_view(realm, parent, window, result);
	if (error != 0)
		return error;

	/* Succeeded: the window. */
	return 0;
}

/*
 * Reports the SVG document an <embed> shows, or null.
 */
int
bind_embed_svg_document(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a loaded SVG document of the same origin is told. */
	error = frame_loaded_document(realm, receiver, DOM_TAG_EMBED, 1, result);
	if (error != 0)
		return error;

	/* Succeeded: the document, or null. */
	return 0;
}

/*
 * Reports an object's actual loaded SVG Document.
 */
int
bind_object_svg_document(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Declared native content kind determines SVG availability. */
	error = frame_loaded_document(realm, receiver, DOM_TAG_OBJECT, 1, result);
	if (error != 0)
		return error;

	/* Succeeded: this is the actual SVG resource owner or null. */
	return 0;
}

/*
 * Refreshes a managed child's viewport from its actual embedding content box.
 *
 * Empty hosts retain the supplied integer viewport contract; active layout hosts
 * provide current used geometry without reading script-visible element properties.
 */
int
bind_frame_viewport(
	struct bind_window *window)
{
	struct bind_window *parent;
	struct dom_element *frame;
	struct vm_cell *roots[2];
	struct bind_box box;
	double width;
	double height;
	unsigned index;
	int connected;
	int found;
	int status;

	/* Primary hosts and retired managed contexts retain their embedding contract. */
	if (!window->owned ||
	    window->detached ||
	    window->frame == NULL)
		return 0;

	/* Resolve the frame's actual current parent owner without consulting global aliases. */
	frame = window->frame;
	parent = frame->node.document->view;
	if (parent == NULL ||
	    parent->detached ||
	    parent->host.node_box == NULL)
		return 0;

	/* Mere ownership by a Document does not make a detached frame rendered. */
	connected = frame->node.document == parent->document && dom_is_connected(&frame->node);
	if (!connected)
		return 0;

	/* A host layout callback may allocate or retire the only connected frame edge. */
	roots[0] = &window->realm->cell;
	roots[1] = &frame->node.cell;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(window->realm->heap, &roots[index]);
		if (status != 0) {
			/* Release only slots whose registration succeeded before the callback. */
			while (index != 0) {
				index--;
				vm_heap_remove_root(window->realm->heap, &roots[index]);
			}

			/* Propagate the failed temporary ownership registration. */
			return status;
		}
	}

	/* No returned geometry is observed if the callback retired or reparented this context. */
	memset(&box, 0, sizeof(box));
	found = parent->host.node_box(parent->host.context, &frame->node, &box);
	if (window->detached ||
	    window->frame != frame ||
	    frame->node.document->view != parent) {
		vm_heap_remove_root(window->realm->heap, &roots[1]);
		vm_heap_remove_root(window->realm->heap, &roots[0]);
		return 0;
	}

	/* Missing layout boxes produce an actual zero-size child viewport. */
	width = 0;
	height = 0;
	if (found) {
		/* Borders and padding surround, rather than enlarge, the child's content viewport. */
		width = box.width - box.border_left - box.border_right - box.padding_left - box.padding_right;
		height = box.height - box.border_top - box.border_bottom - box.padding_top - box.padding_bottom;

		/* A zoomed frame's document sees its size in its own, unzoomed, pixels. */
		if (box.zoom > 0.0) {
			width /= box.zoom;
			height /= box.zoom;
		}
	}

	/* Native negative content extents clamp to zero independently on each axis. */
	if (width < 0)
		width = 0;

	/* Height has the same nonnegative content-box bound. */
	if (height < 0)
		height = 0;

	/* Reject NaN, infinity and out-of-int extents before the existing integer conversion. */
	status = 0;
	if (!(width >= 0) ||
	    !(height >= 0) ||
	    width > INT_MAX ||
	    height > INT_MAX) {
		status = EOVERFLOW;
	} else {
		/* Exact zero stays zero; the established viewport contract uses integral CSS pixels. */
		bind_window_set_viewport_exact(window, (int)width, (int)height, width, height);

		/* The document in a zoomed frame draws at the frame's zoom: its device pixels per CSS pixel. */
		if (found && box.device_zoom > 0.0) {
			bind_window_set_device_scale(window, box.device_zoom);

			/* The screen is the same, in the frame's pixels. */
			bind_window_inherit_screen(window, parent);
			bind_window_set_window_fullscreen(window, parent->window_fullscreen);
		}
	}

	/* No managed ownership edge is registered beyond this one geometry observation. */
	vm_heap_remove_root(window->realm->heap, &roots[1]);
	vm_heap_remove_root(window->realm->heap, &roots[0]);
	if (status != 0)
		return status;

	/* Succeeded: later media cache lookups use the current actual child viewport. */
	return 0;
}

/*
 * Tells whether scripting is enabled for a document: it has a window that
 * is not retired and whose sandbox allows scripts.
 */
int
bind_document_scripting(
	const struct dom_document *document)
{
	const struct bind_window *window;

	window = document->view;
	if (window == NULL || window->detached)
		return 0;
	return (window->sandbox & BIND_SANDBOX_SCRIPTS) == 0;
}

/*
 * Attaches a completed Window to its Document without a DOM-to-binding include.
 */
void
bind_frames_attach(
	struct bind_window *window)
{
	/* Managed Document.context already supplies the traced lifetime edge. */
	window->document->view = window;
	window->document->removed = frame_removed;
	window->document->attribute_changed = bind_environment_attribute_mutation;
	window->document->custom_parsed = bind_custom_parsed;
	window->document->children_parsed = bind_mutation_parsed;
	window->document->slot_changed = bind_mutation_slot_changed;
	window->document->select_chosen = frame_select_chosen;
	window->document->color_sanitize = bind_color_sanitize;

	/* The document its templates' contents are of, if made before, takes the hooks as well. */
	dom_document_hooks_follow(window->document);

	/* Succeeded: wrapper creation and removal can find the actual owner. */
	return;
}

/*
 * A list box that markup or a change of the tree chose an option of (the parser's among them) shows its row in the next
 * rendering update, as one a script chose does; a drop-down menu has no row to show.
 */
static void
frame_select_chosen(
	struct dom_document *document,
	struct dom_element *select)
{
	(void)document;
	if (dom_select_list_rows(select) != 0)
		bind_list_reveal_later(select);
}

/*
 * Retires every child context of a detached Window while keeping its Document.
 */
void
bind_frames_detach(
	struct bind_window *window)
{
	/* Each nested owner is detached before the enclosing Window can disappear. */
	frame_remove_subtree(&window->document->node, 0);

	/* Succeeded: no connected element retains a retired child context. */
	return;
}

/*
 * Clears an explicit primary Window's Document hooks before its C record dies.
 */
void
bind_frames_release(
	struct bind_window *window)
{
	/* The primary embedder calls this while its DOM cells are still live. */
	bind_window_detach(window);
	window->document->view = NULL;
	window->document->removed = NULL;
	window->document->attribute_changed = NULL;
	window->document->style_admitted = NULL;
	window->document->style_elem_governed = 0;
	window->document->slot_changed = NULL;
	window->document->select_chosen = NULL;
	window->document->color_sanitize = NULL;
	dom_document_hooks_follow(window->document);

	/* Succeeded: subsequent DOM removal cannot call the released primary host. */
	return;
}

/* Sets the calling thread's runner: the embedder's thread of an iframe sets its own, a page's own thread none. */
void
bind_set_thread_runner(
	void *runner)
{
	/* This thread's. */
	frame_runner = runner;
}

/* Reports the calling thread's runner (NULL: a page's own thread). */
void *
bind_thread_runner(void)
{
	/* This thread's. */
	return frame_runner;
}

/*
 * Reports the runner an element's browsing context runs on: the element's
 * own thread, or else that of the window of the element's document (NULL
 * for the page's own thread).
 */
void *
bind_element_runner(
	const struct dom_element *element)
{
	const struct bind_window *window;
	unsigned depth;

	/* Up through the frames until one has a thread. */
	for (depth = 0; element != NULL && depth <= FRAME_MAX_DEPTH; depth++) {
		if (element->frame_thread != NULL)
			return element->frame_thread;
		window = element->node.document->view;
		if (window == NULL)
			return NULL;
		element = window->frame;
	}

	/* The page's own thread. */
	return NULL;
}

/* Reports the runner a window's tasks run on (NULL for the page's own thread). */
void *
bind_window_runner(
	const struct bind_window *window)
{
	/* A top-level or retired window runs on the page's thread. */
	if (window->frame == NULL)
		return NULL;
	return bind_element_runner(window->frame);
}

/*
 * Reports the connected child window of an embedding element (an HTML iframe
 * or object), or NULL when the node holds none.
 */
struct bind_window *
bind_frame_child(
	const struct dom_node *node)
{
	const struct dom_element *element;
	const struct vm_realm *realm;

	/* Only an HTML iframe, object or embed holds a frame. */
	if (node->type != DOM_ELEMENT)
		return NULL;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_HTML)
		return NULL;
	if (element->tag != DOM_TAG_IFRAME && element->tag != DOM_TAG_OBJECT && element->tag != DOM_TAG_EMBED)
		return NULL;

	/* Its published context, if there is one. */
	realm = (const struct vm_realm *)element->child_context;
	if (realm == NULL)
		return NULL;
	return realm->host;
}

/* Reports the window of the document that holds the window's embedding element, or NULL (none, or a retired one). */
struct bind_window *
bind_window_frame_parent(
	struct bind_window *window)
{
	struct bind_window *parent;

	if (window == NULL || window->frame == NULL || window->frame->node.document == NULL)
		return NULL;
	parent = window->frame->node.document->view;
	if (parent == NULL || parent->detached || parent == window)
		return NULL;
	return parent;
}

/*
 * Points a frame's own document at another location, as the document's script
 * does when it navigates: the frame element's source attribute stays, and the
 * page loads the location into the frame at its next checkpoint.  Reports in
 * *started whether this window is a connected frame's (a top-level window is
 * navigated by its host).  The navigation carries the URL of the document that
 * made it (referrer; NULL or empty: none) and the referrer policy it gave (a
 * NET_REFERRER_*; 0: none), the form-action rules of a form that asked for
 * it (rules; NULL: none) and what that form posts (post, copied; NULL:
 * nothing).
 */
int
bind_frame_navigate(
	struct bind_window *window,
	const struct bind_origin *initiator,
	const char *referrer,
	int referrer_policy,
	const char *location,
	size_t length,
	const char *rules,
	const struct bind_post *post,
	int *started)
{
	struct vm_string *string;
	struct bind_origin *copy;
	struct bind_post *posted;
	char *from;
	char *carried;

	/* Only a connected frame can be pointed elsewhere. */
	*started = 0;
	if (window->detached || window->frame == NULL)
		return 0;

	/* The location is a string that is never moved, which the element keeps alive. */
	string = vm_string_fixed_utf8(window->realm->heap, location, length);
	if (string == NULL)
		return ENOMEM;
	copy = NULL;
	if (initiator != NULL) {
		copy = malloc(sizeof(*copy));
		if (copy == NULL)
			return ENOMEM;
		*copy = *initiator;
	}
	from = NULL;
	if (referrer != NULL && referrer[0] != '\0') {
		from = strdup(referrer);
		if (from == NULL) {
			free(copy);
			return ENOMEM;
		}
	}
	carried = NULL;
	if (rules != NULL) {
		carried = strdup(rules);
		if (carried == NULL) {
			free(copy);
			free(from);
			return ENOMEM;
		}
	}
	posted = NULL;
	if (post != NULL) {
		posted = bind_post_create(post->content_type, post->body, post->length);
		if (posted == NULL) {
			free(copy);
			free(from);
			free(carried);
			return ENOMEM;
		}
	}
	/* A submission planned before this navigation is dropped by it. */
	window->navigation_serial++;
	window->planned_form = 0;

	/* The frame's element takes it, for its next scan. */
	bind_frame_source_take(window->frame);
	window->frame->child_navigation = string;
	dom_node_barrier(&window->frame->node, string);
	window->frame->child_unload_asked = window->unload_asked;
	window->unload_asked = 0;
	free(window->frame->child_rules);
	window->frame->child_rules = carried;
	free(window->frame->child_post);
	window->frame->child_post = posted;
	free(window->frame->child_initiator);
	window->frame->child_initiator = copy;
	free(window->frame->child_referrer);
	window->frame->child_referrer = from;
	window->frame->child_referrer_policy = referrer_policy;
	window->frame->child_revalidate = 0;

	/* Succeeded: the frame's next scan loads the location. */
	*started = 1;
	return 0;
}

/*
 * Takes in the source attribute of a frame element that a script is about to
 * navigate, as the scan of the frames reads it, so the navigation replaces
 * what the attribute named in the same task (an attribute set after it
 * replaces the navigation in turn).  Before the frame's first load the
 * navigation stands in for the attribute already.
 */
void
bind_frame_source_take(
	struct dom_element *element)
{
	struct vm_string *source;

	/* The first load starts at the navigation. */
	if (!element->child_load_seen)
		return;

	/* The attribute the scan reads for the element. */
	source = dom_embedder_source(element);
	dom_embedder_source_take(element, source);
}

/*
 * Cancels the navigation a connected frame waits to start, as its document's
 * open() does.  A load that has started goes on, and a traversal of the
 * history is not canceled.
 */
void
bind_frame_navigation_drop(
	struct bind_window *window)
{
	struct dom_element *element;
	int traversing;

	/* Only a connected frame of this agent waits for one. */
	if (window->detached || window->frame == NULL)
		return;

	/* Nothing is asked for, or its load has started. */
	element = window->frame;
	if (element->child_navigation == NULL || element->child_navigation == element->child_source)
		return;

	/* A step in the history is still taken. */
	traversing = bind_session_traversing(element);
	if (traversing)
		return;

	/* The location and what would be posted to it are not loaded. */
	element->child_navigation = NULL;
	element->child_unload_asked = 0;
	free(element->child_post);
	element->child_post = NULL;
	element->child_revalidate = 0;

	/* Nor does the document leave for an entry of the history. */
	bind_session_drop_pending(element);
}

/* The name a frame element gives the browsing context it holds: what the context holds once made, the name attribute before. */
static struct vm_string *
frame_element_name(
	struct dom_element *element)
{
	return element->frame_named ? element->frame_name : dom_attribute_ascii(element, "name");
}

/* Tells whether a window's own name (its frame element's, or a top-level window's own) is the name. */
static int
frame_window_named(
	struct bind_window *window,
	const struct vm_string *name)
{
	const struct vm_string *own;

	own = window->frame != NULL ? window->frame->frame_name : window->target_name;
	return own != NULL && vm_string_equal(own, name);
}

/*
 * Tells whether the source may navigate a target that starts the chain of windows start, start's parent, and so on
 * to the top of this agent's tree: when the target or any of its ancestors is of the source's origin (the source
 * itself among them, so its descendants are allowed).
 */
static int
frame_may_navigate(
	struct bind_window *source,
	struct bind_window *start)
{
	struct bind_window *window;
	unsigned depth;

	depth = 0;
	for (window = start; window != NULL && depth <= FRAME_MAX_DEPTH; window = bind_window_frame_parent(window)) {
		if (bind_window_reachable(source, window))
			return 1;
		depth++;
	}
	return 0;
}

/* Tells the console that the source may not navigate the frame a name found (the target's URL is the target window's, or its frame element's). */
static void
frame_navigation_refused(
	struct bind_window *source,
	struct bind_window *target,
	struct dom_element *element)
{
	struct wb_buffer from;
	struct wb_buffer to;
	struct wb_buffer text;
	struct vm_string *src;

	wb_buffer_init(&from);
	wb_buffer_init(&to);
	wb_buffer_init(&text);
	if (source->document == NULL || bind_document_url(source->document, 0, &from) != 0)
		goto done;
	if (target != NULL && target->document != NULL) {
		if (bind_document_url(target->document, 0, &to) != 0)
			goto done;
	} else {
		src = element != NULL ? dom_attribute_ascii(element, "src") : NULL;
		if ((src != NULL ? vm_string_to_utf8(src, &to) : wb_buffer_append_string(&to, "about:blank")) != 0)
			goto done;
	}
	if (wb_buffer_printf(&text, "Navigation of the frame with URL '%s' was refused: the frame with URL '%s' that asked for it is of another origin, and is neither its parent nor its opener.",
	    wb_buffer_string(&to), wb_buffer_string(&from)) != 0)
		goto done;
	bind_console(source, BIND_CONSOLE_ERROR, wb_buffer_string(&text));
done:
	wb_buffer_release(&text);
	wb_buffer_release(&to);
	wb_buffer_release(&from);
}

/*
 * Searches the frames of a window's document, and those of the documents in them, in tree order, for the one named
 * name that the source may navigate (the frame in skip, and what is in it, is left out).  A frame of another agent
 * is found by its element.  A frame a name finds that the source may not navigate is reported to the console, and
 * the search goes on.
 */
static int
frame_find_in(
	struct bind_window *source,
	struct bind_window *window,
	struct vm_string *name,
	struct bind_window *skip,
	unsigned depth,
	struct bind_frame_found *found)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct bind_window *child;
	struct vm_string *own;
	int status;

	if (depth > FRAME_MAX_DEPTH || window->detached || window->document == NULL)
		return 0;
	for (walk = window->document->node.first_child; walk != NULL; walk = bind_following(walk, &window->document->node)) {
		if (!frame_is_shown(walk))
			continue;
		element = (struct dom_element *)walk;
		child = element->child_context != NULL ? ((const struct vm_realm *)element->child_context)->host : NULL;
		if (child != NULL && (child == skip || child->detached))
			continue;
		own = frame_element_name(element);
		if (element->frame_remote != NULL) {
			if (own == NULL || !vm_string_equal(own, name))
				continue;
			if (!frame_may_navigate(source, window)) {
				frame_navigation_refused(source, NULL, element);
				continue;
			}
			found->element = element;
			return 0;
		}
		if (own != NULL && vm_string_equal(own, name)) {
			if (!frame_may_navigate(source, child != NULL ? child : window)) {
				frame_navigation_refused(source, child, element);
			} else {
				/* A frame with no context yet gets its initial one, only once it is known to be allowed. */
				if (child == NULL) {
					status = bind_frame_initial(window, element, &child);
					if (status != 0)
						return status;
				}
				if (child != NULL) {
					found->window = child;
					return 0;
				}
			}
		}
		if (child == NULL)
			continue;
		status = frame_find_in(source, child, name, skip, depth + 1U, found);
		if (status != 0 || found->window != NULL || found->element != NULL)
			return status;
	}
	return 0;
}

/*
 * Finds the window or frame element that a navigation of the source names, as the HTML standard's rules for choosing
 * a navigable do: the source itself, its descendants, then (a sandbox that allows no navigation of others ends the
 * search) the frames of the whole tree of this agent that the source may navigate.  *found holds the window, or the
 * element of a frame of another agent, and neither when nothing is found.
 */
int
bind_frame_find(
	struct bind_window *source,
	struct vm_string *name,
	struct bind_frame_found *found)
{
	struct bind_window *root;
	struct bind_window *parent;
	unsigned depth;
	int status;

	found->window = NULL;
	found->element = NULL;
	if (source->detached)
		return 0;
	if (frame_window_named(source, name)) {
		found->window = source;
		return 0;
	}
	status = frame_find_in(source, source, name, NULL, 0, found);
	if (status != 0 || found->window != NULL || found->element != NULL)
		return status;
	if ((source->sandbox & BIND_SANDBOX_NAVIGATION) != 0U)
		return 0;

	/* The top of this agent's tree: its own name first, then its frames but the source's. */
	root = source;
	for (depth = 0; depth <= FRAME_MAX_DEPTH; depth++) {
		parent = bind_window_frame_parent(root);
		if (parent == NULL)
			break;
		root = parent;
	}
	if (root == source)
		return 0;
	if (frame_window_named(root, name)) {
		if (frame_may_navigate(source, root)) {
			found->window = root;
			return 0;
		}
		frame_navigation_refused(source, root, NULL);
	}
	return frame_find_in(source, root, name, source, 0, found);
}

/*
 * Gives the proxy through which a window of the agent of a frame of another agent (asker) sees that frame's parent, or
 * with top set its top (root is the frame's top-level window): the root's own for the root, and the asker's own for
 * another window of the agent (inside the frame, or of another frame of the agent), so that the messages and
 * navigations through it are the asker's.
 */
static int
frame_remote_relative(
	struct bind_window *asker,
	struct bind_window *root,
	int top,
	vm_value *result)
{
	/* A window that is gone sees nothing. */
	*result = VM_VALUE_NULL;
	if (asker == NULL || asker->detached)
		return 0;

	/* The root keeps its parent's and top's proxies. */
	if (asker == root)
		return bind_remote_relative(root, top ? BIND_REMOTE_TOP : BIND_REMOTE_PARENT, result);

	/* Another window of the agent: its own proxy, one for the top and for the root's parent when that is the top. */
	if (top || root->remote_parent_is_top)
		return bind_remote_relative(asker, BIND_REMOTE_TOP, result);
	return bind_remote_parent_of(asker, root, result);
}

/*
 * Reports the window a window's parent (or, with top set, its outermost ancestor) is as the viewer sees it: the global
 * of a window the viewer reaches, the viewer's restricted view of another, and a proxy for a window of another agent
 * (frame_remote_relative), the asking window's: the window whose script reads the relation, through built-ins or not
 * (bind_window_incumbent), else the window of the realm.  The realm is the one whose native was called.
 */
int
bind_frame_relative(
	struct vm_realm *realm,
	struct bind_window *viewer,
	struct bind_window *window,
	int top,
	vm_value *result)
{
	struct bind_window *relative;
	struct bind_window *asker;
	struct vm_object *global;
	int status;

	/* The window whose script asked (the window of the realm when no other window's did). */
	*result = VM_VALUE_NULL;
	asker = bind_window_incumbent(realm);

	/* The top-level window of a frame of another agent has its parent and top in other agents. */
	if (window->remote_framed && !window->detached)
		return frame_remote_relative(asker, window, top, result);

	/* The relation remains readable from a saved detached Window; a top-level context has no separate ancestor global. */
	global = top ? window->top_global : window->parent_global;
	if (global == NULL)
		global = window->realm->global;
	status = bind_window_of_global(realm, vm_value_cell(global), &relative);
	if (status != 0)
		return status;

	/* A global that is no live window's is not shown. */
	if (relative == NULL)
		return 0;

	/* Under the top-level window of a frame of another agent, the top is in another agent too. */
	if (top && relative != window && relative->remote_framed && !relative->detached && !window->detached)
		return frame_remote_relative(asker, relative, 1, result);

	/* A window of another origin (or an opaque one) is seen only through the restricted view. */
	return bind_window_view(realm, viewer, relative, result);
}

/*
 * Reports the receiver Window's parent, or itself for a top-level context.
 */
int
bind_frame_parent(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Borrowed getters must resolve the receiver's actual Window across realms. */
	status = frame_window_this(realm, this_value, &window);
	if (status != 0)
		return status;

	/* The receiver reports its own parent. */
	return bind_frame_relative(realm, window, window, 0, result);
}

/*
 * Reports the receiver Window's outermost ancestor.
 */
int
bind_frame_top(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Validates a real Window without invoking user-defined document getters. */
	status = frame_window_this(realm, this_value, &window);
	if (status != 0)
		return status;

	/* The receiver reports its own outermost ancestor. */
	return bind_frame_relative(realm, window, window, 1, result);
}

/*
 * Reports the receiver Window itself for the frames attribute.
 */
int
bind_frame_self(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The frames identity is the Window, not a parent alias or a new Array. */
	status = frame_window_this(realm, this_value, &window);
	if (status != 0)
		return status;
	*result = vm_value_cell(window->realm->shown);

	/* Succeeded: the receiver's frames identity is reported. */
	return 0;
}

/*
 * Reports whether a saved Window's browsing context has been retired.
 */
int
bind_frame_closed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	uint64_t answer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The Window remains a valid receiver after its frame is removed. */
	status = frame_window_this(realm, this_value, &window);
	if (status != 0)
		return status;

	/* Retirement changes state without destroying reachable script objects. */
	*result = VM_VALUE_FALSE;
	if (window->detached) {
		*result = VM_VALUE_TRUE;
		return 0;
	}

	/* A window asked to close is closed at once; one the registry does not know stays open. */
	answer = 0U;
	status = bind_opener_ask(window, BIND_OPENER_CLOSED, 0U, NULL, &answer);
	if (status == 0 && answer != 0U)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the receiver's lifecycle state is reported. */
	return 0;
}

/*
 * Reports a child's connected iframe element, or null after retirement.
 */
int
bind_frame_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Resolves the actual receiver rather than the borrowed getter's realm. */
	status = frame_window_this(realm, this_value, &window);
	if (status != 0)
		return status;

	/* Top-level and retired contexts have no connected frame element. */
	*result = VM_VALUE_NULL;
	if (window->frame == NULL)
		return 0;

	/* The element is in the parent's Document, out of reach from another origin. */
	if (window->frame->node.document->view == NULL || !bind_window_reachable(window, window->frame->node.document->view))
		return 0;

	/* The parent Document chooses the frame wrapper's original realm. */
	status = bind_wrap(window, &window->frame->node, result);
	if (status != 0)
		return status;

	/* Succeeded: the connected frame's cached wrapper is reported. */
	return 0;
}

/* Reports a connected iframe's child Document without loading foreign content. */
static int
frame_document(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Detached, inactive and unsupported sandbox contexts expose no Document. */
	*result = VM_VALUE_NULL;
	status = frame_context(realm, this_value, &window);
	if (status != 0)
		return status;

	/* An absent supported context has no child Document to wrap. */
	if (window == NULL)
		return 0;

	/* A Document of another origin (or of an opaque one) is not reachable from the parent. */
	if (!bind_window_reachable(bind_window_of(realm), window))
		return 0;

	/* Its own realm's wrapper was installed with its global document property. */
	status = bind_wrap(window, &window->document->node, result);
	if (status != 0)
		return status;

	/* Succeeded: a distinct initial child Document is reported. */
	return 0;
}

/* Reports a connected iframe's distinct child global object. */
static int
frame_global(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* No caller-realm alias is returned when there is no supported context. */
	*result = VM_VALUE_NULL;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_argument(realm->heap, &this_value);

	/* A frame of another agent is seen through its proxy. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->frame_remote != NULL)
		return bind_remote_child(bind_window_of(realm), (struct dom_element *)node, result);
	status = frame_context(realm, this_value, &window);
	if (status != 0)
		return status;

	/* An absent supported context has no child Window to report. */
	if (window == NULL)
		return 0;

	/* Publishes the child as its parent sees it (its global when the parent reaches it, else the restricted view); a child with no parent window is not shown. */
	*result = VM_VALUE_NULL;
	if (window->frame == NULL || window->frame->node.document->view == NULL)
		return 0;
	return bind_window_view(realm, window->frame->node.document->view, window, result);
}

/* Finds or creates an initial child only while its owning Document is active. */
static int
frame_context(
	struct vm_realm *realm,
	vm_value this_value,
	struct bind_window **window)
{
	struct dom_node *node;
	struct dom_element *element;
	struct bind_window *parent;
	struct vm_realm *child;
	int connected;
	int status;

	/* The interface getter accepts only an actual HTML iframe element. */
	*window = NULL;
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;

	/* Non-element nodes cannot own an HTML iframe context. */
	if (node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Foreign namespaces and unrelated HTMLElement receivers are not iframes. */
	element = (struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IFRAME) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* An inactive saved Document cannot create new browsing contexts. */
	parent = node->document->view;
	if (parent == NULL || parent->detached)
		return 0;

	/* Mere ownership by a Document does not connect a detached element. */
	connected = dom_is_connected(node);
	if (!connected)
		return 0;

	/* Repeated observation preserves the one published context's identity. */
	if (element->child_context != NULL) {
		child = (struct vm_realm *)element->child_context;
		*window = child->host;
		return 0;
	}

	/* An iframe the embedder gave no thread has no browsing context, and one that shows a frame of another agent none of this agent. */
	if (element->frame_refused || element->frame_remote != NULL)
		return 0;

	/* Publishes only a complete initial context, propagating allocation failures. */
	status = frame_create(realm, parent, element, window);
	if (status != 0)
		return status;

	/* Succeeded: the connected element now owns its initial context. */
	return 0;
}

/* Whether a connected iframe would get an initial blank context now (a script's first look at it may make it instead). */
int
bind_frame_blank_later(
	struct bind_window *parent,
	const struct dom_element *element)
{
	return element->child_context == NULL && !element->frame_refused && element->frame_remote == NULL &&
	    parent->context_depth < FRAME_MAX_DEPTH;
}

/*
 * Whether an iframe's insertion loaded its blank document without making its context: the load it recorded is the
 * current one, and no navigation started since.  bind_frame_initial makes the context, as a loaded blank one.
 */
int
bind_frame_blank_waits(
	const struct dom_element *element)
{
	return element->child_context == NULL && element->child_load_seen && element->child_loaded_epoch == element->child_epoch &&
	    element->child_navigation == NULL && !element->frame_refused && element->frame_remote == NULL;
}

/* Gives a connected iframe its initial blank context (the one it has, if any), without throwing. */
int
bind_frame_initial(
	struct bind_window *parent,
	struct dom_element *element,
	struct bind_window **window)
{
	struct vm_realm *child;

	/* An existing context is reported as it is. */
	*window = NULL;
	if (element->child_context != NULL) {
		child = (struct vm_realm *)element->child_context;
		*window = child->host;
		return 0;
	}

	/* An iframe without a context of this agent, or too deep, gets none. */
	if (element->frame_refused || element->frame_remote != NULL)
		return 0;
	if (parent->context_depth >= FRAME_MAX_DEPTH)
		return 0;

	/* Succeeded or failed: the initial context is built as a script's first look at it would. */
	return frame_create(parent->realm, parent, element, window);
}

/* Tells whether a node is one of a document's frames: an iframe, or an object or embed that shows a document. */
static int
frame_is_shown(
	const struct dom_node *node)
{
	const struct dom_element *element;

	/* An HTML element of one of the three. */
	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_HTML)
		return 0;
	if (element->tag == DOM_TAG_IFRAME)
		return 1;
	if (element->tag != DOM_TAG_OBJECT && element->tag != DOM_TAG_EMBED)
		return 0;
	return element->child_context != NULL;
}

/* Compares two frame elements (pointers to them) by the order their frames came in. */
static int
frame_compare(
	const void *one,
	const void *other)
{
	const struct dom_element *first;
	const struct dom_element *second;

	/* No two of a document have the same place. */
	first = *(struct dom_element *const *)one;
	second = *(struct dom_element *const *)other;
	if (first->frame_order < second->frame_order)
		return -1;
	return first->frame_order > second->frame_order;
}

/*
 * Lists the frame elements of a window's document (struct dom_element *) in the order their frames came, as
 * window.frames has them.  One refused a browsing context is listed too, as a frame whose window is null, so that the
 * others keep their numbers whenever it is refused.  An object or embed takes its place the first time it is found
 * to show a document.  The caller releases the list, whatever this returns.
 */
static int
frame_list(
	struct bind_window *window,
	struct wb_vector *list)
{
	struct dom_element *element;
	struct dom_node *walk;
	int error;

	/* A window gone has no frames. */
	wb_vector_init(list, sizeof(element));
	if (window->detached || window->document == NULL)
		return 0;

	/* The elements, in tree order. */
	for (walk = window->document->node.first_child; walk != NULL; walk = bind_following(walk, &window->document->node)) {
		if (!frame_is_shown(walk))
			continue;
		element = (struct dom_element *)walk;
		if (element->frame_order == 0)
			element->frame_order = ++window->document->frame_orders;
		error = wb_vector_push(list, &element);
		if (error != 0)
			return error;
	}

	/* In the order they came. */
	if (list->count > 1U)
		qsort(wb_vector_at(list, 0), list->count, sizeof(element), frame_compare);

	/* Succeeded: the frames are listed. */
	return 0;
}

/* Counts the frames of a window's document (its window.length as another window reads it). */
unsigned
bind_window_frame_count(
	struct bind_window *window)
{
	struct wb_vector list;
	unsigned count;

	/* As many as could be listed. */
	(void)frame_list(window, &list);
	count = (unsigned)list.count;
	wb_vector_release(&list);
	return count;
}

/*
 * Has a function look at each iframe element of a window's document, in the order window.frames has them, until it
 * returns other than 0 (which this returns).  The function changes no tree.
 */
int
bind_window_frame_each(
	struct bind_window *window,
	int (*visit)(struct dom_element *element, void *argument),
	void *argument)
{
	struct wb_vector list;
	size_t index;
	int status;

	/* The frames, until the function ends the look. */
	status = frame_list(window, &list);
	for (index = 0; status == 0 && index < list.count; index++)
		status = visit(*(struct dom_element **)wb_vector_at(&list, index), argument);
	wb_vector_release(&list);
	return status;
}

/* What bind_window_find_number looks for, and finds. */
struct frame_number_search {
	uint64_t number;
	struct dom_element *element;
};

/* Stops at the iframe of the number, which shows no frame of another agent. */
static int
frame_number_visit(
	struct dom_element *element,
	void *argument)
{
	struct frame_number_search *search;

	search = argument;
	if (element->frame_number != search->number || element->frame_remote != NULL)
		return 0;
	search->element = element;
	return 1;
}

/*
 * Finds the window of the iframe of a window's document that has the number a frame element gives, as a script's first
 * look at it would make it.  *found is NULL when there is none, or when the iframe shows a frame of another agent.
 */
int
bind_window_find_number(
	struct bind_window *window,
	uint64_t number,
	struct bind_window **found)
{
	struct frame_number_search search;

	/* The iframes of the document, in order. */
	*found = NULL;
	if (number == 0)
		return 0;
	search.number = number;
	search.element = NULL;
	(void)bind_window_frame_each(window, frame_number_visit, &search);
	if (search.element == NULL)
		return 0;
	return bind_frame_initial(window, search.element, found);
}

/*
 * Gives a frame element of a window's document as the viewer sees its window (undefined when there is none).  A frame
 * of another agent is seen through its element's proxy only by a window that reaches the frame's parent.
 */
int
bind_window_frame_view(
	struct vm_realm *realm,
	struct bind_window *viewer,
	struct bind_window *window,
	struct dom_element *element,
	vm_value *result)
{
	struct bind_window *child;
	int status;

	*result = VM_VALUE_UNDEFINED;
	if (element == NULL)
		return 0;
	if (element->frame_remote != NULL) {
		if (!bind_window_reachable(viewer, window))
			return frame_view_refused(realm);
		return bind_remote_child(viewer, element, result);
	}
	status = bind_frame_initial(window, element, &child);
	if (status != 0)
		return status;
	if (child == NULL) {
		*result = VM_VALUE_NULL;
		return 0;
	}
	return bind_window_view(realm, viewer, child, result);
}

/* Gives the index-th frame of a window's document as the viewer sees it (undefined when there is none). */
int
bind_window_frame_at(
	struct vm_realm *realm,
	struct bind_window *viewer,
	struct bind_window *window,
	unsigned index,
	vm_value *result)
{
	struct dom_element *element;
	struct wb_vector list;
	int status;

	/* The element at the place, or none. */
	element = NULL;
	status = frame_list(window, &list);
	if (status == 0 && index < list.count)
		element = *(struct dom_element **)wb_vector_at(&list, index);
	wb_vector_release(&list);
	if (status != 0)
		return status;

	/* What the viewer sees of its frame. */
	return bind_window_frame_view(realm, viewer, window, element, result);
}

/*
 * Finds the first iframe of a window's document (in the document's own tree, not a shadow tree) whose browsing context
 * has the name, as the name of a window's named property (NULL: none).  Finds a frame of another agent too.
 */
struct dom_element *
bind_window_frame_named(
	struct bind_window *window,
	const struct vm_string *name)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *element;
	const struct vm_realm *child;
	const struct vm_string *own;

	if (window->detached || window->document == NULL || name->length == 0U)
		return NULL;
	for (element = dom_embedder_first(&cursor, window->document); element != NULL; element = dom_embedder_next(&cursor)) {
		if (element->tag != DOM_TAG_IFRAME)
			continue;
		own = frame_element_name(element);
		if (own == NULL || !vm_string_equal(own, name))
			continue;
		if (dom_tree_root(&element->node) != &window->document->node)
			continue;
		child = (const struct vm_realm *)element->child_context;
		if (child != NULL && child->host != NULL && ((const struct bind_window *)child->host)->detached)
			continue;
		return element;
	}
	return NULL;
}

/* Builds an initial blank tree under explicit ownership before context installation. */
static int
frame_create(
	struct vm_realm *caller,
	struct bind_window *parent,
	struct dom_element *element,
	struct bind_window **window)
{
	const struct bind_container *kept;
	struct bind_container *now;
	struct wb_buffer carried;
	struct dom_document *document;
	struct vm_cell *root;
	uint64_t loaded_epoch;
	int pending;
	int loaded;
	int status;

	/* Preserve the existing synchronous nesting exception. */
	if (parent->context_depth >= FRAME_MAX_DEPTH) {
		status = vm_throw_range_error(caller, "Maximum frame nesting depth exceeded.");
		return status;
	}

	/* A frame more than the page may have gets no context. */
	if (bind_frame_admit(parent, element) != 0)
		return 0;

	/* The context's thread first, where the embedder gives frames threads; one it refuses leaves the iframe without a context. */
	if (parent->host.frame_attach != NULL && element->frame_thread == NULL) {
		status = parent->host.frame_attach(parent->host.context, element);
		if (status != 0) {
			element->frame_refused = 1;
			return 0;
		}
	}

	/* Register the slot before allocating any part of the initial tree. */
	root = NULL;
	status = vm_heap_add_root(caller->heap, &root);
	if (status != 0)
		return status;
	document = dom_document_create(caller->heap);
	if (document == NULL) {
		vm_heap_remove_root(caller->heap, &root);
		return ENOMEM;
	}

	/* A blank document its insertion already loaded gets a context that ended its load, before installing records the epoch. */
	loaded = bind_frame_blank_waits(element);

	/* An attempt that has given no document yet goes on: a context made meanwhile does not show its document. */
	pending = 0;
	if (element->child_load_seen && element->child_loaded_epoch != element->child_epoch)
		pending = 1;
	loaded_epoch = element->child_loaded_epoch;

	/* The protected Document owns each node as soon as it is attached. */
	root = &document->node.cell;
	document->quirks = DOM_QUIRKS;
	status = frame_tree(document);

	/* The URL its insertion was given, before its history takes it. */
	now = NULL;
	kept = bind_frame_blank_kept(element);
	if (status == 0 && kept == NULL) {
		status = bind_container_note(parent, element, "about:blank", &now);
		kept = now;
	}
	if (status == 0)
		status = bind_document_set_blank_url(document, kept->base + kept->url);

	/* What it takes of its parent. */
	wb_buffer_init(&carried);
	if (status == 0)
		status = bind_container_carry(parent, kept->policies, kept->base, kept->referrer_policy, &carried);
	free(now);
	if (status == 0)
		status = bind_frame_install(parent, element, document, NULL, 0, wb_buffer_string(&carried), NULL, NULL, window);
	wb_buffer_release(&carried);
	vm_heap_remove_root(caller->heap, &root);
	if (status != 0)
		return status;

	/* Installing recorded the context as the attempt's document, which an attempt under way has yet to give. */
	if (pending)
		element->child_loaded_epoch = loaded_epoch;

	/* What its insertion kept for it is taken. */
	free(element->frame_blank);
	element->frame_blank = NULL;

	/* Initial blank contexts are synchronously complete before observation returns. */
	bind_window_set_ready_state(*window, "complete");

	/* One whose insertion fired its load is showing too, with no pageshow, as a blank document completed in place. */
	if (loaded) {
		bind_window_set_load_ended(*window);
		(*window)->showing = 1;
		(*window)->element_loaded = 1;
	}

	/* Succeeded: the actual initial blank pair is owned by the iframe. */
	return 0;
}

/* Creates html/head/body without a parser or script-created replacement stream. */
static int
frame_tree(
	struct dom_document *document)
{
	struct vm_string *name;
	struct dom_element *html;
	struct dom_element *head;
	struct dom_element *body;

	/* Each allocation is checked before adding the next owned node. */
	name = vm_atom_from_ascii(document->heap, "html");
	if (name == NULL)
		return ENOMEM;

	/* Adds the root only after its name has been allocated successfully. */
	html = dom_element_create(document, DOM_NS_HTML, name, NULL);
	if (html == NULL)
		return ENOMEM;
	dom_append_child(&document->node, &html->node);

	/* The empty head precedes the empty body in the initial document. */
	name = vm_atom_from_ascii(document->heap, "head");
	if (name == NULL)
		return ENOMEM;

	/* Adds an empty head as the root's first child. */
	head = dom_element_create(document, DOM_NS_HTML, name, NULL);
	if (head == NULL)
		return ENOMEM;
	dom_append_child(&html->node, &head->node);

	/* The body exists synchronously when script first observes the context. */
	name = vm_atom_from_ascii(document->heap, "body");
	if (name == NULL)
		return ENOMEM;

	/* Adds the synchronously accessible body after the empty head. */
	body = dom_element_create(document, DOM_NS_HTML, name, NULL);
	if (body == NULL)
		return ENOMEM;
	dom_append_child(&html->node, &body->node);

	/* Succeeded: the canonical blank tree is complete. */
	return 0;
}

/*
 * Finds the Window a value is the global of (a live window whose document's view is that window), and runs no script:
 * the Window is left NULL for any other value.  Fails only for lack of memory.
 */
int
bind_window_of_global(
	struct vm_realm *realm,
	vm_value value,
	struct bind_window **window)
{
	UNUSED_PARAMETER(realm);

	/* No property getter or user code runs while the value is branded. */
	*window = NULL;
	if (!vm_value_is_object(value))
		return 0;
	*window = bind_window_of_object(vm_object_of(value));
	return 0;
}

/* Validates a Window: a realm's global that is a live window (its document's view is the window); no script runs. */
static int
frame_window_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct bind_window **window)
{
	int status;

	/* Anything that is not a real Window is an illegal invocation. */
	status = bind_window_of_global(realm, this_value, window);
	if (status != 0)
		return status;
	if (*window == NULL)
		return bind_throw_illegal(realm);

	/* Succeeded: this receiver has a live retained Window record. */
	return 0;
}

/*
 * Takes the focus from a focused element of a subtree about to leave its
 * document, as blur() does: change, blur and focusout are heard while the
 * element is still in its document, as pages written for Chromium expect.
 */
static int
frame_focus_leaves(
	struct dom_node *root,
	int with_root)
{
	struct bind_window *window;
	struct dom_control *control;
	struct dom_element *element;
	struct vm_heap *heap;
	int connected;
	int within;
	int iframe;
	int status;

	/* A whole document that is left keeps its own focus. */
	if (root->type == DOM_DOCUMENT)
		return 0;

	/* Only a shown document's window has a focus to take. */
	window = bind_document_window(root->document);
	if (window == NULL || window->detached || window->unloading)
		return 0;
	if (window->host.focused == NULL || window->host.focus == NULL)
		return 0;

	/* Asked first: most removals are of a document where nothing is focused. */
	element = window->host.focused(window->host.context, root->document);
	if (element == NULL)
		return 0;

	/* Only a focused element that leaves with the subtree. */
	if (&element->node == root && !with_root)
		return 0;
	within = dom_is_host_including_inclusive_ancestor(root, &element->node);
	if (!within)
		return 0;
	connected = dom_is_connected(root);
	if (!connected)
		return 0;

	/* A frame's element holds the focus of the document inside it, which goes its own way. */
	iframe = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IFRAME);
	if (iframe)
		return 0;

	/* What an input method composes in a text control stays in its value, and the page is not told that it is over (as in Chromium); the input method drops it. */
	control = element->control;
	if (control != NULL && control->composing) {
		control->composing = 0;
		control->compose_length = 0;
		root->document->compose_session++;
	}

	/* The element is held over the listeners, which may let go of it. */
	heap = window->realm->heap;
	status = vm_heap_add_root(heap, (struct vm_cell **)&element);
	if (status != 0)
		return status;
	status = window->host.focus(window->host.context, element, BIND_FOCUS_LEAVE);
	vm_heap_remove_root(heap, (struct vm_cell **)&element);

	/* Reports a failure of the listeners' run. */
	if (status != 0)
		return status;

	/* Succeeded: the focus has left. */
	return 0;
}

/*
 * Has the top-level window of a frame's element that is about to leave its
 * document forget the steps the frame made in the session history, through its
 * joint hook as (11, element).  An exception the prelude throws is its own.
 */
static int
frame_history_forget(
	struct dom_element *element)
{
	struct bind_window *owner;
	struct bind_window *top;
	vm_value arguments[2];
	vm_value returned;
	size_t mark;
	int status;

	/* Only a history longer than the document's one entry holds steps of frames. */
	owner = element->node.document->view;
	if (owner == NULL || owner->detached)
		return 0;
	top = owner;
	if (owner->frame != NULL) {
		status = bind_prelude_joint_top(owner->realm, owner, &top);
		if (status != 0)
			return status;
	}
	if (top == NULL || top->detached || top->remote_framed || top->joint_hook == NULL || bind_window_history_own(top) < 2U)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(top->realm->heap);
	arguments[0] = vm_value_int32(11);
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(top->realm->heap, arguments, 2U);
	vm_pin_local(top->realm->heap, &returned);

	/* The hook drops them. */
	status = bind_wrap(owner, &element->node, &arguments[1]);
	if (status == 0)
		status = vm_call(top->realm, vm_value_cell(top->joint_hook), VM_VALUE_UNDEFINED, arguments, 2, &returned);
	if (status == VM_THROWN) {
		top->realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	return vm_pin_return(top->realm->heap, mark, status);
}

/*
 * Fires pagehide, visibilitychange (hidden) and unload at the windows of the
 * frames in a subtree that is about to leave its document (the root itself
 * counts when with_root is set), each window before its own frames', then
 * retires them.  Nothing runs while the windows are collected.  First a focused
 * element in the subtree hears that it is left (change, blur and focusout).
 */
int
bind_frames_unload(
	struct dom_node *root,
	int with_root)
{
	struct bind_window **list;
	struct vm_cell **slots;
	struct vm_heap *heap;
	struct dom_node *walk;
	struct dom_node *child;
	struct dom_node *next;
	size_t count;
	size_t capacity;
	size_t index;
	size_t registered;
	int canceled;
	int status;

	/* The focus leaves before the subtree does, while the element is still in its document. */
	status = frame_focus_leaves(root, with_root);
	if (status != 0)
		return status;

	/* The steps of the frames of other agents leave the page's history (a whole document that is left keeps its own). */
	for (walk = with_root ? root : root->first_child; walk != NULL && root->type != DOM_DOCUMENT; walk = dom_shadow_following(walk, root)) {
		if (walk->type != DOM_ELEMENT || ((struct dom_element *)walk)->frame_remote == NULL)
			continue;
		status = frame_history_forget((struct dom_element *)walk);
		if (status != 0)
			return status;
	}

	/* The windows of the frames, parents before children. */
	list = NULL;
	count = 0;
	capacity = 0;
	status = frame_unload_gather(root, with_root, &list, &count, &capacity, 0);
	if (status != 0 || count == 0) {
		free(list);
		return status;
	}

	/* The windows stay alive over the listeners' collections, so they get stable root slots. */
	slots = calloc(count, sizeof(*slots));
	if (slots == NULL) {
		free(list);
		return ENOMEM;
	}
	heap = root->document->heap;
	registered = 0;
	for (index = 0; index < count && status == 0; index++) {
		slots[index] = &list[index]->realm->cell;
		status = vm_heap_add_root(heap, &slots[index]);
		if (status == 0)
			registered++;
	}

	/* Each window that is still there hears that its document is left. */
	for (index = 0; index < count && status == 0; index++) {
		/* A listener has already retired it, or is unloading it. */
		if (list[index]->detached || list[index]->unloading)
			continue;

		/* What its frame did is no step to go back over any more. */
		if (root->type != DOM_DOCUMENT && list[index]->frame != NULL) {
			status = frame_history_forget(list[index]->frame);
			if (status != 0)
				break;
		}

		/* The mark keeps the same window from hearing it twice.  Its frame goes, which is no step of the page's history. */
		bind_window_set_unloading(list[index]);
		list[index]->going = 1;

		/* The element leaving the page (not the page being left) ends its navigations under way. */
		if (root->type != DOM_DOCUMENT)
			list[index]->removed = 1;
		status = bind_fire_page_transition(list[index], "pagehide", 0);
		if (status == 0)
			status = bind_window_set_hidden(list[index], 1);
		if (status == 0)
			status = bind_fire_event(list[index], NULL, "unload", BIND_EVENT_DOCUMENT, &canceled);
	}

	/* The windows that heard it go, whatever the operation does next. */
	if (status == 0) {
		if (with_root) {
			frame_remove_subtree(root, 0);
		} else {
			child = root->first_child;
			while (child != NULL) {
				next = child->next;
				frame_remove_subtree(child, 0);
				child = next;
			}
		}
	}

	/* The root slots go in the reverse order. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &slots[registered]);
	}
	free(slots);
	free(list);

	/* Succeeded or failed as the listeners left it. */
	return status;
}

/* Unloads the documents of the frames below a window's document, each before its own frames', then retires them. */
int
bind_window_unload_frames(
	struct bind_window *window)
{
	/* A window already retired has no frames left to unload. */
	if (window == NULL || window->detached)
		return 0;

	/* The frames below its document, not the document itself. */
	return bind_frames_unload(&window->document->node, 0);
}

/* What frame_windows_apply does at each window of the frames. */
#define FRAME_APPLY_HIDE	0
#define FRAME_APPLY_SHOW	1
#define FRAME_APPLY_HIDDEN	2
#define FRAME_APPLY_VISIBLE	3
#define FRAME_APPLY_BACKGROUND	4
#define FRAME_APPLY_FOREGROUND	5

/*
 * Fires pageshow (show) or pagehide, persisted as asked, at the windows of
 * the frames below a window's document, each before its own frames', as
 * its page is shown again from or put in the pages kept for the history:
 * a pagehide at a document whose page is showing, a pageshow at a loaded
 * one whose page is not; each followed by the microtasks its listeners
 * queued.  Stops at the first error.
 */
int
bind_window_frames_page_transition(
	struct bind_window *window,
	int show,
	int persisted)
{
	return frame_windows_apply(window, show ? FRAME_APPLY_SHOW : FRAME_APPLY_HIDE, persisted);
}

/*
 * Sets the visibility state of the documents of the frames below a
 * window's document, each before its own frames', firing visibilitychange
 * at those that change, each followed by its microtasks.  Stops at the
 * first error.
 */
int
bind_window_frames_set_hidden(
	struct bind_window *window,
	int hidden)
{
	return frame_windows_apply(window, hidden ? FRAME_APPLY_HIDDEN : FRAME_APPLY_VISIBLE, 0);
}

/*
 * Records at the documents of the frames below a window's document, each
 * before its own frames', that their view is not seen (background nonzero)
 * or is seen again, firing visibilitychange at those whose state changes,
 * each followed by its microtasks.  An error at one does not stop the
 * others; the first is reported.
 */
int
bind_window_frames_set_background(
	struct bind_window *window,
	int background)
{
	return frame_windows_apply(window, background ? FRAME_APPLY_BACKGROUND : FRAME_APPLY_FOREGROUND, 0);
}

/*
 * Writes at a window and at the windows of the frames below its document
 * that their view is not seen (background nonzero) or is seen again,
 * without an event: what runs, and when, goes by this from now on, whatever
 * becomes of the listeners told afterwards.  It cannot fail.
 */
void
bind_window_mark_background(
	struct bind_window *window,
	int background)
{
	frame_mark_background(window, background != 0, 0U);
}

/* Does what is asked (FRAME_APPLY_*) at the windows of the frames below a window's document, parents before children. */
static int
frame_windows_apply(
	struct bind_window *window,
	int what,
	int persisted)
{
	struct bind_window **list;
	struct bind_window *each;
	struct vm_cell **slots;
	struct vm_heap *heap;
	size_t count;
	size_t capacity;
	size_t index;
	size_t registered;
	int visibility;
	int first;
	int error;
	int status;

	/* A window already retired has no frames. */
	if (window == NULL || window->detached)
		return 0;

	/* The windows of the frames, parents before children. */
	list = NULL;
	count = 0;
	capacity = 0;
	status = frame_unload_gather(&window->document->node, 0, &list, &count, &capacity, 0);
	if (status != 0 || count == 0) {
		free(list);
		return status;
	}

	/* The windows stay alive over the listeners' collections. */
	slots = calloc(count, sizeof(*slots));
	if (slots == NULL) {
		free(list);
		return ENOMEM;
	}
	heap = window->document->heap;
	registered = 0;
	for (index = 0; index < count && status == 0; index++) {
		slots[index] = &list[index]->realm->cell;
		status = vm_heap_add_root(heap, &slots[index]);
		if (status == 0)
			registered++;
	}

	/* Each window that is still there: whether its view is seen is told to all of them, whatever one's listeners did. */
	visibility = what == FRAME_APPLY_BACKGROUND || what == FRAME_APPLY_FOREGROUND;
	first = 0;
	for (index = 0; index < count && status == 0; index++) {
		each = list[index];
		if (each->detached || each->unloading)
			continue;
		if (what == FRAME_APPLY_HIDE) {
			if (!each->showing)
				continue;
			each->showing = 0;
			if (!persisted)
				each->going = 1;
			status = bind_fire_page_transition(each, "pagehide", persisted);
		} else if (what == FRAME_APPLY_SHOW) {
			if (each->showing || !each->load_ended)
				continue;
			each->showing = 1;
			status = bind_fire_page_transition(each, "pageshow", persisted);
			if (persisted) {
				bind_window_reveal_arm(each);
				bind_window_reveal_show(each);
			}
		} else if (visibility) {
			status = bind_window_set_background(each, what == FRAME_APPLY_BACKGROUND);
		} else {
			status = bind_window_set_hidden(each, what == FRAME_APPLY_HIDDEN);
		}

		/* The microtasks follow, after a failed event too where every window is told. */
		if (status == 0 || visibility) {
			error = bind_checkpoint(each);
			if (status == 0)
				status = error;
		}

		/* Kept, and the next window is told all the same. */
		if (visibility && status != 0) {
			if (first == 0)
				first = status;
			status = 0;
		}
	}
	if (status == 0)
		status = first;

	/* The root slots go in the reverse order. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &slots[registered]);
	}
	free(slots);
	free(list);
	return status;
}

/*
 * Asks the windows of the frames below a window's document, parents before children, one after another until one
 * answers (anything but ENOENT); each stays alive over the others' calls.  Reports that answer, ENOENT when none
 * answers (or there is none), or ENOMEM.
 */
int
bind_frames_ask(
	struct bind_window *window,
	int (*ask)(struct bind_window *each, void *argument),
	void *argument)
{
	struct bind_window **list;
	struct vm_cell **slots;
	struct vm_heap *heap;
	size_t count;
	size_t capacity;
	size_t index;
	size_t registered;
	int status;
	int answer;

	/* A window already retired has no frames. */
	if (window == NULL || window->detached)
		return ENOENT;

	/* The windows of the frames, parents before children. */
	list = NULL;
	count = 0;
	capacity = 0;
	status = frame_unload_gather(&window->document->node, 0, &list, &count, &capacity, 0);
	if (status != 0 || count == 0) {
		free(list);
		return status != 0 ? status : ENOENT;
	}

	/* The windows stay alive over the calls. */
	slots = calloc(count, sizeof(*slots));
	if (slots == NULL) {
		free(list);
		return ENOMEM;
	}
	heap = window->document->heap;
	registered = 0;
	for (index = 0; index < count && status == 0; index++) {
		slots[index] = &list[index]->realm->cell;
		status = vm_heap_add_root(heap, &slots[index]);
		if (status == 0)
			registered++;
	}

	/* Each window that is still there, until one answers. */
	answer = status != 0 ? status : ENOENT;
	for (index = 0; index < count && status == 0; index++) {
		if (list[index]->detached)
			continue;
		answer = ask(list[index], argument);
		if (answer != ENOENT)
			break;
	}

	/* The root slots go in the reverse order. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &slots[registered]);
	}
	free(slots);
	free(list);
	return answer;
}

/* Writes the background flag at a window and at the windows of the frames below its document, as deep as they go. */
static void
frame_mark_background(
	struct bind_window *window,
	int background,
	unsigned depth)
{
	struct bind_window *child;
	struct dom_node *root;
	struct dom_node *walk;

	/* A window that is gone shows nothing. */
	if (window == NULL || window->detached)
		return;
	window->background = background;

	/* Nested documents go only so deep. */
	if (depth > FRAME_MAX_DEPTH)
		return;

	/* The frames, in the order the events reach them. */
	root = &window->document->node;
	walk = root->first_child;
	while (walk != NULL) {
		child = bind_frame_child(walk);
		if (child != NULL)
			frame_mark_background(child, background, depth + 1U);
		walk = dom_shadow_following(walk, root);
	}
}

/* Adds the windows of the frames in a subtree (the root itself or not), each before its own frames', to a list. */
static int
frame_unload_gather(
	struct dom_node *root,
	int with_root,
	struct bind_window ***list,
	size_t *count,
	size_t *capacity,
	unsigned depth)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct bind_window *window;
	struct bind_window **grown;
	size_t size;
	int status;

	/* Nested documents go only so deep. */
	if (depth > FRAME_MAX_DEPTH)
		return 0;

	/* The subtree in shadow-including tree order (the root's own shadow tree only with the root). */
	walk = with_root ? root : root->first_child;
	while (walk != NULL) {
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;
			window = NULL;
			if (element->child_context != NULL)
				window = ((struct vm_realm *)element->child_context)->host;

			/* A window that is already retired or unloading is not unloaded again. */
			if (window != NULL && !window->detached && !window->unloading) {
				if (*count == *capacity) {
					size = *capacity == 0 ? 4 : *capacity * 2;
					grown = realloc(*list, size * sizeof(**list));
					if (grown == NULL)
						return ENOMEM;
					*list = grown;
					*capacity = size;
				}
				(*list)[(*count)++] = window;

				/* Its own frames come after it. */
				status = frame_unload_gather(&window->document->node, 0, list, count, capacity, depth + 1);
				if (status != 0)
					return status;
			}
		}
		walk = dom_shadow_following(walk, root);
	}

	/* Succeeded: every window found is in the list. */
	return 0;
}

/* Removes browsing-context ownership before DOM unlinks the removed subtree. */
static void
frame_removed(
	struct dom_document *document,
	struct dom_node *node)
{
	struct bind_window *owner;
	int connected;

	/* Whether the node goes out of the document, rather than out of a parent that was never in it. */
	connected = dom_is_connected(node);

	/* Every iframe below a removed ancestor loses its connected context. */
	frame_remove_subtree(node, connected);

	/* Notifies the host so focus and composition state clear before DOM unlinks the subtree. */
	owner = document != NULL ? document->view : NULL;
	if (connected && owner != NULL && owner->host.node_removed != NULL)
		owner->host.node_removed(owner->host.context, node);

	/* Succeeded: DOM may now unlink without retaining active child contexts. */
	return;
}

/*
 * Walks DOM iteratively and recursively retires only bounded child contexts.
 * connected tells that the subtree goes out of its document: its media
 * elements are marked, for the page to pause them, and its text controls'
 * edits can no longer be undone.
 */
static void
frame_remove_subtree(
	struct dom_node *root,
	int connected)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct bind_window *owner;

	/* The root itself may be the iframe whose connection is disappearing. */
	walk = root;
	while (walk != NULL) {
		/* Ordinary nodes have no browsing context to retire. */
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;

			/* A media element remembers that it left, until its media is looked at. */
			if (connected && element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_VIDEO || element->tag == DOM_TAG_AUDIO))
				element->media_left = 1;

			/* The edits of a text control that left are not undone in it, should it come back (as in Chromium). */
			if (connected && element->control != NULL)
				element->control->text_serial++;

			/* Removal invalidates pending work even if this element is reinserted before completion. */
			element->child_epoch++;
			element->child_load_seen = 0;
			element->child_source = NULL;
			element->child_attribute = NULL;
			element->child_set = 0;
			element->object_data = NULL;
			element->frame_refused = 0;
			frame_forget(element);
			bind_frame_leave(element);

			/* Its thread ends first (the embedder's), then its context. */
			owner = element->node.document->view;
			if ((element->frame_thread != NULL || element->frame_remote != NULL) && owner != NULL && owner->host.frame_detach != NULL)
				owner->host.frame_detach(owner->host.context, element);

			/* The page forgets the painted frame it kept for the element (its address may be used again). */
			if (owner != NULL && owner->host.frame_removed != NULL && dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IFRAME))
				owner->host.frame_removed(owner->host.context, element);

			frame_drop_context(element);
		}

		/* Context retirement never changes the enclosing DOM traversal links. */
		walk = dom_shadow_following(walk, root);
	}

	/* Succeeded: every connected child edge in this subtree was retired. */
	return;
}

/* Forgets what names the browsing context of an element and what waits to navigate it. */
static void
frame_forget(
	struct dom_element *element)
{
	/* A navigation asked of it, its history, and the windows, proxies and names its scripts were given. */
	element->child_navigation = NULL;
	element->child_unload_asked = 0;
	free(element->child_post);
	element->child_post = NULL;
	bind_session_reset(element);
	element->frame_listeners = NULL;
	element->frame_listeners_origin = NULL;
	element->frame_proxy = NULL;
	element->frame_window = NULL;
	element->frame_name = NULL;
	element->frame_named = 0;
	free(element->frame_blank);
	element->frame_blank = NULL;
	free(element->frame_source);
	element->frame_source = NULL;
}

/* Detaches the window an element's context shows, if it has one. */
static void
frame_drop_context(
	struct dom_element *element)
{
	struct vm_realm *realm;
	struct bind_window *window;
	struct bind_window *owner;

	/* A context shown again is a new one: no window names it by the old number, and it comes after the others. */
	element->frame_number = 0;
	element->frame_order = 0;

	/* Only published child contexts participate in synchronous retirement. */
	if (element->child_context == NULL)
		return;

	/* Clears connection ownership before descending into nested contexts. */
	realm = (struct vm_realm *)element->child_context;
	window = realm->host;
	element->child_context = NULL;

	/* The size its SVG document told goes with the document. */
	if (element->child_shape != NULL)
		memset(element->child_shape, 0, sizeof(*element->child_shape));
	if (window == NULL)
		return;

	/* A complete child host loses its connected element before detaching. */
	window->frame = NULL;
	owner = element->node.document->view;
	if (owner != NULL)
		window->realm->job_target = owner->realm;
	bind_window_detach(window);
}

/*
 * Ends the browsing context of an element that shows no document any more.
 */
void
bind_frame_discard(
	struct bind_window *parent,
	struct dom_element *element)
{
	/* A window of no parent left is not discarded here: it went with the parent's. */
	if (parent == NULL || parent->detached)
		return;
	frame_forget(element);
	frame_drop_context(element);
}

/* Reflects iframe src against its actual Document base. */
static int
frame_src_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Brand before reading the native source attribute. */
	error = bind_reflect_url_get(realm, receiver, DOM_TAG_IFRAME, "src", result);
	if (error != 0)
		return error;

	/* Succeeded: src is the real reflected URL. */
	return 0;
}

/* Reflects iframe src after one WebIDL scalar conversion. */
static int
frame_src_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	/* Brand before any potentially reentrant argument conversion. */
	error = bind_reflect_url_set(realm, receiver, DOM_TAG_IFRAME, "src", args, count, result);
	if (error != 0)
		return error;

	/* Succeeded: native src controls subsequent resource tasks. */
	return 0;
}

/* Reports the iframe's srcdoc attribute, or the empty string (srcdoc). */
static int
frame_srcdoc_get(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The string reflection of the attribute. */
	error = bind_reflection_get(realm, receiver, DOM_TAG_IFRAME, "srcdoc", result);
	if (error != 0)
		return error;

	/* Succeeded: the attribute is reported. */
	return 0;
}

/* Sets the iframe's srcdoc attribute, which a document that requires trusted values judges first. */
static int
frame_srcdoc_set(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	vm_value given;
	size_t mark;
	int is_iframe;
	int error;

	*result = VM_VALUE_UNDEFINED;

	/* A receiver that is no iframe gets the reflection's own exception. */
	node = bind_node_of(receiver);
	is_iframe = dom_element_is(node, DOM_NS_HTML, DOM_TAG_IFRAME);
	if (!is_iframe) {
		error = bind_reflection_set(realm, receiver, DOM_TAG_IFRAME, "srcdoc", args, count);
		return error;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &receiver);
	vm_pin_local(realm->heap, &given);

	/* The value given is judged by the rules of the element's window; script may run. */
	given = js_argument(args, count, 0);
	error = bind_trusted_property(realm, (struct dom_element *)node, DOM_TAG_IFRAME, "srcdoc", &given);

	/* The string reflection writes it. */
	if (error == 0)
		error = bind_reflection_set(realm, receiver, DOM_TAG_IFRAME, "srcdoc", &given, 1U);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the attribute is set. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports only a current SVG MIME resource loaded by this iframe. */
static int
frame_svg_document(
	struct vm_realm *realm,
	vm_value receiver,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int error;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The interface brand and actual content kind are checked independently. */
	error = frame_loaded_document(realm, receiver, DOM_TAG_IFRAME, 1, result);
	if (error != 0)
		return error;

	/* Succeeded: the loaded SVG owner or null is available. */
	return 0;
}

/* Finds an existing current native owner without constructing a replacement. */
static int
frame_loaded_document(
	struct vm_realm *realm,
	vm_value receiver,
	int tag,
	int svg,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct vm_realm *child;
	struct bind_window *parent;
	struct bind_window *window;
	int connected;
	int error;

	/* Borrowing an accessor cannot forge an iframe or object interface. */
	*result = VM_VALUE_NULL;
	error = bind_this_node(realm, receiver, &node);
	if (error != 0)
		return error;
	if (node->type != DOM_ELEMENT) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Use actual namespace and tag, independent of public prototype mutation. */
	element = (struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != tag) {
		error = bind_throw_illegal(realm);
		return error;
	}

	/* Inactive Documents and disconnected nodes expose no active child. */
	parent = node->document->view;
	if (parent == NULL || parent->detached)
		return 0;
	connected = dom_is_connected(node);
	if (!connected)
		return 0;
	if (element->child_context == NULL)
		return 0;

	/* SVG availability follows the selected actual response MIME processing kind. */
	child = (struct vm_realm *)element->child_context;
	window = child->host;
	if (window == NULL || window->detached)
		return 0;
	if (svg && window->document->content != DOM_CONTENT_SVG)
		return 0;

	/* A Document of another origin stays out of reach. */
	if (!bind_window_reachable(parent, window))
		return 0;
	error = bind_wrap(window, &window->document->node, result);
	if (error != 0)
		return error;

	/* Succeeded: cached wrapping preserves actual owner identity. */
	return 0;
}

/*
 * Writes the origin a window's requests are made from when it is not the page's own, and sets *given: "null" for a
 * document of an opaque origin, or a document's web origin.  *given is 0 for the page's own window (its page says it),
 * and for a document of the file profile (the page's too).
 */
int
bind_window_request_origin(
	struct bind_window *window,
	struct wb_buffer *origin,
	int *given)
{
	/* The page's own window, and a document of the file profile, are left to the page; an opaque one is "null". */
	*given = 0;
	if (window->origin.kind == BIND_ORIGIN_FILE)
		return 0;
	if (!window->owned && window->origin.kind != BIND_ORIGIN_OPAQUE)
		return 0;
	*given = 1;
	return wb_buffer_append_string(origin, window->origin.text);
}

/*
 * Counts the frames of one top-level page and every document embedded in it, so that one page cannot make
 * more than a fixed number.  One instance is shared by the page and its embedded documents; each frame
 * element that was admitted and each holder of the tally keeps it alive until the last one lets go.
 * full_at is one more than the heap's count of old collections when a frame was last refused for want of
 * room (0: never), read and written atomically (the page's agents share the tally): the heap collects for a
 * frame again only after it completed an old collection on its own since.
 */
struct bind_frame_tally {
	size_t count;
	size_t limit;
	size_t full_at;
	unsigned refs;
};

/*
 * Creates a tally with no frames counted and one reference held by the caller.
 * The limit depends on the width of a pointer.  Returns ENOMEM if it cannot be allocated.
 */
int
bind_frame_tally_create(
	struct bind_frame_tally **tally)
{
	struct bind_frame_tally *made;

	*tally = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->limit = FRAME_TALLY_MAX_64;
	if (sizeof(void *) < 8U)
		made->limit = FRAME_TALLY_MAX_32;
	made->refs = 1U;
	*tally = made;
	return 0;
}

/*
 * Takes one more reference on a tally.
 * The tally must not be NULL.
 */
void
bind_frame_tally_retain(
	struct bind_frame_tally *tally)
{
	(void)portable_atomic_add_fetch(&tally->refs, 1U, PORTABLE_ACQ_REL);
}

/*
 * Drops one reference on a tally and frees it when the last one is gone.
 * A NULL tally is ignored.
 */
void
bind_frame_tally_release(
	struct bind_frame_tally *tally)
{
	if (tally == NULL)
		return;
	if (portable_atomic_sub_fetch(&tally->refs, 1U, PORTABLE_ACQ_REL) == 0U)
		free(tally);
}

/*
 * Reports how many frame elements the tally counts now (none: the page holds no frame with a context).
 * The tally must not be NULL.
 */
size_t
bind_frame_tally_count(
	struct bind_frame_tally *tally)
{
	return portable_atomic_load(&tally->count, PORTABLE_RELAXED);
}

/*
 * Counts a frame element in its parent's tally, unless it is counted already or the parent has no tally.
 * Returns EAGAIN, and reports it in the console, when the page already has as many frames as it may, or
 * its heap has no room left for one more context; the element is then marked refused and stays refused.
 */
int
bind_frame_admit(
	struct bind_window *parent,
	struct dom_element *element)
{
	struct bind_frame_tally *tally;
	struct vm_heap_stats stats;
	size_t room;
	size_t count;

	if (element->frame_refused)
		return EAGAIN;
	tally = parent->host.frame_tally;
	if (element->frame_tally != NULL || tally == NULL)
		return 0;
	count = portable_atomic_add_fetch(&tally->count, 1U, PORTABLE_ACQ_REL);
	if (count > tally->limit) {
		(void)portable_atomic_sub_fetch(&tally->count, 1U, PORTABLE_ACQ_REL);
		element->frame_refused = 1;
		bind_console(parent, BIND_CONSOLE_ERROR, "A frame got no browsing context: the page has as many frames as it may");
		return EAGAIN;
	}

	/* A context whose making would run the page's heap out gets none (it collects once per run of refusals). */
	room = FRAME_HEAP_ROOM_64;
	if (sizeof(void *) < 8U)
		room = FRAME_HEAP_ROOM_32;
	vm_heap_stats(parent->realm->heap, &stats);
	if (!vm_heap_has_room(parent->realm->heap, room, portable_atomic_load(&tally->full_at, PORTABLE_RELAXED) != stats.old_collections + 1U)) {
		vm_heap_stats(parent->realm->heap, &stats);
		portable_atomic_store(&tally->full_at, stats.old_collections + 1U, PORTABLE_RELAXED);
		(void)portable_atomic_sub_fetch(&tally->count, 1U, PORTABLE_ACQ_REL);
		element->frame_refused = 1;
		bind_console(parent, BIND_CONSOLE_ERROR, "A frame got no browsing context: the page has no memory left for one");
		return EAGAIN;
	}
	bind_frame_tally_retain(tally);
	element->frame_tally = tally;
	return 0;
}

/*
 * Removes a frame element from the tally it was counted in and drops the reference it held.
 * An element that was never admitted is left alone.
 */
void
bind_frame_leave(
	struct dom_element *element)
{
	struct bind_frame_tally *tally;

	tally = element->frame_tally;
	if (tally == NULL)
		return;
	element->frame_tally = NULL;
	(void)portable_atomic_sub_fetch(&tally->count, 1U, PORTABLE_ACQ_REL);
	bind_frame_tally_release(tally);
}
