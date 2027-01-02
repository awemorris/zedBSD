/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Same-origin child responses become native tasks, never script inside loader callbacks.
 *
 * A parsed document's load goes in steps (enum frame_step): its parse, which stops at a script that waits and goes
 * on once that came (a stream a script opened meanwhile is waited for until its close); its deferred scripts and
 * modules, each as it comes, and its DOMContentLoaded; then its load, once its sheets, images, scripts and frames
 * are in.  Nothing waits on the page's thread.
 */

#include "page/find.h"
#include "page/page.h"
#include "base/encoding.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "bind/internal.h"
#include "bind/webauthn-core.h"
#include "html/encoding.h"
#include "net/net.h"
#include "xml/dom.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* A longer URL of an embedding document is not handed to a frame of another agent. */
#define FRAME_ANCESTOR_URL_MAX	65536U

/* What a frame's size under its zoom may fall short of the whole pixels of its box by (the box's size was divided by the zoom). */
#define FRAME_PIXEL_SLACK	1e-6

/* Maximum number of queued javascript: tasks allowed for one iframe element at a time. */
#define FRAME_SCRIPT_MAX	64U

/* Maximum UTF-8 byte length of a document produced by a javascript: URL string result. */
#define FRAME_MADE_BODY_MAX	((size_t)64U * 1024U * 1024U)

/* What an iframe's source says of a blank document (frame_source_blank). */
enum frame_blank {
	/* It names another document, or none. */
	FRAME_BLANK_NOT,
	/* It names a blank document, which is loaded. */
	FRAME_BLANK_WHOLE,
	/* It names about:blank with a fragment alone: a place in the blank document the frame shows, or else a blank document. */
	FRAME_BLANK_FRAGMENT
};

/* How far a frame's load is once its document is parsed (frame_load_end). */
enum frame_step {
	/* Not there yet, or over. */
	FRAME_STEP_NONE,
	/* Its parser waits for a script, or a stream replaced it, or it is parsed and nothing after ran yet. */
	FRAME_STEP_PARSE,
	/* Its deferred scripts and parser modules, and then its DOMContentLoaded, are left. */
	FRAME_STEP_END,
	/* Only its load is left, which waits for what it names. */
	FRAME_STEP_LOAD
};

/* One pending response owns a stable precise root and copied metadata until its task ends. */
struct frame_load {
	struct page *page;
	struct dom_element *element;
	struct net_request *request;
	struct net_response response;
	/* When the loader's steps of the response happened, for the document's navigation entry. */
	struct net_timing timing;
	uint64_t epoch;
	int ready;
	int error;
	int blank;
	int srcdoc;
	/* The source is a javascript: URL, which runs in the frame and fetches nothing. */
	int script;
	/* Nothing is loaded into an object or embed: its document is only left. */
	int nothing;
	/* The URL does not parse: nothing is fetched. */
	int malformed;
	/* Whether the response was a picture that cannot be shown: an embed hears error of it too. */
	int picture_failed;
	/* Whether nothing is to be shown, by the response's type, as it is an attachment, or as the URL was refused before it was fetched: an embed hears nothing of it. */
	int unshown;
	/* The child document shown when a javascript: task was queued (rooted when asked_rooted is set; NULL for none). */
	struct dom_document *asked_document;
	int asked_rooted;
	/* The document body came from a javascript: URL string result (replaces the history entry and keeps child sandbox/CSP/origin). */
	int made;
	unsigned made_sandbox;
	/* What a made document takes from the one it replaces: what document.referrer reads (allocated; NULL: none). */
	char *made_referrer;
	/* The URL of a blank load's document (NULL: not one, or the document keeps the URL it has). */
	char *blank_url;
	/* A blank load a window navigated to: that window's origin, which the document takes (initiated). */
	struct bind_origin initiator;
	int initiated;
	/* The response was refused for a frame (a header forbids it), and an empty document stands in its place. */
	int blocked;

	/* The sandboxing flags its response's headers set (BIND_SANDBOX_*). */
	unsigned response_sandbox;
	/* The URL the request asked for (empty for a blank or srcdoc document), to tell a redirect's end from it. */
	struct wb_buffer requested;
	/* The URL of the redirect that the request's rules refused (empty when none did): it was not followed. */
	struct wb_buffer stopped;
	/* The form-action rules of the navigation this load carries out (NULL: none), which tell the sending window. */
	char *rules;
	/* The origins of the documents that embed the frame, nearest first, each ended by LF (found when the response came). */
	struct wb_buffer ancestor_origins;
	/* The load completed the initial about:blank document in place (no pageshow, as in other browsers). */
	int in_place;
	/* What is left of a parsed document's load; the stream opens its end saw, and whether it fired DOMContentLoaded. */
	enum frame_step step;
	unsigned opens;
	int told;
	/* The load of a document a script wrote into the frame and closed: nothing is fetched, only its events fire. */
	int stream;
	/* The URL of the document its request was sent from (allocated; NULL: none) and the referrer policy it was sent under, which document.referrer reads. */
	char *referrer;
	int referrer_policy;
	/* A form's POST brought the response. */
	int posted;
	/* What followed ":~:" in the response's URL, which the document's URL is without (allocated; NULL: none). */
	char *text_directive;
	/* How the document is reached, for its navigation entry ("navigate", "reload" or "back_forward"). */
	const char *navigation_type;
	/* The policies a data:, blob: or navigated blank document takes from the document that started its load (bind_csp_carry's lines; NULL: it takes none here). */
	char *inherited;
	/* How many of the embedding document's policies judge the load: those it had when the source was given. */
	size_t policies;
	/* The load whose activation this load's runs inside, while it is in page->frame_activating. */
	struct frame_load *outer;
	/* The address of a fragment of the document shown, which is gone to in place (NULL: a load). */
	char *fragment_url;
	/* Whether the asker replaces the entry, and whether the address is the element's attribute. */
	int fragment_replace;
	int fragment_attribute;
};

/*
 * What the painting of a frame's document is made of: the document and its generation (any change of its tree, of
 * an element's state or scroll, or of its own scroll grows it), its frames' generations, the sheets the page has, the
 * size and zoom the frame is painted at and the viewport its window has, its document's images, the page's faces,
 * visited links and focus, and the frame's view transition.  It is compared whole (frame_paint_key_read zeroes it first).
 */
struct frame_paint_key {
	const struct dom_document *document;
	uint64_t frames;
	uint32_t generation;
	uint32_t sheets;
	uint32_t images;
	uint32_t images_whole;
	uint32_t fonts;
	uint32_t fonts_hidden;
	uint32_t visits;
	uint32_t focus;
	unsigned transition;
	unsigned sandbox;
	int window_focused;
	int dark;
	int fullscreen;
	int viewport_width;
	int viewport_height;
	int screen_width;
	int screen_height;
	layout_unit width;
	layout_unit height;
	float zoom;
	double device_scale;
	double scroll_x;
	double scroll_y;
};

/*
 * The painted frame of an iframe the page keeps (the last one made), for a frame whose painting is held and for a
 * painting of the page while nothing the frame was painted of moved (key).  The page's
 * cache holds each entry by pointer: an entry stays where it is while the cache grows (a tree being built and a
 * caller on the stack point into it), and goes only when page_frames_prune or page_frames_release frees it.
 */
struct frame_cache_entry {
	const struct dom_element *element;
	struct paint_frame *frame;
	/* The view transition of the frame's document (see page.h's transition), and how many times it changed. */
	struct layout_transition transition;
	int on;
	unsigned generation;
	/*
	 * The document the frame was made of (a root of the page's heap, as the frame's tree keeps no node alive): it keeps
	 * what is taken out of it since the tree was begun (page_frames_settle).  tree is the layout the frame was painted
	 * of, held while frame is.
	 */
	struct dom_document *document;
	struct page_child_tree *tree;
	/* Whether a painting of the page asked for the frame since page_frames_prune last looked. */
	int seen;
	/* Whether a hit test painted the frame again (frame_hit_repaint), and the page's paint_generation then. */
	int repainted;
	uint64_t repainted_at;
	/* The epoch of the context the element showed when the entry was last made current (a document that replaced it makes the entry start again). */
	uint64_t epoch;
	/* What the frame kept was painted of, when a painting of the page made it (painting it again gives the same list while it stays). */
	struct frame_paint_key key;
	int keyed;
	/* Whether the cached frame's display list contained contentful items of its own document. */
	int has_content;
};

/* An iframe element of the page's own document, and how deep it is in it (the depth the walk of the generations counts from). */
struct frame_element {
	const struct dom_element *element;
	int depth;
};

/*
 * What an <object> or <embed> keeps of the size of the SVG document it shows:
 * the picture it tells of, which is first because the element points at it, and
 * the document and generation it was measured at.
 */
struct frame_shape {
	struct img_bitmap picture;
	const struct dom_document *document;
	uint32_t generation;
};

/* The entry at a place of the page's frame cache. */
static struct frame_cache_entry *
frame_cache_at(
	const struct page *page,
	size_t index)
{
	return *(struct frame_cache_entry **)wb_vector_at(&page->frame_cache, index);
}

static void frame_cache_drop(struct frame_cache_entry *entry);
static struct layout_tree *frame_cache_tree(const struct page *page, const struct frame_cache_entry *entry, const struct dom_element *element);
static void frame_collect_hidden_frame(struct page *page, const struct paint_frame *frame, int depth, int *still_hidden);
static void frame_check_slot_pixels(struct page *page, const struct paint_list *list, const struct paint_frame_slot *slots, size_t slot_count, size_t base_offset, int64_t origin_x, int64_t origin_y, int depth, int *still_unrecorded);
static void frame_scroll_note(struct page *page, struct dom_node *node);
static void frame_scroll_settle(struct page *page, const struct layout_tree *tree);
static struct bind_style_context *frame_highlight_styles(struct page *page, struct bind_window *window, float zoom, struct css_engine **engine);
static uint64_t frame_document_sum(struct dom_document *document, int depth, size_t *iframes);
static void frame_load_release(struct frame_load *load);
static void frame_load_done(void *context, struct net_request *request);
static int frame_load_drain(struct page *page, int error);
static int frame_load_scan(struct page *page, struct bind_window *window, struct wb_vector *asked);
static int frame_load_due(struct dom_element *element, struct vm_string **source, struct vm_string **target, int *same);
static int frame_load_begin(struct page *page, struct dom_element *element, struct vm_string *source, int same);
static void frame_load_leaving(struct page *page, struct bind_window *window, const char *url);
static int frame_load_stream_queue(struct page *page, struct dom_element *element, struct bind_window *window);
static int frame_load_stream(struct frame_load *load);
static struct bind_window *frame_blank_first(struct dom_element *element);
static int frame_load_asks(struct dom_element *element, struct vm_string *target);
static int frame_load_ask_unload(struct page *page, struct wb_vector *asked);
static int frame_unload_collect(struct wb_vector *windows, struct wb_vector *remotes, struct bind_window *window, int with_root);
static int frame_unload_fire(struct page *page, struct wb_vector *windows, struct wb_vector *remotes, int nested);
static int frame_load_start(struct page *page, struct dom_element *element, struct vm_string *source, const struct bind_origin *initiator);
static int frame_load_note_policies(struct frame_load *load, const char *location, const struct bind_origin *initiator, const struct bind_container *source);
static int frame_load_send(struct page *page, struct dom_element *element, struct vm_string *source, const struct bind_origin *initiator, const struct bind_container *maker, const struct bind_post *post);
static int frame_load_blob(struct frame_load *load, const char *location, const struct bind_origin *initiator);
static struct bind_window *frame_load_blob_reader(struct dom_element *element, const struct bind_origin *initiator);
static int frame_load_blank(const struct vm_string *source);
static int frame_load_queue(struct page *page, struct dom_element *element, struct frame_load **made);
static int frame_load_target_url(struct dom_element *element, struct vm_string *target, struct wb_buffer *location);
static int frame_load_beside(const char *location, const char *now);
static int frame_load_replaces(struct dom_element *element, struct vm_string *source);
static int frame_load_fragment(struct page *page, struct dom_element *element, struct vm_string *target, int attribute, int *taken);
static void frame_load_fragment_ask(struct page *page, struct dom_element *element, const char *url, struct vm_string *target, int attribute, int *taken);
static void frame_load_whole(struct dom_element *element, int attribute);
static int frame_load_fragment_go(struct frame_load *load);
static int frame_load_is_object(const struct dom_element *element);
static int frame_srcdoc_again(struct dom_element *element, const struct bind_origin *initiator);
static int frame_source_blank(struct dom_element *element, struct vm_string *source, int *blank, struct wb_buffer *url);
static int frame_source_script(struct dom_element *element, struct vm_string *source, struct wb_buffer *location, int *script);
static int frame_load_script_matches(const struct frame_load *load);
static int frame_load_javascript(struct frame_load *load, int *shown);
static int frame_load_made(struct page *page, struct dom_element *element, struct bind_window *window, const uint16_t *units, size_t length);
static int frame_load_made_takes(struct frame_load *load, struct bind_window *window);
static int frame_iframe_inserted(struct page *page, struct dom_element *element);
static int frame_iframes_inserted(struct page *page, struct dom_element **list, size_t count);
static int frame_load_allowed(struct dom_document *document, const struct wb_buffer *location, int foreign, int *allowed);
static int frame_load_recursive(struct page *page, struct dom_element *element, const struct wb_buffer *location, int *recursive);
static int frame_window_key(struct bind_window *window, struct wb_buffer *text, struct wb_buffer *key, int *valid);
static int frame_ancestor_urls(struct page *page, struct dom_element *element, struct wb_buffer *out);
static int frame_window_origin(struct bind_window *window, struct wb_buffer *out);
static int frame_ancestor_origins(struct page *page, struct dom_element *element, struct wb_buffer *out);
static int frame_origin_of_site(const struct bind_origin *own, const struct net_url *own_url, const struct bind_origin *origin);
static int frame_line_of_site(const struct bind_origin *own, const struct net_url *own_url, const char *line);
static int frame_top_partition(const char *top, struct wb_buffer *out);
static int frame_load_embedding(struct frame_load *load);
static int frame_load_refuse(struct frame_load *load);
static int frame_load_secure_above(struct page *page, struct dom_element *element, struct wb_buffer *above, const char **secure);
static int frame_load_mixed(struct page *page, struct dom_element *element, const struct wb_buffer *location, int *allowed);
static int frame_load_hop_rules(struct page *page, struct dom_element *element, struct wb_buffer *rules);
static int frame_load_form_refused(struct frame_load *load);
static int frame_load_csp(struct dom_element *element, size_t policies, int document, const char *url, const char *asked, int *allowed);
static int frame_load_url_key(const char *text, size_t length, struct wb_buffer *out, int *valid);
static int frame_load_current(struct frame_load *load);
static void frame_load_drop_handover(struct frame_load *load);
static void frame_load_unshown(const struct frame_load *load, const char *type);
static int frame_load_save(struct frame_load *load);
static int frame_load_object_failed(struct frame_load *load);
static int frame_load_leave(struct frame_load *load, int swap, int *gone);
static int frame_load_object_leave(struct frame_load *load);
static int frame_load_activate(struct frame_load *load);
static int frame_load_parse(struct frame_load *load, struct dom_document **document, struct page_document_choice *choice);
static int frame_load_metadata(struct frame_load *load, struct dom_document *document, const struct page_document_choice *choice);
static int frame_load_html(struct bind_window *window, const struct wb_buffer *body, const char *content_type, size_t content_type_length, int parent, const struct page_document_choice *choice);
static int frame_load_picture(struct frame_load *load, struct bind_window *window, const struct page_document_choice *choice);
static int frame_load_media(struct frame_load *load, struct bind_window *window, const struct page_document_choice *choice);
static int frame_load_inline(struct vm_cover cover, void *context, struct dom_element *script, uint32_t line, uint32_t column);
static int frame_load_script_empty(const struct dom_element *script, const struct vm_string *source);
static int frame_load_tell_state(struct page *page, struct bind_window *window, const char *state);
static int frame_load_tell_content_loaded(struct page *page, struct bind_window *window);
static int frame_load_events(struct page *page, struct bind_window *window);
static int frame_load_end(struct frame_load *load, struct bind_window *window);
static void frame_shape_update(struct page *page, struct bind_window *window);
static int frame_shape_same(const struct img_bitmap *first, const struct img_bitmap *second);
static int frame_load_settle(struct frame_load *load, struct bind_window *window);
static int frame_load_rewritten(const struct frame_load *load, const struct bind_window *window);
static int frame_load_tell_element(struct bind_window *owner, struct dom_element *element);
static void frame_load_stream_quiet(struct bind_window *window, unsigned opens);
static int frame_load_finish(struct frame_load *load, struct bind_window *window);
static int frame_load_pageshow(struct frame_load *load, struct bind_window *window);
static struct bind_window *frame_load_left(const struct page *page, const struct frame_load *load);
static int frame_load_end_left(struct page *page, struct bind_window *window);
static int frame_load_waiting(struct page *page, const struct frame_load *load, struct bind_window *window);
static void frame_load_lay_fonts(struct page *page, struct bind_window *window);
static int frame_load_finish_held(struct page *page);
static void frame_ring(struct page *page, void *runner);
static int frame_load_remote(struct frame_load *load);
static int frame_threads_walk(struct page *page, struct bind_window *window, int resume);
static int frame_tree_walk(struct page *page, const struct dom_document *document, const layout_unit *point, struct layout_tree **tree, layout_unit *left, layout_unit *top);

/*
 * Tells whether a document the page's iframes showed when they were laid out last has a touch-action other than auto,
 * or a slider: what each frame was found to have as it was made (struct paint_frame), so that a layout of the page
 * walks no box of its iframes.
 */
int
page_frames_touch_actions(
	const struct page *page)
{
	const struct frame_cache_entry *entry;
	size_t index;

	/* Each iframe's layout. */
	for (index = 0; index < page->frame_cache.count; index++) {
		entry = frame_cache_at(page, index);
		if (entry->frame != NULL && entry->frame->touch_actions)
			return 1;
	}

	/* None has. */
	return 0;
}

/*
 * Notes the scrolls frames' layouts held, on the page's thread and outside a
 * lend: their scroll events wait for the next rendering update.
 */
void
page_frame_scrolls_note(
	struct page *page)
{
	struct dom_node *node;
	struct dom_node **items;

	/* Inside a lend they wait for the outermost one to be back. */
	if (page->lending != 0 || vm_thread_is_borrower())
		return;

	/* In the order they were held, each taken off before it is noted (noting may run the prelude, which lends again). */
	while (page->scroll_settled.count != 0) {
		items = page->scroll_settled.items;
		node = items[0];
		page->scroll_settled.count--;
		memmove(&items[0], &items[1], page->scroll_settled.count * sizeof(items[0]));
		(void)bind_note_scroll_kept(node);
	}
}

/*
 * Initializes the Page's empty child response task ownership.
 */
void
page_frames_init(
	struct page *page)
{
	/* Stable allocated records, rather than movable vector slots, own VM root addresses. */
	wb_vector_init(&page->frame_loads, sizeof(struct frame_load *));
	wb_vector_init(&page->frame_cache, sizeof(struct frame_cache_entry *));
	wb_vector_init(&page->child_trees, sizeof(struct page_child_tree *));
	wb_vector_init(&page->frame_elements, sizeof(struct frame_element));
	page->frame_elements_valid = 0;
	wb_vector_init(&page->scroll_settled, sizeof(struct dom_node *));
	page->frames_running = 0;
	wb_buffer_init(&page->embedder_urls);
	wb_buffer_init(&page->embedder_origins);
	wb_buffer_init(&page->cookie_site);

	/* Succeeded: no resource task or temporary root exists yet. */
	return;
}

/*
 * Gives a page the tally its frames are counted in (one shared with the page that embeds it), before its
 * document is loaded.
 * It must be called only before the page reads a document: frames already counted keep the tally they
 * were admitted in, so changing it later would leave them counted in another one.
 */
void
page_set_frame_tally(
	struct page *page,
	struct bind_frame_tally *tally)
{
	bind_frame_tally_retain(tally);
	bind_frame_tally_release(page->frame_tally);
	page->frame_tally = tally;
	if (page->window != NULL)
		page->window->host.frame_tally = tally;
}

/*
 * Gives a page the embedder's threads for its iframes (NULL: they run on
 * the page's thread), before its document is loaded.
 */
void
page_set_frame_calls(
	struct page *page,
	const struct page_frame_calls *calls,
	void *context)
{
	/* The calls from now on, which the window's frames reach through its host. */
	page->frame_calls = calls;
	page->frame_calls_context = context;

	/* A window the page has reaches those calls through its host; with no calls its host reaches none. */
	if (page->window != NULL) {
		if (calls != NULL) {
			page->window->host.frame_attach = page_frame_attach;
			page->window->host.frame_detach = page_frame_detach;
			page->window->host.remote = calls->remote;
		} else {
			page->window->host.frame_attach = NULL;
			page->window->host.frame_detach = NULL;
			page->window->host.remote = NULL;
		}
		page->window->host.remote_context = context;
	}
}

/*
 * Gives an iframe of the page (context) its thread, before its first
 * document: 0 when it has one (or the page gives none), or why not, when
 * it gets no browsing context (said once on its document's console).
 */
int
page_frame_attach(
	void *context,
	struct dom_element *element)
{
	struct page *page;
	struct bind_window *window;
	int error;

	/* The page's calls, a thread it has, or one it was refused already. */
	page = context;
	if (page->frame_calls == NULL || element->frame_thread != NULL)
		return 0;
	if (element->frame_refused)
		return EAGAIN;

	/* The thread, or a refusal the console tells. */
	error = page->frame_calls->attach(page->frame_calls_context, page, element);
	if (error == 0)
		return 0;
	element->frame_refused = 1;
	bind_frame_leave(element);
	window = element->node.document->view;
	if (window != NULL)
		bind_console(window, BIND_CONSOLE_ERROR, "An iframe got no browsing context: no thread could run it (too many frames, or the system refused one)");
	return error;
}

/* Ends the thread of an iframe of the page (context) that leaves its document. */
void
page_frame_detach(
	void *context,
	struct dom_element *element)
{
	struct page *page;
	struct bind_window *child;

	/* Retires active sheet faces belonging to the detached child document's scope. */
	page = context;
	child = bind_frame_child(&element->node);
	if (child != NULL && child->document != NULL && child->document->font_scope != 0U)
		page_fonts_detach_scope(page, child->document->font_scope);

	/* Only what the page's calls gave: the frame of another agent it shows, then its thread. */
	if (page->frame_calls == NULL)
		return;
	if (element->frame_remote != NULL && page->frame_calls->remote_close != NULL)
		page->frame_calls->remote_close(page->frame_calls_context, element);
	if (element->frame_thread != NULL)
		page->frame_calls->detach(page->frame_calls_context, element);
}

/* Ends the threads of a page's iframes, nested ones too, as the page is put away for going back (it keeps its documents). */
void
page_frames_suspend(
	struct page *page)
{
	/* Every iframe of every document of the page. */
	if (page->frame_calls == NULL || page->window == NULL)
		return;
	(void)frame_threads_walk(page, page->window, 0);
}

/*
 * Gives the iframes of a page put away for going back their threads
 * again, as it is shown again.  Returns 0, or why one could not get one
 * (the page is then not to be shown as it was).
 */
int
page_frames_resume(
	struct page *page)
{
	int error;

	/* Every iframe of every document of the page. */
	if (page->frame_calls == NULL || page->window == NULL)
		return 0;
	error = frame_threads_walk(page, page->window, 1);
	return error;
}

/* Ends (resume 0) or gives again (resume 1) the threads of the iframes in a window's document and in theirs; the first refusal is the outcome. */
static int
frame_threads_walk(
	struct page *page,
	struct bind_window *window,
	int resume)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct bind_window *child;
	int is_iframe;
	int error;

	/* Retired owners and maximum-depth contexts hold none. */
	if (window->detached || window->context_depth >= 64U)
		return 0;

	/* Each iframe, then its own document's. */
	walk = window->document->node.first_child;
	while (walk != NULL) {
		/* Takes the node as an iframe when it is one. */
		element = NULL;
		if (walk->type == DOM_ELEMENT) {
			is_iframe = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IFRAME);
			if (is_iframe)
				element = (struct dom_element *)walk;
		}

		/* Ends the frame of another agent the iframe shows. */
		if (element != NULL && !resume && element->frame_remote != NULL && page->frame_calls->remote_close != NULL) {
			/*
			 * A frame of another agent is not kept: the iframe loads its source again when the page is shown again,
			 * which is no step of the page's history.
			 */
			bind_session_abandon(element);
			page->frame_calls->remote_close(page->frame_calls_context, element);
			element->child_load_seen = 0;
			element->child_navigation = NULL;
			element->child_unload_asked = 0;
			free(element->child_post);
			element->child_post = NULL;
		}

		/* Ends the thread of the iframe's own frame. */
		if (element != NULL && !resume && element->frame_thread != NULL)
			page->frame_calls->detach(page->frame_calls_context, element);

		/* Gives the iframe's frame its thread again. */
		if (element != NULL && resume && element->frame_thread == NULL && element->child_context != NULL) {
			error = page->frame_calls->attach(page->frame_calls_context, page, element);
			if (error != 0)
				return error;
		}

		/* Walks the document the iframe shows. */
		child = bind_frame_child(walk);
		if (child != NULL) {
			error = frame_threads_walk(page, child, resume);
			if (error != 0)
				return error;
		}

		/* Moves on to the next node of the document, through its shadow trees. */
		walk = dom_shadow_following(walk, &window->document->node);
	}

	/* Succeeded: every iframe has its thread, or none. */
	return 0;
}

/*
 * Gives the window of the initial about:blank an iframe shows while its first load, which its element has not heard
 * yet, is still to complete it where it stands.  NULL for a frame that shows none or another document, and once that
 * load ended: a blank document asked for later is a new one.
 */
static struct bind_window *
frame_blank_first(
	struct dom_element *element)
{
	struct bind_window *child;

	child = bind_frame_child(&element->node);
	if (child == NULL || child->detached || child->element_loaded)
		return NULL;
	if (child->document->resource_url != NULL || child->document->blank_navigated)
		return NULL;

	/* Succeeded: the first load completes this document. */
	return child;
}

/*
 * Tells whether the documents an iframe or object shows are to hear
 * beforeunload before a load of target replaces them: all but an initial
 * about:blank the load completes in place.
 */
static int
frame_load_asks(
	struct dom_element *element,
	struct vm_string *target)
{
	struct bind_window *child;
	int blank;
	int script;
	int error;

	/* A javascript: URL of an iframe's src runs in the document shown: nothing is left to ask. */
	if (element->tag == DOM_TAG_IFRAME && target != NULL && dom_attribute_ascii(element, "srcdoc") == NULL) {
		error = frame_source_script(element, target, NULL, &script);
		if (error == 0 && script)
			return 0;
	}

	/* A frame of another agent. */
	if (element->frame_remote != NULL)
		return 1;

	/* No document to leave. */
	child = bind_frame_child(&element->node);
	if (child == NULL || child->detached)
		return 0;

	/* A document loaded from a resource. */
	if (child->document->resource_url != NULL)
		return 1;

	/* The initial about:blank that is completed in place: its own document hears nothing. */
	blank = element->child_initiator == NULL && frame_blank_first(element) != NULL && element->tag == DOM_TAG_IFRAME && dom_attribute_ascii(element, "srcdoc") == NULL &&
	    (target == NULL || frame_load_blank(target) || vm_string_equal_ascii(target, "about:blank"));
	if (blank)
		return 0;

	/* Any other initial about:blank is left too, and so are its frames. */
	return 1;
}

/*
 * Gathers a window's document (with_root) and the documents of its frames,
 * each before its own frames', into windows, and the iframes among them
 * that show frames of other agents into remotes; no script runs.
 */
static int
frame_unload_collect(
	struct wb_vector *windows,
	struct wb_vector *remotes,
	struct bind_window *window,
	int with_root)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct bind_window *child;
	int error;

	/* Retired owners and maximum-depth contexts have nothing to leave. */
	if (window->detached || window->context_depth >= 64U)
		return 0;
	if (with_root) {
		error = wb_vector_push(windows, &window);
		if (error != 0)
			return error;
	}

	/* No script runs, so the native traversal links stay stable. */
	walk = window->document->node.first_child;
	while (walk != NULL) {
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;
			if (element->frame_remote != NULL) {
				error = wb_vector_push(remotes, &element);
				if (error != 0)
					return error;
			}
		}
		child = bind_frame_child(walk);
		if (child != NULL) {
			error = frame_unload_collect(windows, remotes, child, 1);
			if (error != 0)
				return error;
		}
		walk = dom_shadow_following(walk, &window->document->node);
	}
	return 0;
}

/*
 * Fires beforeunload at the windows in order, each followed by the
 * microtasks its listeners queued (no prompt is shown, so a cancel does not
 * keep a document, as for one without sticky activation); then the frames
 * of other agents fire theirs, all at once.  Stops at the first error.
 * nested: a script of the page is running, so the events are its own
 * dispatches, with no microtasks run after them.
 */
static int
frame_unload_fire(
	struct page *page,
	struct wb_vector *windows,
	struct wb_vector *remotes,
	int nested)
{
	struct vm_cell **slots;
	struct vm_cover cover;
	struct bind_window *window;
	struct dom_element **elements;
	size_t total;
	size_t index;
	size_t registered;
	int canceled;
	int error;

	total = windows->count + remotes->count;
	if (total == 0)
		return 0;

	/* The windows and the iframe elements stay alive while the listeners run. */
	slots = calloc(total, sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;
	registered = 0;
	error = 0;
	for (index = 0; index < total; index++) {
		if (index < windows->count)
			slots[index] = &(*(struct bind_window **)wb_vector_at(windows, index))->realm->cell;
		else
			slots[index] = &(*(struct dom_element **)wb_vector_at(remotes, index - windows->count))->node.cell;
		error = vm_heap_add_root(page->heap, &slots[index]);
		if (error != 0)
			break;
		registered++;
	}

	/* The documents of the page's agent, each before its own frames'. */
	for (index = 0; error == 0 && index < windows->count; index++) {
		window = *(struct bind_window **)wb_vector_at(windows, index);
		if (window->detached)
			continue;

		/* No window opens while its listeners run (nor in the microtasks they queue). */
		bind_window_dismissal(window, 1);
		if (nested) {
			error = bind_fire_event(window, NULL, "beforeunload", BIND_EVENT_CANCELABLE, &canceled);
		} else {
			cover = vm_cover_task_begin(page->heap);
			error = bind_fire_event_covered(cover, window, NULL, "beforeunload", BIND_EVENT_CANCELABLE, &canceled);
			if (error == 0)
				error = bind_checkpoint_covered(cover, window);
			vm_cover_task_end(page->heap, cover);
		}
		bind_window_dismissal(window, 0);
	}

	/* The frames of other agents, all at once. */
	if (error == 0 && remotes->count != 0 && page->frame_calls != NULL && page->frame_calls->remote_before_unload != NULL) {
		elements = wb_vector_at(remotes, 0);
		page->frame_calls->remote_before_unload(page->frame_calls_context, (struct dom_element *const *)elements,
		    remotes->count, PAGE_UNLOAD_MS);
	}

	/* The roots are let go in the reverse order. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(page->heap, &slots[registered]);
	}
	free(slots);
	return error;
}

/*
 * The documents of the frames the scan left waiting hear beforeunload (as
 * page_before_unload's); an error but running out of memory leaves their
 * loads to start all the same.
 */
static int
frame_load_ask_unload(
	struct page *page,
	struct wb_vector *asked)
{
	struct wb_vector windows;
	struct wb_vector remotes;
	struct dom_element *element;
	struct bind_window *child;
	size_t index;
	int error;

	wb_vector_init(&windows, sizeof(struct bind_window *));
	wb_vector_init(&remotes, sizeof(struct dom_element *));
	error = 0;
	for (index = 0; error == 0 && index < asked->count; index++) {
		element = *(struct dom_element **)wb_vector_at(asked, index);
		if (element->frame_remote != NULL) {
			error = wb_vector_push(&remotes, &element);
			continue;
		}
		child = bind_frame_child(&element->node);
		if (child != NULL)
			error = frame_unload_collect(&windows, &remotes, child, 1);
	}
	if (error == 0)
		error = frame_unload_fire(page, &windows, &remotes, 0);
	wb_vector_release(&windows);
	wb_vector_release(&remotes);

	/* A listener that was stopped does not hold the navigation back. */
	if (error != ENOMEM)
		error = 0;
	return error;
}

/*
 * Fires beforeunload at the page's document and the documents of its
 * frames, each before its own frames' (HTML's checking if unloading is
 * canceled, without a prompt: a cancel is not asked about), each followed
 * by its microtasks; then the frames of other agents among them fire theirs
 * on their threads, all at once, with PAGE_UNLOAD_MS to answer.  Nothing
 * more after a listener that failed or was stopped (its error is returned).
 */
int
page_before_unload(
	struct page *page)
{
	struct wb_vector windows;
	struct wb_vector remotes;
	int error;

	if (page->window == NULL)
		return 0;
	wb_vector_init(&windows, sizeof(struct bind_window *));
	wb_vector_init(&remotes, sizeof(struct dom_element *));
	error = frame_unload_collect(&windows, &remotes, page->window, 1);
	if (error == 0)
		error = frame_unload_fire(page, &windows, &remotes, 0);
	wb_vector_release(&windows);
	wb_vector_release(&remotes);
	return error;
}

/*
 * Fires beforeunload, while a script of the frame's window runs, at the
 * documents a navigation of the window leaves: its own and its frames', as
 * frame_load_ask_unload does for one the scan starts.  A listener that
 * failed does not hold the navigation back.  Returns 0 or ENOMEM.
 */
int
page_frame_before_unload(
	void *context,
	struct bind_window *window)
{
	struct page *page;
	struct wb_vector windows;
	struct wb_vector remotes;
	int asks;
	int error;

	/* Only a frame's window with a document to leave. */
	page = context;
	if (window->frame == NULL)
		return 0;
	asks = frame_load_asks(window->frame, NULL);
	if (!asks)
		return 0;

	/* The documents, then their events. */
	wb_vector_init(&windows, sizeof(struct bind_window *));
	wb_vector_init(&remotes, sizeof(struct dom_element *));
	error = frame_unload_collect(&windows, &remotes, window, 1);
	if (error == 0)
		error = frame_unload_fire(page, &windows, &remotes, 1);
	wb_vector_release(&windows);
	wb_vector_release(&remotes);

	/* A listener that was stopped does not hold the navigation back. */
	if (error != ENOMEM)
		error = 0;
	return error;
}

/* Wakes the thread of a runner of the page's (NULL: the page's own) for work there. */
static void
frame_ring(
	struct page *page,
	void *runner)
{
	/* Only where the embedder gives frames threads. */
	if (page->frame_calls != NULL)
		page->frame_calls->ring(page->frame_calls_context, runner);
}

/*
 * Cancels every child request before the Page heap or its callbacks are released.
 */
void
page_frames_release(
	struct page *page)
{
	struct frame_load **slot;
	size_t index;

	/* Requests lose their callbacks before any native root or Page address is freed. */
	for (index = 0; index < page->frame_loads.count; index++) {
		slot = wb_vector_at(&page->frame_loads, index);
		if (*slot != NULL)
			frame_load_release(*slot);
	}

	/* Release task storage after every stable record is gone. */
	wb_vector_release(&page->frame_loads);

	/* The painted frames the page kept. */
	for (index = 0; index < page->frame_cache.count; index++) {
		frame_cache_drop(frame_cache_at(page, index));
		layout_transition_release(&frame_cache_at(page, index)->transition);
		if (frame_cache_at(page, index)->document != NULL)
			dom_keep_removed(frame_cache_at(page, index)->document, 0);
		vm_heap_remove_root(page->heap, (struct vm_cell **)&frame_cache_at(page, index)->document);
		free(frame_cache_at(page, index));
	}
	wb_vector_release(&page->frame_cache);
	if (page->shared == NULL)
		vm_heap_set_pressure(page->heap, NULL, NULL);

	/* The iframe elements it found in its document. */
	wb_vector_release(&page->frame_elements);
	page->frame_elements_valid = 0;
	wb_vector_release(&page->scroll_settled);
	wb_buffer_release(&page->embedder_urls);
	wb_buffer_release(&page->embedder_origins);
	wb_buffer_release(&page->cookie_site);

	/* Succeeded: loader completion cannot call this Page again. */
	return;
}

/* Tells whether a frame's load waits for what runs after its parse, which a stop of its window then ends. */
int
page_frame_stop(
	struct page *page,
	const struct bind_window *window)
{
	struct frame_load *load;
	struct bind_window *child;
	size_t index;

	/* The load of the window's iframe in the task list, still before its DOMContentLoaded. */
	for (index = 0; index < page->frame_loads.count; index++) {
		load = *(struct frame_load **)wb_vector_at(&page->frame_loads, index);
		if (load == NULL || (load->step != FRAME_STEP_PARSE && load->step != FRAME_STEP_END))
			continue;
		child = bind_frame_child(&load->element->node);
		if (child == window)
			return 1;
	}

	/*
	 * A load currently activating is removed from frame_loads while its
	 * scripts run: count both its end steps and the activation before
	 * frame_load_end once this load installed the window.
	 */
	for (load = page->frame_activating; load != NULL; load = load->outer) {
		if (load->script)
			continue;
		child = bind_frame_child(&load->element->node);
		if (child != window)
			continue;
		if (load->step == FRAME_STEP_PARSE || load->step == FRAME_STEP_END)
			return 1;
		if (load->step == FRAME_STEP_NONE && !load->told &&
		    !window->unloading && load->element->child_loaded_epoch == load->epoch)
			return 1;
	}

	/* No active frame load waits for this window. */
	return 0;
}

/*
 * Stops pending child frame fetches of a window's document without firing
 * their load events: drops in-flight loads that have not installed a document
 * yet, and consumes unscanned source changes so the next scan does not start
 * them.
 */
void
page_frames_stop(
	struct page *page,
	struct bind_window *window)
{
	struct frame_load **slot;
	struct frame_load *load;
	struct dom_embedder_cursor cursor;
	struct dom_element *element;
	struct vm_string *source;
	struct vm_string *target;
	size_t index;
	int starts;
	int same;

	/* A window without a document has no child frames to stop. */
	if (window == NULL || window->document == NULL)
		return;

	/* Drops every fetching load of a child frame of this document. */
	for (index = 0; index < page->frame_loads.count; index++) {
		slot = wb_vector_at(&page->frame_loads, index);
		load = *slot;
		if (load == NULL || load->step != FRAME_STEP_NONE)
			continue;
		if (load->element->node.document != window->document)
			continue;
		*slot = NULL;
		frame_load_drop_handover(load);
		frame_load_release(load);
	}

	/* Marks due child frame sources that have not been scanned yet so they do not start after stop(). */
	for (element = dom_embedder_first(&cursor, window->document); element != NULL; element = dom_embedder_next(&cursor)) {
		starts = frame_load_due(element, &source, &target, &same);
		if (!starts)
			continue;
		dom_embedder_source_take(element, source);
		element->child_source = source;
		element->child_load_seen = 1;
		element->child_navigation = NULL;
		element->child_unload_asked = 0;
		free(element->child_post);
		element->child_post = NULL;
		element->child_revalidate = 0;
		bind_session_drop_pending(element);
	}
}

/*
 * Queues a javascript: URL task on a connected iframe whose src attribute was
 * set without srcdoc, without advancing child_epoch or running script now.
 * If old_value held a non-script src set earlier in the same turn that has not
 * yet been scanned, that pending load starts first so it survives the task.
 * Drops tasks beyond FRAME_SCRIPT_MAX per iframe with a console warning.
 * Returns 0 or ENOMEM.
 */
int
page_frame_script(
	void *context,
	struct dom_element *element,
	struct vm_string *old_value)
{
	struct page *page;
	struct bind_window *parent;
	struct bind_window *child;
	struct vm_string *source;
	struct frame_load *existing;
	struct frame_load *load;
	struct wb_buffer location;
	size_t index;
	size_t queued;
	int script;
	int same;
	int old_script;
	int error;

	/* Only a connected iframe without srcdoc in a live document of this page. */
	page = context;
	if (page == NULL || element == NULL || element->tag != DOM_TAG_IFRAME)
		return 0;
	if (!dom_is_connected(&element->node) || dom_attribute_ascii(element, "srcdoc") != NULL)
		return 0;
	parent = element->node.document->view;
	if (parent == NULL || parent->detached)
		return 0;

	/* Reads the current src attribute and checks whether it resolves to a javascript: URL. */
	source = dom_attribute_ascii(element, "src");
	if (source == NULL)
		return 0;
	wb_buffer_init(&location);
	script = 0;
	error = frame_source_script(element, source, &location, &script);
	if (error != 0 || !script) {
		wb_buffer_release(&location);
		return error;
	}

	/* The very first load of an iframe still uses the scan path to create and load its initial document. */
	if (!element->child_load_seen) {
		wb_buffer_release(&location);
		return 0;
	}

	/*
	 * Starts a non-script src set earlier in the same task before overwriting
	 * child_attribute, so an in-flight navigation survives a following javascript: URL.
	 */
	if (old_value != NULL) {
		same = 0;
		if (old_value == element->child_attribute)
			same = 1;
		else if (element->child_attribute != NULL)
			same = vm_string_equal(old_value, element->child_attribute);
		if (!same) {
			old_script = 0;
			error = frame_source_script(element, old_value, NULL, &old_script);
			if (error != 0) {
				wb_buffer_release(&location);
				return error;
			}
			if (!old_script) {
				error = frame_load_begin(page, element, old_value, 0);
				if (error != 0) {
					wb_buffer_release(&location);
					return error;
				}
				if (!dom_is_connected(&element->node)) {
					wb_buffer_release(&location);
					return 0;
				}
				source = dom_attribute_ascii(element, "src");
				if (source == NULL) {
					wb_buffer_release(&location);
					return 0;
				}
			}
		}
	}

	/* Records the javascript: src as consumed by attribute tracking without changing child_source or child_epoch. */
	dom_embedder_source_take(element, source);

	/* Bounds queued javascript: tasks per iframe so a loop cannot grow the queue unboundedly. */
	queued = 0;
	for (index = 0; index < page->frame_loads.count; index++) {
		existing = *(struct frame_load **)wb_vector_at(&page->frame_loads, index);
		if (existing != NULL && existing->script && existing->element == element)
			queued++;
	}
	if (queued >= FRAME_SCRIPT_MAX) {
		bind_console(parent, BIND_CONSOLE_WARN, "An iframe dropped a javascript: URL because too many were queued.");
		wb_buffer_release(&location);
		return 0;
	}

	/* Allocates the task record capturing the current epoch and displayed child document. */
	load = calloc(1, sizeof(*load));
	if (load == NULL) {
		wb_buffer_release(&location);
		return ENOMEM;
	}
	load->page = page;
	load->element = element;
	load->epoch = element->child_epoch;
	load->script = 1;
	load->ready = 1;
	load->navigation_type = "navigate";
	child = bind_frame_child(&element->node);
	if (child != NULL && !child->detached)
		load->asked_document = child->document;
	net_response_init(&load->response);
	wb_buffer_init(&load->ancestor_origins);
	wb_buffer_init(&load->requested);
	wb_buffer_init(&load->stopped);

	/* Roots the owning iframe element before copying URL storage or rooting asked_document. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&load->element);
	if (error != 0) {
		wb_buffer_release(&location);
		net_response_release(&load->response);
		free(load);
		return error;
	}
	if (load->asked_document != NULL) {
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&load->asked_document);
		if (error != 0) {
			wb_buffer_release(&location);
			frame_load_release(load);
			return error;
		}
		load->asked_rooted = 1;
	}

	/* Copies the serialized javascript: URL and queues the task for the next drain. */
	error = wb_buffer_append(&load->requested, location.data, location.length);
	wb_buffer_release(&location);
	if (error != 0) {
		frame_load_release(load);
		return error;
	}
	error = wb_vector_push(&page->frame_loads, &load);
	if (error != 0) {
		frame_load_release(load);
		return error;
	}

	/* Succeeded: the javascript: task is queued for the next checkpoint drain. */
	return 0;
}

/*
 * Replaces a framed window's document with the HTML string a javascript: URL
 * returned (for location.href, location.assign, and targeted links).
 * Returns 0 or ENOMEM.
 */
int
page_frame_made(
	void *context,
	struct bind_window *window,
	const uint16_t *units,
	size_t length)
{
	struct page *page;
	struct dom_element *element;
	int error;

	/* Only a connected iframe currently displaying window replaces its document. */
	page = context;
	if (page == NULL || window == NULL || window->detached || window->frame == NULL)
		return 0;
	element = window->frame;
	if (element->tag != DOM_TAG_IFRAME || !dom_is_connected(&element->node))
		return 0;
	if (bind_frame_child(&element->node) != window)
		return 0;

	/* Builds and activates the generated HTML document in place of the current entry. */
	error = frame_load_made(page, element, window, units, length);
	if (error != 0)
		return error;

	/* Succeeded: the frame now shows or finishes loading the generated document. */
	return 0;
}

/*
 * A window of the page (context) is about to revoke an object URL: the loads of the page's frames that point to it
 * start now, so that they read it (bind_host.object_url_leaves).
 */
void
page_object_url_leaves(
	void *context,
	struct bind_window *window,
	const char *url)
{
	struct page *page;

	/* Every frame of the page, whichever window revokes: the URL is read as its holder may read it. */
	UNUSED_PARAMETER(window);
	page = context;
	if (page->window != NULL)
		frame_load_leaving(page, page->window, url);
}

/*
 * Starts changed connected sources and drains one finite completed-task snapshot.
 */
int
page_frames_checkpoint(
	struct page *page)
{
	struct wb_vector asked;
	void *runner;
	int status;
	int error;

	/*
	 * Checkpoints inside the parser's run (its scripts') and reentrant child callbacks defer to a stable outer task; a parse
	 * that waits between feeds (for a script on its way) lets the frames it has reached so far load.
	 */
	if (page->frames_running || page->parse_running)
		return 0;

	/* Scanning starts actual requests; their borrowed completion callbacks only copy C bytes. */
	page->frames_running = 1;
	wb_vector_init(&asked, sizeof(struct dom_element *));
	error = frame_load_scan(page, page->window, &asked);

	/* The documents some loads are to replace hear beforeunload first; then those loads start. */
	if (error == 0 && asked.count != 0) {
		error = frame_load_ask_unload(page, &asked);
		if (error == 0)
			error = frame_load_scan(page, page->window, NULL);
	}
	wb_vector_release(&asked);
	if (error != 0) {
		/* A failed scan still cancels stale/ready tasks and restores outer execution. */
		status = frame_load_drain(page, error);
		if (status != 0)
			return status;

		/* Succeeded: the failed snapshot has released its terminal records. */
		return 0;
	}

	/* Activates only current ready tasks after a successful scan. */
	error = frame_load_drain(page, 0);
	if (error != 0)
		return error;

	/* Finds the thread this checkpoint runs on: a frame's thread, or none for the page's own. */
	runner = bind_thread_runner();

	/* A window load that waited for these frames fires when the last is done (on the page's own thread, which a frame's thread wakes). */
	if (runner != NULL) {
		frame_ring(page, NULL);
		return 0;
	}

	/* Fires the window's load on the page's own thread. */
	error = page_fire_load_resume(page);
	if (error != 0)
		return error;

	/* Succeeded: the finite completed-task snapshot has a terminal outcome. */
	return 0;
}

/* Finds a frame's document under a window whose fonts.ready can be resolved: laid out, its sheets and web fonts in (NULL: none). */
static struct dom_document *
frame_fonts_ready(
	struct page *page,
	struct bind_window *window,
	unsigned depth)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;
	struct dom_document *document;
	struct dom_document *found;

	if (window->detached || window->document == NULL || depth >= 64U)
		return NULL;
	for (walk = dom_embedder_first(&cursor, window->document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&walk->node);
		if (child != NULL && !child->detached && child->document != NULL) {
			document = child->document;
			if (!document->fonts_settled && document->fonts_laid_out && document->view == child &&
			    !page_sheets_frame_pending(page, document) && !page_fonts_pending_scope(page, document->font_scope))
				return document;
			found = frame_fonts_ready(page, child, depth + 1U);
			if (found != NULL)
				return found;
		}
	}
	return NULL;
}

/*
 * Tells whether the document of a frame or of a frame under it still waits for its first layout; told to take them,
 * takes them all as laid out, since no painting lays out a frame whose box is not painted.
 */
static int
frame_fonts_unlaid(
	struct page *page,
	struct bind_window *window,
	unsigned depth,
	int take)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;
	struct dom_document *document;
	int found;

	if (window->detached || window->document == NULL || depth >= 64U)
		return 0;
	document = window->document;
	found = !document->fonts_settled && !document->fonts_laid_out && document->view == window;
	if (found && !take)
		return 1;
	if (found) {
		document->fonts_laid_out = 1;
		page->frame_fonts_due = 1;
	}
	for (walk = dom_embedder_first(&cursor, document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&walk->node);
		if (child != NULL && frame_fonts_unlaid(page, child, depth + 1U, take) && !take)
			return 1;
	}
	return found;
}

/*
 * After a document is laid out into a tree: the documents of its frames that the tree gives no box to paint (none, an
 * empty one or a hidden one) are never laid out by painting, so their document.fonts.ready waits for no layout.
 */
void
page_frames_fonts_unpainted(
	struct page *page,
	struct dom_document *document,
	const struct layout_tree *tree)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;
	const struct layout_box *box;

	for (walk = dom_embedder_first(&cursor, document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		/* Only a frame with a document under it that still waits for its first layout is looked for in the tree. */
		child = bind_frame_child(&walk->node);
		if (child == NULL || !frame_fonts_unlaid(page, child, 0U, 0))
			continue;
		box = layout_box_of(tree, &walk->node);
		if (box != NULL && box->width > 0 && box->height > 0 && box->style->visibility == 0)
			continue;
		(void)frame_fonts_unlaid(page, child, 0U, 1);
	}
}

/*
 * Resolves document.fonts.ready of the frames' documents a layout left for the page's turn, one at a time (resolving
 * it may run a script, which may change the frames), then runs the microtasks.
 */
int
page_frames_fonts_settle(
	struct page *page)
{
	struct dom_document *document;
	unsigned count;
	int error;

	if (!page->frame_fonts_due)
		return 0;
	page->frame_fonts_due = 0;
	if (page->window == NULL)
		return 0;
	for (count = 0; count < 64U; count++) {
		document = frame_fonts_ready(page, page->window, 0U);
		if (document == NULL)
			break;
		error = bind_document_fonts_settle(document);
		if (error != 0)
			return error;
	}
	if (count == 64U)
		page->frame_fonts_due = 1;
	if (count == 0)
		return 0;
	return page_task_checkpoint(page);
}

/* Tells whether the path of an about: URL is about:blank's: blank, ignoring case, or blank followed by a slash. */
int
page_path_blank(
	const char *path)
{
	static const char word[] = "blank";
	unsigned index;
	char unit;

	/* Matches the five letters, ignoring ASCII case. */
	if (path == NULL)
		return 0;
	for (index = 0; index < 5U; index++) {
		unit = path[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (char)(unit - 'A' + 'a');
		if (unit != word[index])
			return 0;
	}

	/* Nothing may follow, or only a slash. */
	if (path[5] == '\0')
		return 1;
	return path[5] == '/' && path[6] == '\0';
}

/*
 * Tells whether an iframe's source names a blank document (FRAME_BLANK_*): none, empty, or an about: URL but
 * about:srcdoc, which names no document of its own.  url is given the document's URL then.  Returns 0, or ENOMEM.
 */
static int
frame_source_blank(
	struct dom_element *element,
	struct vm_string *source,
	int *blank,
	struct wb_buffer *url)
{
	struct net_url base;
	struct net_url parsed;
	struct wb_buffer raw;
	int differs;
	int error;

	/* No source, or one of only spaces, is blank. */
	*blank = FRAME_BLANK_NOT;
	if (source == NULL || frame_load_blank(source)) {
		*blank = FRAME_BLANK_WHOLE;
		error = wb_buffer_append_string(url, "about:blank");
		return error;
	}

	/* Resolves the text against the document's base as a navigation would. */
	wb_buffer_init(&raw);
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));
	error = vm_string_to_utf8(source, &raw);
	if (error == 0)
		error = bind_reflection_base(element->node.document, &base);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&raw), raw.length, &base, &parsed);
	differs = 1;
	if (error == 0 && parsed.scheme != NULL && parsed.host == NULL)
		differs = strcmp(parsed.scheme, "about");
	if (differs == 0 && parsed.path != NULL)
		differs = strcmp(parsed.path, "srcdoc") == 0;
	if (differs == 0) {
		*blank = FRAME_BLANK_WHOLE;
		if (page_path_blank(parsed.path) && parsed.fragment != NULL && parsed.query == NULL)
			*blank = FRAME_BLANK_FRAGMENT;
		error = net_url_serialize(&parsed, 0, url);
	}

	/* Only exhaustion is an error; an unparsable source is not blank. */
	net_url_release(&base);
	net_url_release(&parsed);
	wb_buffer_release(&raw);
	if (error == ENOMEM)
		return error;
	return 0;
}

/*
 * Tells whether an iframe's source is a javascript: URL, resolving it as
 * frame_source_blank does; location (NULL: not wanted) is given its
 * serialization then.  Returns 0, or ENOMEM.
 */
static int
frame_source_script(
	struct dom_element *element,
	struct vm_string *source,
	struct wb_buffer *location,
	int *script)
{
	struct net_url base;
	struct net_url parsed;
	struct wb_buffer raw;
	int error;

	*script = 0;
	wb_buffer_init(&raw);
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));
	error = vm_string_to_utf8(source, &raw);
	if (error == 0)
		error = bind_reflection_base(element->node.document, &base);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&raw), raw.length, &base, &parsed);
	if (error == 0 && parsed.scheme != NULL && strcmp(parsed.scheme, "javascript") == 0) {
		*script = 1;
		if (location != NULL)
			error = net_url_serialize(&parsed, 0, location);
	}

	/* Only exhaustion is an error; an unparsable source is no script. */
	net_url_release(&base);
	net_url_release(&parsed);
	wb_buffer_release(&raw);
	if (error == ENOMEM)
		return error;
	return 0;
}

/*
 * Gives a just inserted blank iframe its initial document at once and fires its load event, as the insertion steps of an
 * iframe do.  Its browsing context (a realm and a window, and the prelude run in it) is made by a script's first look at
 * it, or by a press in it, not here: an iframe nothing looks into costs no context.  What the context takes from the
 * time of the insertion (the sandbox attribute's flags, the parent's base URL and policies) is kept for it now.
 */
static int
frame_iframe_inserted(
	struct page *page,
	struct dom_element *element)
{
	struct bind_window *owner;
	struct bind_window *child;
	struct vm_string *source;
	struct wb_buffer url;
	int blank;
	int error;

	/* An attempt already started, or a frame of another agent, is left to the scan. */
	if (element->child_load_seen || element->child_navigation != NULL || element->frame_remote != NULL)
		return 0;

	/* Only a connected iframe of a live document of this page. */
	owner = element->node.document->view;
	if (owner == NULL || owner->detached || owner->host.context != (void *)page)
		return 0;
	if (element->node.document != owner->document || !dom_is_connected(&element->node))
		return 0;

	/* The referrerpolicy it was inserted with is the one of its first load, and of the blank document shown until then. */
	bind_frame_container_note(element, 1);

	/* A srcdoc document loads later, with what this document has now. */
	if (dom_attribute_ascii(element, "srcdoc") != NULL)
		return bind_frame_source_note(owner, element);

	/* Only a source naming the blank document loads at once. */
	source = dom_attribute_ascii(element, "src");
	wb_buffer_init(&url);
	error = frame_source_blank(element, source, &blank, &url);
	if (error == 0 && blank == FRAME_BLANK_NOT)
		error = bind_frame_source_note(owner, element);
	if (error != 0 || blank == FRAME_BLANK_NOT) {
		wb_buffer_release(&url);
		return error;
	}

	/* The attempt's generation is taken before any context is made, which records it as the loaded one. */
	element->child_epoch++;
	child = NULL;
	if (bind_frame_blank_later(owner, element)) {
		/* The browsing context made later takes its name, its sandbox, its base URL and its policies as they are now. */
		bind_frame_name_start(element);
		free(element->frame_blank);
		element->frame_blank = NULL;
		error = bind_container_note(owner, element, wb_buffer_string(&url), (struct bind_container **)&element->frame_blank);
	} else {
		error = bind_frame_initial(owner, element, &child);
		if (error == 0 && (child == NULL || child->document->resource_url != NULL)) {
			wb_buffer_release(&url);
			return 0;
		}
		if (error == 0) {
			error = bind_document_set_blank_url(child->document, wb_buffer_string(&url));
			bind_session_note_url(child, wb_buffer_string(&url));
		}
	}
	wb_buffer_release(&url);
	if (error != 0)
		return error;

	/* The scan then sees this source as loaded, as after a load of the blank document. */
	element->child_loaded_epoch = element->child_epoch;
	element->child_container_noted = 0;
	dom_embedder_source_take(element, source);
	element->child_source = source;
	element->child_load_seen = 1;
	if (child != NULL) {
		bind_window_set_load_ended(child);

		/* Its page is showing from then on, with no pageshow, as a blank document completed in place. */
		child->showing = 1;
		child->element_loaded = 1;
	}

	/* A fragment alone only goes to a place of the document that was there. */
	if (blank == FRAME_BLANK_FRAGMENT)
		return 0;

	/* Only the element hears the event: the blank document was complete from its start. */
	error = frame_load_tell_element(owner, element);
	if (error != 0)
		return error;

	/* Succeeded: the blank document's load was told. */
	return 0;
}

/*
 * A DOM operation inserted a subtree: the connected iframes in it (in tree
 * order, whatever the listeners do meanwhile) get their initial documents.
 */
int
page_frames_inserted(
	struct page *page,
	struct dom_node *node)
{
	struct dom_node *walk;
	struct dom_element **list;
	size_t count;
	size_t index;

	/* Counts the iframes in the subtree; most insertions have none. */
	count = 0;
	for (walk = node; walk != NULL; walk = dom_shadow_following(walk, node)) {
		if (dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IFRAME))
			count++;
	}
	if (count == 0)
		return 0;

	/* A copy in tree order survives whatever a listener does to the subtree. */
	list = calloc(count, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	index = 0;
	for (walk = node; walk != NULL; walk = dom_shadow_following(walk, node)) {
		if (dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IFRAME))
			list[index++] = (struct dom_element *)walk;
	}
	return frame_iframes_inserted(page, list, count);
}

/*
 * The parser reached a script: the blank iframes it put into the document before it get their initial documents and tell their
 * load, which the script does not hear any more.
 */
int
page_frames_parsed(
	struct page *page,
	struct dom_document *document)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *element;
	struct dom_element **list;
	size_t count;
	size_t index;

	/* Counts the iframes nothing was loaded into yet; most scripts have none before them. */
	count = 0;
	for (element = dom_embedder_first(&cursor, document); element != NULL; element = dom_embedder_next(&cursor)) {
		if (dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IFRAME) && !element->child_load_seen)
			count++;
	}
	if (count == 0)
		return 0;

	/* A copy, as the listeners may change the document. */
	list = calloc(count, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	index = 0;
	for (element = dom_embedder_first(&cursor, document); element != NULL; element = dom_embedder_next(&cursor)) {
		if (dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IFRAME) && !element->child_load_seen)
			list[index++] = element;
	}
	return frame_iframes_inserted(page, list, count);
}

/* Gives each still eligible iframe of a list its initial document in turn, and frees the list; the first error stops. */
static int
frame_iframes_inserted(
	struct page *page,
	struct dom_element **list,
	size_t count)
{
	size_t index;
	size_t rooted;
	int error;

	/* The iframes stay while the listeners run. */
	error = 0;
	for (rooted = 0; rooted < count; rooted++) {
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&list[rooted]);
		if (error != 0)
			break;
	}

	/* Each still-eligible iframe is handled in turn; the first error stops. */
	for (index = 0; error == 0 && index < count; index++)
		error = frame_iframe_inserted(page, list[index]);

	/* Registered slots leave the heap before the list is freed. */
	while (rooted != 0) {
		rooted--;
		vm_heap_remove_root(page->heap, (struct vm_cell **)&list[rooted]);
	}
	free(list);
	return error;
}

/* Drains a finite task snapshot and restores the outer checkpoint state on either outcome. */
static int
frame_load_drain(
	struct page *page,
	int error)
{
	struct frame_load **slot;
	struct frame_load *load;
	size_t index;
	size_t count;
	size_t kept;
	void *element_runner;
	void *own_runner;
	struct bind_window *left;
	int current;

	/* A prior scan failure suppresses activation but still releases terminal records. */
	count = page->frame_loads.count;
	for (index = 0; index < count; index++) {
		/* Re-fetch the vector slot after any script can append and move vector storage. */
		slot = wb_vector_at(&page->frame_loads, index);
		load = *slot;
		if (load == NULL)
			continue;

		/* A parsed document that waits goes on below; one its frame left is dropped. */
		if (load->step != FRAME_STEP_NONE) {
			current = frame_load_current(load);
			if (!current) {
				/* The document it leaves shown is completed on its own thread, which is woken for it. */
				left = frame_load_left(page, load);
				if (left != NULL) {
					element_runner = bind_element_runner(load->element);
					own_runner = bind_thread_runner();
					if (element_runner != own_runner) {
						frame_ring(page, element_runner);
						continue;
					}
				}
				*slot = NULL;
				frame_load_release(load);
				if (left != NULL && error == 0)
					error = frame_load_end_left(page, left);
			}
			continue;
		}

		/* A response of a frame of another thread is activated there, which is woken for it. */
		current = frame_load_current(load);
		if (current && load->ready) {
			element_runner = bind_element_runner(load->element);
			own_runner = bind_thread_runner();
			if (element_runner != own_runner) {
				frame_ring(page, element_runner);
				continue;
			}
		}

		/* A frame the document's end started waits for the next task. */
		if (current && load->ready && page->frames_held)
			continue;

		/* Removed, adopted, reinserted and superseded sources cannot activate a stale response. */
		if (!current || load->ready) {
			/* Remove the task's public slot before execution can cause another checkpoint. */
			*slot = NULL;
			if (current && error == 0) {
				/* Its scripts may ask about it while it is out of the list. */
				load->outer = page->frame_activating;
				page->frame_activating = load;
				error = frame_load_activate(load);
				page->frame_activating = load->outer;
				if (error != 0) {
					frame_load_release(load);
					continue;
				}

				/* A document that still waits keeps its task (and the loads above it wait). */
				if (load->step != FRAME_STEP_NONE) {
					slot = wb_vector_at(&page->frame_loads, index);
					*slot = load;
					continue;
				}
			}

			/* Releases the terminal record after its callbacks have unwound. */
			frame_load_release(load);
		}
	}

	/* The parsed documents whose frames are all loaded now finish (their load events), deepest first. */
	if (error == 0)
		error = frame_load_finish_held(page);

	/* Compact only after the snapshot so callbacks never change an outstanding loop index. */
	kept = 0;
	for (index = 0; index < page->frame_loads.count; index++) {
		slot = wb_vector_at(&page->frame_loads, index);
		if (*slot != NULL) {
			load = *slot;
			slot = wb_vector_at(&page->frame_loads, kept);
			*slot = load;
			kept++;
		}
	}

	/* Restore ordinary task execution even when allocation or interpretation failed. */
	page->frame_loads.count = kept;
	page->frames_running = 0;
	if (error != 0)
		return error;

	/* Succeeded: every ready task in this snapshot has a terminal outcome. */
	return 0;
}

/* Releases one owning C task after suppressing its still-pending callback. */
static void
frame_load_release(
	struct frame_load *load)
{
	/* Cancellation never runs a callback and precedes removal of its native owner root. */
	if (load->request != NULL)
		net_request_cancel(load->request);

	/* Drops the stable native roots before releasing copied response storage. */
	if (load->asked_rooted)
		vm_heap_remove_root(load->page->heap, (struct vm_cell **)&load->asked_document);
	vm_heap_remove_root(load->page->heap, (struct vm_cell **)&load->element);
	net_response_release(&load->response);
	wb_buffer_release(&load->ancestor_origins);
	wb_buffer_release(&load->requested);
	wb_buffer_release(&load->stopped);
	free(load->rules);
	free(load->inherited);
	free(load->fragment_url);
	free(load->referrer);
	free(load->made_referrer);
	free(load->text_directive);
	free(load->blank_url);
	free(load);

	/* Succeeded: neither loader nor heap retains this task record. */
	return;
}

/* Copies a borrowed response without invoking VM allocation, script or events. */
static void
frame_load_done(
	void *context,
	struct net_request *request)
{
	struct frame_load *load;
	const struct net_response *response;
	const char *stopped;
	int error;

	/* Loader request storage ceases to belong to this task on completion. */
	load = context;
	load->request = NULL;

	/* A redirect that the rules refused is kept before the failure it also is. */
	stopped = net_request_stopped(request);
	if (stopped != NULL) {
		error = wb_buffer_append_string(&load->stopped, stopped);
		if (error != 0)
			load->error = error;
		load->ready = 1;
		return;
	}
	error = net_request_error(request);
	if (error != 0) {
		load->error = error;
		load->ready = 1;
		return;
	}

	/* Copies actual response metadata while the loader still owns the borrowed bytes. */
	net_request_timing(request, &load->timing);
	load->posted = net_request_posted(request);
	response = net_request_response(request);
	load->response.status = response->status;
	error = wb_buffer_append(&load->response.url, response->url.data, response->url.length);
	if (error != 0) {
		load->error = error;
		load->ready = 1;
		return;
	}

	/* Copies the declaration independently of the final URL. */
	error = wb_buffer_append(&load->response.content_type, response->content_type.data, response->content_type.length);
	if (error != 0) {
		load->error = error;
		load->ready = 1;
		return;
	}

	/* Copies the complete body before marking the response ready. */
	error = wb_buffer_append(&load->response.body, response->body.data, response->body.length);
	if (error != 0) {
		load->error = error;
		load->ready = 1;
		return;
	}

	/* Copies the header lines, which tell whether the document may be shown in a frame. */
	error = wb_buffer_append(&load->response.headers, response->headers.data, response->headers.length);
	if (error != 0) {
		load->error = error;
		load->ready = 1;
		return;
	}

	/* Ready means the next outer Page checkpoint may inspect the real response outcome. */
	load->error = error;
	load->ready = 1;

	/* Succeeded: the callback has queued only native C work. */
	return;
}

/*
 * The window that navigated a frame, as its load takes it: the origin the navigation kept, or one no one shares
 * (stored in unknown) when none was kept, so a blank document of such a navigation is never given another's origin.
 */
static const struct bind_origin *
frame_load_scripted(
	const struct dom_element *element,
	struct bind_origin *unknown)
{
	if (element->child_initiator != NULL)
		return element->child_initiator;
	bind_origin_opaque(unknown);
	return unknown;
}

/*
 * Walks each actual active Document iteratively, descending only bounded child contexts.
 * asked gathers the elements whose documents are to hear beforeunload before their load starts
 * (neither started nor walked now); NULL starts every load.
 */
static int
frame_load_scan(
	struct page *page,
	struct bind_window *window,
	struct wb_vector *asked)
{
	struct vm_string *target;
	int starts;
	int taken;
	int asks;
	int asked_already;
	struct dom_embedder_cursor cursor;
	struct dom_element *element;
	struct vm_string *source;
	struct vm_realm *child;
	struct bind_window *nested;
	int same;
	int error;

	/* Retired owners and maximum-depth contexts create no further child tasks. */
	if (window->detached || window->context_depth >= 64U)
		return 0;

	/* No script executes during source scanning, so the list of the document's frames stays as it is. */
	for (element = dom_embedder_first(&cursor, window->document); element != NULL; element = dom_embedder_next(&cursor)) {
		/* What a load of the element would start from now, if one would. */
		starts = frame_load_due(element, &source, &target, &same);

		/* A fragment of the document shown is gone to in place: nothing loads, and nothing is left. */
		if (starts && element->child_load_seen) {
			error = frame_load_fragment(page, element, target, !same, &taken);
			if (error != 0)
				return error;
			if (taken)
				starts = 0;
		}

		/* Those of a navigation a script made heard beforeunload when it was made. */
		asked_already = 0;
		if (starts && element->child_unload_asked && target == element->child_navigation) {
			element->child_unload_asked = 0;
			asked_already = 1;
		}

		/* The documents it would replace hear beforeunload first: it waits for the next scan, its documents not walked. */
		if (starts && asked != NULL && !asked_already) {
			asks = frame_load_asks(element, target);
			if (asks) {
				error = wb_vector_push(asked, &element);
				if (error != 0)
					return error;
				continue;
			}
		}

		/* The load starts. */
		if (starts) {
			error = frame_load_begin(page, element, source, same);
			if (error != 0)
				return error;
		}

		/* Descend through the current real child, never an unverified URL alias. */
		child = (struct vm_realm *)element->child_context;
		if (child != NULL) {
			nested = child->host;
			if (nested != NULL) {
				/* A script closed the stream of a written document whose load its element has not heard. */
				if (!starts &&
				    nested->stream_ended == 1 &&
				    element->child_loaded_epoch == element->child_epoch) {
					error = frame_load_stream_queue(page, element, nested);
					if (error != 0)
						return error;
				}

				/* Walks the frames of the document shown. */
				error = frame_load_scan(page, nested, asked);
				if (error != 0)
					return error;
			}
		}
	}

	/* Succeeded: connected changed sources now have native pending records. */
	return 0;
}

/*
 * Tells whether a load of an iframe, an object or an embed would start now: its source attribute changed, or a script
 * navigated it.  Gives the attribute it shows (NULL for none), the source the load would start from, and whether the
 * attribute is the one it was loaded from.
 */
static int
frame_load_due(
	struct dom_element *element,
	struct vm_string **source,
	struct vm_string **target,
	int *same)
{
	struct vm_string *attribute;
	int script;

	/* Only real HTML embedding interfaces are listed.  Object data and iframe src are ordinary live native attributes. */
	attribute = dom_embedder_source(element);

	/* String equality prevents reloading when an unchanged attribute has a new allocation. */
	*same = 0;
	if (attribute == element->child_attribute) {
		*same = 1;
	} else if (attribute != NULL && element->child_attribute != NULL) {
		*same = vm_string_equal(attribute, element->child_attribute);
	}
	*source = attribute;

	/* A value given since the last load took one is loaded again, the same value too. */
	if (element->child_load_seen && element->child_set)
		*same = 0;

	/*
	 * A javascript: src on an already-seen iframe is queued as a task on
	 * attribute mutation rather than started as a navigation by the scan.
	 */
	if (element->tag == DOM_TAG_IFRAME &&
	    element->child_load_seen &&
	    !*same &&
	    attribute != NULL &&
	    dom_attribute_ascii(element, "srcdoc") == NULL) {
		script = 0;
		if (frame_source_script(element, attribute, NULL, &script) == 0 && script) {
			dom_embedder_source_take(element, attribute);
			*same = 1;
		}
	}

	/* The source a load would start from now (frame_load_begin's branches). */
	*target = attribute;
	if (!element->child_load_seen && element->child_navigation != NULL) {
		*target = element->child_navigation;
		return 1;
	}
	if (!element->child_load_seen || !*same)
		return 1;
	if (element->child_navigation != NULL && element->child_navigation != element->child_source) {
		*target = element->child_navigation;
		return 1;
	}

	/* Nothing to load. */
	return 0;
}

/*
 * Tells whether a load from an element's source attribute (source) takes the
 * place of the history entry the frame is at: an object's or an embed's always,
 * an iframe's when it names the URL the document shown has now.
 */
static int
frame_load_replaces(
	struct dom_element *element,
	struct vm_string *source)
{
	struct bind_window *parent;
	struct bind_window *child;
	struct vm_string *srcdoc;
	struct wb_buffer now;
	struct wb_buffer location;
	int reached;
	int differs;
	int error;

	/* An object or an embed keeps one entry for what it shows. */
	if (element->tag != DOM_TAG_IFRAME)
		return 1;

	/* Only a document this page's thread shows, which the page can reach, tells its URL. */
	parent = element->node.document->view;
	if (source == NULL || parent == NULL || element->frame_remote != NULL)
		return 0;
	child = bind_frame_child(&element->node);
	if (child == NULL)
		return 0;
	reached = bind_window_reachable(parent, child);
	if (!reached)
		return 0;

	/* The document's URL now, and the address the load goes to (an iframe's srcdoc stands over its src). */
	wb_buffer_init(&now);
	wb_buffer_init(&location);
	srcdoc = dom_attribute_ascii(element, "srcdoc");
	error = bind_document_url(child->document, 0, &now);
	if (error == 0 && srcdoc != NULL)
		error = wb_buffer_append_string(&location, "about:srcdoc");
	else if (error == 0)
		error = frame_load_target_url(element, source, &location);

	/* An address that cannot be told is another one. */
	differs = 1;
	if (error == 0)
		differs = strcmp(wb_buffer_string(&location), wb_buffer_string(&now));
	wb_buffer_release(&now);
	wb_buffer_release(&location);
	if (differs != 0)
		return 0;

	/* Succeeded: the same address is loaded again. */
	return 1;
}

/*
 * Starts the load frame_load_due tells of, taking in the attribute it was
 * given.  Returns 0 or an errno value.
 */
static int
frame_load_begin(
	struct page *page,
	struct dom_element *element,
	struct vm_string *source,
	int same)
{
	struct bind_origin unknown;
	int replaces;
	int error;

	/* A frame a script navigated before its first load starts at that location: its initial about:blank never loads. */
	if (!element->child_load_seen && element->child_navigation != NULL) {
		dom_embedder_source_take(element, source);
		error = frame_load_start(page, element, element->child_navigation, frame_load_scripted(element, &unknown));
		return error;
	}

	/* A changed attribute replaces where a script in the child navigated it. */
	if (!element->child_load_seen || !same) {
		dom_embedder_source_take(element, source);
		element->child_navigation = NULL;
		element->child_unload_asked = 0;
		free(element->child_post);
		element->child_post = NULL;
		replaces = frame_load_replaces(element, source);
		bind_session_ask(element, replaces);
		error = frame_load_start(page, element, source, NULL);
		return error;
	}

	/* The child navigated itself: its new location loads, the attribute unchanged. */
	error = frame_load_start(page, element, element->child_navigation, frame_load_scripted(element, &unknown));
	return error;
}

/*
 * Starts, in a window's document and its frames', each load of an iframe whose source names the object URL (an
 * object or embed reads its data after the script, as other browsers do).  One whose documents would hear
 * beforeunload first is left to the scan, which asks them (and then reads the URL as it finds it).
 */
static void
frame_load_leaving(
	struct page *page,
	struct bind_window *window,
	const char *url)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *element;
	struct vm_string *source;
	struct vm_string *target;
	struct vm_realm *child;
	struct wb_buffer text;
	size_t length;
	int starts;
	int same;
	int asks;
	int differs;
	int named;

	/* Retired owners and maximum-depth contexts create no further child tasks. */
	if (window->detached || window->context_depth >= 64U)
		return;

	length = strlen(url);
	for (element = dom_embedder_first(&cursor, window->document); element != NULL; element = dom_embedder_next(&cursor)) {
		/* A load about to start from the URL (with or without a fragment) starts now. */
		starts = frame_load_due(element, &source, &target, &same);
		named = 0;
		if (starts && target != NULL && element->tag == DOM_TAG_IFRAME) {
			wb_buffer_init(&text);
			if (vm_string_to_utf8(target, &text) == 0 && text.length >= length) {
				differs = strncmp(wb_buffer_string(&text), url, length);
				named = differs == 0 && (text.length == length || wb_buffer_string(&text)[length] == '#');
			}
			wb_buffer_release(&text);
		}
		if (named) {
			asks = frame_load_asks(element, target);
			if (asks && element->frame_remote == NULL)
				asks = bind_windows_hear_unload(page->windows);
			if (!asks && frame_load_begin(page, element, source, same) != 0)
				return;
		}

		/* The frames of the document shown. */
		child = (struct vm_realm *)element->child_context;
		if (child != NULL && child->host != NULL)
			frame_load_leaving(page, child->host, url);
	}
}

/*
 * Queues a record of an element that fetches nothing and is ready, which the
 * next checkpoint activates; *made is it, for the caller to say what it does.
 * Returns 0 or an errno value.
 */
static int
frame_load_queue(
	struct page *page,
	struct dom_element *element,
	struct frame_load **made)
{
	struct frame_load *load;
	int error;

	/* A stable allocated slot owns the temporary embedding element root. */
	load = calloc(1, sizeof(*load));
	if (load == NULL)
		return ENOMEM;

	/* It takes the element's generation, and has nothing to wait for. */
	load->page = page;
	load->element = element;
	load->epoch = element->child_epoch;
	load->ready = 1;
	load->navigation_type = "navigate";

	/* The buffers every record releases. */
	net_response_init(&load->response);
	wb_buffer_init(&load->ancestor_origins);
	wb_buffer_init(&load->requested);
	wb_buffer_init(&load->stopped);

	/* The element stays while the task does. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&load->element);
	if (error != 0) {
		net_response_release(&load->response);
		free(load);
		return error;
	}

	/* Publishes the task for the next checkpoint. */
	error = wb_vector_push(&page->frame_loads, &load);
	if (error != 0) {
		frame_load_release(load);
		return error;
	}

	/* Succeeded: the task is queued. */
	*made = load;
	return 0;
}

/*
 * Writes into location the address a source or a navigation of the element
 * names, resolved against the base of the element's document.  Returns 0 or
 * the error.
 */
static int
frame_load_target_url(
	struct dom_element *element,
	struct vm_string *target,
	struct wb_buffer *location)
{
	struct net_url base;
	struct net_url parsed;
	struct wb_buffer raw;
	int error;

	wb_buffer_init(&raw);
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));

	/* The text, resolved and written out again. */
	error = vm_string_to_utf8(target, &raw);
	if (error != 0)
		goto done;
	error = bind_reflection_base(element->node.document, &base);
	if (error != 0)
		goto done;
	error = net_url_parse(wb_buffer_string(&raw), raw.length, &base, &parsed);
	if (error != 0)
		goto done;
	error = net_url_serialize(&parsed, 0, location);
	if (error == 0)
		error = bind_csp_upgrade(element->node.document->view, location);

done:
	net_url_release(&base);
	net_url_release(&parsed);
	wb_buffer_release(&raw);
	return error;
}

/* Tells whether location names a fragment of the address now: they differ only from "#" on. */
static int
frame_load_beside(
	const char *location,
	const char *now)
{
	const char *hash;
	size_t length;
	int differs;

	/* Only the fragment may differ. */
	hash = strchr(location, '#');
	if (hash == NULL)
		return 0;
	length = strcspn(now, "#");
	if ((size_t)(hash - location) != length)
		return 0;
	differs = strncmp(location, now, length);
	if (differs != 0)
		return 0;

	/* Succeeded: the same address but for the fragment. */
	return 1;
}

/*
 * Queues the going to a fragment of the document an element shows, when target
 * names one (the address of that document but for what follows "#"): nothing is
 * fetched and the document stays.  attribute says that target is the element's
 * attribute, not where a script in its child went.  *taken is 1 when it was
 * queued, or asked of the frame of another agent the element shows.  Returns 0
 * or ENOMEM.
 */
static int
frame_load_fragment(
	struct page *page,
	struct dom_element *element,
	struct vm_string *target,
	int attribute,
	int *taken)
{
	struct frame_load *load;
	struct bind_window *child;
	struct vm_string *srcdoc;
	struct wb_buffer now;
	struct wb_buffer location;
	char *fragment;
	int traversing;
	int beside;
	int remote;
	int error;

	/* Nothing to go to. */
	*taken = 0;
	if (target == NULL)
		return 0;

	/* A frame of another agent is asked through the view (one the view cannot ask is loaded). */
	remote = 0;
	if (element->frame_remote != NULL) {
		if (page->frame_calls == NULL || page->frame_calls->remote_fragment == NULL)
			return 0;
		remote = 1;
	}

	/* A document this page's thread shows is moved in place, and a blank one once its first load ended (any other of a fallback base of its own is loaded). */
	child = NULL;
	if (!remote) {
		child = bind_frame_child(&element->node);
		if (child == NULL || child->detached)
			return 0;
		if (child->document->resource_url == NULL && !child->element_loaded)
			return 0;
		if (child->document->resource_url != NULL && child->base_url != NULL)
			return 0;
	}

	/* A form's POST, a revalidating reload and a traversal load, and so does one that could not move. */
	if (element->child_post != NULL || element->child_revalidate || element->child_whole)
		return 0;
	traversing = bind_session_traversing(element);
	if (traversing)
		return 0;

	/* An iframe's srcdoc stands over its src. */
	if (attribute && element->tag == DOM_TAG_IFRAME) {
		srcdoc = dom_attribute_ascii(element, "srcdoc");
		if (srcdoc != NULL)
			return 0;
	}
	wb_buffer_init(&now);
	wb_buffer_init(&location);

	/* The address target names, and that of the document shown. */
	error = frame_load_target_url(element, target, &location);
	if (error != 0)
		goto done;

	/* The frame of another agent keeps the URL its document has now with its history. */
	if (remote)
		error = bind_session_url(element, &now);
	else
		error = bind_document_url(child->document, 0, &now);
	if (error != 0)
		goto done;

	/* Only the fragment may differ. */
	beside = frame_load_beside(wb_buffer_string(&location), wb_buffer_string(&now));
	if (!beside)
		goto done;

	/* The frame of another agent is asked; this page queues nothing. */
	if (remote) {
		frame_load_fragment_ask(page, element, wb_buffer_string(&location), target, attribute, taken);
		goto done;
	}

	/* The record keeps the address, and the source is taken in so that the next scan loads nothing. */
	fragment = strdup(wb_buffer_string(&location));
	if (fragment == NULL) {
		error = ENOMEM;
		goto done;
	}
	error = frame_load_queue(page, element, &load);
	if (error != 0) {
		free(fragment);
		goto done;
	}
	load->fragment_url = fragment;
	load->fragment_attribute = attribute;
	load->fragment_replace = 0;
	if (!attribute)
		load->fragment_replace = bind_session_asked_replace(element);
	if (attribute) {
		dom_embedder_source_take(element, target);
	} else {
		element->child_source = target;
		dom_node_barrier(&element->node, target);
	}

	*taken = 1;

done:
	wb_buffer_release(&now);
	wb_buffer_release(&location);

	/* An address that does not resolve is left to the load. */
	if (error == ENOMEM)
		return ENOMEM;
	return 0;
}

/*
 * Asks the frame of another agent an element shows to go to url, a fragment of
 * its document.  A load on its way ends (the generation moves), and the
 * frame's answer (page_remote_fragment_done) tells how it went.  *taken is 1
 * when it was asked: a frame that could not be asked is loaded.
 */
static void
frame_load_fragment_ask(
	struct page *page,
	struct dom_element *element,
	const char *url,
	struct vm_string *target,
	int attribute,
	int *taken)
{
	int replace;
	int error;

	/* Who asks decides what becomes of the history entry. */
	replace = 0;
	if (!attribute)
		replace = bind_session_asked_replace(element);
	if (element->tag != DOM_TAG_IFRAME)
		replace = 1;

	/* The load on its way is not taken, and the answer is told from that of a later request by the generation. */
	element->child_epoch++;
	element->child_loaded_epoch = element->child_epoch;

	/* The frame takes the request; one that cannot is given back what was asked, and is loaded. */
	error = page->frame_calls->remote_fragment(page->frame_calls_context, element, url, attribute, replace);
	if (error != 0) {
		bind_session_ask(element, replace);
		return;
	}

	/* The source is taken in so that the next scan loads nothing. */
	if (attribute) {
		dom_embedder_source_take(element, target);
	} else {
		element->child_source = target;
		dom_node_barrier(&element->node, target);
	}

	*taken = 1;
}

/*
 * Has the next scan load an element's source whole: a fragment of it could not
 * be gone to.  attribute says that the source was the element's attribute.
 */
static void
frame_load_whole(
	struct dom_element *element,
	int attribute)
{
	element->child_whole = 1;
	if (attribute)
		element->child_attribute = NULL;
	else
		element->child_source = NULL;
}

/*
 * Goes to the fragment a record names inside the document an element shows.  A
 * document whose URL has changed since the record was made is not moved: the
 * source is no longer taken in, so that the next checkpoint loads it whole.
 * An element whose document the page cannot reach hears load when the loaded
 * document went there.  Returns 0, ENOMEM, or a fatal status.
 */
static int
frame_load_fragment_go(
	struct frame_load *load)
{
	struct dom_element *element;
	struct bind_window *parent;
	struct bind_window *window;
	struct bind_window *after;
	struct wb_buffer now;
	int reached;
	int current;
	int beside;
	int moved;
	int how;
	int error;

	/* The element's window and the document it shows. */
	element = load->element;
	parent = element->node.document->view;
	window = bind_frame_child(&element->node);
	if (parent == NULL || window == NULL)
		return 0;

	/* The document's address, which scripts may have changed since the record was made. */
	wb_buffer_init(&now);
	error = bind_document_url(window->document, 0, &now);
	if (error != 0) {
		wb_buffer_release(&now);
		return error;
	}
	beside = frame_load_beside(load->fragment_url, wb_buffer_string(&now));
	wb_buffer_release(&now);

	/* Not a fragment of it any more: the source is loaded whole. */
	if (!beside) {
		current = frame_load_current(load);
		if (!current)
			return 0;
		frame_load_whole(element, load->fragment_attribute);
		frame_ring(load->page, NULL);
		return 0;
	}

	/* Who asks decides what becomes of the history entry. */
	how = BIND_FRAGMENT_FOREIGN;
	reached = bind_window_reachable(parent, window);
	if (reached)
		how = BIND_FRAGMENT_OWN;
	if (load->fragment_replace || element->tag != DOM_TAG_IFRAME)
		how = BIND_FRAGMENT_REPLACE;
	error = bind_frame_fragment(window, load->fragment_url, how, &moved);
	if (error != 0)
		return error;

	/* load is heard of a document that moved, once it has loaded, where the page cannot reach it. */
	if (!moved)
		return 0;
	current = frame_load_current(load);
	if (!current)
		return 0;
	after = bind_frame_child(&element->node);
	if (after != window || !window->load_ended)
		return 0;
	reached = bind_window_reachable(parent, window);
	if (reached)
		return 0;
	error = frame_load_tell_element(parent, element);
	if (error != 0)
		return error;

	/* Succeeded: the element has heard. */
	return 0;
}

/* Makes the task that fires the load of a written document whose stream was closed. */
static int
frame_load_stream_queue(
	struct page *page,
	struct dom_element *element,
	struct bind_window *window)
{
	struct frame_load *load;
	int error;

	/* It takes the generation of the written document. */
	error = frame_load_queue(page, element, &load);
	if (error != 0)
		return error;
	load->stream = 1;

	/* The page holds the load now, so no scan makes another. */
	window->stream_ended = 2;

	/* Succeeded: the task is queued. */
	return 0;
}

/* Tells whether an embedder element is an HTML <object> or <embed>. */
static int
frame_load_is_object(
	const struct dom_element *element)
{
	if (element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED)
		return 1;

	return 0;
}

/* Tells whether a source names nothing: every unit is an HTML space (TAB, LF, FF, CR, SPACE), or there are none. */
static int
frame_load_blank(
	const struct vm_string *source)
{
	uint16_t unit;
	size_t index;

	/* Any other unit names something. */
	for (index = 0; index < source->length; index++) {
		unit = vm_string_at(source, index);
		if (unit != 0x09U && unit != 0x0aU && unit != 0x0cU && unit != 0x0dU && unit != 0x20U)
			return 0;
	}

	/* Only spaces, or empty. */
	return 1;
}

/*
 * Tells whether a navigation of an iframe to about:srcdoc may load the
 * srcdoc text again, which gets its parent's origin: a window of the
 * parent's origin started it, or the element's sandbox gives what loads
 * there an opaque origin.  A window of another origin does not run the
 * parent's srcdoc as the parent.
 */
static int
frame_srcdoc_again(
	struct dom_element *element,
	const struct bind_origin *initiator)
{
	struct bind_window *parent;

	/* Only a frame of a live document. */
	parent = element->node.document->view;
	if (parent == NULL || parent->detached)
		return 0;

	/* Whatever the element's sandbox holds has an opaque origin. */
	if ((bind_frame_sandbox_flags(element) & BIND_SANDBOX_ORIGIN) != 0U)
		return 1;
	return bind_origin_same(initiator, bind_window_origin(parent));
}

/* Notes the document that holds the frame as the one that led to its srcdoc document, which document.referrer tells by its policy.  Returns 0, or ENOMEM. */
static int
frame_load_srcdoc_referrer(
	struct frame_load *load,
	int policy)
{
	struct wb_buffer text;
	int error;

	wb_buffer_init(&text);
	error = bind_window_referrer_url(load->element->node.document->view, &text);
	if (error == 0 && text.length != 0) {
		load->referrer = strdup(wb_buffer_string(&text));
		if (load->referrer == NULL)
			error = ENOMEM;
	}
	load->referrer_policy = policy;
	wb_buffer_release(&text);
	return error;
}

/*
 * Starts one real source attempt with a stable native owner and copied
 * complete URL.  initiator is the origin of the window that navigated the
 * frame to source (NULL: source is the element's attribute); such a source
 * is a URL, which loads the srcdoc text only when it is about:srcdoc.
 * What a form posted with that navigation goes with this attempt alone.
 */
static int
frame_load_start(
	struct page *page,
	struct dom_element *element,
	struct vm_string *source,
	const struct bind_origin *initiator)
{
	struct bind_container *maker;
	struct bind_post *post;
	int error;

	/* A navigation asked for while this one starts brings its own. */
	post = NULL;
	if (initiator != NULL) {
		post = element->child_post;
		element->child_post = NULL;
	}

	/* What the document of an iframe's own source takes, noted when the source was given; a source nothing noted is given now. */
	maker = NULL;
	error = 0;
	if (initiator == NULL && element->tag == DOM_TAG_IFRAME) {
		if (element->frame_source == NULL)
			error = bind_frame_source_note(element->node.document->view, element);
		maker = element->frame_source;
		element->frame_source = NULL;
	}

	/* The loader copies what it sends. */
	if (error == 0)
		error = frame_load_send(page, element, source, initiator, maker, post);
	free(maker);
	free(post);
	return error;
}

/* Carries out frame_load_start, posting post (NULL: the source is fetched with GET). */
static int
frame_load_send(
	struct page *page,
	struct dom_element *element,
	struct vm_string *source,
	const struct bind_origin *initiator,
	const struct bind_container *maker,
	const struct bind_post *post)
{
	struct frame_load *load;
	size_t policies;
	struct net_url base;
	struct net_url parsed;
	struct wb_buffer raw;
	struct wb_buffer location;
	struct wb_buffer blank_url;
	struct bind_window *child;
	int blank;
	int srcdoc;
	int allowed;
	int permitted;
	int recursive;
	int remote;
	int revalidate;
	int traversing;
	int malformed;
	int script;
	int object_url;
	int nothing;
	int object;
	int error;

	/* The policies the document that holds the frame had when the source was given, or all it has now. */
	policies = SIZE_MAX;
	if (maker != NULL)
		policies = maker->policies;

	/* Whether this load is a reload, taken by it alone. */
	revalidate = element->child_revalidate;
	element->child_revalidate = 0;

	/* Any earlier image watch on this object or embed belongs to the previous source. */
	if (frame_load_is_object(element))
		page_images_object_unwatch(page, element);

	/* A frame more than the page may have gets no browsing context (an object without data gets none to count). */
	if (element->tag == DOM_TAG_IFRAME || (source != NULL && !frame_load_blank(source))) {
		error = bind_frame_admit(element->node.document->view, element);
		if (error != 0)
			return 0;
	}

	/* An iframe gets its thread before its first document, where the embedder gives them (one it refuses gets no document). */
	if (element->tag == DOM_TAG_IFRAME && page->frame_calls != NULL && element->frame_thread == NULL) {
		error = page_frame_attach(page, element);
		if (error != 0)
			return 0;
	}

	/* Publish attempted source identity before any callback or recursively observed checkpoint. */
	element->child_source = source;
	dom_node_barrier(&element->node, source);
	element->child_whole = 0;
	element->child_load_seen = 1;
	element->child_epoch++;
	bind_frame_container_note(element, 0);
	blank = FRAME_BLANK_NOT;
	wb_buffer_init(&blank_url);
	srcdoc = initiator == NULL && element->tag == DOM_TAG_IFRAME && dom_attribute_ascii(element, "srcdoc") != NULL;

	/* A navigation to about:srcdoc (a traversal back to that entry, say) loads the attribute's text again, where it may. */
	if (initiator != NULL && element->tag == DOM_TAG_IFRAME && dom_attribute_ascii(element, "srcdoc") != NULL &&
	    vm_string_equal_ascii(source, "about:srcdoc") && frame_srcdoc_again(element, initiator)) {
		srcdoc = 1;
		source = dom_attribute_ascii(element, "srcdoc");
	}
	if (srcdoc) {
		/* The document is the attribute's text, given as the frame's own resource. */
		blank = FRAME_BLANK_NOT;
	} else if (element->tag == DOM_TAG_IFRAME) {
		/* Absence, empty source and about:blank use the genuine initial blank owner. */
		error = frame_source_blank(element, source, &blank, &blank_url);
		if (error != 0) {
			wb_buffer_release(&blank_url);
			return error;
		}

		/* A fragment of the blank document the frame shows loads nothing; over any other document it is loaded. */
		child = bind_frame_child(&element->node);
		if (blank == FRAME_BLANK_FRAGMENT && (child == NULL || child->document->resource_url == NULL))
			blank = FRAME_BLANK_NOT;
	}

	/*
	 * Objects without a usable data source have no resource to navigate: one
	 * that shows a document leaves it.
	 */
	nothing = 0;
	object = frame_load_is_object(element);
	if (!blank && !srcdoc && (source == NULL || frame_load_blank(source))) {
		if (element->child_context == NULL) {
			wb_buffer_release(&blank_url);
			return 0;
		}
		nothing = 1;
	} else if (object && element->child_context != NULL && vm_string_equal_ascii(source, "about:blank")) {
		nothing = 1;
	}

	/* Resolve actual source text using this Document's base, before allocating request storage. */
	wb_buffer_init(&raw);
	wb_buffer_init(&location);
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));
	error = 0;
	permitted = 1;
	malformed = 0;

	/*
	 * A javascript: URL of the element's own attribute runs in the frame on
	 * its initial load.  Only the attribute's: a navigation a window asked
	 * of the frame is judged where it was asked.
	 */
	script = 0;
	if (initiator == NULL && element->tag == DOM_TAG_IFRAME && !blank && !srcdoc && !nothing) {
		error = frame_source_script(element, source, &location, &script);
		if (error != 0)
			goto release_urls;
	}
	allowed = blank || srcdoc || script || nothing;
	if (!blank && !srcdoc && !script && !nothing) {
		error = vm_string_to_utf8(source, &raw);
		if (error != 0)
			goto release_urls;

		/* Uses this Document's actual base before resolving source text. */
		if (maker != NULL)
			error = net_url_parse(maker->base, strlen(maker->base), NULL, &base);
		else
			error = bind_reflection_base(element->node.document, &base);
		if (error != 0)
			goto release_urls;

		/* Parses the source against the validated native base. */
		error = net_url_parse(wb_buffer_string(&raw), raw.length, &base, &parsed);
		if (error == EINVAL && (object || element->tag == DOM_TAG_IFRAME)) {
			/* The load's own task tells an object that its URL is none, and gives an iframe an empty document. */
			malformed = 1;
			allowed = 1;
			error = 0;
			goto release_urls;
		}

		/* Any other failure starts no load. */
		if (error != 0)
			goto release_urls;

		/* Copies the complete request location before checking origin. */
		error = net_url_serialize(&parsed, 0, &location);
		if (error != 0)
			goto release_urls;

		/* The embedding document's policies may ask for it over a secure connection. */
		error = bind_csp_upgrade(element->node.document->view, &location);
		if (error != 0)
			goto release_urls;

		/* Allows the profile of addresses a nested document may come from. */
		error = frame_load_allowed(element->node.document, &location, 1, &allowed);
		if (error != 0)
			goto release_urls;

		/* A document the frame would show for a second time among its ancestors is not loaded. */
		if (allowed) {
			error = frame_load_recursive(page, element, &location, &recursive);
			if (error != 0)
				goto release_urls;
			if (recursive)
				allowed = 0;
		}

		/*
		 * The embedding document's policies may refuse the URL: nothing is fetched, and the frame then shows an empty
		 * document.  An object fails instead, one of another origin too.
		 */
		if (allowed || frame_load_is_object(element)) {
			error = frame_load_csp(element, policies, 0, wb_buffer_string(&location), NULL, &permitted);
			if (error != 0)
				goto release_urls;
			if (!permitted)
				allowed = 1;
		}

		/* Nor is a page sent in the clear fetched into one that came over https: the frame keeps the document it has. */
		if (allowed && permitted) {
			error = frame_load_mixed(page, element, &location, &allowed);
			if (error != 0)
				goto release_urls;
		}
	}

release_urls:

	/* Syntax and unsupported origin refusals do not expose a normal foreign Document. */
	net_url_release(&base);
	net_url_release(&parsed);
	wb_buffer_release(&raw);
	if (error == 0 && !allowed && object && element->child_context != NULL) {
		/* An object that shows a document leaves it when the new one may not be shown. */
		nothing = 1;
		allowed = 1;
	}
	if (error != 0 || !allowed) {
		wb_buffer_release(&blank_url);
		wb_buffer_release(&location);
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* A stable allocated slot owns the temporary embedding element root. */
	load = calloc(1, sizeof(*load));
	if (load == NULL) {
		wb_buffer_release(&blank_url);
		wb_buffer_release(&location);
		return ENOMEM;
	}

	/* A blank document's URL is the load's own copy. */
	if (blank) {
		load->blank_url = strdup(wb_buffer_string(&blank_url));
		if (load->blank_url == NULL) {
			wb_buffer_release(&blank_url);
			wb_buffer_release(&location);
			free(load);
			return ENOMEM;
		}
	}
	wb_buffer_release(&blank_url);

	/* Initialize owning response buffers before any request can complete synchronously. */
	load->page = page;
	load->element = element;
	load->epoch = element->child_epoch;
	load->blank = blank != FRAME_BLANK_NOT;
	load->srcdoc = srcdoc;
	load->policies = policies;
	load->script = script;
	load->nothing = nothing;
	load->malformed = malformed;
	if (blank && initiator != NULL) {
		load->initiator = *initiator;
		load->initiated = 1;
	}

	/* A reload of the frame, a step in its history, or any other load. */
	traversing = bind_session_traversing(element);
	load->navigation_type = "navigate";
	if (revalidate)
		load->navigation_type = "reload";
	else if (traversing)
		load->navigation_type = "back_forward";

	/* The buffers its response fills. */
	net_response_init(&load->response);
	wb_buffer_init(&load->ancestor_origins);
	wb_buffer_init(&load->requested);
	wb_buffer_init(&load->stopped);
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&load->element);
	if (error != 0) {
		wb_buffer_release(&location);
		net_response_release(&load->response);
		free(load->blank_url);
		free(load);
		return error;
	}

	/* Real asynchronous web loading is required; no synchronous HTTP fallback blocks the Page. */
	remote = page_net_is_remote(wb_buffer_string(&location));
	object_url = strncmp(wb_buffer_string(&location), "blob:", 5U) == 0;
	if (!blank && !srcdoc && !nothing)
		error = wb_buffer_append(&load->requested, location.data, location.length);
	if (error != 0) {
		wb_buffer_release(&location);
		frame_load_release(load);
		return error;
	}

	/* The policies of a document that has no response to give it any, as they are when its load starts. */
	if (!nothing)
		error = frame_load_note_policies(load, wb_buffer_string(&location), initiator, maker);
	if (error != 0) {
		wb_buffer_release(&location);
		frame_load_release(load);
		return error;
	}

	/* The response, or what stands for it. */
	if (blank || script || nothing) {
		load->ready = 1;
	} else if ((malformed || !permitted) && object) {
		/* Nothing is fetched: an object hears error, and an embed nothing of it. */
		load->unshown = 1;
		load->error = EINVAL;
		load->ready = 1;
	} else if (malformed || !permitted) {
		/* A refused URL is not fetched: an empty document stands for it at once. */
		load->ready = 1;
		error = frame_load_refuse(load);
		if (error != 0) {
			wb_buffer_release(&location);
			frame_load_release(load);
			return error;
		}
	} else if (srcdoc) {
		/* The srcdoc text is the response: HTML at about:srcdoc. */
		load->ready = 1;
		error = vm_string_to_utf8(source, &load->response.body);
		if (error == 0)
			error = wb_buffer_append_string(&load->response.url, "about:srcdoc");
		if (error == 0)
			error = wb_buffer_append_string(&load->response.content_type, "text/html;charset=utf-8");
		if (error == 0 && maker != NULL)
			error = frame_load_srcdoc_referrer(load, maker->referrer_policy);
		if (error != 0) {
			wb_buffer_release(&location);
			frame_load_release(load);
			return error;
		}
		load->response.status = 200;
	} else if (remote && page->loader != NULL) {
		/* A frame's navigation: its SameSite cookies by the site of the documents above it, started by the one that holds it. */
		struct net_send send;
		struct wb_buffer origins;
		struct wb_buffer site;
		struct wb_buffer parent;
		struct wb_buffer rules;
		struct wb_buffer headers;
		char *judged;
		int policy;

		memset(&send, 0, sizeof(send));
		judged = NULL;
		wb_buffer_init(&origins);
		wb_buffer_init(&site);
		wb_buffer_init(&parent);
		wb_buffer_init(&rules);
		wb_buffer_init(&headers);

		/*
		 * The document that holds the frame is the referrer of a load its source attribute starts, under the
		 * iframe's referrerpolicy when it names a valid one; a navigation of the frame's own document carries the
		 * referrer and policy of the document that started it.  The request is for a nested document.
		 */
		error = page_referrer_send(page, element->node.document->view, &parent, &send);
		if (initiator != NULL) {
			send.referrer = element->child_referrer;
			if (element->child_referrer_policy != 0)
				send.referrer_policy = element->child_referrer_policy;
		} else if (element->tag == DOM_TAG_IFRAME) {
			policy = bind_element_referrer_policy(element);
			if (policy != 0)
				send.referrer_policy = policy;
		}

		/*
		 * A navigation's SameSite cookies and Sec-Fetch-Site are judged from the window that made it (a traversal or
		 * reload of the history as that entry's load was), not from the one that holds the frame.
		 */
		if (error == 0)
			error = bind_session_load(element, initiator, wb_buffer_string(&location), post != NULL, &judged);
		if (judged != NULL && send.cookie_site != NULL)
			send.cookie_initiator = judged;
		/* What holds the document, which the request's Sec-Fetch-Dest names. */
		send.frame = NET_NESTED_IFRAME;
		if (element->tag == DOM_TAG_OBJECT)
			send.frame = NET_NESTED_OBJECT;
		else if (element->tag == DOM_TAG_EMBED)
			send.frame = NET_NESTED_EMBED;
		if (revalidate)
			send.cache = NET_CACHE_NO_CACHE;
		if (error == 0 && send.referrer != NULL) {
			load->referrer = strdup(send.referrer);
			if (load->referrer == NULL)
				error = ENOMEM;
		}
		load->referrer_policy = send.referrer_policy;
		if (error == 0 && send.cookie_site != NULL) {
			error = frame_ancestor_origins(page, element, &origins);
			if (error == 0)
				send.cookie_site = page_cookie_site_of(&site, NULL, (const char *)origins.data, origins.length);
		}

		/* The rules each redirect is asked of before it is followed (the loader copies the text). */
		if (error == 0)
			error = frame_load_hop_rules(page, element, &rules);

		/* A navigation a form asked for carries its form-action too; a load its attribute starts does not. */
		if (error == 0 && initiator != NULL && element->child_rules != NULL) {
			load->rules = strdup(element->child_rules);
			if (load->rules == NULL)
				error = ENOMEM;
			else
				error = wb_buffer_append_string(&rules, load->rules);
		}
		if (error == 0 && rules.length != 0) {
			send.hop_check = bind_csp_hop_refused;
			send.hop_rules = wb_buffer_string(&rules);
		}

		/* A form's post to the frame, from the origin of the window that submitted it. */
		if (error == 0 && post != NULL)
			error = page_post_fill(&send, &headers, post->content_type, post->body, post->length, initiator->text);
		if (error == 0)
			error = net_loader_client_send(page_client(page), wb_buffer_string(&location), NET_FETCH_DOCUMENT, &send, frame_load_done, load, &load->request);
		free(judged);
		wb_buffer_release(&origins);
		wb_buffer_release(&site);
		wb_buffer_release(&parent);
		wb_buffer_release(&rules);
		wb_buffer_release(&headers);
		if (error != 0) {
			wb_buffer_release(&location);
			frame_load_release(load);
			return error;
		}
	} else if (object_url && post == NULL) {
		/* An object URL's Blob is in the documents' own tables: nothing is fetched. */
		error = frame_load_blob(load, wb_buffer_string(&location), initiator);
		if (error != 0) {
			wb_buffer_release(&location);
			frame_load_release(load);
			return error;
		}
	} else if (!remote && post == NULL) {
		error = page_fetch_response(page_cookies(load->page), "about:blank", wb_buffer_string(&location), &load->response);
		if (error != 0) {
			/* A local resource refusal is the task outcome, not a setup failure. */
			load->error = error;
			error = 0;
		}

		/* Local completion is consumed by the same outer task as network completion. */
		load->ready = 1;
	} else {
		/* No loader for a web address, or a post to an address that is not one, which fetches nothing in its place. */
		load->error = ENOTSUP;
		load->ready = 1;
	}

	/* Store one task only after request setup has an explicit owning outcome. */
	wb_buffer_release(&location);

	/* Publishes the stable owning task after all request setup has succeeded. */
	error = wb_vector_push(&page->frame_loads, &load);
	if (error != 0) {
		frame_load_release(load);
		return error;
	}

	/* Succeeded: the actual response will be consumed at an outer checkpoint. */
	return 0;
}

/*
 * Gives the load of an object URL (blob:...) the Blob it names as its
 * response, read now from the tables of the origin that asks for it
 * (frame_load_blob_reader): one of another origin than the URL's maker reads
 * nothing.  A URL that names nothing there leaves the load's error, and the
 * frame keeps the document it has.  initiator is the origin of the window
 * that navigated the frame (NULL: the URL is the element's attribute).
 * Returns 0 with the load ready, or ENOMEM.
 */
static int
frame_load_blob(
	struct frame_load *load,
	const char *location,
	const struct bind_origin *initiator)
{
	struct dom_element *element;
	struct bind_window *holder;
	struct bind_window *reader;
	struct wb_buffer text;
	const char *referrer;
	int policy;
	int named;
	int error;

	/* The element's attribute is its document's; a navigation is the navigating window's. */
	element = load->element;
	holder = element->node.document->view;
	reader = holder;
	if (initiator != NULL)
		reader = frame_load_blob_reader(element, initiator);
	error = ENOENT;
	if (reader != NULL) {
		error = page_script_fetch_blob(load->page, reader, location, &load->response.body, &load->response.url,
		    &load->response.content_type, &load->response.status);
	}

	/* A Blob with no type is text, whatever it holds. */
	if (error == 0 && load->response.content_type.length == 0)
		error = wb_buffer_append_string(&load->response.content_type, "text/plain");

	/*
	 * What document.referrer reads is decided as for a fetched document: the holder's URL under the iframe's
	 * referrerpolicy for the element's attribute, and what the navigating document gave for a navigation.
	 */
	wb_buffer_init(&text);
	referrer = NULL;
	policy = 0;
	if (error == 0 && holder != NULL)
		policy = bind_window_referrer_policy(holder);
	if (error == 0 && holder != NULL && initiator == NULL) {
		error = bind_window_referrer_url(holder, &text);
		if (error == 0 && text.length != 0)
			referrer = wb_buffer_string(&text);
		named = 0;
		if (element->tag == DOM_TAG_IFRAME)
			named = bind_element_referrer_policy(element);
		if (named != 0)
			policy = named;
	} else if (error == 0 && initiator != NULL) {
		referrer = element->child_referrer;
		if (element->child_referrer_policy != 0)
			policy = element->child_referrer_policy;
	}

	/* The load keeps a copy, as the load of a fetched document does. */
	if (error == 0 && referrer != NULL) {
		load->referrer = strdup(referrer);
		if (load->referrer == NULL)
			error = ENOMEM;
	}
	load->referrer_policy = policy;
	wb_buffer_release(&text);
	if (error == ENOMEM)
		return error;

	/* Succeeded: the Blob, or why there is none, is the outcome of the load's task. */
	load->error = error;
	load->ready = 1;
	return 0;
}

/*
 * Finds the window whose object URLs a navigation of an element's frame
 * reads: the first of the initiator's origin among the document that holds
 * the frame, the ones above it, and then the frame's own (an opaque origin is
 * only its own document's).  NULL when none is of that origin.
 */
static struct bind_window *
frame_load_blob_reader(
	struct dom_element *element,
	const struct bind_origin *initiator)
{
	struct bind_window *window;
	int same;

	/* The holder of the frame, and what embeds it, nearest first. */
	window = element->node.document->view;
	while (window != NULL) {
		same = bind_origin_same(initiator, bind_window_origin(window));
		if (same)
			return window;
		if (window->frame == NULL)
			break;
		window = window->frame->node.document->view;
	}

	/* The frame's own document navigating itself. */
	window = bind_frame_child(&element->node);
	if (window == NULL)
		return NULL;
	same = bind_origin_same(initiator, bind_window_origin(window));
	if (!same)
		return NULL;

	/* Succeeded: the frame's own window is of the initiator's origin. */
	return window;
}

/*
 * Notes the policies the document of a load takes from the one that started it.  A data: or blob: URL has no response
 * to give any, so its document is under those of the document that started the load: the parent for the element's
 * attribute, and for a script's navigation the ones the navigation carried.  One that carried none (a traversal of
 * the history) takes the parent's, and those of the frame's own document too when that has the initiator's origin and
 * the parent's is another: both are kept, so the document is never under less than either.  A blank document a window
 * navigated the frame to is the same, but takes only the parent's when nothing was carried; the element's blank and
 * srcdoc documents take theirs when they are made.  Returns 0, or ENOMEM.
 */
static int
frame_load_note_policies(
	struct frame_load *load,
	const char *location,
	const struct bind_origin *initiator,
	const struct bind_container *source)
{
	struct bind_window *parent;
	struct bind_window *own;
	struct wb_buffer carried;
	const char *rules;
	int inherits;
	int same;
	int error;

	/* Any other document has a response (a blank or srcdoc one has no URL here; a javascript: URL may leave a blank one). */
	parent = load->element->node.document->view;
	if (parent == NULL)
		return 0;
	inherits = load->blank || load->srcdoc || load->script || bind_csp_url_inherits(location);
	if (!inherits)
		return 0;

	/* What a script's navigation carried: the policies its document had when it asked. */
	rules = load->element->child_rules;
	if (initiator != NULL && rules != NULL && rules[0] == 'P') {
		load->inherited = strdup(rules);
		if (load->inherited == NULL)
			return ENOMEM;
		return 0;
	}

	/* The parent's, those it had when the source was given (now for a navigation that carried none): one it gets later is not the frame's. */
	wb_buffer_init(&carried);
	if (source != NULL)
		error = bind_container_carry(parent, source->policies, source->base, source->referrer_policy, &carried);
	else
		error = bind_container_carry_now(parent, &carried);

	/* A navigation of another origin than the parent's may be the frame's own document's. */
	own = NULL;
	if (error == 0 && initiator != NULL && !load->blank) {
		same = bind_origin_same(initiator, bind_window_origin(parent));
		if (!same)
			own = bind_frame_child(&load->element->node);
	}
	if (own != NULL) {
		same = bind_origin_same(initiator, bind_window_origin(own));
		if (same)
			error = bind_container_carry_now(own, &carried);
	}

	/* The load keeps a copy, as the documents may be gone when its response is shown. */
	if (error == 0) {
		load->inherited = strdup(wb_buffer_string(&carried));
		if (load->inherited == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&carried);
	if (error != 0)
		return error;

	/* Succeeded: the load holds the policies of its document. */
	return 0;
}

/*
 * Tells whether a document may show one at location in a frame, before the request and again for the URL the
 * response came from.  With foreign (an iframe, an object or an embed) any web page may be shown, under its own
 * origin, and a data: one, whose origin is opaque; without it only a document of the owner's origin.  A local file
 * is shown by a local file alone.  What a blob: URL may load is decided by the tables of object URLs.
 *
 * The owner is judged by its window's origin: a URL its base names, or one it took from its maker, is no part of it.
 */
static int
frame_load_allowed(
	struct dom_document *document,
	const struct wb_buffer *location,
	int foreign,
	int *allowed)
{
	const struct bind_origin *owner;
	struct bind_origin origin;
	struct net_url child;
	int differs;
	int error;

	/* A document without a window shows none. */
	*allowed = 0;
	if (document->view == NULL)
		return 0;
	owner = bind_window_origin(document->view);

	/* The complete requested or redirected location. */
	memset(&child, 0, sizeof(child));
	error = net_url_parse(wb_buffer_string(location), location->length, NULL, &child);
	if (error == 0)
		error = bind_origin_of_url(&child, &origin);
	if (error != 0) {
		net_url_release(&child);
		return error;
	}

	/* A blob: URL, then a local file, then a web page or a data: document. */
	differs = strcmp(child.scheme, "blob");
	if (differs == 0)
		*allowed = 1;
	else if (origin.kind == BIND_ORIGIN_FILE)
		*allowed = owner->kind == BIND_ORIGIN_FILE;
	else if (foreign)
		*allowed = net_http_is_web(child.scheme) || strcmp(child.scheme, "data") == 0;
	else
		*allowed = bind_origin_same(owner, &origin);
	net_url_release(&child);

	/* Succeeded: allowed tells whether the document may be shown. */
	return 0;
}

/* Writes an absolute URL without its fragment into out; valid is 0 when the text does not parse. */
static int
frame_load_url_key(
	const char *text,
	size_t length,
	struct wb_buffer *out,
	int *valid)
{
	struct net_url url;
	int error;

	/* A text that does not parse names no document to compare. */
	*valid = 0;
	memset(&url, 0, sizeof(url));
	error = net_url_parse(text, length, NULL, &url);
	if (error != 0) {
		net_url_release(&url);
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* The serialization without the fragment is the key. */
	error = net_url_serialize(&url, 1, out);
	net_url_release(&url);
	if (error != 0)
		return error;

	/* Succeeded: out holds the key. */
	*valid = 1;
	return 0;
}

/* Writes the URL of a window's document without its fragment into key (text is scratch); valid is 0 when it names none. */
static int
frame_window_key(
	struct bind_window *window,
	struct wb_buffer *text,
	struct wb_buffer *key,
	int *valid)
{
	int error;

	*valid = 0;
	wb_buffer_clear(text);
	wb_buffer_clear(key);
	error = bind_document_url(window->document, 0, text);
	if (error != 0)
		return error;
	return frame_load_url_key(wb_buffer_string(text), text->length, key, valid);
}

/*
 * Tells whether a frame of the element at location would show, for a second time, the document of one of
 * its ancestors (the document holding the element included), fragments aside.  The documents of other
 * agents that embed the page are counted too, from the URLs they handed it.
 */
static int
frame_load_recursive(
	struct page *page,
	struct dom_element *element,
	const struct wb_buffer *location,
	int *recursive)
{
	struct wb_buffer target;
	struct wb_buffer text;
	struct wb_buffer key;
	struct bind_window *window;
	const char *line;
	const char *end;
	const char *stop;
	unsigned depth;
	unsigned matches;
	int valid;
	int error;

	/* The element's own document is the nearest ancestor. */
	*recursive = 0;
	wb_buffer_init(&target);
	wb_buffer_init(&text);
	wb_buffer_init(&key);
	error = frame_load_url_key(wb_buffer_string(location), location->length, &target, &valid);
	if (error != 0 || !valid)
		goto release_buffers;

	/* Walks the ancestors from the nearest, within the depth a window nests to. */
	window = element->node.document->view;
	matches = 0;
	depth = 0;
	while (window != NULL && window->document != NULL && depth <= 64U) {
		error = frame_window_key(window, &text, &key, &valid);
		if (error != 0)
			goto release_buffers;

		/* A second match stops the load. */
		if (valid && key.length == target.length && memcmp(key.data, target.data, target.length) == 0) {
			matches++;
			if (matches >= 2U) {
				*recursive = 1;
				goto release_buffers;
			}
		}

		/* The top window has no frame. */
		if (window->frame == NULL)
			break;
		window = window->frame->node.document->view;
		depth++;
	}

	/* The documents of other agents above the page's top, one URL on each line (already without fragments). */
	line = (const char *)page->embedder_urls.data;
	end = line;
	if (line != NULL)
		end += page->embedder_urls.length;
	while (line != NULL && line < end) {
		stop = memchr(line, '\n', (size_t)(end - line));
		if (stop == NULL)
			stop = end;
		if ((size_t)(stop - line) == target.length && memcmp(line, target.data, target.length) == 0) {
			matches++;
			if (matches >= 2U) {
				*recursive = 1;
				break;
			}
		}
		line = stop + 1;
	}

release_buffers:
	wb_buffer_release(&target);
	wb_buffer_release(&text);
	wb_buffer_release(&key);
	if (error != 0)
		return error;

	/* Succeeded: recursive tells whether the load stops. */
	return 0;
}

/* Gives the URLs, fragments excluded, of the documents that embed the element's frame, nearest first, each ended by LF. */
static int
frame_ancestor_urls(
	struct page *page,
	struct dom_element *element,
	struct wb_buffer *out)
{
	struct wb_buffer text;
	struct wb_buffer key;
	struct bind_window *window;
	unsigned depth;
	int valid;
	int error;

	/* Walks as far up as the match does. */
	wb_buffer_init(&text);
	wb_buffer_init(&key);
	error = 0;
	window = element->node.document->view;
	depth = 0;
	while (window != NULL && window->document != NULL && depth <= 64U) {
		error = frame_window_key(window, &text, &key, &valid);
		if (error != 0)
			break;
		if (valid && key.length != 0 && key.length <= FRAME_ANCESTOR_URL_MAX) {
			error = wb_buffer_append(out, key.data, key.length);
			if (error == 0)
				error = wb_buffer_append(out, "\n", 1);
			if (error != 0)
				break;
		}
		if (window->frame == NULL)
			break;
		window = window->frame->node.document->view;
		depth++;
	}

	/* The page's own embedders are further up. */
	if (error == 0 && page->embedder_urls.length != 0)
		error = wb_buffer_append(out, page->embedder_urls.data, page->embedder_urls.length);
	wb_buffer_release(&text);
	wb_buffer_release(&key);
	return error;
}

/* Writes the origin of a window's document into out ("null" for an opaque one, and for the profile of local files). */
static int
frame_window_origin(
	struct bind_window *window,
	struct wb_buffer *out)
{
	return wb_buffer_append_string(out, bind_window_origin(window)->text);
}

/* Gives the origins of the documents that embed the element's frame, nearest first, each ended by LF. */
static int
frame_ancestor_origins(
	struct page *page,
	struct dom_element *element,
	struct wb_buffer *out)
{
	int error;

	/* As far up as the windows go. */
	error = page_window_ancestor_origins(page, element->node.document->view, out);
	if (error == ENOENT)
		error = 0;
	return error;
}

/*
 * Gives the origins of the documents of a window and of those that embed it, nearest first, each ended by LF, the
 * page's own embedders last.  ENOENT when the way up stops before the page's own window (a window without its
 * document, or one taken out), out holding what was found; or ENOMEM.
 */
int
page_window_ancestor_origins(
	struct page *page,
	struct bind_window *window,
	struct wb_buffer *out)
{
	unsigned depth;
	int whole;
	int error;

	/* Walks as far up as the windows do. */
	error = 0;
	whole = 0;
	depth = 0;
	while (window != NULL && !window->detached && window->document != NULL && depth <= 64U) {
		error = frame_window_origin(window, out);
		if (error == 0)
			error = wb_buffer_append(out, "\n", 1);
		if (error != 0)
			return error;
		if (window->frame == NULL) {
			whole = 1;
			break;
		}
		window = window->frame->node.document->view;
		depth++;
	}

	/* The page's own embedders are further up. */
	if (page->embedder_origins.length != 0)
		error = wb_buffer_append(out, page->embedder_origins.data, page->embedder_origins.length);
	if (error != 0)
		return error;

	/* Succeeded: out holds every embedding origin, or what there is of them. */
	return whole ? 0 : ENOENT;
}

/*
 * Writes the partition of a window's storage into out: "1" for a top-level window and one whose embedding documents
 * are all of its site, else "3:" and the top-level document's site ("3:file://" for a local file).  A window of an
 * opaque origin writes nothing: no other window has its origin.  When another site's document embeds it and the
 * top-level one has no site of its own to name (an opaque origin, or one of another agent told only as "null"), *opaque
 * is 1 and nothing is written.  A way up that is cut is not taken for the top: ENOENT.  Else 0 or ENOMEM; out is empty
 * on failure.
 */
int
page_window_partition(
	struct page *page,
	struct bind_window *window,
	struct wb_buffer *out,
	int *opaque)
{
	const struct bind_origin *own;
	const struct bind_origin *origin;
	const struct bind_origin *top;
	struct bind_window *current;
	struct net_url own_url;
	struct wb_buffer line;
	const char *start;
	const char *end;
	const char *stop;
	unsigned depth;
	int whole;
	int other;
	int same;
	int error;

	/* Starts with nothing written. */
	wb_buffer_clear(out);
	*opaque = 0;

	/* A window of an opaque origin is alone whatever embeds it. */
	own = bind_window_origin(window);
	if (own->kind == BIND_ORIGIN_OPAQUE)
		return 0;

	/* A web origin's site is compared through its URL. */
	memset(&own_url, 0, sizeof(own_url));
	wb_buffer_init(&line);
	if (own->kind == BIND_ORIGIN_TUPLE) {
		error = net_url_parse(own->text, strlen(own->text), NULL, &own_url);
		if (error != 0)
			goto done;
	}

	/* Walks as far up as the windows do, noting a document of another site and the last one reached. */
	current = window;
	top = own;
	whole = 0;
	other = 0;
	for (depth = 0; depth <= 64U; depth++) {
		if (current == NULL || current->detached || current->document == NULL)
			break;
		origin = bind_window_origin(current);
		same = frame_origin_of_site(own, &own_url, origin);
		if (!same)
			other = 1;
		top = origin;

		/* The page's own window ends the windows of this agent; one in a frame of another agent must have been told what embeds it. */
		if (current->frame == NULL) {
			if (!current->remote_framed || page->embedder_origins.length != 0)
				whole = 1;
			break;
		}
		current = current->frame->node.document->view;
	}

	/* A cut way up tells neither the sites nor the top. */
	if (!whole) {
		error = ENOENT;
		goto done;
	}

	/* The documents of other agents are further up, told only by their origins' text, a line each, the top's last. */
	error = 0;
	start = (const char *)page->embedder_origins.data;
	end = start;
	if (page->embedder_origins.length != 0)
		end = start + page->embedder_origins.length;
	while (start < end) {
		stop = memchr(start, '\n', (size_t)(end - start));
		if (stop == NULL)
			stop = end;
		wb_buffer_clear(&line);
		error = wb_buffer_append(&line, start, (size_t)(stop - start));
		if (error != 0)
			goto done;
		same = frame_line_of_site(own, &own_url, wb_buffer_string(&line));
		if (!same)
			other = 1;
		start = stop;
		if (start < end)
			start++;
	}

	/* Every embedding document is of the window's site: it is not partitioned. */
	if (!other) {
		error = wb_buffer_append_string(out, "1");
		goto done;
	}

	/* The top is the last line of another agent's documents; "null" there is a local file or an opaque origin, which cannot be told apart. */
	if (page->embedder_origins.length != 0) {
		same = strcmp(wb_buffer_string(&line), "null");
		if (same == 0)
			*opaque = 1;
		else
			error = frame_top_partition(wb_buffer_string(&line), out);
		goto done;
	}

	/* The top is a window of this agent. */
	if (top->kind == BIND_ORIGIN_OPAQUE)
		*opaque = 1;
	else if (top->kind == BIND_ORIGIN_FILE)
		error = wb_buffer_append_string(out, "3:file://");
	else
		error = frame_top_partition(top->text, out);

done:
	/* Nothing half written is left behind. */
	if (error != 0)
		wb_buffer_clear(out);
	wb_buffer_release(&line);
	net_url_release(&own_url);
	if (error != 0)
		return error;

	/* Succeeded: out holds the partition, or *opaque says it has no name. */
	return 0;
}

/* Tells whether a window's origin is of the site of own (own_url: a web origin's URL): local files are of one site, an opaque origin of none. */
static int
frame_origin_of_site(
	const struct bind_origin *own,
	const struct net_url *own_url,
	const struct bind_origin *origin)
{
	int same;

	/* An opaque origin is of no site, not even of itself seen from below. */
	if (origin->kind == BIND_ORIGIN_OPAQUE)
		return 0;

	/* Local files are of the files' site alone. */
	if (own->kind == BIND_ORIGIN_FILE) {
		if (origin->kind != BIND_ORIGIN_FILE)
			return 0;
		return 1;
	}
	if (origin->kind != BIND_ORIGIN_TUPLE)
		return 0;

	/* Two web origins. */
	same = net_site_same(origin->text, own_url);
	return same;
}

/*
 * Tells whether the origin a document of another agent was told as is of the site of own.  "null" (a local file or an
 * opaque origin) is taken for another site, so that nothing of another site is ever shared.
 */
static int
frame_line_of_site(
	const struct bind_origin *own,
	const struct net_url *own_url,
	const char *line)
{
	int same;

	/* A local file's window has no site in common with a web origin, and another agent's local file cannot be told. */
	if (own->kind != BIND_ORIGIN_TUPLE)
		return 0;

	/* Two web origins ("null" parses as no URL, of no site). */
	same = net_site_same(line, own_url);
	return same;
}

/* Writes the partition that names a top-level web origin's site. */
static int
frame_top_partition(
	const char *top,
	struct wb_buffer *out)
{
	struct net_url url;
	int error;

	/* The origin's URL gives its site. */
	memset(&url, 0, sizeof(url));
	error = net_url_parse(top, strlen(top), NULL, &url);
	if (error != 0)
		return error;
	error = wb_buffer_append_string(out, "3:");
	if (error == 0)
		error = net_site_text(&url, out);
	net_url_release(&url);
	if (error != 0)
		return error;

	/* Succeeded: the site is named. */
	return 0;
}

/*
 * Applies the response's frame headers (X-Frame-Options, the frame-ancestors of a Content-Security-Policy) to the
 * frame that would show it: a response they forbid is told to the embedding window's console and replaced by an
 * empty document.
 */
static int
frame_load_embedding(
	struct frame_load *load)
{
	struct wb_buffer message;
	struct bind_window *parent;
	int verdict;
	int error;

	/* Finds who embeds the frame, then checks the headers against them. */
	wb_buffer_clear(&load->ancestor_origins);
	error = frame_ancestor_origins(load->page, load->element, &load->ancestor_origins);
	if (error != 0)
		return error;
	wb_buffer_init(&message);
	error = page_frame_policy_check((const char *)load->response.headers.data, load->response.headers.length, wb_buffer_string(&load->response.url), load->response.url.length, (const char *)load->ancestor_origins.data, load->ancestor_origins.length, &verdict, &message);
	if (error != 0) {
		wb_buffer_release(&message);
		return error;
	}
	if (verdict == PAGE_FRAME_ALLOWED) {
		wb_buffer_release(&message);
		return 0;
	}

	/* Tells the embedding document's console why the frame stays empty. */
	parent = load->element->node.document->view;
	if (parent != NULL && !parent->detached && message.length != 0)
		bind_console(parent, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
	wb_buffer_release(&message);

	/* An empty HTML document stands for the refused response. */
	return frame_load_refuse(load);
}

/* Makes an empty HTML document of no one's origin stand for a document the frame may not show. */
static int
frame_load_refuse(
	struct frame_load *load)
{
	int error;

	/* The response is replaced by an empty one. */
	load->blocked = 1;
	wb_buffer_clear(&load->response.body);
	wb_buffer_clear(&load->response.headers);
	wb_buffer_clear(&load->response.content_type);
	wb_buffer_clear(&load->response.url);
	error = wb_buffer_append_string(&load->response.content_type, "text/html;charset=utf-8");
	if (error == 0)
		error = wb_buffer_append_string(&load->response.url, "about:blank");
	if (error != 0)
		return error;
	load->response.status = 200;

	/* Succeeded: the frame shows an empty document. */
	return 0;
}

/*
 * Asks the policies of the document that embeds an iframe or an object whether it may show a URL (frame-src, else
 * child-src, else default-src; of an object, object-src, else default-src).  document says an object's data turned out
 * to be a document, which is asked of as an iframe's.  asked is the URL first asked for when a redirect led to url
 * (NULL: none did).  A violation is told to that document.
 */
static int
frame_load_csp(
	struct dom_element *element,
	size_t policies,
	int document,
	const char *url,
	const char *asked,
	int *allowed)
{
	struct bind_csp_request request;
	struct bind_window *parent;

	/* Only a window that is still there has policies. */
	*allowed = 1;
	parent = element->node.document->view;
	if (parent == NULL || parent->detached)
		return 0;

	/* An object's picture is asked of the policies its load is first judged by (images.c). */
	if (asked == NULL && !document)
		page_object_note_policies(element);

	/* It was under none when the source was given. */
	if (policies == 0)
		return 0;

	/* The embedding window's policies answer. */
	memset(&request, 0, sizeof(request));
	request.policies = policies;
	request.kind = frame_load_is_object(element) && !document ? BIND_CSP_OBJECT : BIND_CSP_FRAME;
	request.url = url;
	request.asked = asked;
	request.redirected = asked != NULL;
	return bind_csp_check(parent, &request, allowed, NULL);
}

/*
 * Finds whether a document above a frame of the element came over https: secure is where the nearest such one's line
 * starts in above (which keeps the lines' text), or NULL.
 */
static int
frame_load_secure_above(
	struct page *page,
	struct dom_element *element,
	struct wb_buffer *above,
	const char **secure)
{
	const char *found;
	int error;

	/* The documents above it, a line each: their URLs, and their origins (one made of no response has another's). */
	*secure = NULL;
	error = wb_buffer_append_string(above, "\n");
	if (error == 0)
		error = frame_ancestor_urls(page, element, above);
	if (error == 0)
		error = frame_ancestor_origins(page, element, above);
	if (error != 0)
		return error;

	/* The nearest one that came over https. */
	found = strstr(wb_buffer_string(above), "\nhttps://");
	if (found != NULL)
		*secure = found + 1;

	/* Succeeded: secure says whether one came so. */
	return 0;
}

/*
 * Refuses (allowed is 0) a page sent in the clear for a frame of the element when a document that embeds it came over
 * https, and tells the embedding document's console.  A page of the machine itself never crosses a network, so it may load.
 */
static int
frame_load_mixed(
	struct page *page,
	struct dom_element *element,
	const struct wb_buffer *location,
	int *allowed)
{
	struct wb_buffer above;
	struct wb_buffer message;
	struct net_url url;
	const char *secure;
	int guarded;
	int error;

	/* Only an http page of another machine is at stake. */
	memset(&url, 0, sizeof(url));
	error = net_url_parse(wb_buffer_string(location), location->length, NULL, &url);
	if (error != 0)
		return error;
	guarded = strcmp(url.scheme, "http");
	if (guarded == 0)
		guarded = webauthn_secure_context(url.scheme, url.host != NULL ? url.host : "");
	net_url_release(&url);
	if (guarded)
		return 0;

	/* A document above it that came over https refuses the page. */
	wb_buffer_init(&above);
	wb_buffer_init(&message);
	error = frame_load_secure_above(page, element, &above, &secure);
	if (error == 0 && secure != NULL) {
		*allowed = 0;
		error = wb_buffer_printf(&message, "Mixed Content: The page at '%.*s' was loaded over HTTPS, but requested an insecure frame '%s'. This request has been blocked; the content must be served over HTTPS.", (int)strcspn(secure, "\n"), secure, wb_buffer_string(location));
		if (error == 0 && element->node.document->view != NULL)
			bind_console(element->node.document->view, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
	}
	wb_buffer_release(&above);
	wb_buffer_release(&message);
	if (error != 0)
		return error;

	/* Succeeded: allowed tells whether the page may load. */
	return 0;
}

/*
 * Writes the rules a frame's request is checked against before it follows a redirect: the embedding document's
 * frame-src (an object's object-src), and no page in the clear under a document that came over https.
 */
static int
frame_load_hop_rules(
	struct page *page,
	struct dom_element *element,
	struct wb_buffer *rules)
{
	struct wb_buffer above;
	struct bind_window *parent;
	const char *secure;
	int error;

	/* The embedding window's policies govern the document. */
	parent = element->node.document->view;
	if (parent != NULL && !parent->detached) {
		if (frame_load_is_object(element)) {
			error = bind_csp_hop_rules(parent, BIND_CSP_OBJECT, rules);
			if (error == 0)
				error = bind_csp_hop_rules(parent, BIND_CSP_FRAME, rules);
		} else {
			error = bind_csp_hop_rules(parent, BIND_CSP_FRAME, rules);
		}
		if (error != 0)
			return error;
	}

	/* A document above that came over https lets no page in the clear in. */
	wb_buffer_init(&above);
	error = frame_load_secure_above(page, element, &above, &secure);
	if (error == 0 && secure != NULL)
		error = wb_buffer_append_string(rules, "H\n");
	wb_buffer_release(&above);
	if (error != 0)
		return error;

	/* Succeeded: rules holds what applies, or nothing. */
	return 0;
}

/*
 * Tells why a form's redirect of the frame was not followed: the window that sent the form, when it is in this
 * agent's page, and else the embedding document's console.
 */
static int
frame_load_form_refused(
	struct frame_load *load)
{
	struct bind_window *parent;
	struct wb_buffer line;
	int told;
	int error;

	/* The sending window's own report. */
	error = bind_csp_form_redirected(load->page->windows, load->rules, wb_buffer_string(&load->stopped), &told);
	if (error != 0)
		return error;
	parent = load->element->node.document->view;
	if (told || parent == NULL || parent->detached)
		return 0;

	/* The console of the document that holds the frame. */
	wb_buffer_init(&line);
	error = bind_csp_form_refused_line(wb_buffer_string(&load->stopped), &line);
	if (error == 0)
		bind_console(parent, BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	wb_buffer_release(&line);
	if (error != 0)
		return error;

	/* Succeeded: the refusal is told. */
	return 0;
}

/* Validates generation, actual source, active owner and connection without running script. */
static int
frame_load_current(
	struct frame_load *load)
{
	struct dom_element *element;
	struct bind_window *window;
	struct vm_string *source;
	int connected;
	int same;

	/* Removal increments generation even when reinsertion happens before completion. */
	element = load->element;
	if (element->child_epoch != load->epoch)
		return 0;
	window = element->node.document->view;
	if (window == NULL || window->detached)
		return 0;
	connected = element->node.document == window->document && dom_is_connected(&element->node);
	if (!connected)
		return 0;

	/* Attribute edits during completion events invalidate the remaining work immediately. */
	source = dom_embedder_source(element);

	/* Absence remains a real distinct source state. */
	if (source == element->child_attribute)
		return 1;
	if (source != NULL && element->child_attribute != NULL) {
		same = vm_string_equal(source, element->child_attribute);
		if (same)
			return 1;
	}

	/* The attribute no longer matches this load attempt. */
	return 0;
}

/* A load that ends with no document drops the history its frame's document left for it, unless a later navigation of the frame waits. */
static void
frame_load_drop_handover(
	struct frame_load *load)
{
	struct dom_element *element;

	element = load->element;
	if (!frame_load_current(load))
		return;
	if (element->child_navigation != NULL && element->child_navigation != element->child_source)
		return;
	bind_session_drop_pending(element);
}

/*
 * Saves the response of an iframe that shows no document of it (a successful one, where files are saved).  Returns 1
 * when it was saved, or refused by the sandbox of the frame or its parent (the console says so), 0 when it is not the
 * page's to save.
 */
static int
frame_load_save(
	struct frame_load *load)
{
	struct bind_window *parent;
	unsigned flags;
	int status;
	int saves;
	int error;

	/* Only an iframe's success with a body, and only where files are saved. */
	status = load->response.status;
	if (load->element->tag != DOM_TAG_IFRAME || status < 200 || status > 299 || status == 204 || status == 205)
		return 0;
	saves = page_downloads(load->page);
	if (!saves)
		return 0;

	/* A frame sandboxed without 'allow-downloads' saves nothing. */
	parent = load->element->node.document->view;
	flags = bind_frame_sandbox_flags(load->element);
	if (parent != NULL)
		flags |= parent->sandbox;
	if ((flags & BIND_SANDBOX_DOWNLOADS) != 0U) {
		if (parent != NULL && !parent->detached)
			bind_console(parent, BIND_CONSOLE_WARN, "a download was refused: the frame is sandboxed without 'allow-downloads'");
		return 1;
	}

	/* The bytes go to the downloads. */
	error = page_download_response(load->page, NULL, &load->response);
	if (error != 0)
		return 0;

	/* Succeeded: it is saved. */
	return 1;
}

/*
 * Tells the embedding document's console why an iframe shows no new document: its response is of a type (type) that is
 * not shown in a frame, or declares none that can be read (type is NULL).  Only the origin of its URL is told, not its
 * path or query, which may be private.  An object needs no line, as it shows its fallback content.
 */
static void
frame_load_unshown(
	const struct frame_load *load,
	const char *type)
{
	struct bind_window *parent;
	struct wb_buffer origin;
	struct wb_buffer line;
	struct net_url url;
	const char *what;
	int error;

	/* Only a window that is still there has a console. */
	parent = load->element->node.document->view;
	if (load->element->tag != DOM_TAG_IFRAME || parent == NULL || parent->detached)
		return;

	/* What the response lacks: a type that is shown, or any type. */
	what = "of type ";
	if (type == NULL) {
		what = "with no declared type";
		type = "";
	}

	/* The line; one lost for want of memory changes nothing. */
	wb_buffer_init(&origin);
	wb_buffer_init(&line);
	memset(&url, 0, sizeof(url));
	error = net_url_parse(wb_buffer_string(&load->response.url), load->response.url.length, NULL, &url);
	if (error == 0)
		error = net_url_component(&url, NET_URL_ORIGIN, &origin);
	if (error == 0)
		error = wb_buffer_printf(&line, "An iframe loaded no document: one %s%s cannot be shown in it, and downloads are not supported yet: %s", what, type, wb_buffer_string(&origin));
	if (error == 0)
		bind_console(parent, BIND_CONSOLE_INFO, wb_buffer_string(&line));
	net_url_release(&url);
	wb_buffer_release(&origin);
	wb_buffer_release(&line);
}

/*
 * Leaves for good the document an element shows: pageswap when the response of a navigation replaces it (swap nonzero),
 * pagehide (not persisted), visibilitychange to hidden and unload on it, then on the documents of its frames.  *gone says a
 * later attempt took the frame meanwhile.
 */
static int
frame_load_leave(
	struct frame_load *load,
	int swap,
	int *gone)
{
	struct bind_window *leaving;
	struct vm_realm *realm;
	struct vm_cell *root;
	const char *url;
	int canceled;
	int current;
	int shared;
	int error;

	/* An element with no context shows nothing to leave. */
	*gone = 0;
	realm = (struct vm_realm *)load->element->child_context;
	if (realm == NULL || realm->host == NULL)
		return 0;
	leaving = realm->host;

	/* The window left is held while its listeners run: one may remove the element. */
	root = &realm->cell;
	error = vm_heap_add_root(load->page->heap, &root);
	if (error != 0)
		return error;

	/* Each step only while the frame is still this attempt's. */
	error = 0;
	current = 1;
	if (swap) {
		url = wb_buffer_string(&load->response.url);
		shared = bind_origin_owns_response(bind_window_origin(leaving), url, load->response.origin_changes);
		error = bind_fire_frame_page_swap(leaving, url, shared);
		current = error == 0 && frame_load_current(load);
	}

	/* The document is being left from here on. */
	if (current) {
		bind_window_set_unloading(leaving);
		error = bind_fire_page_transition(leaving, "pagehide", 0);
		current = error == 0 && frame_load_current(load);
	}

	/* The document left is hidden, as a page left is. */
	if (current) {
		error = bind_window_set_hidden(leaving, 1);
		current = error == 0 && frame_load_current(load);
	}

	/* unload, with the document as its target. */
	if (current) {
		error = bind_fire_event(leaving, NULL, "unload", BIND_EVENT_DOCUMENT, &canceled);
		current = error == 0 && frame_load_current(load);
	}

	/* The documents of its frames are left with it. */
	if (current) {
		error = bind_window_unload_frames(leaving);
		current = error == 0 && frame_load_current(load);
	}

	vm_heap_remove_root(load->page->heap, &root);
	*gone = !current;

	/* Succeeded or failed: an error stops the steps. */
	return error;
}

/* Ends the document of an object or embed that shows none any more: left as a page is, then forgotten. */
static int
frame_load_object_leave(
	struct frame_load *load)
{
	struct dom_element *element;
	struct bind_window *parent;
	int gone;
	int error;

	/* An iframe keeps its document. */
	element = load->element;
	if (!frame_load_is_object(element) || element->child_context == NULL)
		return 0;

	/* Its listeners may give the element another source or remove it: that attempt then has the frame. */
	error = frame_load_leave(load, 0, &gone);
	if (error != 0 || gone)
		return error;
	parent = element->node.document->view;
	bind_frame_discard(parent, element);

	/* It is the box of its fallback content from now on: it is laid out again. */
	dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);

	/* Succeeded: the element shows no document. */
	return 0;
}

/*
 * Fires error at an object whose data could not be loaded: its URL does not parse, the request failed, or the status is
 * not a success (an embed hears load, as other browsers give it, and hears nothing of a URL that does not parse or that
 * the policies refuse before it is fetched; of a picture that cannot be shown it hears error, as an object does), then ends the document it showed.  Data that loaded
 * but is not shown, by its type or as an attachment, is error for an object, which shows its fallback content, and
 * nothing for an embed.
 */
static int
frame_load_object_failed(
	struct frame_load *load)
{
	struct bind_window *parent;
	int canceled;
	int current;
	int error;

	/* An iframe hears no error, nor does an object that went or was given other data since. */
	parent = load->element->node.document->view;
	current = frame_load_current(load);
	if (!frame_load_is_object(load->element) || !current || parent == NULL || parent->detached)
		return 0;

	/* A page with no loader cannot tell: it asked for no document, and may show the data as an image. */
	if (load->error == ENOTSUP)
		return frame_load_object_leave(load);

	/* The event. */
	error = 0;
	if (load->element->tag != DOM_TAG_EMBED || load->picture_failed)
		error = bind_fire_event(parent, &load->element->node, "error", 0, &canceled);
	else if (!load->malformed && !load->unshown)
		error = bind_fire_event(parent, &load->element->node, "load", 0, &canceled);
	if (error != 0)
		return error;

	/* A listener that gave it other data keeps the frame for that. */
	if (!frame_load_current(load))
		return 0;

	/* Succeeded: its listeners were told, and it shows no document. */
	return frame_load_object_leave(load);
}

/* Tells whether the frame still displays the document that stood when a javascript: task was queued. */
static int
frame_load_script_matches(
	const struct frame_load *load)
{
	struct bind_window *child;

	child = bind_frame_child(&load->element->node);
	if (load->asked_document != NULL) {
		if (child == NULL || child->detached)
			return 0;
		if (child->document != load->asked_document)
			return 0;
		return 1;
	}

	/* Queued before a context existed (initial or lazy blank): matches until replaced by a document with a URL or stream. */
	if (child == NULL)
		return 1;
	if (child->detached)
		return 0;
	if (child->document->resource_url != NULL || child->stream_opens != 0U)
		return 0;
	return 1;
}

/*
 * Builds a ready HTML frame_load from a UTF-16 string returned by a javascript:
 * URL and activates it without advancing child_epoch, inheriting the child's
 * URL, origin, CSP and sandbox flags and replacing its current history entry.
 * Unpaired surrogates become U+FFFD; bodies over FRAME_MADE_BODY_MAX are
 * discarded with a console warning.  Returns 0 or ENOMEM.
 */
static int
frame_load_made(
	struct page *page,
	struct dom_element *element,
	struct bind_window *window,
	const uint16_t *units,
	size_t length)
{
	struct bind_window *parent;
	struct frame_load *load;
	struct wb_buffer body;
	uint32_t code_point;
	size_t offset;
	size_t used;
	int exceeded;
	int error;

	/* Validates that the iframe and child window are still live and connected. */
	if (window == NULL || window->detached || window->document == NULL)
		return 0;
	if (element == NULL || element->tag != DOM_TAG_IFRAME || !dom_is_connected(&element->node))
		return 0;
	if (bind_frame_child(&element->node) != window)
		return 0;
	parent = element->node.document->view;
	if (parent == NULL || parent->detached)
		return 0;

	/* Encodes UTF-16 units to UTF-8, replacing lone surrogates with U+FFFD and enforcing the body size cap. */
	wb_buffer_init(&body);
	exceeded = 0;
	error = 0;
	if (length > FRAME_MADE_BODY_MAX) {
		exceeded = 1;
	} else {
		offset = 0;
		while (offset < length) {
			used = wb_utf16_decode(units + offset, length - offset, &code_point);
			offset += used;
			if (code_point >= 0xd800U && code_point <= 0xdfffU)
				code_point = WB_REPLACEMENT;
			error = wb_buffer_append_utf8(&body, code_point);
			if (error != 0)
				break;
			if (body.length > FRAME_MADE_BODY_MAX) {
				exceeded = 1;
				break;
			}
		}
	}
	if (error != 0) {
		wb_buffer_release(&body);
		return error;
	}
	if (exceeded) {
		bind_console(parent, BIND_CONSOLE_WARN, "A javascript: URL returned a document larger than 64 MiB and was ignored.");
		wb_buffer_release(&body);
		return 0;
	}

	/* Allocates the synthetic load preserving child_epoch so an in-flight navigation survives. */
	load = calloc(1, sizeof(*load));
	if (load == NULL) {
		wb_buffer_release(&body);
		return ENOMEM;
	}
	load->page = page;
	load->element = element;
	load->epoch = element->child_epoch;
	load->ready = 1;
	load->made = 1;
	load->made_sandbox = window->sandbox;
	load->initiated = 1;
	load->initiator = *bind_window_origin(window);
	load->navigation_type = "navigate";
	net_response_init(&load->response);
	wb_buffer_init(&load->ancestor_origins);
	wb_buffer_init(&load->requested);
	wb_buffer_init(&load->stopped);
	load->response.status = 200;

	/* Roots the owning iframe element before allocating response strings or activating. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&load->element);
	if (error != 0) {
		wb_buffer_release(&body);
		net_response_release(&load->response);
		free(load);
		return error;
	}

	/* Transfers the encoded body and copies the child's URL, HTML MIME type and CSP. */
	load->response.body = body;
	wb_buffer_init(&body);
	error = bind_document_url(window->document, 0, &load->response.url);
	if (error == 0)
		error = wb_buffer_append_string(&load->response.content_type, "text/html;charset=utf-8");
	if (error == 0)
		error = frame_load_made_takes(load, window);
	if (error != 0) {
		frame_load_release(load);
		return error;
	}

	/* Activates through the ordinary frame_load_activate path while linked into frame_activating. */
	load->outer = page->frame_activating;
	page->frame_activating = load;
	error = frame_load_activate(load);
	page->frame_activating = load->outer;
	if (error == 0 && load->step != FRAME_STEP_NONE) {
		error = wb_vector_push(&page->frame_loads, &load);
		if (error == 0)
			return 0;
	}
	frame_load_release(load);
	if (error != 0)
		return error;

	/* Succeeded: the generated HTML document completed activation. */
	return 0;
}

/*
 * Keeps in a made load what the new document takes from the one it replaces: its policies, the base URL an about:
 * document was made with (not the parent's now), and what document.referrer reads.  0 or ENOMEM.
 */
static int
frame_load_made_takes(
	struct frame_load *load,
	struct bind_window *window)
{
	struct wb_buffer text;
	struct wb_buffer carried;
	const char *base;
	int error;

	/* The policies it is under, and the base a document at an about: URL resolves against, which its window has. */
	wb_buffer_init(&text);
	wb_buffer_init(&carried);
	base = NULL;
	error = 0;
	if (window->base_url != NULL) {
		error = vm_string_to_utf8(window->base_url, &text);
		base = wb_buffer_string(&text);
	}
	if (error == 0)
		error = bind_container_carry(window, SIZE_MAX, base, window->document->referrer_policy, &carried);
	if (error == 0) {
		load->inherited = strdup(wb_buffer_string(&carried));
		if (load->inherited == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&carried);
	wb_buffer_release(&text);
	if (error != 0)
		return error;

	/* The document that led to the one replaced led to this one too. */
	if (window->document->referrer == NULL)
		return 0;
	wb_buffer_init(&text);
	error = vm_string_to_utf8(window->document->referrer, &text);
	if (error == 0) {
		load->made_referrer = strdup(wb_buffer_string(&text));
		if (load->made_referrer == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&text);
	return error;
}

/*
 * Runs the javascript: URL of an iframe's src in the frame's window.  *shown
 * says the frame's initial blank document stands, not yet loaded, and the
 * load goes on as a blank one's; if the script returned a string, the frame's
 * document is replaced with it instead.  Returns 0, or ENOMEM.
 */
static int
frame_load_javascript(
	struct frame_load *load,
	int *shown)
{
	struct dom_element *element;
	struct bind_window *parent;
	struct bind_window *child;
	struct dom_document *before_document;
	struct vm_cell *roots[3];
	struct wb_units made;
	unsigned registered;
	int matches;
	int current;
	int string;
	int ran;
	int error;

	/* A document of another agent is out of reach, as is a frame no longer shown or whose document changed. */
	*shown = 0;
	element = load->element;
	parent = element->node.document->view;
	if (element->frame_remote != NULL || parent == NULL || parent->detached)
		return 0;
	matches = frame_load_script_matches(load);
	if (!matches)
		return 0;

	/* The frame's window, its initial about:blank one made now when it has none. */
	child = bind_frame_child(&element->node);
	if (child == NULL) {
		error = bind_frame_initial(parent, element, &child);
		if (error != 0 || child == NULL)
			return error;
	}
	before_document = child->document;

	/* Both windows' realms and the pre-run document stay rooted while the script runs. */
	roots[0] = &child->realm->cell;
	roots[1] = parent->realm->managed ? &parent->realm->cell : NULL;
	roots[2] = &before_document->node.cell;
	error = 0;
	for (registered = 0; registered < 3U; registered++) {
		error = vm_heap_add_root(load->page->heap, &roots[registered]);
		if (error != 0)
			break;
	}
	wb_units_init(&made);
	string = 0;
	ran = 0;
	if (error == 0)
		error = bind_window_javascript_url(parent, child, wb_buffer_string(&load->requested), &made, &string, &ran);

	/* Acts on the result only if this attempt, window and document still stand. */
	before_document = (struct dom_document *)roots[2];
	current = frame_load_current(load);
	if (error == 0 && ran && current && !child->detached &&
	    bind_frame_child(&element->node) == child &&
	    child->document == before_document) {
		if (string) {
			/* A string result replaces the frame's document directly. */
			error = frame_load_made(load->page, element, child, made.data, made.length);
		} else if (child->document->resource_url == NULL && !child->element_loaded) {
			/* The initial blank document whose load the element has not heard is completed in place. */
			load->blank = 1;
			load->script = 0;
			*shown = 1;
		}
	}
	wb_units_release(&made);
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(load->page->heap, &roots[registered]);
	}
	if (error != 0)
		return error;

	/* Succeeded: the javascript: task ran or was skipped. */
	return 0;
}

/*
 * Gives the window made for a load's document what its response's headers say, the Content-Security-Policies among it,
 * before the document is published (bind_frame_install's ready).  Blank, srcdoc and javascript: documents have no
 * response, and a PDF's viewer, which loads nothing and runs no script, takes none of its.  Returns 0, or ENOMEM.
 */
static int
frame_load_answered(
	struct bind_window *made,
	void *context)
{
	struct frame_load *load;

	/* The sandbox comes first: what the other headers ask for is judged under it. */
	load = context;
	bind_window_sandbox_add(made, load->response_sandbox);
	return page_policy_install(made, load->response.status, (const char *)load->response.headers.data, load->response.headers.length,
	    wb_buffer_string(&load->response.url));
}

/* Publishes a verified supported parse before inline scripts and actual completion events. */
static int
frame_load_activate(
	struct frame_load *load)
{
	struct dom_document *document;
	struct bind_window *parent;
	struct bind_window *leaving;
	struct bind_window *window;
	struct vm_realm *realm;
	struct vm_cell *roots[3];
	unsigned index;
	unsigned registered;
	int canceled;
	int allowed;
	const char *content_type;
	size_t content_type_length;
	int parent_encoding;
	int recursive;
	int sandboxed;
	int foreign;
	unsigned flags;
	unsigned policy;
	int permitted;
	int current;
	int gone;
	int remote;
	int told;
	int nosniff;
	int attachment;
	int framed;
	int picture;
	enum dom_document_content content;
	struct page_document_choice choice;
	struct bind_text_arrival arrival;
	const char *decided;
	char *directive;
	const char *kept;
	const char *carried;
	int (*ready)(struct bind_window *made, void *context);
	int differs;
	int shown;
	int viewed;
	int image_shown;
	int image_waiting;
	int opaque;
	int saved;
	int error;

	/* A written document's load fetched nothing: only its events are left to fire. */
	if (load->stream) {
		error = frame_load_stream(load);
		if (error != 0)
			return error;
		return 0;
	}

	/* A fragment of the document shown is gone to inside it. */
	if (load->fragment_url != NULL) {
		error = frame_load_fragment_go(load);
		return error;
	}

	/* Nothing to load into an object: only the document it shows is left. */
	if (load->nothing)
		return frame_load_object_leave(load);

	/* A javascript: URL runs first; the load goes on only for a blank document it leaves in place. */
	if (load->script) {
		error = frame_load_javascript(load, &shown);
		if (error != 0 || !shown)
			return error;
	}

	/*
	 * A redirect the rules refused was not followed, so there is nothing to show from it.  One the embedding document's
	 * policies refuse is told to that document and leaves the frame an empty document (an object fails), as a refused
	 * first URL does; any other keeps the document the frame has.
	 */
	if (load->error != ENOMEM && load->stopped.length != 0) {
		error = frame_load_csp(load->element, load->policies, 0, wb_buffer_string(&load->stopped), wb_buffer_string(&load->requested), &permitted);
		if (error != 0)
			return error;
		if (permitted && frame_load_is_object(load->element)) {
			error = frame_load_csp(load->element, load->policies, 1, wb_buffer_string(&load->stopped), wb_buffer_string(&load->requested), &permitted);
			if (error != 0)
				return error;
		}
		if (permitted) {
			allowed = 1;
			error = frame_load_mixed(load->page, load->element, &load->stopped, &allowed);
			if (error != 0)
				return error;

			/* Neither refused it: the form that asked for the load did. */
			if (allowed && load->rules != NULL) {
				error = frame_load_form_refused(load);
				if (error != 0)
					return error;
			}
			frame_load_drop_handover(load);
			return frame_load_object_failed(load);
		}
		if (!frame_load_is_object(load->element)) {
			error = frame_load_refuse(load);
			if (error != 0)
				return error;
			load->error = 0;
		}
	}

	/*
	 * An iframe whose request to the network failed shows an empty document
	 * of no one's origin, as one refused does, and tells its element it loaded.
	 */
	remote = 0;
	if (load->error != 0 && load->requested.length != 0)
		remote = page_net_is_remote(wb_buffer_string(&load->requested));
	if (remote && load->error != ENOMEM && load->error != ENOTSUP && load->element->tag == DOM_TAG_IFRAME && load->stopped.length == 0) {
		error = frame_load_refuse(load);
		if (error != 0)
			return error;
		load->error = 0;
	}

	/* Network failures remain failed resources rather than forged successful child loads. */
	if (load->error != 0) {
		if (load->error == ENOMEM)
			return ENOMEM;
		frame_load_drop_handover(load);
		return frame_load_object_failed(load);
	}

	if (frame_load_is_object(load->element) && !load->blank &&
	    (load->response.status < 200 || load->response.status > 299))
		return frame_load_object_failed(load);

	/* Redirects must retain the verified actual origin before any parsed DOM is exposed. */
	policy = 0;
	if (load->made)
		policy = load->made_sandbox;
	if (!load->blank && !load->srcdoc && !load->blocked && !load->made) {
		error = frame_load_allowed(load->element->node.document, &load->response.url, 1, &allowed);
		if (error == 0 && allowed)
			error = frame_load_mixed(load->page, load->element, &load->response.url, &allowed);
		if (error != 0)
			return error;
		if (!allowed) {
			frame_load_drop_handover(load);
			return frame_load_object_leave(load);
		}

		/* A redirect that ends at a document the frame would show for a second time among its ancestors ends there. */
		error = frame_load_recursive(load->page, load->element, &load->response.url, &recursive);
		if (error != 0)
			return error;
		if (recursive) {
			frame_load_drop_handover(load);
			return frame_load_object_leave(load);
		}

		/* A redirect's end is asked of the embedding document's policies again (with its path not compared). */
		permitted = 1;
		if (strcmp(wb_buffer_string(&load->requested), wb_buffer_string(&load->response.url)) != 0) {
			error = frame_load_csp(load->element, load->policies, 0, wb_buffer_string(&load->response.url), wb_buffer_string(&load->requested), &permitted);
			if (error != 0)
				return error;
			if (!permitted && frame_load_is_object(load->element))
				return frame_load_object_failed(load);
		}

		/* What an object's or embed's response is, by its type as an iframe's: a PDF is shown in the viewer. */
		viewed = 0;
		if (frame_load_is_object(load->element)) {
			nosniff = page_policy_nosniff((const char *)load->response.headers.data, load->response.headers.length);
			page_document_choose(wb_buffer_string(&load->response.content_type), load->response.content_type.length, nosniff, load->response.body.data, load->response.body.length, &choice);
			viewed = choice.pdf;
		}

		/* An object's data that is a document is asked of the policies on frames too, first where it was asked for and then where a redirect ended. */
		framed = load->element->tag == DOM_TAG_IFRAME;
		if (!framed && choice.shown && choice.kind != PAGE_DOCUMENT_IMAGE)
			framed = 1;
		if (framed && frame_load_is_object(load->element)) {
			error = frame_load_csp(load->element, load->policies, 1, wb_buffer_string(&load->requested), NULL, &permitted);
			if (error == 0 && permitted && strcmp(wb_buffer_string(&load->requested), wb_buffer_string(&load->response.url)) != 0)
				error = frame_load_csp(load->element, load->policies, 1, wb_buffer_string(&load->response.url), wb_buffer_string(&load->requested), &permitted);
			if (error != 0)
				return error;
			if (!permitted)
				return frame_load_object_failed(load);
		}

		/* A form-action that only reports is told of where a redirect ended (the enforced ones passed each hop). */
		if (load->rules != NULL) {
			error = bind_csp_form_redirected(load->page->windows, load->rules, wb_buffer_string(&load->response.url), &told);
			if (error != 0)
				return error;
		}

		/*
		 * A 204 or 205 response says there is no document to show: a navigated frame keeps the one it has.  An object
		 * or embed whose response names no type of document leaves the one it showed, and hears nothing.
		 */
		if (load->response.status == 204 || load->response.status == 205) {
			if (!frame_load_is_object(load->element)) {
				frame_load_drop_handover(load);
				return 0;
			}
			error = page_document_content(wb_buffer_string(&load->response.content_type), load->response.content_type.length, &content);
			if (error != 0) {
				frame_load_drop_handover(load);
				return frame_load_object_leave(load);
			}
		}

		/*
		 * Nor is a document sent as an attachment shown, which would be saved as a file (an object's picture still is):
		 * an object hears error, an embed nothing.
		 */
		attachment = page_policy_attachment((const char *)load->response.headers.data, load->response.headers.length);
		if ((framed || viewed) && attachment) {
			saved = frame_load_save(load);
			if (!saved)
				bind_console(load->element->node.document->view, BIND_CONSOLE_WARN, "Downloads are not supported yet, so no file is saved.");
			frame_load_drop_handover(load);
			load->unshown = 1;
			return frame_load_object_failed(load);
		}

		/*
		 * The headers may forbid the document to be shown in a frame: it then stays an empty one of this agent.  They
		 * say nothing of an object's picture, which is no document (one the type says is an SVG document is framed).
		 */
		picture = !framed && strncasecmp(wb_buffer_string(&load->response.content_type), "image/", 6U) == 0;
		error = 0;
		if (!permitted)
			error = frame_load_refuse(load);
		else if (!picture)
			error = frame_load_embedding(load);
		if (error != 0)
			return error;

		/* An object a header refuses is not given an empty document: it failed. */
		if (load->blocked && frame_load_is_object(load->element))
			return frame_load_object_failed(load);

		/* The sandbox its headers set (none for a refused response, whose headers are gone). */
		policy = page_policy_sandbox((const char *)load->response.headers.data, load->response.headers.length);
	}

	/* A document of another origin, where the embedder gives such frames agents of their own, goes to one; one of this agent ends the frame of another the iframe shows. */
	if (load->element->tag == DOM_TAG_IFRAME && load->page->frame_calls != NULL && load->page->frame_calls->remote_load != NULL) {
		parent = load->element->node.document->view;
		if (!load->blank && !load->srcdoc && !load->blocked && !load->made && parent != NULL && !parent->detached) {
			/* A sandboxed iframe or document, and any iframe in a sandboxed document, stays with this agent (no other agent is given the flags). */
			sandboxed = bind_frame_sandbox_flags(load->element) != 0 || parent->sandbox != 0 || policy != 0;
			if (!sandboxed) {
				/* Tells whether the response's origin is another agent's. */
				foreign = bind_frame_foreign(parent, wb_buffer_string(&load->response.url), load->response.url.length);
				if (foreign) {
					/* A response that is not shown as a document goes to no agent: the frame keeps the one it has. */
					nosniff = page_policy_nosniff((const char *)load->response.headers.data, load->response.headers.length);
					page_document_choose(wb_buffer_string(&load->response.content_type), load->response.content_type.length, nosniff, load->response.body.data, load->response.body.length, &choice);

					/* A PDF's viewer stays in this agent: its bytes are read in a process of its own, and no script reaches it. */
					if (!choice.pdf) {
						if (!choice.shown) {
							saved = frame_load_save(load);
							if (!saved)
								frame_load_unshown(load, choice.type);
							frame_load_drop_handover(load);
							return 0;
						}
						error = frame_load_remote(load);
						return error;
					}
				}
			}
		}

		/* A frame of another agent the iframe showed is ended by a document of this agent. */
		if (load->element->frame_remote != NULL) {
			load->page->frame_calls->remote_close(load->page->frame_calls_context, load->element);
			load->element->frame_proxy = NULL;
		}
	}

	/* The document's URL is the response's without its fragment directive, which its window is given. */
	directive = NULL;
	if (load->response.url.data != NULL && !load->blank && !load->srcdoc && !load->made) {
		error = net_url_take_directive((char *)load->response.url.data, &directive);
		if (error != 0)
			return error;
		load->response.url.length = strlen((const char *)load->response.url.data);
	}
	if (directive != NULL) {
		free(load->text_directive);
		load->text_directive = directive;
	}

	/* Protect a not-yet-published Document, the executing realm, and its parent realm across every VM allocation. */
	roots[0] = NULL;
	roots[1] = NULL;
	roots[2] = NULL;
	registered = 0;
	error = 0;
	for (index = 0; index < 3U; index++) {
		error = vm_heap_add_root(load->page->heap, &roots[index]);
		if (error != 0)
			goto release_roots;

		/* Keeps partial publication recoverable if the next registration fails. */
		registered++;
	}

	/* The initial blank document a script saw already completes in place once, with what the script put in it. */
	document = NULL;
	window = NULL;
	parent = load->element->node.document->view;
	if (parent != NULL)
		roots[2] = &parent->realm->cell;
	if (load->blank && !load->initiated)
		window = frame_blank_first(load->element);

	/* One whose sandbox is not what the element and its parent give now is not reused: a new one is made. */
	if (window != NULL) {
		flags = bind_frame_sandbox_flags(load->element);
		if (parent != NULL)
			flags |= parent->sandbox;
		else
			flags = BIND_SANDBOX_ALL;
		if (flags != window->sandbox)
			window = NULL;
	}

	/* Existing initial blank ownership is distinct from replacement of a loaded resource. */
	if (window != NULL) {
		load->in_place = 1;

		/* The document shown is the one of this attempt from now on: nothing is to replace it. */
		load->element->child_loaded_epoch = load->epoch;
		realm = (struct vm_realm *)load->element->child_context;
		window = realm->host;
		document = window->document;
		roots[0] = &document->node.cell;
		roots[1] = &realm->cell;

		/* Its URL is the one this attempt asked for (a javascript: URL leaves the one it had). */
		if (load->blank_url != NULL) {
			error = bind_document_set_blank_url(document, load->blank_url);
			if (error != 0)
				goto release_roots;
			bind_session_note_url(window, load->blank_url);
		}
	} else {
		/* Strict XML projection finishes before realm publication or script execution. */
		memset(&choice, 0, sizeof(choice));
		error = frame_load_parse(load, &document, &choice);
		if (error != 0) {
			/* Unsupported MIME/ordinary refusal still creates no accessible child. */
			if (error == ENOTSUP || error == EINVAL) {
				if (frame_load_is_object(load->element)) {
					/* A picture whose response keeps this origin out is one that cannot be shown. */
					allowed = 1;
					if (parent != NULL && !parent->detached) {
						allowed = net_http_resource_allows((const char *)load->response.headers.data, load->response.headers.length,
						    bind_window_origin(parent)->text, wb_buffer_string(&load->response.url), load->response.url.length);
					}
					if (!allowed) {
						load->picture_failed = 1;
						error = frame_load_object_failed(load);
						frame_load_drop_handover(load);
						goto release_roots;
					}
					image_shown = 0;
					image_waiting = 0;
					error = page_images_object_adopt(load->page, load->element, wb_buffer_string(&load->requested), &load->response, &image_shown, &image_waiting);
					if (error == ENOMEM)
						goto release_roots;
					if (image_shown || image_waiting) {
						frame_load_drop_handover(load);
						if (image_shown && parent != NULL && !parent->detached)
							(void)bind_fire_event(parent, &load->element->node, "load", 0, &canceled);

						/* The picture stands where a document did: that one is left. */
						error = 0;
						if (frame_load_current(load))
							error = frame_load_object_leave(load);
						goto release_roots;
					}

					/* Nothing shows it: an embed of a picture that cannot be read hears of it, of another type nothing. */
					differs = strncmp(choice.type, "image/", 6U);
					if (differs == 0)
						load->picture_failed = 1;
					else
						load->unshown = 1;
					error = frame_load_object_failed(load);
					frame_load_drop_handover(load);
					goto release_roots;
				}

				/* An iframe's console is told the type decided, or that none was declared. */
				decided = error == EINVAL ? NULL : choice.type;
				saved = frame_load_save(load);
				if (!saved)
					frame_load_unshown(load, decided);
				error = frame_load_object_leave(load);
				frame_load_drop_handover(load);
			}
			goto release_roots;
		}

		/* Publishes the parsed Document root before metadata allocates VM strings. */
		roots[0] = &document->node.cell;
		if (load->blank_url != NULL) {
			error = bind_document_set_blank_url(document, load->blank_url);
			if (error != 0)
				goto release_roots;
		}
		if (!load->blank) {
			error = frame_load_metadata(load, document, choice.shown ? &choice : NULL);
			if (error != 0)
				goto release_roots;

			/* A made document reads what the one it replaces did. */
			if (load->made_referrer != NULL) {
				document->referrer = vm_string_from_utf8(load->page->heap, load->made_referrer, strlen(load->made_referrer));
				if (document->referrer == NULL) {
					error = ENOMEM;
					goto release_roots;
				}
				dom_node_barrier(&document->node, document->referrer);
			}

			/* What document.referrer reads: the Referer its request carried. */
			if (load->referrer != NULL) {
				error = page_document_set_referrer(load->page, document, load->referrer, load->referrer_policy, wb_buffer_string(&load->response.url));
				if (error != 0)
					goto release_roots;
			}
		}

		/*
		 * The document that is left for good, an initial about:blank one
		 * too, is unloaded (pagehide, not persisted, visibilitychange to
		 * hidden, then unload), then the documents of its frames; then it
		 * is replaced if the frame is still this attempt's (a blank load
		 * the initial document completes in place above leaves nothing).
		 */
		realm = (struct vm_realm *)load->element->child_context;
		leaving = NULL;
		if (realm != NULL)
			leaving = realm->host;
		if (load->blank && (leaving != NULL || load->initiated || load->element->frame_blank != NULL))
			document->blank_navigated = 1;
		if (leaving != NULL) {
			/* A document generated from a javascript: URL replaces the current history entry instead of pushing. */
			if (load->made)
				bind_session_ask(load->element, 1);
			error = frame_load_leave(load, 1, &gone);
			if (error != 0 || gone)
				goto release_roots;
		}

		/*
		 * Installs the actual parsed graph, never an earlier blank substitute; a sandbox its headers set without allow-same-origin makes its origin opaque from the start, before the prelude runs.
		 * The policies a data:, blob: or navigated blank document takes from the one that started its load are its own from then, before it is parsed for scripts.
		 */
		/* A PDF's viewer has an origin of its own and takes no policy from the one that started its load. */
		/* A made document keeps the opaque origin of the one it replaces; any other sandbox without allow-same-origin gives a new one. */
		opaque = (policy & BIND_SANDBOX_ORIGIN) != 0 && !(load->made && load->initiator.kind == BIND_ORIGIN_OPAQUE);
		ready = NULL;
		if (!load->blank && !load->srcdoc && !load->made && !choice.pdf)
			ready = frame_load_answered;
		carried = load->inherited;
		if (choice.pdf)
			carried = NULL;

		/* A document no response gives its policies is never shown without those it takes. */
		if (ready == NULL && carried == NULL && !choice.pdf && !load->blocked) {
			error = EINVAL;
			goto release_roots;
		}
		load->response_sandbox = policy;
		error = bind_frame_install(parent, load->element, document, load->initiated ? &load->initiator : NULL,
		    load->blocked || choice.pdf || opaque, carried, ready, load, &window);
		if (load->made)
			bind_session_ask(load->element, 0);
		if (error != 0)
			goto release_roots;

		/* The sandbox of a document that had no headers to read joins its frame's, before its scripts run. */
		if (ready == NULL)
			bind_window_sandbox_add(window, policy);

		/* The directive of its URL, before its scripts run (a framed document is never scrolled by it). */
		if (load->text_directive != NULL) {
			memset(&arrival, 0, sizeof(arrival));
			arrival.directive = load->text_directive;
			error = bind_window_set_text_arrival(window, &arrival);
			if (error != 0)
				goto release_roots;
		}

		/* The history entry the document took keeps whether a form's POST brought it. */
		bind_session_set_posted(window, load->posted);

		/* And the policies it took, for a traversal back to it (a blob: URL's are its maker's, not the history's). */
		kept = load->inherited;
		differs = strncmp(wb_buffer_string(&load->requested), "blob:", 5U);
		if (differs == 0 || choice.pdf)
			kept = NULL;
		error = bind_session_set_policies(window, kept);
		if (error != 0)
			goto release_roots;

		if (!load->blank && !load->srcdoc && !load->made) {
			/* The fetch of the document, for its navigation entry. */
			page_navigation_timing(window, wb_buffer_string(&load->response.url), load->response.status, (const char *)load->response.content_type.data,
			    load->response.content_type.length, load->response.body.length, &load->timing, load->navigation_type);
		} else if (load->srcdoc) {
			/* A srcdoc document has no response: its navigation entry tells the text and how it was reached. */
			page_navigation_timing(window, "about:srcdoc", 0, "", 0, load->response.body.length, &load->timing, load->navigation_type);
		}

		/* Roots the executing child realm before the parser can invoke scripts. */
		roots[1] = &window->realm->cell;
		load->opens = window->stream_opens;
		if (choice.pdf) {
			/* The viewer takes the bytes over and writes the empty document; nothing is parsed from them here. */
			error = page_frame_pdf(load->page, window, &load->response.body, wb_buffer_string(&load->response.url));
		} else if (document->content == DOM_CONTENT_HTML) {
			/* A document of the same origin takes its parent's encoding when it declares none. */
			parent_encoding = WB_ENCODING_NONE;
			if (!load->blank && !load->srcdoc && !load->made) {
				error = frame_load_allowed(load->element->node.document, &load->response.url, 0, &allowed);
				if (error != 0)
					goto release_roots;
				if (allowed)
					parent_encoding = load->element->node.document->character_set;
			}
			content_type = wb_buffer_string(&load->response.content_type);
			content_type_length = load->response.content_type.length;

			/* A blank document, like one made from a string, is UTF-8. */
			if (load->blank) {
				content_type = "text/html;charset=utf-8";
				content_type_length = strlen(content_type);
			}
			if (choice.kind == PAGE_DOCUMENT_IMAGE)
				error = frame_load_picture(load, window, &choice);
			else if (choice.kind == PAGE_DOCUMENT_MEDIA)
				error = frame_load_media(load, window, &choice);
			else
				error = frame_load_html(window, &load->response.body, content_type, content_type_length, parent_encoding, choice.shown ? &choice : NULL);
		} else {
			error = page_xml_scripts_run(window, window->document, frame_load_inline, window);
		}

		/* A parser or interpreter failure suppresses completion events. */
		if (error != 0)
			goto release_roots;

		/* A script the parser stopped at that came already runs now. */
		if (window->document_parser != NULL && !window->detached) {
			error = page_scripts_run_ready(load->page);
			if (error != 0)
				goto release_roots;
		}
	}

	/* Actual completion events require the same current native attempt after all script callbacks. */
	current = frame_load_current(load);
	if (window != NULL && current) {
		/* The parent can observe this verified child navigation before its load event. */
		if (!load->blank && !load->srcdoc && !load->blocked && !load->made) {
			error = page_record_visited(load->page, &load->response.url);
			if (error != 0)
				goto release_roots;
		}

		/* A document whose parse a script stopped drops any queued scripts and has no DOMContentLoaded or load. */
		if (window->parser_aborted) {
			(void)page_stream_drop(load->page, window);
			goto release_roots;
		}

		/*
		 * A blank document a script wrote into before this load, whose stream is still open: the element hears the
		 * blank document's load, and the close brings the rest.
		 */
		if (load->in_place && window->document_parser != NULL) {
			error = frame_load_tell_element(parent, load->element);
			goto release_roots;
		}

		/* The rest of its parse and its end, as far as they can go now, and its load when nothing is on its way. */
		load->step = FRAME_STEP_PARSE;
		error = frame_load_end(load, window);
		if (error == 0 && load->step == FRAME_STEP_LOAD)
			error = frame_load_settle(load, window);
		if (error != 0)
			goto release_roots;
	}

release_roots:

	/* Clears the replace-entry hint if activation exited before bind_frame_install. */
	if (load->made)
		bind_session_ask(load->element, 0);

	/* Temporary owners end after scripts and callbacks have unwound. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(load->page->heap, &roots[registered]);
	}

	/* Propagate fatal native failure without declaring a successful load. */
	if (error != 0)
		return error;

	/* Succeeded: only an actual supported current resource could produce a load event. */
	return 0;
}

/* Fires the events of a written document whose stream was closed, its DOMContentLoaded first and its load once what it waits for is in. */
static int
frame_load_stream(
	struct frame_load *load)
{
	struct bind_window *window;
	struct vm_cell *root;
	int error;

	/* The frame still shows the window the stream was written into. */
	window = bind_frame_child(&load->element->node);
	if (window == NULL || window->detached)
		return 0;

	/* Its realm stays while its scripts run, which may take the frame away. */
	root = &window->realm->cell;
	error = vm_heap_add_root(load->page->heap, &root);
	if (error != 0)
		return error;

	/* The sheets and images the written document names start loading; its load waits for them. */
	error = page_sheets_frame_start(load->page, window->document);
	if (error == 0)
		error = page_images_frame_start(load->page, window->document);

	/* Its deferred scripts and modules run, its DOMContentLoaded fires and its load comes, as far as they can now. */
	if (error == 0) {
		load->step = FRAME_STEP_END;
		error = frame_load_end(load, window);
	}
	if (error == 0 && load->step == FRAME_STEP_LOAD)
		error = frame_load_settle(load, window);

	/* The scripts are done with the realm. */
	vm_heap_remove_root(load->page->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the written document heard its events or waits for them. */
	return 0;
}

/*
 * Shows a response of another agent's origin in the frame of another
 * agent the iframe has (or a new one): the document it shows now is left
 * (pagehide, unload) and its window retired, and the embedder loads the
 * response on the frame's own thread; the iframe's load event and the
 * page's wait for it come when that document loaded (page_remote_loaded).
 */
static int
frame_load_remote(
	struct frame_load *load)
{
	struct page_remote_response response;
	struct bind_origin origin;
	struct net_url url;
	struct wb_buffer ancestors;
	struct wb_buffer listed;
	struct wb_buffer name;
	struct bind_window *parent;
	int gone;
	int error;

	/* The documents that embed the frame, for it to count against its own iframes, and those its location lists. */
	wb_buffer_init(&ancestors);
	wb_buffer_init(&listed);

	/* The document that holds the frame. */
	parent = load->element->node.document->view;

	/* The document that is left (an initial about:blank one too) is unloaded, then its frames', unless a later attempt took the frame meanwhile. */
	error = frame_load_leave(load, 1, &gone);
	if (error != 0 || gone)
		return error;

	/* Retires the window the iframe showed, which the frame of another agent replaces. */
	bind_frame_retire(parent, load->element);

	/* The frame's name goes with the response: the frame's window carries it as its own. */
	bind_frame_name_start(load->element);
	wb_buffer_init(&name);
	if (load->element->frame_name != NULL) {
		error = vm_string_to_utf8(load->element->frame_name, &name);
		if (error != 0) {
			wb_buffer_release(&name);
			wb_buffer_release(&listed);
			wb_buffer_release(&ancestors);
			return error;
		}
	}

	/* The response, to the frame's thread. */
	response.url = wb_buffer_string(&load->response.url);
	response.mime = wb_buffer_string(&load->response.content_type);
	response.mime_length = load->response.content_type.length;
	response.body = load->response.body.data;
	response.length = load->response.body.length;
	response.name = wb_buffer_string(&name);
	response.name_length = name.length;
	error = frame_ancestor_urls(load->page, load->element, &ancestors);
	if (error != 0) {
		wb_buffer_release(&listed);
		wb_buffer_release(&ancestors);
		wb_buffer_release(&name);
		return error;
	}
	response.ancestor_urls = (const char *)ancestors.data;
	response.ancestor_urls_length = ancestors.length;
	response.ancestor_origins = (const char *)load->ancestor_origins.data;
	response.ancestor_origins_length = load->ancestor_origins.length;
	response.headers = (const char *)load->response.headers.data;
	response.headers_length = load->response.headers.length;
	response.status = load->response.status;
	response.referrer = load->referrer;
	response.referrer_policy = load->referrer_policy;
	response.posted = load->posted;

	/* What the parent's document decides for the frame's, which its own agent cannot see. */
	response.insecure = parent->insecure;
	memset(&url, 0, sizeof(url));
	error = net_url_parse(response.url, load->response.url.length, NULL, &url);
	if (error == 0)
		error = bind_origin_of_url(&url, &origin);
	net_url_release(&url);
	if (error == EINVAL) {
		bind_origin_opaque(&origin);
		error = 0;
	}
	if (error == 0)
		error = bind_frame_permissions(load->element, &origin, &response.permissions);
	if (error == 0)
		error = bind_frame_ancestor_list(parent, load->element, &origin, &listed);
	response.ancestor_list = (const char *)listed.data;
	response.ancestor_list_length = listed.length;
	if (error != 0) {
		wb_buffer_release(&listed);
		wb_buffer_release(&ancestors);
		wb_buffer_release(&name);
		return error;
	}
	error = load->page->frame_calls->remote_load(load->page->frame_calls_context, load->page, load->element, &response);
	wb_buffer_release(&listed);
	wb_buffer_release(&ancestors);
	wb_buffer_release(&name);
	if (error != 0) {
		bind_console(parent, BIND_CONSOLE_ERROR, "A frame of another origin could not be shown: no thread could run it (too many frames, or the system refused one)");

		/* Only running out of memory is a failure of the load; a refused thread leaves the iframe empty. */
		if (error == ENOMEM)
			return ENOMEM;
		return 0;
	}

	/* The load this attempt made is the iframe's now. */
	load->element->child_loaded_epoch = load->element->child_epoch;

	/* Succeeded: the frame loads on its thread; the parent sees it through its proxy. */
	return page_record_visited(load->page, &load->response.url);
}

/*
 * Gives the number of the frame item of an iframe that shows a frame of
 * another agent (0 for another), told the size the page lays it out at
 * (a layout tree's frame_remote; on the page's thread or the style
 * thread).
 */
uint64_t
page_frame_remote(
	void *context,
	const struct dom_element *element,
	layout_unit width,
	layout_unit height,
	float zoom)
{
	struct page *page;

	/* Only the frames the page's calls gave. */
	page = context;
	if (element->frame_remote == NULL || page->frame_calls == NULL || page->frame_calls->remote_frame == NULL)
		return 0;
	return page->frame_calls->remote_frame(page->frame_calls_context, element, (int)layout_to_px(width), (int)layout_to_px(height), zoom);
}

/* A frame of another agent the page shows started to load a document: the window's load waits for it (the page's tasks held). */
void
page_remote_loading(
	struct page *page,
	struct dom_element *element)
{
	/* One more, and its iframe's document waits for it. */
	page->remote_loads++;
	element->frame_remote_loading = 1;
}

/*
 * A frame of another agent the page shows loaded its document (fire), or
 * ended before it did: the iframe's load event fires, and the window's
 * load once nothing else is waited for (on the page's own thread; a
 * frame's thread wakes it).  The page's tasks are held.
 */
int
page_remote_loaded(
	struct page *page,
	struct dom_element *element,
	int fire)
{
	struct bind_window *parent;
	int canceled;
	int error;

	/* One less; a frame that ended (inside the removal of its iframe, say) leaves the rest to the page's own thread's next round. */
	if (page->remote_loads != 0)
		page->remote_loads--;
	if (element != NULL)
		element->frame_remote_loading = 0;
	if (!fire) {
		frame_ring(page, NULL);
		return 0;
	}

	/* The iframe's load. */
	parent = element->node.document->view;
	if (parent != NULL && !parent->detached) {
		error = bind_fire_event(parent, &element->node, "load", 0, &canceled);
		if (error != 0)
			return error;
	}

	/* A frame's document that waited for it finishes, and the window's load fires once nothing else is waited for (on the page's own thread). */
	return page_frames_checkpoint(page);
}

/*
 * A frame of another agent answered a move to a fragment it was asked for:
 * the document went there, and the iframe's load event fires; or the frame
 * shows another document by now (whole), and the source is loaded.  The
 * answer of a request another has overtaken (epoch is no more the element's
 * generation) is not heard.  The page's tasks are held.
 */
int
page_remote_fragment_done(
	struct page *page,
	struct dom_element *element,
	uint64_t epoch,
	int whole,
	int attribute)
{
	struct bind_window *parent;
	int canceled;
	int error;

	/* A later request or load has taken the element. */
	if (epoch != element->child_epoch)
		return 0;

	/* The next checkpoint loads the source, or the iframe hears load for the move. */
	parent = element->node.document->view;
	if (whole) {
		frame_load_whole(element, attribute);
	} else if (parent != NULL && !parent->detached) {
		error = bind_fire_event(parent, &element->node, "load", 0, &canceled);
		if (error != 0)
			return error;
	}

	/* Loads what is due now, and finishes a document that waited. */
	error = page_frames_checkpoint(page);
	if (error != 0)
		return error;

	/* Succeeded: the answer was taken. */
	return 0;
}

/*
 * Points an iframe that shows a frame of another agent at a URL (its
 * document's script, a window that may navigate it): the page loads it as
 * a script's navigation of a frame, at its next checkpoint, into a frame of
 * another agent or of its own as its origin says.  The navigation carries the
 * URL of the document that made it (referrer; NULL or empty: none) and the
 * referrer policy it gave (a NET_REFERRER_*; 0: none), and the form-action rules of a form that asked for it (rules;
 * NULL: none), what that form posts (post, copied; NULL: nothing), and asks the server again when it is a reload
 * (revalidate).  The page's tasks are held.
 */
int
page_remote_navigate(
	struct page *page,
	struct dom_element *element,
	const struct bind_origin *initiator,
	const char *referrer,
	int referrer_policy,
	const char *url,
	const char *rules,
	const struct bind_post *post,
	int revalidate)
{
	struct vm_string *string;
	struct bind_origin *copy;
	struct bind_post *posted;
	char *from;
	char *carried;

	/* The location is a string that is never moved, which the element keeps alive. */
	string = vm_string_fixed_utf8(page->heap, url, strlen(url));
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
	bind_frame_source_take(element);
	element->child_navigation = string;
	dom_node_barrier(&element->node, string);
	element->child_unload_asked = 0;
	free(element->child_post);
	element->child_post = posted;
	free(element->child_rules);
	element->child_rules = carried;
	free(element->child_initiator);
	element->child_initiator = copy;
	free(element->child_referrer);
	element->child_referrer = from;
	element->child_referrer_policy = referrer_policy;
	element->child_revalidate = revalidate;

	/* Started at the next checkpoint (this one, unless one runs). */
	return page_frames_checkpoint(page);
}

/* Selects HTML, text, or strictly parses the full XML input before publishing any native graph. */
static int
frame_load_parse(
	struct frame_load *load,
	struct dom_document **document,
	struct page_document_choice *choice)
{
	struct xml_document *model;
	struct xml_error failure;
	enum dom_document_content content;
	int nosniff;
	int object;
	int error;

	/* The type is decided from the declared one and the bytes, for an object or embed as for an iframe. */
	*document = NULL;
	memset(choice, 0, sizeof(*choice));
	content = DOM_CONTENT_HTML;
	if (!load->blank && !load->srcdoc && !load->made) {
		nosniff = page_policy_nosniff((const char *)load->response.headers.data, load->response.headers.length);
		page_document_choose(wb_buffer_string(&load->response.content_type), load->response.content_type.length, nosniff, load->response.body.data, load->response.body.length, choice);

		/* A PDF is shown too: the viewer makes its document, which starts as an empty one. */
		if (!choice->shown && !choice->pdf) {
			if (choice->type[0] == '\0')
				return EINVAL;
			return ENOTSUP;
		}

		/*
		 * A picture an object or embed shows is made no document: the caller gives it to the page's pictures.  One
		 * without a byte cannot be shown; a media gets its player document even when empty.
		 */
		object = frame_load_is_object(load->element);
		if (choice->kind == PAGE_DOCUMENT_IMAGE && (object || load->response.body.length == 0))
			return ENOTSUP;
		content = choice->content;
		if (choice->kind == PAGE_DOCUMENT_TEXT ||
		    choice->kind == PAGE_DOCUMENT_IMAGE ||
		    choice->kind == PAGE_DOCUMENT_MEDIA)
			content = DOM_CONTENT_HTML;
	}

	/* HTML and text documents own an initially empty native Document before parser activation. */
	if (content == DOM_CONTENT_HTML) {
		*document = dom_document_create(load->page->heap);
		if (*document == NULL)
			return ENOMEM;

		/* Succeeded: the empty HTML owner is ready for actual parser activation. */
		return 0;
	}

	/* The entire XML input must be well-formed before scripts or partial nodes become accessible. */
	model = NULL;
	memset(&failure, 0, sizeof(failure));
	error = xml_document_parse(&model, load->response.body.data, load->response.body.length, &failure);
	if (error == 0) {
		error = xml_document_project(load->page->heap, model, content, document);
		if (error != 0) {
			xml_document_destroy(model);
			return error;
		}

		/* Releases the C parse model after its native graph is complete. */
		xml_document_destroy(model);
	} else if (error != ENOMEM) {
		/* Ordinary parse errors produce a real private error Document without recovered script nodes. */
		error = xml_document_error(load->page->heap, &failure, "urn:zedbsd:xml-parser-error", DOM_CONTENT_XML, document);
	}

	/* Preserve allocation failure as a failed native task. */
	if (error != 0)
		return error;

	/* Succeeded: the actual native graph reflects full parse or explicit parse failure. */
	return 0;
}

/* Stores the actual final URL and lowercase decided or declared MIME essence as traced native metadata. */
static int
frame_load_metadata(
	struct frame_load *load,
	struct dom_document *document,
	const struct page_document_choice *choice)
{
	struct wb_buffer essence;
	const unsigned char *mime;
	size_t first;
	size_t end;
	size_t index;
	unsigned char byte;
	int error;

	/* The protected Document retains each metadata allocation before the next one. */
	document->resource_url = vm_string_from_utf8(document->heap, wb_buffer_string(&load->response.url), load->response.url.length);
	if (document->resource_url == NULL)
		return ENOMEM;
	dom_node_barrier(&document->node, document->resource_url);

	/* When page_document_choose decided the type, document.contentType reflects it directly. */
	if (choice != NULL && choice->shown && choice->type[0] != '\0') {
		document->resource_mime = vm_string_from_utf8(document->heap, choice->type, strlen(choice->type));
		if (document->resource_mime == NULL)
			return ENOMEM;
		dom_node_barrier(&document->node, document->resource_mime);
		return 0;
	}

	/* MIME validation already succeeded; retain its exact declared essence rather than an enum alias. */
	mime = load->response.content_type.data;
	first = 0;
	end = load->response.content_type.length;
	while (first < end) {
		byte = mime[first];
		if (byte != ' ' && byte != '\t')
			break;
		first++;
	}

	/* Parameters do not belong to Document.contentType. */
	for (index = first; index < end; index++) {
		if (mime[index] == ';') {
			end = index;
			break;
		}
	}

	/* Remove HTTP trailing whitespace before lowercasing the validated essence. */
	while (end > first) {
		byte = mime[end - 1U];
		if (byte != ' ' && byte != '\t')
			break;
		end--;
	}

	/* C storage owns the normalized declaration before conversion into a traced VM string. */
	wb_buffer_init(&essence);
	error = 0;
	for (index = first; index < end; index++) {
		byte = mime[index];
		if (byte >= 'A' && byte <= 'Z')
			byte += 'a' - 'A';
		error = wb_buffer_append(&essence, &byte, 1U);
		if (error != 0) {
			wb_buffer_release(&essence);
			return error;
		}
	}

	/* The actual declared text/xml remains text/xml even when the native content kind is XML. */
	document->resource_mime = vm_string_from_utf8(document->heap, wb_buffer_string(&essence), essence.length);
	if (document->resource_mime == NULL) {
		wb_buffer_release(&essence);
		return ENOMEM;
	}
	dom_node_barrier(&document->node, document->resource_mime);

	/* Release normalization storage before returning either outcome. */
	wb_buffer_release(&essence);

	/* Succeeded: metadata is owned by the actual Document graph. */
	return 0;
}

/*
 * Gives a script-created parser of a frame's document the hooks of the frame's
 * own parser, so that the scripts it parses run as the frame's do, and gives up
 * what the replaced parse left to run.
 */
int
page_frame_stream_start(
	struct page *page,
	struct bind_window *window,
	struct html_parser *parser)
{
	int error;

	/* The replaced parse runs nothing more. */
	error = page_stream_drop(page, window);
	if (error != 0)
		return error;

	/* Its scripts go as the frame's parse runs them. */
	html_parser_set_script_hook(parser, frame_load_inline, window);
	html_parser_set_style_hook(parser, page_style_parsed, page);

	/* Succeeded: the stream parses as the frame's own parser does. */
	return 0;
}

/* Feeds real HTML or plain-text input under traced active-parser ownership in the actual child realm. */
static int
frame_load_html(
	struct bind_window *window,
	const struct wb_buffer *body,
	const char *content_type,
	size_t content_type_length,
	int parent,
	const struct page_document_choice *choice)
{
	struct wb_units units;
	struct html_parser *parser;
	int encoding;
	int charset;
	int json;
	int text_document;
	int used;
	int blocked;
	int error;
	int active;

	/* Prepares both temporary input and nullable parser ownership. */
	wb_units_init(&units);
	parser = NULL;
	active = 0;
	text_document = choice != NULL && choice->kind == PAGE_DOCUMENT_TEXT;

	/* Decodes in the encoding the document is in; a byte order mark wins and is dropped. */
	if (text_document) {
		encoding = html_encoding_determine_text(body->data, body->length, choice->declared, choice->declared_length);
		charset = wb_encoding_from_content_type(choice->declared, choice->declared_length);
		json = page_json_type(choice->type);
		if (json && charset == WB_ENCODING_NONE)
			encoding = WB_ENCODING_UTF_8;
	} else {
		encoding = html_encoding_determine(body->data, body->length, content_type, content_type_length, parent);
	}
	error = wb_encoding_decode(encoding, body->data, body->length, &units, &used);
	if (error != 0)
		goto release_parser;

	/* The scripts the parser runs see the encoding as document.characterSet. */
	window->document->character_set = used;

	/* Creates the actual child parser only after complete byte decoding. */
	error = html_parser_create(&parser, window->document, (window->sandbox & BIND_SANDBOX_SCRIPTS) == 0);
	if (error != 0)
		goto release_parser;

	/* Transfers parser tracing to the Window before script-triggered allocation. */
	window->document_parser = parser;
	html_parser_transfer_ownership(parser);
	html_parser_set_script_hook(parser, frame_load_inline, window);
	html_parser_set_meta_hook(parser, bind_csp_meta_parsed, window);
	html_parser_set_style_hook(parser, page_style_parsed, window->host.context);

	/* The browser's own markup around a picture or a media keeps its inline style; a picture also takes the bytes that came. */
	if (choice != NULL && (choice->kind == PAGE_DOCUMENT_IMAGE || choice->kind == PAGE_DOCUMENT_MEDIA))
		html_parser_set_own_markup(parser);
	if (choice == NULL || choice->kind != PAGE_DOCUMENT_IMAGE)
		html_parser_set_image_hook(parser, page_image_parsed, window->host.context);
	window->document_parser_depth++;
	active = 1;
	if (text_document) {
		error = html_parser_begin_text(parser);
		if (error != 0)
			goto release_parser;
	}
	error = html_parser_feed(parser, units.data, units.length);
	if (error != 0)
		goto release_parser;

	/* Processes actual EOF after all fed input succeeds. */
	blocked = html_parser_blocked(parser);
	if (!blocked) {
		error = html_parser_finish(parser);
		if (error != 0)
			goto release_parser;
		blocked = html_parser_blocked(parser);
	}

	/* A script the parser waits for keeps it in the window: it parses on after that one ran, which ends it. */
	if (blocked) {
		window->document_parser_depth--;
		window->document_parser_close = 1;
		wb_units_release(&units);
		return 0;
	}

release_parser:
	/* Removes only ownership that this call actually published. */
	if (active) {
		window->document_parser_depth--;
		window->document_parser = NULL;
		window->document_parser_close = 0;
	}

	/* No parser source or insertion stack survives the completed call. */
	if (parser != NULL)
		html_parser_destroy(parser);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the real HTML parser has reached EOF in the actual child realm. */
	return 0;
}

/*
 * Makes a frame's document of a picture: the markup made around it, whose <img> is given the bytes that came, so that
 * nothing is fetched again.  No script runs in it, and as a page of its own it is not quirks, without a DOCTYPE.
 */
static int
frame_load_picture(
	struct frame_load *load,
	struct bind_window *window,
	const struct page_document_choice *choice)
{
	static const char declared[] = "text/html;charset=utf-8";
	struct wb_buffer markup;
	struct dom_node *image;
	const char *url;
	int width;
	int height;
	int shown;
	int ready;
	int waiting;
	int error;

	/* A size in the header says it can be shown. */
	width = 0;
	height = 0;
	shown = 0;
	error = img_probe(load->response.body.data, load->response.body.length, &width, &height);
	if (error == 0 && width > 0 && height > 0)
		shown = 1;

	/* The markup around its URL, read as a document's text is. */
	url = wb_buffer_string(&load->response.url);
	wb_buffer_init(&markup);
	error = page_media_markup(url, choice, 1, 0, shown, width, height, &markup);
	if (error == 0)
		error = frame_load_html(window, &markup, declared, sizeof(declared) - 1U, WB_ENCODING_NONE, choice);
	wb_buffer_release(&markup);
	if (error != 0)
		return error;
	window->document->quirks = DOM_NO_QUIRKS;

	/* The element is the last of the markup, unless a line of text says that the picture cannot be shown. */
	image = &window->document->node;
	while (image->last_child != NULL)
		image = image->last_child;
	if (!dom_element_is(image, DOM_NS_HTML, DOM_TAG_IMG))
		return 0;

	/* It takes the bytes that came, and is watched for its load event. */
	error = page_images_object_adopt(load->page, (struct dom_element *)image, url, &load->response, &ready, &waiting);
	if (error == 0)
		error = page_image_host(load->page, (struct dom_element *)image, 0, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the document shows the picture, or will once it is decoded. */
	return 0;
}

/*
 * Makes a frame's document of a sound or a video: the markup made around its
 * player, not quirks despite having no DOCTYPE.  The media element loads its
 * resource from the response's URL.
 */
static int
frame_load_media(
	struct frame_load *load,
	struct bind_window *window,
	const struct page_document_choice *choice)
{
	static const char declared[] = "text/html;charset=utf-8";
	struct wb_buffer markup;
	struct dom_node *video;
	const char *url;
	int error;

	/* Builds the framed player markup around the response URL. */
	url = wb_buffer_string(&load->response.url);
	wb_buffer_init(&markup);
	error = page_media_markup(url, choice, 1, 1, 0, 0, 0, &markup);

	/* Parses the generated markup as UTF-8 HTML whose inline styles bypass style-src. */
	if (error == 0)
		error = frame_load_html(window, &markup, declared, sizeof(declared) - 1U, WB_ENCODING_NONE, choice);
	wb_buffer_release(&markup);
	if (error != 0)
		return error;

	/* Media documents are standards mode despite having no DOCTYPE. */
	window->document->quirks = DOM_NO_QUIRKS;

	/* Finds the generated video element at the end of the body. */
	video = &window->document->node;
	while (video->last_child != NULL)
		video = video->last_child;
	if (!dom_element_is(video, DOM_NS_HTML, DOM_TAG_VIDEO))
		return 0;

	/* Registers the player with the page's media table and begins resource selection. */
	error = page_media_host(load->page, (struct dom_element *)video, BIND_MEDIA_LOAD, -1.0, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the document holds the framed media player. */
	return 0;
}

/*
 * Fetches and runs a frame's external classic script, as its parser reaches it
 * or, for a deferred one, once its document is parsed.
 *
 * The caller has entered the script's scope and fires load or error: failed
 * tells that the script could not be fetched.  The script runs with the cover
 * given (vm/gc.h), or as a piece of the host's work.  Returns ENOMEM or the
 * interpreter's error.
 */
int
page_frame_script_run(
	struct vm_cover cover,
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	const struct vm_string *src,
	const char *integrity,
	int *failed)
{
	struct net_url base;
	struct net_url parsed;
	struct wb_buffer raw;
	struct wb_buffer location;
	struct wb_buffer final;
	struct wb_buffer bytes;
	struct wb_buffer content_type;
	struct wb_buffer rules;
	struct wb_units units;
	struct vm_heap *heap;
	struct vm_cover task;
	vm_value kept_realm;
	size_t mark;
	int status;
	int allowed;
	int trusted;
	int origin_changes;
	int disclosure;
	int remote;
	int refused;
	int judged;
	int error;

	/* The src is resolved against the document's base, fetched and decoded. */
	wb_buffer_init(&raw);
	wb_buffer_init(&location);
	wb_buffer_init(&final);
	wb_buffer_init(&bytes);
	wb_buffer_init(&content_type);
	wb_buffer_init(&rules);
	wb_units_init(&units);
	memset(&base, 0, sizeof(base));
	memset(&parsed, 0, sizeof(parsed));
	error = vm_string_to_utf8(src, &raw);
	if (error == 0)
		error = bind_reflection_base(script->node.document, &base);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&raw), raw.length, &base, &parsed);
	if (error == 0)
		error = net_url_serialize(&parsed, 0, &location);
	if (error == 0)
		error = bind_csp_upgrade(window, &location);

	/* A policy may refuse the script's URL: it is then a script that could not be fetched, and nothing is fetched. */
	trusted = 0;
	if (error == 0) {
		error = bind_csp_check_script(window, script, wb_buffer_string(&location), NULL, 0, 0, &allowed, &trusted);
		if (error == 0 && !allowed)
			error = EACCES;
		if (error == 0)
			error = bind_csp_script_rules(window, script, &rules);
	}
	remote = error == 0 && net_loader_takes(wb_buffer_string(&location));
	origin_changes = 0;
	if (error == 0 && remote && page_cors_mode(script) != PAGE_CORS_NONE)
		error = page_script_fetch_cors_now(page, window, script, page_cors_mode(script), wb_buffer_string(&location), &bytes, &final, &content_type, &status);
	else if (error == 0 && strncmp(wb_buffer_string(&location), "blob:", 5U) == 0)
		error = page_script_fetch_blob(page, window, wb_buffer_string(&location), &bytes, &final, &content_type, &status);
	else if (error == 0)
		error = page_window_fetch_now(page, window, wb_buffer_string(&location), NET_FETCH_SCRIPT, wb_buffer_string(&rules), &bytes, &final, &content_type, &status,
		    &origin_changes);

	/* A redirect the policies do not allow is a script they refused; one its response fails still tells of its redirect. */
	if ((error == 0 || error == EPERM || error == EACCES) &&
	    remote &&
	    final.length != 0) {
		judged = bind_csp_script_redirected(window, script, wb_buffer_string(&rules), wb_buffer_string(&location), wb_buffer_string(&final), &refused);
		if (judged != 0)
			error = judged;
		else if (refused)
			error = EACCES;
	}
	if (error == 0 && (status < 200 || status > 299))
		error = EINVAL;

	/* The bytes have to be what the element's integrity asks for. */
	if (error == 0)
		error = page_script_integrity(page, window, integrity, page_cors_mode(script),
		    final.length != 0 ? wb_buffer_string(&final) : wb_buffer_string(&location), origin_changes, bytes.data, bytes.length);
	if (error == 0)
		error = page_script_decode_text(script, wb_buffer_string(&content_type), content_type.length, bytes.data, bytes.length, &units);

	/* A source that could not be read is the script's failure: it hears error, and does not run. */
	*failed = 0;
	if (error != 0 && error != ENOMEM) {
		*failed = 1;
		error = 0;
	}

	/* It runs as the script of the URL it came from, its errors told as the way there allows. */
	if (error == 0 && !*failed) {
		disclosure = page_script_disclosure(page_cors_mode(script), wb_buffer_string(&location), origin_changes);
		heap = window->realm->heap;
		mark = vm_pin_enter(heap);
		vm_pin_local(heap, &kept_realm);
		if (window->realm->managed)
			vm_keep(&kept_realm, window->realm);
		task = vm_cover_task_begin(heap);
		if (task.segment != 0U)
			cover = task;
		error = bind_run_script_external_covered(cover, window, units.data, units.length, wb_buffer_string(&final), trusted, disclosure);
		vm_cover_task_end(heap, task);
		vm_pin_leave(heap, mark);
	}
	net_url_release(&base);
	net_url_release(&parsed);
	wb_buffer_release(&raw);
	wb_buffer_release(&location);
	wb_buffer_release(&final);
	wb_buffer_release(&bytes);
	wb_buffer_release(&content_type);
	wb_buffer_release(&rules);
	wb_units_release(&units);
	return error;
}

/* Invokes the existing classic inline preparation from the production HTML parser, with the cover of the script that wrote the element or as a piece of the host's work. */
static int
frame_load_inline(
	struct vm_cover cover,
	void *context,
	struct dom_element *script,
	uint32_t line,
	uint32_t column)
{
	struct bind_window *window;
	struct vm_heap *heap;
	struct vm_string *source;
	struct vm_string *defer;
	struct vm_string *async;
	struct bind_script_scope scope;
	struct vm_cover task;
	vm_value kept_realm;
	size_t mark;
	char *integrity;
	int empty;
	int failed;
	int written;
	int waits;
	int blocking;
	int kept;
	int canceled;
	int present;
	int error;

	/* The microtasks of what the parser put in run first; a callback may take the script out. */
	window = context;
	error = bind_script_checkpoint(cover, window, script, &present);
	if (error != 0)
		return error;
	if (!present)
		return 0;

	/* A document whose sandbox (its own or inherited) lacks allow-scripts runs none. */
	if ((window->sandbox & BIND_SANDBOX_SCRIPTS) != 0) {
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;
		return 0;
	}

	/* A module waits in its window's graph until the document is parsed (a blank src is the graph's error). */
	source = dom_script_source(script);
	if (page_script_module(script) && window->host.context != NULL) {
		empty = frame_load_script_empty(script, source);
		if (empty) {
			script->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
			return 0;
		}
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;
		error = page_module_enqueue(window->host.context, window, script);
		return error == ENOMEM ? error : 0;
	}

	/* An import map is in force at once in the frame's own module state. */
	if (page_script_importmap(script) && window->host.context != NULL) {
		empty = frame_load_script_empty(script, source);
		if (empty) {
			script->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
			return 0;
		}
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;
		error = page_import_map_prepare(window->host.context, window, script, NULL);
		return error == ENOMEM ? error : 0;
	}

	/* Whether a script's stream wrote what is parsed, and not the frame's own source. */
	written = 0;
	if (window->document_parser != NULL)
		written = html_parser_written(window->document_parser);

	/* A parser that can stop and go on later does: a stream's, and a load's own where the page fetches beside it. */
	waits = written;
	if (!written && window->document_parser != NULL && window->host.context != NULL)
		waits = ((const struct page *)window->host.context)->loader != NULL;

	/* A type that is neither a classic script nor a module is not run, whatever its src. */
	if (!page_script_classic(script)) {
		/* A written one is given up as the page's own parser gives it up, so that a later change can prepare it. */
		if (written) {
			script->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
			return 0;
		}
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;
		return 0;
	}

	/* A classic script for browsers without modules does not run (nomodule means nothing on an SVG one). */
	if (script->ns != DOM_NS_SVG && dom_attribute_ascii(script, "nomodule") != NULL) {
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;
		return 0;
	}

	/* A source that names nothing does not run; queues an element task to fire error. */
	if (source != NULL && frame_load_blank(source)) {
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;
		if (window->host.context != NULL) {
			error = page_script_prepare_external(window->host.context, window, script, source, PAGE_SCRIPT_ADDED);
			if (error == ENOMEM)
				return error;
		}
		return 0;
	}

	/* A script with a source is fetched where the parser stands (a web one through the loader, waited for), and run as the page's own are. */
	if (source != NULL && window->host.context != NULL) {
		struct page *page;

		page = window->host.context;
		script->node.flags |= DOM_NODE_SCRIPT_STARTED;

		/* A classic script with defer (and not async) waits, as the page's does, until the document is parsed; an SVG one is never deferred. */
		defer = NULL;
		async = NULL;
		if (script->ns != DOM_NS_SVG) {
			defer = dom_attribute_ascii(script, "defer");
			async = dom_attribute_ascii(script, "async");
		}
		if (defer != NULL && async == NULL) {
			error = page_script_defer(page, window, script, source);
			if (error == ENOMEM)
				return error;
			return 0;
		}
		if (async != NULL) {
			error = page_script_prepare_external(page, window, script, source, PAGE_SCRIPT_ADDED);
			if (error == ENOMEM)
				return error;
			return 0;
		}

		/*
		 * The parser stops at it until it came and ran: the page's queue fetches it, so that neither the script
		 * that wrote it nor the page's thread waits for the network.
		 */
		if (waits) {
			/* The sheets before it start loading beside it. */
			error = page_sheets_frame_blocking(page, window->document, &blocking);
			if (error != 0)
				return error;
			error = page_script_prepare_external(page, window, script, source, PAGE_SCRIPT_BLOCKING);
			if (error == 0)
				html_parser_block(window->document_parser);
			if (error == ENOMEM)
				return error;
			return 0;
		}

		/* The element hears load after the script ran, or error when it could not be fetched; it is rooted for the run, which may remove it. */
		failed = 0;
		integrity = NULL;
		error = page_integrity_attribute(script, &integrity);
		if (error == 0)
			error = vm_heap_add_root(page->heap, (struct vm_cell **)&script);
		if (error == 0) {
			error = bind_window_enter_script(window, script, &scope);
			if (error == 0) {
				error = page_frame_script_run(cover, page, window, script, source, integrity, &failed);
				bind_window_leave_script(window, &scope);
			}
			if (error == 0 && !window->detached) {
				heap = window->realm->heap;
				mark = vm_pin_enter(heap);
				vm_pin_local(heap, &kept_realm);
				if (window->realm->managed)
					vm_keep(&kept_realm, window->realm);
				task = vm_cover_task_begin(heap);
				if (task.segment != 0U)
					cover = task;
				error = bind_fire_event_covered(cover, window, &script->node, failed ? "error" : "load", 0, &canceled);
				vm_cover_task_end(heap, task);
				vm_pin_leave(heap, mark);
			}
			vm_heap_remove_root(page->heap, (struct vm_cell **)&script);
		}
		free(integrity);

		/* A script that cannot be fetched, or fails, is only that script's failure. */
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* The parser stops at an inline script while a sheet before it is on its way. */
	if (waits && window->host.context != NULL && !frame_load_script_empty(script, source)) {
		error = page_sheets_frame_blocking(window->host.context, window->document, &blocking);
		if (error != 0)
			return error;
		if (blocking) {
			error = page_script_prepare_inline(window->host.context, window, script, line, column, &kept);
			if (error != 0)
				return error;
			if (kept)
				html_parser_block(window->document_parser);
			return 0;
		}
	}

	/* The shared hook preserves document.write insertion and ordinary child globals. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);
	task = vm_cover_task_begin(heap);
	if (task.segment != 0U)
		cover = task;
	error = bind_run_inline_script_at_covered(cover, window, script, line, column);
	vm_cover_task_end(heap, task);
	vm_pin_leave(heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: this inline script completed through the actual interpreter. */
	return 0;
}

/* Tells whether a script element has no src and no text, so the parser gives it up. */
static int
frame_load_script_empty(
	const struct dom_element *script,
	const struct vm_string *source)
{
	const struct dom_node *child;

	if (source != NULL)
		return 0;
	for (child = script->node.first_child; child != NULL; child = child->next) {
		if ((child->type == DOM_TEXT || child->type == DOM_CDATA_SECTION) &&
		    ((const struct dom_character_data *)child)->data.length != 0)
			return 0;
	}

	/* Succeeded: there is nothing to run. */
	return 1;
}

/*
 * Moves a child document's readiness and tells its scripts, as a piece of the
 * host's work of its own, so that what a listener lets go is freed while it
 * runs (under a script the piece gets no cover).  The caller keeps the
 * window's realm in a root.
 */
static int
frame_load_tell_state(
	struct page *page,
	struct bind_window *window,
	const char *state)
{
	struct vm_cover cover;
	int error;

	/* The state, and readystatechange when it is a new one. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_window_update_ready_state_covered(cover, window, state);
	vm_cover_task_end(page->heap, cover);
	if (error != 0)
		return error;

	/* Succeeded: the scripts were told. */
	return 0;
}

/*
 * Fires a child document's DOMContentLoaded as frame_load_tell_state tells a
 * state.  The caller keeps the window's realm in a root.
 */
static int
frame_load_tell_content_loaded(
	struct page *page,
	struct bind_window *window)
{
	struct vm_cover cover;
	int error;

	/* The dispatch, after which nothing here uses a cell. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_fire_dom_content_loaded_covered(cover, window);
	vm_cover_task_end(page->heap, cover);
	if (error != 0)
		return error;

	/* Succeeded: the listeners ran. */
	return 0;
}

/* Dispatches a parsed child document's DOMContentLoaded. */
static int
frame_load_events(
	struct page *page,
	struct bind_window *window)
{
	int error;

	/* Document readiness becomes interactive only after actual supported parsing. */
	error = frame_load_tell_state(page, window, "interactive");
	if (error != 0)
		return error;
	error = frame_load_tell_content_loaded(page, window);
	if (error != 0)
		return error;

	/* Succeeded: the document is interactive. */
	return 0;
}

/*
 * Fires the load event of a frame's element.  A stream its listeners open in
 * the frame's document brings no further load, which would go round for ever;
 * the document of the frame is the one shown before the event, or the one a
 * listener's first look made (one a listener took away, or put in its place,
 * is left alone).
 */
static int
frame_load_tell_element(
	struct bind_window *owner,
	struct dom_element *element)
{
	struct bind_window *shown;
	struct bind_window *written;
	struct vm_heap *heap;
	struct vm_cell *roots[2];
	struct vm_cover cover;
	unsigned opens;
	int canceled;
	int error;

	/* The frame's document before the event, and how many streams it had. */
	shown = bind_frame_child(&element->node);
	opens = 0;
	if (shown != NULL)
		opens = shown->stream_opens;

	/*
	 * The owner's realm and the shown document's stay while the listeners run,
	 * which may take either away; a realm freed there could give its address
	 * to the next one, which would pass for the document shown before.
	 */
	heap = owner->realm->heap;
	roots[0] = &owner->realm->cell;
	roots[1] = NULL;
	if (shown != NULL)
		roots[1] = &shown->realm->cell;
	error = vm_heap_add_root(heap, &roots[0]);
	if (error != 0)
		return error;
	error = vm_heap_add_root(heap, &roots[1]);
	if (error != 0) {
		vm_heap_remove_root(heap, &roots[0]);
		return error;
	}

	/* The event runs the listeners. */
	cover = vm_cover_task_begin(heap);
	error = bind_fire_event_covered(cover, owner, &element->node, "load", 0, &canceled);
	vm_cover_task_end(heap, cover);

	/* The document the frame has now, when it is the one asked about. */
	written = NULL;
	if (error == 0)
		written = bind_frame_child(&element->node);
	if (written != NULL && (shown == NULL || written == shown)) {
		/* A stream a listener opened ends quietly; one closed before has no load left to bring either. */
		if (written->stream_opens != opens) {
			frame_load_stream_quiet(written, opens);
		} else if (!written->stream_quiet) {
			written->stream_ended = 0;
		}
	}

	/* The two documents were compared; their realms may go. */
	vm_heap_remove_root(heap, &roots[1]);
	vm_heap_remove_root(heap, &roots[0]);
	if (error != 0)
		return error;

	/* Succeeded: the element heard its load. */
	return 0;
}

/*
 * Makes the stream opened in a load listener since opens was read a quiet one:
 * it ends at DOMContentLoaded.  One already closed, whose events the load
 * under way was to fire, is given to the page's next scan.
 */
static void
frame_load_stream_quiet(
	struct bind_window *window,
	unsigned opens)
{
	/* No stream was opened meanwhile. */
	if (window->stream_opens == opens)
		return;

	/* The stream opened last is the listener's. */
	window->stream_quiet = 1;
	if (window->stream_ended == 2)
		window->stream_ended = 1;
}

/*
 * Carries on the end of a frame's document as far as it can go now: once no
 * parser of it is open, its deferred scripts and parser modules as each
 * comes, its DOMContentLoaded, then the documents of its own frames.
 * load->step tells what is left: FRAME_STEP_PARSE or FRAME_STEP_END (it waits
 * for a parser, a script or a sheet), FRAME_STEP_LOAD (its load) or
 * FRAME_STEP_NONE (nothing).
 *
 * Returns 0, or an error code.
 */
static int
frame_load_end(
	struct frame_load *load,
	struct bind_window *window)
{
	struct vm_cell *root;
	unsigned opens;
	int current;
	int waiting;
	int error;

	/* Its realm stays while its scripts run, which may take the frame away. */
	root = &window->realm->cell;
	error = vm_heap_add_root(load->page->heap, &root);
	if (error != 0)
		return error;

	/* Each turn goes a step further, or ends the document a script wrote meanwhile. */
	for (;;) {
		/* One that left the frame, was replaced or was stopped ends here (dropping queued deferred scripts and modules). */
		current = frame_load_current(load);
		if (!current || window->detached || window->parser_aborted) {
			if (window->parser_aborted)
				(void)page_stream_drop(load->page, window);
			load->step = FRAME_STEP_NONE;
			break;
		}

		/* A parser still open is waited for: the load's own, for the script it stopped at, or a stream, for its close. */
		if (window->document_parser != NULL)
			break;

		/*
		 * A parsed document is interactive (one a stream replaced keeps the
		 * stream's state), and its sheets and images start loading beside its
		 * deferred scripts.
		 */
		if (load->step == FRAME_STEP_PARSE) {
			load->step = FRAME_STEP_END;
			if (!load->in_place && window->stream_opens == load->opens)
				error = frame_load_tell_state(load->page, window, "interactive");
			if (error == 0)
				error = page_sheets_frame_start(load->page, window->document);
			if (error == 0)
				error = page_images_frame_start(load->page, window->document);
			if (error != 0)
				break;
			continue;
		}
		opens = window->stream_opens;
		load->told = 0;
		error = page_deferred_run(load->page, window, &waiting);
		if (error != 0)
			break;
		current = frame_load_current(load);
		if (!current || window->detached || window->parser_aborted)
			continue;

		/* Another document was written meanwhile: its end is this one, once it is closed. */
		if (window->stream_opens != opens)
			continue;
		if (waiting)
			break;

		/* A written document was complete at its close, and only its event is left. */
		load->told = 1;
		if (load->stream)
			error = frame_load_tell_content_loaded(load->page, window);
		else
			error = frame_load_events(load->page, window);
		if (error != 0)
			break;
		load->opens = opens;

		/* A stream opened in a load listener ends here: a further load would go round for ever. */
		if (load->stream && window->stream_quiet) {
			window->stream_ended = 0;
			load->step = FRAME_STEP_NONE;
			break;
		}
		current = frame_load_current(load);
		if (!current || window->detached || window->parser_aborted)
			continue;

		/* Its sheets and images start loading and its frames load (not those of a blank document nothing wrote). */
		load->step = FRAME_STEP_LOAD;
		error = page_sheets_frame_start(load->page, window->document);
		if (error == 0)
			error = page_images_frame_start(load->page, window->document);
		if (error == 0 && (!load->blank || window->stream_opens != 0U))
			error = frame_load_scan(load->page, window, NULL);
		break;
	}

	/* The scripts are done with the realm. */
	vm_heap_remove_root(load->page->heap, &root);
	return error;
}

/*
 * Finishes at once a document whose end is done when nothing of it is on its
 * way; else its task stays, and frame_load_finish_held finishes it.
 *
 * Returns 0, or an error code.
 */
static int
frame_load_settle(
	struct frame_load *load,
	struct bind_window *window)
{
	int waiting;
	int rewritten;
	int error;

	/* An initial blank document nothing wrote waits for nothing. */
	waiting = 0;
	if (!load->blank || window->stream_opens != 0U)
		waiting = frame_load_waiting(load->page, load, window);

	/* One written and closed by its own events ends again first. */
	rewritten = frame_load_rewritten(load, window);
	if (waiting || rewritten)
		return 0;

	/* Nothing is left: its load fires now. */
	load->step = FRAME_STEP_NONE;
	error = frame_load_finish(load, window);
	return error;
}

/* Tells whether a document was written and closed since the end of the load's document was run. */
static int
frame_load_rewritten(
	const struct frame_load *load,
	const struct bind_window *window)
{
	if (window->stream_ended != 2)
		return 0;
	return !load->told || window->stream_opens != load->opens;
}

/* Completes a child document: its load, then its still-connected embedding element's. */
static int
frame_load_finish(
	struct frame_load *load,
	struct bind_window *window)
{
	struct bind_window *parent;
	struct bind_window *child;
	struct vm_cover cover;
	unsigned opens;
	int current;
	int present;
	int error;

	/* This load fires for what was written, so no stream waits for one. */
	window->stream_ended = 0;

	/* A callback may have removed or superseded the native attempt since the document was parsed. */
	current = frame_load_current(load);
	if (!current || window->detached)
		return 0;

	/* Its URL's fragment becomes its target (a frame of the page's thread does not scroll). */
	error = bind_scroll_to_url_fragment(window, 1, &present);
	if (error != 0)
		return error;
	current = frame_load_current(load);
	if (!current || window->detached)
		return 0;

	/* The links whose sheets are in (or failed) tell it, before the document completes. */
	error = page_sheets_frame_fire(load->page, window);
	if (error != 0)
		return error;
	current = frame_load_current(load);
	if (!current || window->detached)
		return 0;

	/* A callback may have removed or superseded the native attempt before Window completion. */
	error = frame_load_tell_state(load->page, window, "complete");
	if (error != 0)
		return error;
	opens = window->stream_opens;
	cover = vm_cover_task_begin(load->page->heap);
	error = bind_fire_window_load_covered(cover, window);
	vm_cover_task_end(load->page->heap, cover);
	if (error != 0)
		return error;
	bind_window_set_load_ended(window);

	/* A stream a load listener of the window opened brings no further load. */
	child = bind_frame_child(&load->element->node);
	if (child == window)
		frame_load_stream_quiet(window, opens);
	current = frame_load_current(load);
	if (!current || window->detached)
		return 0;

	/* The actual owning parent dispatches the embedding element event after child completion. */
	parent = load->element->node.document->view;
	window->element_loaded = 1;
	error = frame_load_tell_element(parent, load->element);
	if (error != 0)
		return error;

	/* From then on its page is showing: a document that loaded hears pageshow (not persisted), after its element's load. */
	current = frame_load_current(load);
	if (!current || window->detached)
		return 0;
	window->showing = 1;
	if (!load->in_place) {
		error = frame_load_pageshow(load, window);
		if (error != 0)
			return error;
	}

	/* Succeeded: the real current resource completed exactly one native load task. */
	return 0;
}

/* Fires a child document's first pageshow, during which a navigation still replaces the entry. */
static int
frame_load_pageshow(
	struct frame_load *load,
	struct bind_window *window)
{
	struct vm_cell *root;
	struct vm_cover cover;
	int error;

	/* Its realm stays while the listeners run, which may take the frame away. */
	root = &window->realm->cell;
	error = vm_heap_add_root(load->page->heap, &root);
	if (error != 0)
		return error;

	/* The listeners run while the window says it is in its first pageshow. */
	window->in_pageshow = 1;
	cover = vm_cover_task_begin(load->page->heap);
	error = bind_fire_page_transition_covered(cover, window, "pageshow", 0);
	vm_cover_task_end(load->page->heap, cover);
	window->in_pageshow = 0;
	bind_window_reveal_show(window);
	vm_heap_remove_root(load->page->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the document was told it is shown. */
	return 0;
}

/*
 * The window of a parsed document that its frame still shows, its load not come, when the task that waited for that
 * load is set aside by a later attempt of the frame (NULL when there is none).  An attempt that brings no document (a
 * 204, a download, an address not shown) leaves it shown.
 */
static struct bind_window *
frame_load_left(
	const struct page *page,
	const struct frame_load *load)
{
	const struct frame_load *other;
	struct bind_window *window;
	size_t index;

	/* Only an iframe shows a document past the attempt that would have replaced it. */
	if (load->element->tag != DOM_TAG_IFRAME)
		return NULL;
	window = bind_frame_child(&load->element->node);
	if (window == NULL || window->detached || window->load_ended || window->document_parser != NULL)
		return NULL;

	/* One whose document is being made or waits is its own task's to complete. */
	for (index = 0; index < page->frame_loads.count; index++) {
		other = *(struct frame_load **)wb_vector_at(&page->frame_loads, index);
		if (other != NULL && other->element == load->element && other->step != FRAME_STEP_NONE &&
		    other->epoch == load->element->child_epoch)
			return NULL;
	}

	/* Succeeded: the document is left without a load to come. */
	return window;
}

/* Ends the loading of a document left shown: it is complete and hears no load, as one whose loading was stopped. */
static int
frame_load_end_left(
	struct page *page,
	struct bind_window *window)
{
	struct vm_cell *root;
	int error;

	/* Its realm stays while the listeners run, which may take the frame away. */
	root = &window->realm->cell;
	error = vm_heap_add_root(page->heap, &root);
	if (error != 0)
		return error;

	/* Its loading is over, without a load. */
	bind_window_set_load_ended(window);
	error = frame_load_tell_state(page, window, "complete");
	vm_heap_remove_root(page->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: the document shown is complete. */
	return 0;
}

/* Tells whether what a parsed child document waits for is on its way: a submission planned for its window or a navigation of its own frame, which leave it, a frame of its own (its own task aside, of this agent or of another), an external or added script, a sheet, an image, or a web font its text asks for (a layout asks first). */
static int
frame_load_waiting(
	struct page *page,
	const struct frame_load *load,
	struct bind_window *window)
{
	struct dom_node *walk;
	struct frame_load *other;
	size_t index;
	int planned;
	int current;

	/* A submission planned for it, or a navigation of its frame that waits to start, leaves the document before its load. */
	planned = bind_submission_planned(window);
	if (!window->parser_aborted && planned)
		return 1;
	if (!window->parser_aborted && load->element->child_navigation != NULL &&
	    load->element->child_navigation != load->element->child_source)
		return 1;

	/* A task of this agent for an element of the document, a waiting parsed one included, is a frame still loading. */
	for (index = 0; index < page->frame_loads.count; index++) {
		other = *(struct frame_load **)wb_vector_at(&page->frame_loads, index);
		if (other == NULL || other == load)
			continue;
		if (other->element->node.document != window->document)
			continue;
		current = frame_load_current(other);
		if (current)
			return 1;
	}

	/* A frame of another agent that has not loaded its document yet. */
	walk = window->document->node.first_child;
	while (walk != NULL) {
		if (walk->type == DOM_ELEMENT && ((struct dom_element *)walk)->frame_remote_loading)
			return 1;
		walk = dom_shadow_following(walk, &window->document->node);
	}

	/* An external script of the document, or a module a script added, has not run. */
	if (page_scripts_pending(page, window->document))
		return 1;

	/* A sheet its links name is on its way. */
	if (page_sheets_frame_pending(page, window->document))
		return 1;

	/* An image it shows has not come, or its element has not heard its load or error yet. */
	if (page_images_frame_pending(page, window->document))
		return 1;

	/* A web font its text asks for is on its way (a layout asks for them first). */
	frame_load_lay_fonts(page, window);
	if (!window->detached && page_fonts_loading_scope(page, window->document->font_scope))
		return 1;

	/* Nothing is on its way. */
	return 0;
}

/*
 * Declares the web fonts of a frame's shown document as its layout would and, when no layout has met one of them
 * yet, lays the document out, so that the faces its text wants start loading before its load is decided (as the
 * page's own document is laid out before its load).  A frame without a viewport leaves them to its first layout.
 */
static void
frame_load_lay_fonts(
	struct page *page,
	struct bind_window *window)
{
	struct dom_document *document;
	struct css_engine *engine;
	double width;
	double height;
	int viewport_width;
	int viewport_height;

	/* Not while the page is laid out or painted, nor for a document the page does not show. */
	document = window->document;
	if (page->laying_out || page->painting != 0 || page->gate_verifying || !page_document_shown(page, document))
		return;

	/* The faces of its sheets as they are now. */
	if (bind_window_child_styles(window, &engine, &viewport_width, &viewport_height) != 0 || engine == NULL)
		return;
	if (window->detached || window->document != document || page_fonts_add_frame(page, document, engine) != 0)
		return;

	/* The layout a script's geometry query in it would make, when a face waits for one. */
	if (page_fonts_unlaid_scope(page, document->font_scope))
		page_child_document_size(page, window, &width, &height);
}

/* Finishes the parsed child documents none of whose frames is loading any more, deepest first, until none is left to finish. */
static int
frame_load_finish_held(
	struct page *page)
{
	struct frame_load **slot;
	struct frame_load *load;
	struct bind_window *window;
	struct bind_window *left;
	struct vm_realm *realm;
	struct vm_cell *root;
	void *element_runner;
	size_t index;
	int progress;
	int current;
	int waiting;
	int error;

	/*
	 * Keeps the realm of the document in hand while its events run, which may
	 * take its frame away: they are told with covers, under which a realm
	 * nothing has is freed at once.
	 */
	root = NULL;
	error = vm_heap_add_root(page->heap, &root);
	if (error != 0)
		return error;

	/* A finished document can free the one above it, so the pass repeats while it makes progress. */
	do {
		progress = 0;
		for (index = page->frame_loads.count; index-- > 0;) {
			slot = wb_vector_at(&page->frame_loads, index);
			load = *slot;
			if (load == NULL || load->step == FRAME_STEP_NONE)
				continue;

			/* The document before this one is no longer in hand. */
			root = NULL;

			/* A document still in its frame waits while a frame of its own is loading. */
			window = NULL;
			current = frame_load_current(load);
			if (current) {
				realm = (struct vm_realm *)load->element->child_context;
				if (realm != NULL)
					window = realm->host;
				if (window != NULL && !window->detached) {
					root = &window->realm->cell;

					/* A document written and closed while its load waited ends again. */
					if (load->step == FRAME_STEP_LOAD && frame_load_rewritten(load, window))
						load->step = FRAME_STEP_END;

					if (load->step != FRAME_STEP_LOAD) {
						/*
						 * A parser of it is open, or what runs after its parse waits for a
						 * script or a sheet.  No other thread is woken meanwhile, or it and
						 * this one would ring each other for ever.
						 */
						waiting = window->document_parser != NULL;
						if (!waiting && load->step == FRAME_STEP_END)
							waiting = page_deferred_waiting(page, window);
						if (waiting && !window->parser_aborted)
							continue;
						element_runner = bind_element_runner(load->element);
						if (element_runner != bind_thread_runner()) {
							frame_ring(page, element_runner);
							continue;
						}
						error = frame_load_end(load, window);
						if (error != 0)
							goto out;
						if (load->step == FRAME_STEP_PARSE || load->step == FRAME_STEP_END)
							continue;

						/* One that ended without a load only goes (the scripts may have moved the vector's storage). */
						if (load->step == FRAME_STEP_NONE) {
							slot = wb_vector_at(&page->frame_loads, index);
							*slot = NULL;
							progress = 1;
							frame_load_release(load);
							continue;
						}
					}
					waiting = frame_load_waiting(page, load, window);
					if (waiting) {
						/* Meanwhile the links whose sheets are in tell it (on its own thread), once all have come. */
						if (!window->detached && bind_element_runner(load->element) == bind_thread_runner() &&
						    !page_sheets_frame_pending(page, window->document)) {
							error = page_sheets_frame_fire(page, window);
							if (error != 0)
								goto out;
						}
						continue;
					}
				}

				/* A frame of another thread is finished there, which is woken for it. */
				element_runner = bind_element_runner(load->element);
				if (element_runner != bind_thread_runner()) {
					frame_ring(page, element_runner);
					continue;
				}
			}

			/* A document its frame still shows past a later attempt is completed on its own thread, which is woken for it. */
			left = NULL;
			if (!current) {
				left = frame_load_left(page, load);
				if (left != NULL) {
					element_runner = bind_element_runner(load->element);
					if (element_runner != bind_thread_runner()) {
						frame_ring(page, element_runner);
						continue;
					}
				}
			}

			/* The task leaves the vector before its events run; one whose frame left only ends. */
			slot = wb_vector_at(&page->frame_loads, index);
			*slot = NULL;
			progress = 1;
			error = 0;
			if (current && window != NULL && !window->detached)
				error = frame_load_finish(load, window);
			frame_load_release(load);
			if (left != NULL && error == 0)
				error = frame_load_end_left(page, left);
			if (error != 0)
				goto out;
		}
	} while (progress);

out:
	/* No document is in hand any more. */
	vm_heap_remove_root(page->heap, &root);
	if (error != 0)
		return error;

	/* Succeeded: every document whose frames are done has completed. */
	return 0;
}

/* Gives each loaded child the content size of its iframe, object or embed for its viewport, from the page's last layout. */
static void
frame_size_walk(
	struct page *page,
	const struct layout_box *box)
{
	const struct dom_element *element;
	const struct vm_realm *child;
	struct bind_window *window;
	double exact_width;
	double exact_height;
	float zoom;
	int embeds;

	for (; box != NULL; box = box->next) {
		/* Passes by a box with no embedded document in it or below it. */
		if ((box->within & (LAYOUT_WITHIN_FRAME | LAYOUT_WITHIN_UNKNOWN)) == 0U)
			continue;

		/* Counts the box the walk looks at. */
		wb_stats_add(WB_STAT_LAYOUT_WALK_BOXES_COUNT, 1);

		if (box->node != NULL && box->node->type == DOM_ELEMENT) {
			element = (const struct dom_element *)box->node;
			if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IFRAME && element->frame_remote != NULL && page->frame_calls != NULL &&
			    page->frame_calls->remote_frame != NULL)
				(void)page->frame_calls->remote_frame(page->frame_calls_context, element, (int)layout_to_px(box->width), (int)layout_to_px(box->height),
				    box->style->zoom_eff > 0.0f ? box->style->zoom_eff : 1.0f);
			embeds = page_frame_embeds(element);
			if (embeds && element->child_context != NULL) {
				child = (const struct vm_realm *)element->child_context;
				window = child->host;
				if (window != NULL && !window->detached) {
					zoom = box->style->zoom_eff > 0.0f ? box->style->zoom_eff : 1.0f;
					exact_width = (double)layout_to_px(box->width) / (double)zoom;
					exact_height = (double)layout_to_px(box->height) / (double)zoom;
					bind_window_set_viewport_exact(window, (int)exact_width, (int)exact_height, exact_width, exact_height);
					bind_window_set_device_scale(window, (double)zoom);
					bind_window_inherit_screen(window, page->window);
				}
			}
		}

		/* Gives the boxes inside this one the sizes of their documents. */
		frame_size_walk(page, box->first_child);
	}
}

void
page_frames_size(
	struct page *page)
{
	if (page->laid_out && page->layout.root != NULL)
		frame_size_walk(page, page->layout.root);
}

/*
 * Tells each <object> and <embed> that shows an SVG document the size the
 * document gives it now, and marks one whose size changed for a new layout.
 * Nothing is done while the page is laid out or painted.
 */
void
page_frame_shapes_sync(
	struct page *page)
{
	struct bind_window *window;

	/* A layout or a painting reads the sizes: they stay as they are until it is done. */
	if (page->laying_out || page->painting || page->gate_verifying)
		return;

	/* Every window of a frame, the frames inside frames too. */
	for (window = page->windows; window != NULL; window = window->list_next)
		frame_shape_update(page, window);
}

/*
 * Measures a frame's SVG document for the <object> or <embed> that shows it,
 * when the document changed since it was measured.  An element whose frame
 * shows a document of another kind is told no size.
 */
static void
frame_shape_update(
	struct page *page,
	struct bind_window *window)
{
	struct img_bitmap picture;
	struct dom_element *element;
	struct dom_element *svg;
	struct dom_document *document;
	struct frame_shape *shape;
	int same;
	int error;

	/* Only a window an <object> or <embed> shows now. */
	element = window->frame;
	document = window->document;
	if (element == NULL || document == NULL || window->detached)
		return;
	if (element->ns != DOM_NS_HTML ||
	    (element->tag != DOM_TAG_OBJECT && element->tag != DOM_TAG_EMBED))
		return;
	if (element->child_context != &window->realm->cell)
		return;

	/* One never told a size needs one only for an SVG document. */
	shape = (struct frame_shape *)element->child_shape;
	if (shape == NULL && document->content != DOM_CONTENT_SVG)
		return;

	/* The document measured already, unchanged since. */
	if (shape != NULL && shape->document == document && shape->generation == document->generation)
		return;

	/* The size the root gives, none for another kind of document or one with no <svg> yet. */
	memset(&picture, 0, sizeof(picture));
	if (document->content == DOM_CONTENT_SVG) {
		svg = page_svg_first(document);
		if (svg != NULL) {
			error = page_svg_measure_document(page, svg, &picture);
			if (error != 0)
				memset(&picture, 0, sizeof(picture));
		}
	}

	/* The element keeps the size; without memory it keeps the default object size. */
	if (shape == NULL) {
		shape = calloc(1, sizeof(*shape));
		if (shape == NULL)
			return;
		element->child_shape = &shape->picture;
	}
	same = frame_shape_same(&shape->picture, &picture);
	shape->picture = picture;
	shape->document = document;
	shape->generation = document->generation;

	/* A new size lays the element out again. */
	if (!same)
		dom_note_change(&element->node, DOM_CHANGE_STATE, NULL, NULL);
}

/* Tells whether two measured sizes lay a box out the same. */
static int
frame_shape_same(
	const struct img_bitmap *first,
	const struct img_bitmap *second)
{
	return first->vector == second->vector &&
	    first->width == second->width &&
	    first->height == second->height &&
	    first->no_ratio == second->no_ratio &&
	    first->has_natural == second->has_natural &&
	    first->natural_width == second->natural_width &&
	    first->natural_height == second->natural_height &&
	    !(first->view_ratio < second->view_ratio) &&
	    !(first->view_ratio > second->view_ratio);
}

/* Finds the entry the page keeps for an iframe (NULL when it has none). */
static struct frame_cache_entry *
frame_cache_find(
	struct page *page,
	const struct dom_element *element)
{
	struct frame_cache_entry *entry;
	size_t index;

	for (index = 0; index < page->frame_cache.count; index++) {
		entry = frame_cache_at(page, index);
		if (entry->element == element)
			return entry;
	}
	return NULL;
}

/* Marks the pictures the painted documents the page keeps for its iframes point at (their trees and lists), for page_images_sweep. */
void
page_frames_mark_images(
	struct page *page,
	struct page_image_marks *marks)
{
	struct frame_cache_entry *entry;
	size_t index;

	for (index = 0; index < page->frame_cache.count; index++) {
		entry = frame_cache_at(page, index);
		if (entry->frame == NULL)
			continue;
		if (entry->tree != NULL && entry->tree->on)
			page_image_marks_tree(marks, &entry->tree->tree);
		page_image_marks_list(marks, &entry->frame->list);
	}
}

/* An entry of the page's frame cache by the address of its element, for page_frames_prune. */
struct frame_cache_key {
	uintptr_t address;
	size_t index;
};

/* Orders the keys by address. */
static int
frame_cache_key_compare(
	const void *left,
	const void *right)
{
	uintptr_t a;
	uintptr_t b;

	a = ((const struct frame_cache_key *)left)->address;
	b = ((const struct frame_cache_key *)right)->address;
	return a < b ? -1 : (a > b ? 1 : 0);
}

/* Marks the entries whose element is the node of a box of a tree, queueing the ones newly marked (0, or ENOMEM). */
static int
frame_cache_mark_tree(
	const struct layout_tree *tree,
	const struct frame_cache_key *keys,
	size_t count,
	unsigned char *live,
	size_t *queue,
	size_t *queued,
	struct wb_vector *boxes)
{
	const struct layout_box *box;
	const struct layout_box *child;
	const struct frame_cache_key *found;
	struct frame_cache_key key;

	if (tree->root == NULL)
		return 0;
	wb_vector_clear(boxes);
	box = tree->root;
	if (wb_vector_push(boxes, &box) != 0)
		return ENOMEM;
	while (boxes->count != 0) {
		box = *(const struct layout_box **)wb_vector_at(boxes, boxes->count - 1U);
		wb_vector_pop(boxes);
		if (box->node != NULL) {
			key.address = (uintptr_t)box->node;
			found = bsearch(&key, keys, count, sizeof(*keys), frame_cache_key_compare);
			if (found != NULL && !live[found->index]) {
				live[found->index] = 1;
				queue[(*queued)++] = found->index;
			}
		}
		for (child = box->first_child; child != NULL; child = child->next) {
			if (wb_vector_push(boxes, &child) != 0)
				return ENOMEM;
		}
	}
	return 0;
}

/*
 * The oldest select serial the layout of a painted iframe the page keeps was
 * prepared under (UINT64_MAX: none is kept).
 */
uint64_t
page_frames_fonts_oldest(
	const struct page *page)
{
	const struct frame_cache_entry *entry;
	uint64_t oldest;
	size_t index;

	oldest = UINT64_MAX;
	for (index = 0; index < page->frame_cache.count; index++) {
		entry = *(struct frame_cache_entry *const *)wb_vector_at(&page->frame_cache, index);
		if (entry->tree == NULL || !entry->tree->on)
			continue;
		if (entry->tree->tree.font_prepared < oldest)
			oldest = entry->tree->tree.font_prepared;
	}

	/* Succeeded: the oldest of them. */
	return oldest;
}

/*
 * Lets go of the painted documents the page keeps for iframes it no longer shows (after a layout, before its
 * generations are taken): an entry stays while its element has a box in the page's layout, or in the kept tree of
 * an entry that stays (an iframe inside an iframe).  The elements are compared by address alone, as one taken out
 * of its document may be gone.  Nothing goes while an entry is held on a stack (frame_cache_busy).
 */
void
page_frames_prune(
	struct page *page)
{
	struct frame_cache_entry *entry;
	struct frame_cache_key *keys;
	struct bind_window *window;
	struct wb_vector boxes;
	unsigned char *live;
	unsigned char *known;
	size_t *queue;
	size_t queued;
	size_t before;
	size_t count;
	size_t index;
	size_t found;
	size_t kept;
	int error;

	/* None inside a lend or a painting (skipping only puts it off to the next layout). */
	count = page->frame_cache.count;
	if (count == 0 || !page->laid_out || page->lending != 0 || page->painting != 0 || page->frame_cache_busy != 0)
		return;
	keys = calloc(count, sizeof(*keys));
	live = calloc(count, sizeof(*live));
	known = calloc(count, sizeof(*known));
	queue = calloc(count, sizeof(*queue));
	if (keys == NULL || live == NULL || known == NULL || queue == NULL) {
		free(keys);
		free(live);
		free(known);
		free(queue);
		return;
	}
	for (index = 0; index < count; index++) {
		entry = frame_cache_at(page, index);
		keys[index].address = (uintptr_t)(const void *)entry->element;
		keys[index].index = index;
	}
	qsort(keys, count, sizeof(*keys), frame_cache_key_compare);

	/*
	 * The iframes of the page's layout, then of the frames that stay, until no more are found.  Those of the page's
	 * layout just made, and of a frame that may be read (frame_cache_tree), are known to be alive.
	 */
	wb_vector_init(&boxes, sizeof(const struct layout_box *));
	queued = 0;
	error = frame_cache_mark_tree(&page->layout, keys, count, live, queue, &queued, &boxes);
	for (index = 0; index < queued; index++)
		known[queue[index]] = 1;
	for (index = 0; error == 0 && index < queued; index++) {
		entry = frame_cache_at(page, queue[index]);
		if (entry->frame == NULL || entry->tree == NULL || !entry->tree->on)
			continue;
		before = queued;
		error = frame_cache_mark_tree(&entry->tree->tree, keys, count, live, queue, &queued, &boxes);
		if (known[queue[index]] && frame_cache_tree(page, entry, entry->element) != NULL) {
			for (found = before; found < queued; found++)
				known[queue[found]] = 1;
		}
	}
	wb_vector_release(&boxes);

	/*
	 * After a painting, the frames it did not ask for, and those of a document the iframe no longer shows, go too
	 * (their entries stay), unless the frame's painting is held: what their documents kept for them goes with them,
	 * as it does for an entry whose frame went when its element showed another document (frame_cache_refresh).
	 */
	if (error == 0 && page->paint_generation != page->frames_pruned) {
		for (index = 0; index < count; index++) {
			entry = frame_cache_at(page, index);
			if (live[index] && entry->frame == NULL && entry->document != NULL) {
				page_frames_settle(page, entry->document);
				entry->document = NULL;
			}
			if (!live[index] || !known[index] || entry->frame == NULL)
				continue;
			window = bind_frame_child(&entry->element->node);
			if (window != NULL && window->frame_hold)
				continue;
			if (entry->seen && window != NULL && !window->detached && window->document == entry->document)
				continue;
			frame_cache_drop(entry);
			page_frames_settle(page, entry->document);
			entry->document = NULL;
		}
		for (index = 0; index < count; index++)
			frame_cache_at(page, index)->seen = 0;
		page->frames_pruned = page->paint_generation;
	}

	/* The others go (all stay when memory ran out), with what their documents kept for them; the ones that stay keep their order. */
	if (error == 0) {
		for (index = 0; index < count; index++) {
			entry = frame_cache_at(page, index);
			if (!live[index])
				frame_cache_drop(entry);
		}
		for (index = 0; index < count; index++) {
			entry = frame_cache_at(page, index);
			if (!live[index])
				page_frames_settle(page, entry->document);
		}
		kept = 0;
		for (index = 0; index < count; index++) {
			entry = frame_cache_at(page, index);
			if (!live[index]) {
				layout_transition_release(&entry->transition);
				vm_heap_remove_root(page->heap, (struct vm_cell **)&entry->document);
				free(entry);
				continue;
			}
			if (kept != index)
				*(struct frame_cache_entry **)wb_vector_at(&page->frame_cache, kept) = entry;
			kept++;
		}
		page->frame_cache.count = kept;
	}
	free(keys);
	free(live);
	free(known);
	free(queue);
}

/*
 * Gives the tree a hit test may read of the frame an entry keeps: the one the page's table has of the frame's document (the
 * newest), or the one the frame was painted of while its painting is held or its view transition runs.  NULL when the
 * frame's document is not the one the iframe shows now, or did not keep every subtree taken out of it since the tree was
 * begun (its nodes may then be gone), as for a frame not painted yet.  A tree's nodes are in the document or in what it
 * keeps, so alive, though some may be out of the document now (as for the page's own layout between a script and the next
 * layout).
 */
static struct layout_tree *
frame_cache_tree(
	const struct page *page,
	const struct frame_cache_entry *entry,
	const struct dom_element *element)
{
	struct bind_window *window;
	struct page_child_tree *record;

	if (entry == NULL || entry->frame == NULL || entry->tree == NULL || entry->document == NULL)
		return NULL;
	window = bind_frame_child(&element->node);
	if (window == NULL || window->detached || window->document != entry->document)
		return NULL;
	record = entry->tree;
	if (!window->frame_hold && !entry->on)
		record = page_child_tree_find(page, entry->document);
	if (record == NULL || !record->on || !record->readable || record->document != entry->document || entry->document->kept_lost > record->stamp)
		return NULL;
	return &record->tree;
}

/* Lets go of the painted frame an entry keeps, and of the layout it was painted of. */
static void
frame_cache_drop(
	struct frame_cache_entry *entry)
{
	paint_frame_release(entry->frame);
	entry->frame = NULL;
	page_child_tree_unref(entry->tree);
	entry->tree = NULL;
}

/*
 * Tells a document to keep what is taken out of it for as long as a layout the page keeps of it for a hit test was begun
 * before (the oldest one's serial; a painted frame's, or the table's), or to stop when the page keeps none of it that may
 * be read (one begun before the document lost what it kept is not read again).
 */
void
page_frames_settle(
	struct page *page,
	struct dom_document *document)
{
	struct frame_cache_entry *entry;
	struct page_child_tree *record;
	uint64_t oldest;
	size_t index;
	int kept;

	if (document == NULL)
		return;
	kept = 0;
	oldest = UINT64_MAX;
	for (index = 0; index <= page->frame_cache.count; index++) {
		if (index < page->frame_cache.count) {
			entry = frame_cache_at(page, index);
			if (entry->frame == NULL || entry->document != document)
				continue;
			record = entry->tree;
		} else {
			record = page_child_tree_find(page, document);
		}
		if (record == NULL || !record->readable || record->stamp < document->kept_lost)
			continue;
		kept = 1;
		if (record->stamp < oldest)
			oldest = record->stamp;
	}
	if (!kept)
		dom_keep_removed(document, 0);
	else
		dom_kept_release(document, oldest);
}

/* Has the page whose own heap is full let go of what it keeps for its frames. */
static void
frame_cache_pressure(
	void *context)
{
	page_frames_make_room(context);
}

/*
 * Lets every document the page keeps frames of go of what it kept for them, when the page's heap is full (the frames
 * are then not read until painted again: frame_cache_tree).
 */
void
page_frames_make_room(
	struct page *page)
{
	struct frame_cache_entry *entry;
	size_t index;

	for (index = 0; index < page->frame_cache.count; index++) {
		entry = frame_cache_at(page, index);
		if (entry->document != NULL && entry->document->keep_removed)
			dom_kept_lose(entry->document);
	}
}

/* Finds the entry the page keeps for an iframe, making an empty one when it has none (NULL when memory runs out). */
static struct frame_cache_entry *
frame_cache_get(
	struct page *page,
	const struct dom_element *element)
{
	struct frame_cache_entry *entry;

	entry = frame_cache_find(page, element);
	if (entry != NULL)
		return entry;
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return NULL;
	entry->element = element;
	entry->epoch = element->child_loaded_epoch;
	if (vm_heap_add_root(page->heap, (struct vm_cell **)&entry->document) != 0) {
		free(entry);
		return NULL;
	}
	if (wb_vector_push(&page->frame_cache, &entry) != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&entry->document);
		free(entry);
		return NULL;
	}

	/* The page's own heap asks it for room when it is full (one it shares asks each of its pages). */
	if (page->shared == NULL)
		vm_heap_set_pressure(page->heap, frame_cache_pressure, page);
	return entry;
}

/*
 * An iframe element is leaving its document: retires its child document's active
 * sheet faces and clears the cached frame entry's element pointer (the address
 * may be reused by another element).  The entry stays (it may be on a stack) and
 * goes at the next prune.  The iframes of the document it showed leave through
 * their own calls.
 */
void
page_frame_removed(
	void *context,
	struct dom_element *element)
{
	struct page *page;
	struct bind_window *child;
	struct frame_cache_entry *entry;

	/* Clears active sheet face ranks for the child document leaving its frame. */
	page = context;
	child = bind_frame_child(&element->node);
	if (child != NULL && child->document != NULL && child->document->font_scope != 0U)
		page_fonts_detach_scope(page, child->document->font_scope);

	/* Detaches any cached frame picture entry referencing this element address. */
	entry = frame_cache_find(context, element);
	if (entry != NULL)
		entry->element = NULL;
}

/* Starts an entry again when a document replaced the one its element showed (the frame kept is the old document's picture). */
static void
frame_cache_refresh(
	struct frame_cache_entry *entry,
	const struct dom_element *element)
{
	if (entry->epoch == element->child_loaded_epoch)
		return;
	if (entry->on) {
		layout_transition_release(&entry->transition);
		entry->on = 0;
	}
	frame_cache_drop(entry);
	entry->generation++;
	entry->epoch = element->child_loaded_epoch;
}

/* frame_cache_get, for the document the element shows now. */
static struct frame_cache_entry *
frame_cache_current(
	struct page *page,
	const struct dom_element *element)
{
	struct frame_cache_entry *entry;

	entry = frame_cache_get(page, element);
	if (entry != NULL)
		frame_cache_refresh(entry, element);
	return entry;
}

/*
 * Gives the layout of the document an <iframe> element shows in a viewport of a size in the frame's own pixels device
 * pixels (zoom is the factor the frame's document is under): a reference the caller lets go (page_child_tree_unref), NULL
 * when the frame has no document or cascade yet.  A transition given is the one the tree is built with; apart makes a tree
 * of the caller's own (for a transition to be measured), out of the page's table.  The engine is held for the whole
 * call, as the tree given holds it.
 */
static int
frame_tree(
	struct page *page,
	const struct dom_element *element,
	layout_unit width,
	layout_unit height,
	float zoom,
	const struct layout_transition *transition,
	int apart,
	struct page_child_tree **out)
{
	struct bind_window *window;
	struct dom_document *document;
	struct css_engine *engine;
	struct bind_style_context *styles;
	struct page_child_tree *record;
	double scroll_x;
	double scroll_y;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double exact_width;
	double exact_height;
	layout_unit moved_by;
	int viewport_width;
	int viewport_height;
	int current_width;
	int current_height;
	int built;
	int status;

	*out = NULL;
	window = bind_frame_child(&element->node);
	if (window == NULL || window->detached || window->document == NULL)
		return 0;
	status = bind_window_child_styles(window, &engine, &viewport_width, &viewport_height);
	if (status != 0 || engine == NULL || window->detached)
		return 0;

	/* The engine is held for the whole call, as a layout made with it holds it. */
	styles = bind_window_child_styles_hold(window, engine);
	if (styles == NULL)
		return 0;

	/* No size given: the frame's own, in its unzoomed pixels (the real ones, its box's divided by the zoom), under the zoom it has. */
	if (zoom <= 0.0f)
		zoom = css_engine_base_zoom(engine);
	bind_window_viewport_exact(window, &exact_width, &exact_height);
	if (layout_to_px(width) > 0)
		viewport_width = (int)layout_to_px(width);
	else
		viewport_width = (int)(exact_width * (double)zoom + FRAME_PIXEL_SLACK);
	if (layout_to_px(height) > 0)
		viewport_height = (int)layout_to_px(height);
	else
		viewport_height = (int)(exact_height * (double)zoom + FRAME_PIXEL_SLACK);
	css_engine_set_base_zoom(engine, zoom);
	document = window->document;
	scroll_x = document->scroll_x;
	scroll_y = document->scroll_y;

	/* The page's table's layout of the document when it was made of all this one is made of, or one made now. */
	status = page_child_tree_make(page, document, engine, viewport_width, viewport_height, layout_place_from_px((float)(scroll_x * zoom)),
	    layout_place_from_px((float)(scroll_y * zoom)), transition, apart, &record, &built);

	/* A scroll the document no longer reaches (it shrank, or its frame grew) is kept inside it, and laid out at that. */
	if (status == 0) {
		page_scroll_limits(&record->tree, (double)viewport_width, (double)viewport_height, &low_x, &high_x, &low_y, &high_y);

		/* What moved the content above the viewport's anchor moves the scroll by as much (css-scroll-anchoring). */
		if (transition == NULL && !apart && scroll_y > 0.0 && record->tree.root != NULL) {
			moved_by = layout_anchor_moved(document, &document->node, record->tree.root, 0);
			scroll_y += (double)layout_to_px(moved_by) / zoom;
		}

		/* The scroll kept within what the document scrolls over. */
		page_scroll_clamp(&scroll_x, low_x / zoom, high_x / zoom);
		page_scroll_clamp(&scroll_y, low_y / zoom, high_y / zoom);
		if (scroll_x != document->scroll_x || scroll_y != document->scroll_y) {
			document->scroll_x = scroll_x;
			document->scroll_y = scroll_y;

			/* Its scroll events are noted on the page's thread once the lend is back (this may be a painting). */
			frame_scroll_note(page, &document->node);

			/* The containers this tree held elsewhere are written back before the tree goes: its notes are already the new ones. */
			if (transition == NULL)
				frame_scroll_settle(page, &record->tree);
			page_child_tree_unref(record);
			page->frame_why = PAGE_FRAME_WHY_SCROLL;

			/* The second layout is made with the cascade the window has now, held as the first was. */
			bind_window_child_styles_discard(styles);
			status = bind_window_child_styles(window, &engine, &current_width, &current_height);
			if (status != 0 || engine == NULL || window->detached || window->document != document)
				return 0;
			styles = bind_window_child_styles_hold(window, engine);
			if (styles == NULL)
				return 0;
			css_engine_set_base_zoom(engine, zoom);
			status = page_child_tree_make(page, document, engine, viewport_width, viewport_height, layout_place_from_px((float)(scroll_x * zoom)),
			    layout_place_from_px((float)(scroll_y * zoom)), transition, apart, &record, &built);
		}
	}
	if (status != 0) {
		bind_window_child_styles_discard(styles);
		return 0;
	}

	/* Verifying: a tree made before is compared with a whole one, painted as it is (the focus is set for each painting). */
	if (!built && transition == NULL && !apart && document->heap == page->heap && page_cache_mode() == PAGE_CACHE_VERIFY) {
		record->tree.focused = NULL;
		record->tree.range_pressed = NULL;
		record->tree.mark_count = 0;
		record->tree.composition_marked = 0;
		record->tree.caret_block_control = NULL;
		record->tree.caret_block_end = 0;
		page_child_verify(page, document, engine, &record->tree, viewport_width, viewport_height, record->laid.scroll_x, record->laid.scroll_y);
	}
	*out = record;

	/* The elements the layout held are written back, not in a view transition's tree, and noted as the document is. */
	if (transition == NULL) {
		frame_scroll_settle(page, &record->tree);

		/* What the viewport now holds in place is noted for the next layout. */
		if (!apart)
			layout_anchor_frame_note(document, &record->tree, zoom);
	}
	page_frame_scrolls_note(page);

	/* The tree holds its engine itself. */
	bind_window_child_styles_discard(styles);
	return 0;
}

/*
 * Keeps a node whose scroll a frame's layout held, for the page's thread to
 * note (page_frame_scrolls_note).  A failure for memory loses its events.
 */
static void
frame_scroll_note(
	struct page *page,
	struct dom_node *node)
{
	(void)wb_vector_push(&page->scroll_settled, &node);
}

/* Writes the places a frame's layout held its elements' scrolls at back to them (as page_scroll_settle, noted later). */
static void
frame_scroll_settle(
	struct page *page,
	const struct layout_tree *tree)
{
	const struct layout_scroll_clamp *clamp;
	struct dom_element *element;
	size_t index;

	/* Each element the layout held. */
	for (index = 0; index < tree->scroll_clamp_count; index++) {
		clamp = &tree->scroll_clamps[index];
		element = clamp->element;

		/* An element written back already (a tree taken from the geometry) is left. */
		if (element->scroll_x == clamp->x && element->scroll_y == clamp->y)
			continue;
		element->scroll_x = clamp->x;
		element->scroll_y = clamp->y;
		frame_scroll_note(page, &element->node);

		/* A box an anchor placed was put where the scroll stood before: the frame is laid out again. */
		if (tree->anchor_followed)
			dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
	}
}

/*
 * Holds the cascade of a frame's window, under the frame's zoom, for the
 * styles of its custom highlights and of its selection; NULL, and no engine,
 * for a window without either.  The holder goes with bind_window_child_styles_discard.
 */
static struct bind_style_context *
frame_highlight_styles(
	struct page *page,
	struct bind_window *window,
	float zoom,
	struct css_engine **engine)
{
	struct bind_highlight given;
	struct bind_highlight_range range;
	struct bind_style_context *styles;
	int viewport_width;
	int viewport_height;
	int found;
	int status;

	/* A frame without highlights, selection, places find found and text a directive named takes no engine. */
	*engine = NULL;
	if (window == NULL)
		return NULL;
	found = bind_highlights_at(window, 0, &given);
	if (found == 0)
		found = page_highlights_selection(page, window, &range);
	if (found == 0)
		found = page_find_marked(page, window->document);
	if (found == 0)
		found = bind_text_target_count(window) != 0U;
	if (found == 0)
		return NULL;

	/* The engine, as frame_tree takes and holds it. */
	status = bind_window_child_styles(window, engine, &viewport_width, &viewport_height);
	if (status != 0 || *engine == NULL || window->detached) {
		*engine = NULL;
		return NULL;
	}
	styles = bind_window_child_styles_hold(window, *engine);
	if (styles == NULL) {
		*engine = NULL;
		return NULL;
	}

	/* A cascade made again does not have the frame's zoom yet. */
	if (zoom > 0.0f)
		css_engine_set_base_zoom(*engine, zoom);

	/* Succeeded: the engine is held. */
	return styles;
}

/*
 * Lays out and paints the document an <iframe> element shows in a viewport of a size, and keeps the result in the
 * page's cache (NULL out when the frame has no document or cascade yet; otherwise a reference the caller releases).
 */
static int
frame_make_held(
	struct page *page,
	const struct dom_element *element,
	layout_unit width,
	layout_unit height,
	float zoom,
	struct dom_document *document,
	uint64_t stamp,
	struct dom_document **old,
	struct paint_frame **out)
{
	struct page_child_tree *record;
	struct layout_tree *tree;
	struct paint_frame *frame;
	struct frame_cache_entry *entry;
	struct bind_window *window;
	struct bind_window *window0;
	struct bind_style_context *styles;
	struct css_engine *engine;
	uint64_t epoch0;
	int has_content;
	int status;

	*out = NULL;
	*old = NULL;
	entry = frame_cache_current(page, element);

	/* The context the frame is made for: a script the lends let run may replace it (the tree is then of a document that is gone). */
	window0 = bind_frame_child(&element->node);
	epoch0 = element->child_loaded_epoch;
	status = frame_tree(page, element, width, height, zoom, entry != NULL && entry->on ? &entry->transition : NULL, 0, &record);
	if (status != 0 || record == NULL)
		return status;
	frame = calloc(1, sizeof(*frame));
	if (frame == NULL) {
		page_child_tree_unref(record);
		return ENOMEM;
	}
	tree = &record->tree;
	frame->scroll_x = tree->scroll_x;
	frame->scroll_y = tree->scroll_y;
	frame->refs = 1U;

	/* The tree is not made again in place while it is painted (a script the lends let run may ask for a layout of it). */
	record->readers++;
	tree->focused = page->window_focused ? page_focused_element(page) : NULL;
	tree->range_pressed = page->range_pressed;
	page_compose_marks(page, tree, window0 != NULL ? window0->document : NULL);
	page_caret_block(page, tree, window0 != NULL ? window0->document : NULL);

	/* A touch-action or a slider in it is one the shell waits for the page's answer for. */
	frame->touch_actions = page_touch_actions_find(tree);
	if (frame->touch_actions)
		page->touch_actions_used = 1;

	/* The frame's own highlights are painted over it, with the styles of its document. */
	styles = frame_highlight_styles(page, window0, zoom, &engine);
	status = page_lend_paint(page, &frame->list, tree, engine, window0);
	if (styles != NULL)
		bind_window_child_styles_discard(styles);

	/* A script the lends let run may have taken the iframe out, or shown another document in it: it shows nothing then. */
	window = bind_frame_child(&element->node);
	if (status == 0 && (window == NULL || window != window0 || element->child_loaded_epoch != epoch0 || window->detached ||
	    window->document == NULL)) {
		record->readers--;
		page_child_tree_unref(record);
		paint_frame_release(frame);
		return 0;
	}
	if (status == 0)
		status = page_paint_frame_focus(page, &frame->list, tree, window->document);
	record->readers--;
	if (status != 0) {
		page_child_tree_unref(record);
		paint_frame_release(frame);
		return status;
	}

	/* The blank document an iframe begins with lets the page through in either scheme until a script opens it, as in other browsers. */
	if (window->document->resource_url == NULL && !window->document->blank_navigated && window->stream_opens == 0U)
		frame->list.canvas_base = 0U;

	/* Notes contentful frame paintings once per unrecorded child document for script-thread recording. */
	has_content = 0;
	if (!window->paint_recorded) {
		has_content = page_paint_list_has_content(&frame->list, frame->scroll_x, frame->scroll_y, width, height);
		if (!page->gate_verifying) {
			if (has_content) {
				if (window->hidden || (page->frame_seen_given && !page->frame_seen_any)) {
					page->frame_paint_skipped_hidden = 1;
				} else if (!window->paint_pending) {
					window->paint_pending = 1;
					page->frame_paint_due = 1;
				}
			} else {
				page->frame_paint_unrecorded = 1;
			}
		}
	}

	/* The page keeps it too, for as long as the frame's painting may be held. */
	entry = frame_cache_get(page, element);
	if (entry != NULL) {
		portable_atomic_fetch_add(&frame->refs, 1U, PORTABLE_RELAXED);
		frame_cache_drop(entry);
		entry->frame = frame;
		entry->keyed = 0;
		entry->has_content = has_content;
		*old = entry->document;
		entry->document = document;
		record->refs++;
		entry->tree = record;

		/* Its nodes are all alive from the frame's beginning on (also those of a tree made before, of the same document as it is). */
		record->readable = document != NULL;
		record->stamp = stamp;
	}
	page_child_tree_unref(record);
	*out = frame;
	return 0;
}

/* frame_make, with the page's frame cache held (no entry goes while it runs). */
static int
frame_make(
	struct page *page,
	const struct dom_element *element,
	layout_unit width,
	layout_unit height,
	float zoom,
	struct paint_frame **out)
{
	struct bind_window *window;
	struct dom_document *document;
	struct dom_document *old;
	uint64_t stamp;
	int status;

	/*
	 * The document keeps what is taken out of it from before the frame is begun (a script the lends let run may
	 * take nodes out of it), unless it is of another heap: then the frame is not read (frame_cache_tree).
	 */
	document = NULL;
	window = bind_frame_child(&element->node);
	if (window != NULL && !window->detached && window->document != NULL && window->document->heap == page->heap) {
		document = window->document;
		dom_keep_removed(document, 1);
	}
	stamp = dom_detach_serial();

	page->frame_cache_busy++;
	status = frame_make_held(page, element, width, height, zoom, document, stamp, &old, out);
	page->frame_cache_busy--;

	/* What the frames the page keeps no longer need goes. */
	page_frames_settle(page, document);
	if (old != document)
		page_frames_settle(page, old);
	return status;
}

/* Marks as asked for the frames a kept frame's list holds, and theirs, as painting it again would have (page_frames_prune keeps them). */
static void
frame_cache_see(
	struct page *page,
	const struct paint_frame *frame,
	int depth)
{
	const struct paint_frame *held;
	struct frame_cache_entry *entry;
	struct bind_window *window;
	size_t index;
	size_t at;

	if (depth > 64)
		return;
	for (index = 0; index < frame->list.frames.count; index++) {
		held = *(struct paint_frame *const *)wb_vector_at(&frame->list.frames, index);
		for (at = 0; at < page->frame_cache.count; at++) {
			entry = frame_cache_at(page, at);
			if (entry->frame == held) {
				entry->seen = 1;
				if (!page->gate_verifying && entry->element != NULL) {
					window = bind_frame_child(&entry->element->node);
					if (window != NULL && !window->detached && !window->paint_recorded) {
						if (entry->has_content) {
							if (window->hidden || (page->frame_seen_given && !page->frame_seen_any)) {
								page->frame_paint_skipped_hidden = 1;
							} else if (!window->paint_pending) {
								window->paint_pending = 1;
								page->frame_paint_due = 1;
							}
						} else {
							page->frame_paint_unrecorded = 1;
						}
					}
				}
				frame_cache_see(page, held, depth + 1);
				break;
			}
		}
	}
}

/* Reads what the painting of the document a frame's window shows is made of now, at a size and zoom. */
static void
frame_paint_key_read(
	const struct page *page,
	const struct frame_cache_entry *entry,
	struct bind_window *window,
	layout_unit width,
	layout_unit height,
	float zoom,
	struct frame_paint_key *key)
{
	size_t iframes;

	memset(key, 0, sizeof(*key));
	key->document = window->document;
	iframes = 0;
	key->frames = frame_document_sum(window->document, 0, &iframes);
	key->generation = window->document->generation;
	key->sheets = window->host.sheets_generation != NULL ? window->host.sheets_generation(window->host.context) : 0U;
	key->images = window->document->images_generation;
	key->images_whole = page->images_whole_generation;
	key->fonts = page->fonts_generation;
	key->fonts_hidden = page->fonts_hidden_generation;
	key->visits = page->visits_generation;
	key->focus = page->focus_generation;
	key->transition = entry->generation;
	key->sandbox = window->sandbox;
	key->window_focused = page->window_focused;
	key->dark = window->dark;
	key->fullscreen = window->window_fullscreen;
	key->viewport_width = window->viewport_width;
	key->viewport_height = window->viewport_height;
	key->screen_width = window->screen_width;
	key->screen_height = window->screen_height;
	key->width = width;
	key->height = height;
	key->zoom = zoom;
	key->device_scale = window->device_scale;
	key->scroll_x = window->document->scroll_x;
	key->scroll_y = window->document->scroll_y;
}

/*
 * Gives the painted document an <iframe> element shows, for the painting of the page (a reference the caller
 * releases; NULL when the frame has no document or no cascade yet).  While the frame's document holds its
 * painting (a view transition's update callback is running) the one kept is given again.
 */
int
page_frame_paint(
	void *context,
	const struct dom_element *element,
	layout_unit width,
	layout_unit height,
	float zoom,
	struct paint_frame **out)
{
	struct page *page;
	struct bind_window *window;
	struct frame_cache_entry *entry;
	struct frame_paint_key key;
	int status;
	int own;

	page = context;
	*out = NULL;
	window = bind_frame_child(&element->node);
	if (window == NULL || window->detached || window->document == NULL)
		return 0;
	entry = frame_cache_find(page, element);
	if (entry != NULL)
		frame_cache_refresh(entry, element);
	if (window->frame_hold && entry != NULL && entry->frame != NULL) {
		entry->seen = 1;
		portable_atomic_fetch_add(&entry->frame->refs, 1U, PORTABLE_RELAXED);
		*out = entry->frame;
		return 0;
	}

	/*
	 * The frame kept, when nothing it was painted of moved since: not in a view transition, and no video of a frame's
	 * document (its pictures and controls are drawn into the list).
	 */
	memset(&key, 0, sizeof(key));
	if (entry != NULL && !entry->on && !page_media_in_frames(page)) {
		frame_paint_key_read(page, entry, window, width, height, zoom, &key);
		if (entry->keyed && frame_cache_tree(page, entry, element) != NULL && memcmp(&key, &entry->key, sizeof(key)) == 0) {
			entry->seen = 1;
			if (!page->gate_verifying && !window->paint_recorded) {
				if (entry->has_content) {
					if (window->hidden || (page->frame_seen_given && !page->frame_seen_any)) {
						page->frame_paint_skipped_hidden = 1;
					} else if (!window->paint_pending) {
						window->paint_pending = 1;
						page->frame_paint_due = 1;
					}
				} else {
					page->frame_paint_unrecorded = 1;
				}
			}
			frame_cache_see(page, entry->frame, 0);
			portable_atomic_fetch_add(&entry->frame->refs, 1U, PORTABLE_RELAXED);
			*out = entry->frame;
			return 0;
		}
	}

	/* A frame's list is not the page's: its pictures are drawn as it is made. */
	own = page->images_svg_list;
	page->images_svg_list = 0;
	status = frame_make(page, element, width, height, zoom, out);
	page->images_svg_list = own;
	entry = frame_cache_find(page, element);
	if (entry != NULL)
		entry->seen = 1;

	/* What it was painted of, its scroll as the layout kept it inside the document, when nothing moved while it was made. */
	if (status == 0 && *out != NULL && entry != NULL && entry->frame == *out && key.document != NULL && window == bind_frame_child(&element->node) &&
	    !window->detached && window->document == key.document && window->document->generation == key.generation) {
		key.scroll_x = window->document->scroll_x;
		key.scroll_y = window->document->scroll_y;
		memcpy(&entry->key, &key, sizeof(key));
		entry->keyed = 1;
	}
	return status;
}

/*
 * Promotes contentful child iframes painted into a display list while hidden
 * to pending script-thread recording once their windows become visible.
 */
void
page_frames_collect_hidden_paint(
	struct page *page,
	const struct paint_list *list)
{
	const struct paint_frame_slot *slot;
	const struct paint_frame *frame;
	size_t index;
	int still_hidden;

	/* Requires an active page and painted display list. */
	if (page == NULL || list == NULL)
		return;

	/* Walks every child frame currently painted in the display list or scene. */
	still_hidden = 0;
	if (list->slots.count > 0U) {
		for (index = 0U; index < list->slots.count; index++) {
			slot = wb_vector_at(&list->slots, index);
			if (slot->frame != NULL)
				frame_collect_hidden_frame(page, slot->frame, 0, &still_hidden);
		}
	} else {
		for (index = 0U; index < list->frames.count; index++) {
			frame = *(struct paint_frame *const *)wb_vector_at(&list->frames, index);
			if (frame != NULL)
				frame_collect_hidden_frame(page, frame, 0, &still_hidden);
		}
	}

	/* Clears the hidden-frame flag once no painted contentful child frame remains hidden. */
	if (!still_hidden)
		page->frame_paint_skipped_hidden = 0;
}

/* Checks one painted child frame and its nested child frames for newly visible unrecorded windows. */
static void
frame_collect_hidden_frame(
	struct page *page,
	const struct paint_frame *frame,
	int depth,
	int *still_hidden)
{
	const struct paint_frame *nested;
	struct frame_cache_entry *entry;
	struct bind_window *window;
	size_t at;
	size_t index;

	/* Guards recursion depth to match frame_cache_see. */
	if (depth > 64 || frame == NULL)
		return;

	/* Matches the painted frame against the page's frame cache to inspect its contentful flag. */
	for (at = 0U; at < page->frame_cache.count; at++) {
		entry = frame_cache_at(page, at);
		if (entry->frame != frame)
			continue;
		if (entry->has_content && entry->element != NULL) {
			window = bind_frame_child(&entry->element->node);
			if (window != NULL && !window->detached && !window->paint_recorded) {
				if (window->hidden || (page->frame_seen_given && !page->frame_seen_any)) {
					*still_hidden = 1;
				} else if (!window->paint_pending) {
					window->paint_pending = 1;
					page->frame_paint_due = 1;
				}
			}
		}
		break;
	}

	/* Visits nested same-agent child frames painted inside this frame. */
	for (index = 0U; index < frame->list.frames.count; index++) {
		nested = *(struct paint_frame *const *)wb_vector_at(&frame->list.frames, index);
		if (nested != NULL)
			frame_collect_hidden_frame(page, nested, depth + 1, still_hidden);
	}
}

/*
 * Rechecks painted same-agent child frame slots in a display list or renewed
 * scene after live image, canvas, or video pixels changed, promoting newly
 * contentful unrecorded child windows without rebuilding their frame lists.
 */
void
page_frames_check_pixels(
	struct page *page,
	const struct paint_list *list)
{
	int still_unrecorded;

	/* Requires an active page and painted display list with frame slots. */
	if (page == NULL || list == NULL)
		return;

	/* Walks top-level and nested child frame slots using the live items in list. */
	still_unrecorded = 0;
	if (list->slots.count > 0U) {
		frame_check_slot_pixels(page,
					list,
					(const struct paint_frame_slot *)list->slots.items,
					list->slots.count,
					0U,
					0,
					0,
					0,
					&still_unrecorded);
	}

	/* Records the live pixel generations just checked and clears the unrecorded hint when none remain. */
	page->frame_paint_images = page->images_pixels_generation;
	page->frame_paint_canvas = page->canvas_generation;
	page->frame_paint_media = page->media_picture_generation;
	if (!still_unrecorded)
		page->frame_paint_unrecorded = 0;
}

/* Inspects one level of embedded same-agent frame slots in a parent display list for newly arrived pixels. */
static void
frame_check_slot_pixels(
	struct page *page,
	const struct paint_list *list,
	const struct paint_frame_slot *slots,
	size_t slot_count,
	size_t base_offset,
	int64_t origin_x,
	int64_t origin_y,
	int depth,
	int *still_unrecorded)
{
	const struct paint_item *items;
	const struct paint_frame_slot *slot;
	const struct paint_frame_slot *sub_slots;
	struct frame_cache_entry *entry;
	struct frame_cache_entry *candidate;
	struct bind_window *window;
	size_t index;
	size_t at;
	size_t slot_base;
	size_t slot_end;
	size_t canvas_offset;
	size_t sub_slot_count;
	layout_unit clip_x;
	layout_unit clip_y;
	layout_unit clip_width;
	layout_unit clip_height;
	int64_t next_origin_x;
	int64_t next_origin_y;
	int has_content;

	/* Guards recursion depth to match frame_cache_see. */
	if (depth > 64 || slots == NULL || slot_count == 0U)
		return;

	/* Visits each embedded same-agent child slot and recurses into any nested slots. */
	items = (const struct paint_item *)list->items.items;
	for (index = 0U; index < slot_count; index++) {
		slot = &slots[index];
		if (slot->frame == NULL)
			continue;
		if (base_offset > list->items.count || slot->first > list->items.count - base_offset)
			continue;
		slot_base = base_offset + slot->first;
		if (slot->count > list->items.count - slot_base)
			continue;
		if (slot->count < slot->frame->list.items.count)
			continue;
		slot_end = slot_base + slot->count;
		canvas_offset = slot->count - slot->frame->list.items.count;

		/* Matches the painted frame against the page's frame cache to reach its current child window safely. */
		entry = NULL;
		for (at = 0U; at < page->frame_cache.count; at++) {
			candidate = frame_cache_at(page, at);
			if (candidate->frame == slot->frame) {
				entry = candidate;
				break;
			}
		}

		/* Checks an unrecorded child frame slot whose document still matches the painted frame. */
		if (entry != NULL && entry->element != NULL) {
			window = bind_frame_child(&entry->element->node);
			if (window != NULL &&
			    !window->detached &&
			    window->document != NULL &&
			    window->document == entry->document &&
			    !window->paint_recorded) {
				if (entry->has_content) {
					if (window->hidden || (page->frame_seen_given && !page->frame_seen_any)) {
						page->frame_paint_skipped_hidden = 1;
					} else if (!window->paint_pending) {
						window->paint_pending = 1;
						page->frame_paint_due = 1;
					}
				} else if (slot->count > 0U) {
					/* Takes the iframe's content-box clip emitted immediately before the slot. */
					if (slot_base > 0U &&
					    items[slot_base - 1U].kind == PAINT_CLIP &&
					    items[slot_base - 1U].open == 0U) {
						clip_x = items[slot_base - 1U].x;
						clip_y = items[slot_base - 1U].y;
						clip_width = items[slot_base - 1U].width;
						clip_height = items[slot_base - 1U].height;
					} else {
						clip_x = (layout_unit)(origin_x + (int64_t)slot->x);
						clip_y = (layout_unit)(origin_y + (int64_t)slot->y);
						clip_width = slot->width;
						clip_height = slot->height;
					}

					/* Scans only this iframe's own renewed items, excluding nested sub-slots. */
					sub_slots = (const struct paint_frame_slot *)slot->frame->list.slots.items;
					sub_slot_count = slot->frame->list.slots.count;
					has_content = page_paint_list_slot_has_content(list,
										       slot_base,
										       slot_end,
										       clip_x,
										       clip_y,
										       clip_width,
										       clip_height,
										       sub_slots,
										       sub_slot_count,
										       slot_base + canvas_offset);
					if (has_content) {
						entry->has_content = 1;
						if (window->hidden || (page->frame_seen_given && !page->frame_seen_any)) {
							page->frame_paint_skipped_hidden = 1;
						} else if (!window->paint_pending) {
							window->paint_pending = 1;
							page->frame_paint_due = 1;
						}
					} else {
						*still_unrecorded = 1;
					}
				} else {
					*still_unrecorded = 1;
				}
			}
		}

		/* Recurses into nested same-agent child frames even when the enclosing iframe already recorded. */
		if (slot->frame->list.slots.count > 0U && depth < 64) {
			next_origin_x = origin_x + (int64_t)slot->x - (int64_t)slot->frame->scroll_x;
			next_origin_y = origin_y + (int64_t)slot->y - (int64_t)slot->frame->scroll_y;
			frame_check_slot_pixels(page,
						list,
						(const struct paint_frame_slot *)slot->frame->list.slots.items,
						slot->frame->list.slots.count,
						slot_base + canvas_offset,
						next_origin_x,
						next_origin_y,
						depth + 1,
						still_unrecorded);
		}
	}
}

/*
 * Paints the document an <iframe> shows as it is now and keeps it (the frame is then asked to hold it).  The iframe may
 * be in the document of another iframe: its box is in the layout that document was last painted in.
 */
int
page_frame_capture(
	void *context,
	struct dom_element *element)
{
	struct page *page;
	struct paint_frame *frame;
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	int error;

	page = context;
	if (!page_frame_tree(page, element->node.document, &tree, &left, &top))
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL)
		return 0;
	error = frame_make(page, element, box->width, box->height, box->style->zoom_eff, &frame);
	if (error == 0 && frame != NULL)
		paint_frame_release(frame);
	return error;
}

/*
 * Adds up the generations of the documents the iframes, objects and embeds below a document (and in the shadow trees
 * of its hosts) hold (a change in any of them changes the sum), and counts those elements met in *iframes.
 */
static uint64_t
frame_generation_walk(
	const struct dom_node *node,
	int depth,
	size_t *iframes)
{
	const struct dom_node *child;
	const struct dom_element *element;
	const struct vm_realm *realm;
	const struct bind_window *window;
	uint64_t sum;
	int embeds;

	sum = 0;
	if (depth > 64)
		return 0;
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		embeds = page_frame_embeds(element);
		if (embeds)
			(*iframes)++;
		if (embeds && element->child_context != NULL) {
			realm = (const struct vm_realm *)element->child_context;
			window = realm->host;
			if (window != NULL && !window->detached && window->document != NULL) {
				sum += window->document->generation + window->document->images_generation + 1U + (window->frame_hold ? 1000003U : 0U);
				sum += frame_generation_walk(&window->document->node, depth + 1, iframes);
			}
		}
		if (element->shadow_root != NULL)
			sum += frame_generation_walk(element->shadow_root, depth + 1, iframes);
	}
	for (child = node->first_child; child != NULL; child = child->next)
		sum += frame_generation_walk(child, depth + 1, iframes);
	return sum;
}

/*
 * Adds up what frame_generation_walk adds up below the document node of a frame's document at depth (its iframes,
 * objects and embeds found through the document's list of embedding elements, not by a walk of its tree), and counts them in *iframes.
 */
static uint64_t
frame_document_sum(
	struct dom_document *document,
	int depth,
	size_t *iframes)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *element;
	const struct dom_node *walk;
	const struct vm_realm *realm;
	const struct bind_window *window;
	uint64_t sum;
	int embeds;
	int at;

	sum = 0;
	if (depth > 64)
		return 0;
	for (element = dom_embedder_first(&cursor, document); element != NULL; element = dom_embedder_next(&cursor)) {
		embeds = page_frame_embeds(element);
		if (!embeds)
			continue;

		/* The depth the walk would meet it at; one deeper than the walk goes is left out. */
		at = depth + 1;
		walk = element->node.parent;
		while (walk != NULL && walk != &document->node && at <= 64) {
			at++;
			if (walk->parent != NULL)
				walk = walk->parent;
			else
				walk = dom_shadow_of(walk) != NULL ? &dom_shadow_of(walk)->host->node : NULL;
		}
		if (at > 64)
			continue;
		(*iframes)++;
		if (element->child_context == NULL)
			continue;
		realm = (const struct vm_realm *)element->child_context;
		window = realm->host;
		if (window != NULL && !window->detached && window->document != NULL) {
			sum += window->document->generation + window->document->images_generation + 1U + (window->frame_hold ? 1000003U : 0U);
			sum += frame_document_sum(window->document, at + 1, iframes);
		}
	}
	return sum;
}

/*
 * Tells whether a document is one the page shows: its own, or that of an
 * iframe of a document it shows (laid out and painted with the page).
 */
int
page_document_shown(
	const struct page *page,
	const struct dom_document *document)
{
	const struct bind_window *window;
	unsigned depth;

	/* Up through the frames, as far as their nesting goes. */
	for (depth = 0; document != NULL && depth <= 64U; depth++) {
		if (document == page->document)
			return 1;
		window = document->view;
		if (window == NULL || window->detached || window->frame == NULL)
			return 0;
		document = window->frame->node.document;
	}
	return 0;
}

/* The sum of the generations of the documents in the page's iframes, objects and embeds, which the page's layout notes (the frames are painted into it). */
uint64_t
page_frames_generation(
	struct page *page)
{
	uint64_t sum;
	size_t iframes;

	/* The documents and the iframes they have. */
	sum = page_frames_generation_count(page, &iframes);

	/* Succeeded: the sum. */
	return sum;
}

/*
 * Finds the iframe, object and embed elements of a document the way frame_generation_walk meets them (the same depth
 * limit), in the order of the tree (the shadow tree of a host after the host); ENOMEM when one cannot be kept.
 */
static int
frame_elements_walk(
	const struct dom_node *node,
	int depth,
	struct wb_vector *list)
{
	const struct dom_node *child;
	const struct dom_element *element;
	struct frame_element found;
	int embeds;
	int error;

	/* A node too deep is not looked at, nor is what is below it. */
	if (depth > 64)
		return 0;

	/* An element of the document that may hold a document. */
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		embeds = page_frame_embeds(element);
		if (embeds) {
			found.element = element;
			found.depth = depth;
			error = wb_vector_push(list, &found);
			if (error != 0)
				return error;
		}
		if (element->shadow_root != NULL) {
			error = frame_elements_walk(element->shadow_root, depth + 1, list);
			if (error != 0)
				return error;
		}
	}

	/* What is below it. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = frame_elements_walk(child, depth + 1, list);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Adds up the generations of the documents the page's own iframe, object and embed elements hold (kept in
 * frame_elements), and those of the frames the page painted, and counts those elements met in *iframes.
 */
static uint64_t
frame_elements_sum(
	const struct page *page,
	size_t *iframes)
{
	const struct frame_element *found;
	const struct dom_element *element;
	const struct vm_realm *realm;
	const struct bind_window *window;
	uint64_t sum;
	size_t index;

	/* The documents the elements hold. */
	sum = 0;
	for (index = 0; index < page->frame_elements.count; index++) {
		found = wb_vector_at(&page->frame_elements, index);
		element = found->element;
		(*iframes)++;
		if (element->child_context == NULL)
			continue;
		realm = (const struct vm_realm *)element->child_context;
		window = realm->host;
		if (window != NULL && !window->detached && window->document != NULL) {
			sum += window->document->generation + window->document->images_generation + 1U + (window->frame_hold ? 1000003U : 0U);
			sum += frame_document_sum(window->document, found->depth + 1, iframes);
		}
	}

	/* The frames the page painted. */
	for (index = 0; index < page->frame_cache.count; index++)
		sum += frame_cache_at(page, index)->generation;
	return sum;
}

/* Finds the iframe, object and embed elements of the page's document as it is now, unless they are kept (frame_elements_valid stays 0 when one cannot be). */
static void
frame_elements_refresh(
	struct page *page)
{
	if (page->frame_elements_valid && page->frame_elements_generation == page->document->embed_generation)
		return;
	wb_vector_clear(&page->frame_elements);
	page->frame_elements_valid = 0;
	if (frame_elements_walk(&page->document->node, 0, &page->frame_elements) == 0) {
		page->frame_elements_generation = page->document->embed_generation;
		page->frame_elements_valid = 1;
	}
}

/*
 * Computes page_frames_generation and counts the iframe, object and embed elements of the page's document (and of
 * theirs) in *iframes; a document of no such element walked again before it changes gives the same sum without them.
 *
 * Those elements of the page's own document are found by walking it once for each embed_generation it has (a
 * subtree with an iframe or object going in or out grows it, as does the whole document), and the sum is then taken
 * over them alone; the documents they hold are walked as they are.
 */
uint64_t
page_frames_generation_count(
	struct page *page,
	size_t *iframes)
{
	uint64_t sum;
	uint64_t whole;
	size_t whole_iframes;
	size_t index;

	*iframes = 0;
	if (page->document == NULL)
		return 0;

	/* The elements of the document as it is now. */
	frame_elements_refresh(page);

	/* The documents they hold, or the whole document walked as it was before they were kept (out of memory). */
	if (page->frame_elements_valid) {
		sum = frame_elements_sum(page, iframes);
	} else {
		sum = frame_generation_walk(&page->document->node, 0, iframes);
		for (index = 0; index < page->frame_cache.count; index++)
			sum += frame_cache_at(page, index)->generation;
	}

	/* A sheet of a frame's link came or failed: the frames are laid out again. */
	sum += page->frame_sheets_generation;

	/* Verifying: the whole document is walked and compared. */
	if (page_cache_mode() == PAGE_CACHE_VERIFY && page->frame_elements_valid) {
		whole_iframes = 0;
		whole = frame_generation_walk(&page->document->node, 0, &whole_iframes);
		for (index = 0; index < page->frame_cache.count; index++)
			whole += frame_cache_at(page, index)->generation;
		whole += page->frame_sheets_generation;
		if (whole != sum || whole_iframes != *iframes) {
			page->cache.mismatches++;
			fprintf(stderr, "layout-cache: frames mismatch cached=%llu/%zu whole=%llu/%zu\n", (unsigned long long)sum, *iframes, (unsigned long long)whole, whole_iframes);
		}
	}
	return sum;
}

/* How many times a hit test paints an iframe again whose kept frame may not be read (a script may run meanwhile). */
#define FRAME_HIT_REPAINTS 4

/* How a hit test goes into the documents of iframes, and what it found on the way. */
struct frame_hit {
	/* A point on an img with an image map is the area of the map it is in, as an event's target is. */
	int image_maps;
	/* A press: the browsing context of a blank iframe the point is in, not made yet, is made (as a script's first look at it would). */
	int make;
	/* The point is in the document of a blank iframe whose browsing context is not made (the node found is the iframe). */
	int blank;
	/* Why making such a context failed (0: it did not). */
	int error;
	/* Wanted: the details whose made summary is under the point (layout_hit_made_summary), in summary. */
	int made_summary;
	struct dom_node *summary;
};

/*
 * Paints again the document of an iframe whose kept frame may not be read (frame_cache_tree), in a box of a layout,
 * for a hit test outside a painting, a lend and a held painting, once while the page's painting stays the same (a
 * hit test then finds the iframe itself): 1 when a window was made or the frame was painted, so that the trees the
 * test read may be gone and it starts over.  For a press (hit->make) a blank iframe whose browsing context is not made
 * yet gets it first; hit->error says why that failed.
 */
static int
frame_hit_repaint(
	struct page *page,
	struct dom_element *element,
	const struct layout_box *box,
	struct frame_hit *hit)
{
	struct frame_cache_entry *entry;
	struct bind_window *window;
	struct bind_window *owner;
	struct paint_frame *frame;
	layout_unit width;
	layout_unit height;
	float zoom;
	int status;
	int moved;

	entry = frame_cache_find(page, element);
	if (entry != NULL && entry->repainted && entry->repainted_at == page->paint_generation)
		return 0;
	if (page->painting != 0 || page->lending != 0 || page->frame_cache_busy != 0 || vm_thread_is_borrower())
		return 0;

	/* What is read of the box, before a context made now (whose prelude runs) can change the layout. */
	width = box->width;
	height = box->height;
	zoom = box->style->zoom_eff;
	if (width <= 0 || height <= 0)
		return 0;

	/* A press in a blank document whose context is not made yet makes it, as when a script first looks at it. */
	window = bind_frame_child(&element->node);
	owner = element->node.document->view;
	moved = 0;
	if (window == NULL && hit->make && bind_frame_blank_waits(element) && owner != NULL && !owner->detached) {
		status = bind_frame_initial(owner, element, &window);
		if (status != 0) {
			hit->error = status;
			return 0;
		}
		moved = 1;
	}
	if (window == NULL || window->detached || window->document == NULL || window->document->heap != page->heap ||
	    window->frame_hold)
		return moved;
	status = frame_make(page, element, width, height, zoom, &frame);
	entry = frame_cache_find(page, element);
	if (entry != NULL) {
		entry->repainted = 1;
		entry->repainted_at = page->paint_generation;
	}
	if (status == 0)
		paint_frame_release(frame);
	return 1;
}

/*
 * Finds the node under a point of the page (document coordinates in pixels), going into the documents of the iframes
 * it is in: the node (text too), how far the point's document is from the page's top left (a frame's content box)
 * and the layout the node is in (the page's, or its frame's).  NULL when the page has no box there; in an iframe where
 * its document has none, that document's root element; an iframe whose kept frame may not be read (frame_cache_tree)
 * is itself the node, as one not painted yet.  So is a blank iframe whose browsing context is not made yet, unless
 * the hit is a press (hit->make), which makes it; hit->blank says the point is in its document then.  NULL with
 * hit->error set when making a context failed.
 */
static struct dom_node *
frame_hit_node(
	struct page *page,
	int x,
	int y,
	int *offset_x,
	int *offset_y,
	const struct layout_tree **found,
	struct frame_hit *hit)
{
	const struct layout_tree *tree;
	const struct layout_tree *frame_tree;
	const struct layout_box *box;
	struct dom_element *element;
	struct dom_document *shown;
	struct dom_node *node;
	struct dom_node *inner;
	layout_unit px;
	layout_unit py;
	layout_unit frame_x;
	layout_unit frame_y;
	layout_unit left;
	layout_unit top;
	layout_unit origin_x;
	layout_unit origin_y;
	layout_unit mapped_x;
	layout_unit mapped_y;
	int repaints;
	int depth;
	int placed;

	*offset_x = 0;
	*offset_y = 0;
	*found = NULL;
	hit->blank = 0;
	hit->error = 0;
	if (!page->laid_out)
		return NULL;
	tree = &page->layout;
	px = (layout_unit)x * LAYOUT_UNIT;
	py = (layout_unit)y * LAYOUT_UNIT;
	node = layout_hit_node(tree, px, py);
	left = 0;
	top = 0;
	repaints = 0;
	for (depth = 0; node != NULL && depth < PAGE_FRAME_DEPTH; depth++) {
		if (node->type != DOM_ELEMENT)
			break;
		element = (struct dom_element *)node;
		if (!page_frame_holds(element))
			break;
		frame_tree = frame_cache_tree(page, frame_cache_find(page, element), element);
		box = layout_box_of(tree, node);

		/* A blank document whose context is not made yet has nothing that listens: only a press goes into it (and makes it). */
		if (frame_tree == NULL && box != NULL && !hit->make && bind_frame_child(node) == NULL && bind_frame_blank_waits(element)) {
			placed = page_box_content_origin(tree, box, node, &origin_x, &origin_y);
			mapped_x = px;
			mapped_y = py;
			if (placed)
				placed = layout_point_into(box, &mapped_x, &mapped_y);
			if (placed) {
				frame_x = mapped_x - origin_x;
				frame_y = mapped_y - origin_y;
				hit->blank = frame_x >= 0 && frame_y >= 0 && frame_x < box->width && frame_y < box->height;
			}
			break;
		}

		/* A kept frame that may not be read is painted again, and the walk starts over (the paint may run a script and make trees again). */
		if (frame_tree == NULL && box != NULL && repaints < FRAME_HIT_REPAINTS && frame_hit_repaint(page, element, box, hit)) {
			repaints++;
			if (!page->laid_out)
				return NULL;
			tree = &page->layout;
			px = (layout_unit)x * LAYOUT_UNIT;
			py = (layout_unit)y * LAYOUT_UNIT;
			node = layout_hit_node(tree, px, py);
			left = 0;
			top = 0;
			depth = -1;
			continue;
		}
		if (hit->error != 0)
			return NULL;
		if (frame_tree == NULL || box == NULL)
			break;
		placed = page_box_content_origin(tree, box, node, &origin_x, &origin_y);
		if (!placed)
			break;

		/* The point with the transforms on the iframe and around it undone (one scaled to nothing covers none). */
		mapped_x = px;
		mapped_y = py;
		placed = layout_point_into(box, &mapped_x, &mapped_y);
		if (!placed)
			break;

		/* The point in the frame's own document: from its content box. */
		frame_x = mapped_x - origin_x;
		frame_y = mapped_y - origin_y;
		if (frame_x < 0 || frame_y < 0 || frame_x >= box->width || frame_y >= box->height)
			break;
		frame_x += frame_tree->scroll_x;
		frame_y += frame_tree->scroll_y;
		inner = layout_hit_node(frame_tree, frame_x, frame_y);

		/* Where the frame's document has no box, its root element, as for the page's own (page_input_element_at). */
		if (inner == NULL) {
			shown = page_frame_document(page, element);
			for (inner = shown != NULL ? shown->node.first_child : NULL; inner != NULL; inner = inner->next) {
				if (inner->type == DOM_ELEMENT)
					break;
			}
		}

		/* A document without one: the iframe, in the layout it is in. */
		if (inner == NULL)
			break;

		/* What the transforms undone moved the point counts in how far the frame's document is, as its place does. */
		left += px - mapped_x;
		top += py - mapped_y;
		tree = frame_tree;
		px = frame_x;
		py = frame_y;
		left += origin_x - tree->scroll_x;
		top += origin_y - tree->scroll_y;
		node = inner;
	}

	/* Inside an inline svg, the SVG element drawn at the point. */
	node = page_hit_svg(tree, node, px, py);
	node = page_hit_list_box(tree, node, px, py);
	if (hit->made_summary)
		hit->summary = layout_hit_made_summary(tree, px, py);
	if (hit->image_maps)
		node = page_hit_image_map(tree, node, px, py);
	*offset_x = (int)layout_to_px(left);
	*offset_y = (int)layout_to_px(top);
	*found = tree;
	return node;
}

/*
 * Finds the details whose made summary (the box it shows in place of a summary child it lacks) is under a point of the
 * page (document coordinates in pixels), in the document of the iframe the point is in: NULL for none.
 */
struct dom_node *
page_hit_made_summary(
	struct page *page,
	int x,
	int y)
{
	struct frame_hit hit;
	const struct layout_tree *found;
	int offset_x;
	int offset_y;

	memset(&hit, 0, sizeof(hit));
	hit.made_summary = 1;
	(void)frame_hit_node(page, x, y, &offset_x, &offset_y, &found, &hit);
	return hit.summary;
}

/*
 * Finds the node under a point of the page, as frame_hit_node does without the areas of image maps.  *blank (when
 * not NULL) says the point is in the document of a blank iframe whose browsing context is not made yet: the node is
 * the iframe, and that document has nothing in it.  *found holds until the next layout, script or painting.
 */
struct dom_node *
page_hit_node_in(
	struct page *page,
	int x,
	int y,
	int *offset_x,
	int *offset_y,
	const struct layout_tree **found,
	int *blank)
{
	struct frame_hit hit;
	struct dom_node *node;

	memset(&hit, 0, sizeof(hit));
	node = frame_hit_node(page, x, y, offset_x, offset_y, found, &hit);
	if (blank != NULL)
		*blank = hit.blank;
	return node;
}

/*
 * Finds the node an event at a point of the page (document coordinates in pixels) targets: the area of an image map
 * where the point is in one.  A press (make) makes the browsing context of a blank iframe the point is in, if it is
 * not made yet; otherwise *blank says the point is in the document of such an iframe (*node is the iframe).
 * Returns 0, or why making the context failed (ENOMEM).
 */
int
page_hit_target(
	struct page *page,
	int x,
	int y,
	int make,
	struct dom_node **node,
	int *blank)
{
	struct frame_hit hit;
	const struct layout_tree *found;
	int offset_x;
	int offset_y;

	memset(&hit, 0, sizeof(hit));
	hit.image_maps = 1;
	hit.make = make;
	*node = frame_hit_node(page, x, y, &offset_x, &offset_y, &found, &hit);
	*blank = hit.blank;
	return hit.error;
}

/*
 * Finds the iframe element that shows a document the page shows through its iframes of the same agent: NULL for the
 * page's own document, or for a document it does not show (its window gone, or its iframe left its document).
 * *shown says whether the page shows the document at all (its own, or through a chain of such iframes).
 */
struct dom_element *
page_frame_owner(
	struct page *page,
	const struct dom_document *document,
	int *shown)
{
	const struct dom_document *walk;
	struct bind_window *window;
	struct dom_element *element;
	struct dom_element *owner;
	int connected;
	int depth;

	/* The chain from the document up to the page's own. */
	*shown = 0;
	owner = NULL;
	walk = document;
	for (depth = 0; walk != NULL && depth <= PAGE_FRAME_DEPTH; depth++) {
		/* The page's own document ends the chain. */
		if (walk == page->document) {
			*shown = 1;
			return owner;
		}

		/* A window still shown by its iframe, which is in its own document. */
		window = walk->view;
		if (window == NULL || window->detached || window->frame == NULL || window->document != walk)
			return NULL;
		element = window->frame;
		if (bind_frame_child(&element->node) != window || element->node.document == NULL)
			return NULL;
		connected = dom_is_connected(&element->node);
		if (!connected)
			return NULL;

		/* The first iframe is the document's own; the walk goes on to the document it is in. */
		if (owner == NULL)
			owner = element;
		walk = element->node.document;
	}

	/* Too deep, or no document. */
	return NULL;
}

/*
 * Finds the document an iframe of the page shows in the page's agent (NULL for none: no document yet, or one of
 * another agent).
 */
struct dom_document *
page_frame_document(
	struct page *page,
	const struct dom_element *element)
{
	struct bind_window *window;
	int shown;

	window = bind_frame_child(&element->node);
	if (window == NULL || window->detached || window->document == NULL)
		return NULL;
	(void)page_frame_owner(page, window->document, &shown);
	if (!shown)
		return NULL;
	return window->document;
}

/*
 * Tells whether an element is one that may show a document of its own in the page: an iframe, an object or an embed.
 */
int
page_frame_embeds(
	const struct dom_element *element)
{
	/* Only an element of HTML embeds a document. */
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* An iframe, an object or an embed. */
	if (element->tag == DOM_TAG_IFRAME || element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED)
		return 1;

	return 0;
}

/*
 * Tells whether the user's input goes into the document an element shows: an
 * iframe's, or the one an object or embed has loaded (a page or the viewer of a
 * PDF).
 */
int
page_frame_holds(
	const struct dom_element *element)
{
	struct bind_window *window;
	int loaded;

	if (element->ns != DOM_NS_HTML)
		return 0;
	if (element->tag == DOM_TAG_IFRAME)
		return 1;
	if (element->tag != DOM_TAG_OBJECT && element->tag != DOM_TAG_EMBED)
		return 0;

	/* An object or embed that shows a picture, its fallback or nothing takes the input itself. */
	loaded = layout_element_loaded_object(element);
	if (!loaded)
		return 0;
	window = bind_frame_child(&element->node);
	if (window == NULL || window->document == NULL)
		return 0;

	return 1;
}

/*
 * Finds the layout a document the page shows was last laid out in (the page's own, or its iframe's as it was painted)
 * and how far that document is from the page's top left, in layout units (an iframe's content box, from its piece of the
 * line for an inline iframe, as page_hit_node_in counts it).  Returns 0 when the document has no layout.  The tree
 * holds until the next layout, script or painting.
 */
int
page_frame_tree(
	struct page *page,
	const struct dom_document *document,
	struct layout_tree **tree,
	layout_unit *left,
	layout_unit *top)
{
	int found;

	/* The walk without a point: the iframes only move the document. */
	found = frame_tree_walk(page, document, NULL, tree, left, top);
	if (!found)
		return 0;

	/* Succeeded: the document's layout. */
	return 1;
}

/*
 * As page_frame_tree, for a point of the page (page coordinates, in layout units): *left and *top are such that the
 * point less them is that point in the document, the transforms on the iframes it is in and around them undone.  The
 * tree holds until the next layout, script or painting.
 */
int
page_frame_tree_at(
	struct page *page,
	const struct dom_document *document,
	layout_unit x,
	layout_unit y,
	struct layout_tree **tree,
	layout_unit *left,
	layout_unit *top)
{
	layout_unit point[2];
	int found;

	/* The walk with the point taken through each iframe. */
	point[0] = x;
	point[1] = y;
	found = frame_tree_walk(page, document, point, tree, left, top);
	if (!found)
		return 0;

	/* Succeeded: the document's layout. */
	return 1;
}

/*
 * Walks down from the page's layout to a document's, through the iframes it is in, adding up how far each moves it.
 * With a point (x and y in page coordinates; NULL for none), the transforms on each iframe and around it are undone for
 * the point, and their movement of it is counted too.  Returns 0 when the document has no layout.
 */
static int
frame_tree_walk(
	struct page *page,
	const struct dom_document *document,
	const layout_unit *point,
	struct layout_tree **tree,
	layout_unit *left,
	layout_unit *top)
{
	const struct dom_element *chain[PAGE_FRAME_DEPTH + 1];
	const struct dom_document *walk;
	struct layout_tree *at;
	struct layout_tree *frame;
	const struct layout_box *box;
	struct dom_element *owner;
	layout_unit origin_x;
	layout_unit origin_y;
	layout_unit x;
	layout_unit y;
	layout_unit mapped_x;
	layout_unit mapped_y;
	int count;
	int shown;
	int placed;

	/* The page's own document. */
	*tree = NULL;
	*left = 0;
	*top = 0;
	if (!page->laid_out)
		return 0;
	if (document == page->document) {
		*tree = &page->layout;
		return 1;
	}

	/* The iframes from the document up to the page's own. */
	count = 0;
	walk = document;
	while (walk != page->document) {
		owner = page_frame_owner(page, walk, &shown);
		if (owner == NULL || count > PAGE_FRAME_DEPTH)
			return 0;
		chain[count] = owner;
		count++;
		walk = owner->node.document;
	}

	/* Down from the page's layout, each iframe's box and painted frame, as the hit test goes. */
	at = &page->layout;
	while (count > 0) {
		count--;
		box = layout_box_of(at, &chain[count]->node);
		frame = frame_cache_tree(page, frame_cache_find(page, chain[count]), chain[count]);
		if (box == NULL || frame == NULL)
			return 0;
		placed = page_box_content_origin(at, box, &chain[count]->node, &origin_x, &origin_y);
		if (!placed)
			return 0;

		/* The point, in the document the iframe is in, with the transforms undone (kept where scaled to nothing). */
		if (point != NULL) {
			x = point[0] - *left;
			y = point[1] - *top;
			mapped_x = x;
			mapped_y = y;
			placed = layout_point_into(box, &mapped_x, &mapped_y);
			if (placed) {
				*left += x - mapped_x;
				*top += y - mapped_y;
			}
		}
		at = frame;
		*left += origin_x - at->scroll_x;
		*top += origin_y - at->scroll_y;
	}

	/* Succeeded: the document's layout. */
	*tree = at;
	return 1;
}

/*
 * Moves a scroller the person may move by a distance (pixels of the page, down and right positive) inside its range,
 * or only tells whether it would (apply 0): an element whose overflow lets the person scroll it (page_user_scroll_range,
 * in the layout its document was painted in), or the document of an iframe of the same agent (node is the document).
 * Gives where it is and its range, in the page's pixels, when state is not NULL, and the iframe of a document in
 * *owner when owner is not NULL (NULL when it has none).  Returns whether it moves; 0 for one that is no longer shown.
 */
static int
frame_scroller_move(
	struct page *page,
	struct dom_node *node,
	int apply,
	double delta_x,
	double delta_y,
	struct page_scroll_state *state,
	struct dom_element **owner)
{
	struct page_scroll_state own;
	struct layout_tree *tree;
	struct layout_tree *outer;
	const struct layout_box *box;
	struct dom_document *document;
	struct dom_element *element;
	struct dom_element *frame;
	layout_unit left;
	layout_unit top;
	double zoom;
	double next_x;
	double next_y;
	int shown;
	int user_x;
	int user_y;
	int held;
	int user;
	int gesture;
	int dropped;
	int moved;
	int down;

	if (state == NULL)
		state = &own;
	memset(state, 0, sizeof(*state));
	if (owner != NULL)
		*owner = NULL;
	if (node == NULL || node->document == NULL)
		return 0;
	document = node->document;
	if (!page_frame_tree(page, document, &tree, &left, &top))
		return 0;

	/* An element, in its document's layout (whose pixels are the page's). */
	if (node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
		if (!dom_is_connected(node) || !page_user_scroll_range(tree, element, state))
			return 0;
		next_x = state->x;
		next_y = state->y;
		/* An axis with no range keeps the place it is at (a script may have scrolled it where the person cannot). */
		if (state->high_x > state->low_x) {
			next_x += delta_x;
			page_scroll_clamp(&next_x, state->low_x, state->high_x);
		}
		if (state->high_y > state->low_y) {
			next_y += delta_y;
			page_scroll_clamp(&next_y, state->low_y, state->high_y);
		}
		if (next_x == state->x && next_y == state->y)
			return 0;
		if (apply) {
			/* A scroll under way by itself is stopped where it is, unless this input is the tail of the run it ends. */
			gesture = page->scroll_gesture != 0U && page->scroll_latch == node;
			dropped = page_scroll_motion_input(page, node, delta_x, delta_y, gesture);
			if (dropped)
				return 1;

			/* A scroller that snaps is held within the positions its run may not pass; held in place, the run still goes on. */
			held = page_snap_limit(page, node, state, &next_x, &next_y);
			if (held && next_x == state->x && next_y == state->y) {
				bind_note_scroll_held(node);
				return 1;
			}
			user = 1;
			if (page->snap.scroller == node)
				user = 2;

			/* Whether the person moves it down or up, which the drawing may follow. */
			moved = next_y != state->y;
			down = next_y > state->y;

			/* The state counts the layout's pixels; the element keeps CSS pixels of its document. */
			element->scroll_x = next_x / state->zoom;
			element->scroll_y = next_y / state->zoom;
			state->x = next_x;
			state->y = next_y;
			dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
			(void)bind_note_scroll(&element->node, user);
			page_scroll_shown_note(page, &element->node);
			if (moved && document == page->document) {
				/* Another scroller takes another turn (page_roll_state). */
				if (page->roll_node != &element->node)
					page->roll_turn++;
				page->roll_node = &element->node;
				page->roll_moved_ns = wb_os_monotonic_ns();
				page->roll_way = down;
			}
		}
		return 1;
	}

	/* A frame's document: the iframe that shows it, and the zoom it is under (its scroll is in its own pixels). */
	if (node != &document->node || document == page->document)
		return 0;
	frame = page_frame_owner(page, document, &shown);
	if (frame == NULL || !page_frame_tree(page, frame->node.document, &outer, &left, &top))
		return 0;
	if (owner != NULL)
		*owner = frame;
	box = layout_box_of(outer, &frame->node);
	zoom = 1.0;
	if (box != NULL && box->style != NULL && box->style->zoom_eff > 0.0f)
		zoom = box->style->zoom_eff;
	state->width = layout_to_px(tree->viewport_width);
	state->height = layout_to_px(tree->viewport_height);
	page_scroll_limits(tree, state->width, state->height, &state->low_x, &state->high_x, &state->low_y, &state->high_y);
	state->x = document->scroll_x * zoom;
	state->y = document->scroll_y * zoom;
	page_viewport_user_axes(tree, &user_x, &user_y);
	if (dom_iframe_still(frame)) {
		user_x = 0;
		user_y = 0;
	}
	if (!user_x)
		state->low_x = state->high_x = state->x;
	if (!user_y)
		state->low_y = state->high_y = state->y;
	next_x = document->scroll_x + delta_x / zoom;
	next_y = document->scroll_y + delta_y / zoom;
	page_scroll_clamp(&next_x, state->low_x / zoom, state->high_x / zoom);
	page_scroll_clamp(&next_y, state->low_y / zoom, state->high_y / zoom);
	if (next_x == document->scroll_x && next_y == document->scroll_y)
		return 0;
	if (apply) {
		document->scroll_x = next_x;
		document->scroll_y = next_y;
		state->x = next_x * zoom;
		state->y = next_y * zoom;
		dom_note_change(&document->node, DOM_CHANGE_SCROLL, NULL, NULL);
		(void)bind_note_scroll(&document->node, 1);
		page_scroll_shown_note(page, &document->node);
	}
	return 1;
}

/*
 * Tells whether a box that could not move keeps a scroll of a distance to itself (overscroll-behavior), so that nothing
 * around it moves: a scroll container, or the root box of a frame's document (document nonzero), whose behavior on an
 * axis the distance goes along is contain or none and which does not clip that axis.
 */
static int
frame_scroll_kept(
	const struct layout_box *box,
	int document,
	double delta_x,
	double delta_y)
{
	int list;
	int textarea;
	int clips;
	int own_x;
	int own_y;
	int stops_x;
	int stops_y;

	if (box == NULL || box->style == NULL)
		return 0;
	own_x = box->style->overflow_x;
	own_y = box->style->overflow_y;

	/* The viewport of a frame takes its root's behavior, whether or not the document overflows it. */
	if (!document) {
		/* Only a scroll container has a behavior: a list, a textarea, or a box that clips and may be scrolled. */
		list = box->control == DOM_CONTROL_SELECT && (box->kind == LAYOUT_REPLACED || (box->kind == LAYOUT_BLOCK && box->list_rows != NULL));
		textarea = (box->kind == LAYOUT_REPLACED || box->kind == LAYOUT_BLOCK) && box->control == DOM_CONTROL_TEXTAREA;
		if (!list && !textarea) {
			if (box->kind != LAYOUT_BLOCK)
				return 0;
			clips = layout_clips(box);
			if (!clips)
				return 0;
			if (own_x != CSS_OVERFLOW_AUTO && own_x != CSS_OVERFLOW_SCROLL && own_x != CSS_OVERFLOW_HIDDEN &&
			    own_y != CSS_OVERFLOW_AUTO && own_y != CSS_OVERFLOW_SCROLL && own_y != CSS_OVERFLOW_HIDDEN)
				return 0;
		}
	} else {
		own_x = CSS_OVERFLOW_AUTO;
		own_y = CSS_OVERFLOW_AUTO;
	}

	/* An axis stops the chain when the distance goes along it, its behavior keeps it and it is not clipped. */
	stops_x = delta_x != 0.0 && own_x != CSS_OVERFLOW_CLIP &&
	    (box->style->overscroll_x == CSS_OVERSCROLL_CONTAIN || box->style->overscroll_x == CSS_OVERSCROLL_NONE);
	stops_y = delta_y != 0.0 && own_y != CSS_OVERFLOW_CLIP &&
	    (box->style->overscroll_y == CSS_OVERSCROLL_CONTAIN || box->style->overscroll_y == CSS_OVERSCROLL_NONE);

	/* Reports whether one stops it. */
	return stops_x || stops_y;
}

/*
 * Tells whether the page's own document, shown in a frame, keeps a scroll of a distance it did not take from what is
 * around the frame (its root element's overscroll-behavior), as page_scroll_find does for a frame of the same agent.
 */
int
page_scroll_root_kept(
	struct page *page,
	double delta_x,
	double delta_y)
{
	int laid_out;
	int kept;

	/* The root element's behavior, as the document is laid out now. */
	laid_out = page_layout_current(page);
	if (!laid_out)
		return 0;
	kept = frame_scroll_kept(page->layout.root, 1, delta_x, delta_y);

	/* Reports whether it keeps it. */
	return kept;
}

/*
 * Finds the innermost scroller around a node that can move by a distance (pixels of the page, down and right
 * positive): the elements around the node that the person may scroll, then the node's document when an iframe of the
 * same agent shows it, then the same in the document around that, out to the page's own document (whose elements
 * count, but not the document itself: the view scrolls it).  Returns the element or the frame's document, or NULL
 * when none can (the page's scroll is the view's), with where it is and its range in *state.  A scroller or a frame's
 * document that cannot move and keeps the scroll to itself (overscroll-behavior) ends the search with NULL,
 * state->kept set and state->keeper naming it; with state NULL (a selection being dragged) the behavior is not looked at.
 */
struct dom_node *
page_scroll_find(
	struct page *page,
	struct dom_node *node,
	double delta_x,
	double delta_y,
	struct page_scroll_state *state)
{
	struct layout_tree *tree;
	struct dom_document *document;
	struct dom_element *owner;
	struct dom_node *walk;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	int laid_out;
	int moves;
	int kept;
	int depth;

	if (state != NULL)
		state->kept = 0;
	for (depth = 0; node != NULL && node->document != NULL && depth <= PAGE_FRAME_DEPTH; depth++) {
		/* The elements around the node in its document, nearest first. */
		document = node->document;
		laid_out = page_frame_tree(page, document, &tree, &left, &top);
		if (laid_out) {
			for (walk = node; walk != NULL && walk != &document->node; walk = dom_flat_parent(walk)) {
				if (walk->type != DOM_ELEMENT)
					continue;
				moves = frame_scroller_move(page, walk, 0, delta_x, delta_y, state, NULL);
				if (moves)
					return walk;

				/* One that cannot move and keeps the scroll ends the search. */
				if (state == NULL)
					continue;
				box = layout_box_of(tree, walk);
				kept = frame_scroll_kept(box, 0, delta_x, delta_y);
				if (kept) {
					state->kept = 1;
					state->keeper = walk;
					return NULL;
				}
			}
		}

		/* The page's own document is the view's; a frame's can move, or the one around it is next. */
		if (document == page->document)
			return NULL;
		moves = frame_scroller_move(page, &document->node, 0, delta_x, delta_y, state, &owner);
		if (moves)
			return &document->node;

		/* A frame's document that keeps the scroll, at its root element, keeps it from what is around the frame. */
		if (state != NULL && laid_out) {
			kept = frame_scroll_kept(tree->root, 1, delta_x, delta_y);
			if (kept) {
				state->kept = 1;
				state->keeper = &document->node;
				return NULL;
			}
		}
		if (owner == NULL)
			return NULL;
		node = &owner->node;
	}

	/* None can. */
	return NULL;
}

/*
 * Moves a scroller page_scroll_find found by a distance (pixels of the page) inside its range, and only it, with
 * where it is then and its range in *state (NULL: not given).  Returns whether it moved (0 too for one that is no
 * longer shown).
 */
int
page_scroll_move(
	struct page *page,
	struct dom_node *scroller,
	double delta_x,
	double delta_y,
	struct page_scroll_state *state)
{
	return frame_scroller_move(page, scroller, 1, delta_x, delta_y, state, NULL);
}

/*
 * Scrolls by a distance the innermost scroller around a node that can move that way (page_scroll_find), and only it.
 * Returns whether one moved, or one keeps the scroll to itself (0: none can, the view scrolls the page).
 */
int
page_scroll_chain_by(
	struct page *page,
	struct dom_node *node,
	double delta_x,
	double delta_y)
{
	struct page_scroll_state state;
	struct dom_node *scroller;

	scroller = page_scroll_find(page, node, delta_x, delta_y, &state);
	if (scroller == NULL)
		return state.kept;
	return page_scroll_move(page, scroller, delta_x, delta_y, NULL);
}

/* Finds the node under a point of the page, going into the documents of its iframes (page_hit_node_in without the layout). */
struct dom_node *
page_hit_node(
	struct page *page,
	int x,
	int y,
	int *offset_x,
	int *offset_y)
{
	const struct layout_tree *tree;

	return page_hit_node_in(page, x, y, offset_x, offset_y, &tree, NULL);
}

/* The view transition of a frame's document, as the page's is (page_view_transition): steps 1 (capture the old state), 2 (the new state, shown), 0 (end). */
static int
frame_view_transition_held(
	struct page *page,
	struct dom_element *element,
	int step)
{
	struct frame_cache_entry *entry;
	struct page_child_tree *record;
	struct layout_tree *tree;
	struct bind_window *window;
	struct bind_window *window0;
	uint64_t epoch0;
	int changed;
	int error;

	entry = frame_cache_current(page, element);
	if (entry == NULL)
		return 0;
	if (step == 0 || step == 1) {
		if (entry->on) {
			/* A frame painted while the transition was shown draws its captured images, which go with it: it is not given again. */
			if (entry->transition.show) {
				frame_cache_drop(entry);
				page_frames_settle(page, entry->document);
				entry->document = NULL;
			}
			window = bind_frame_child(&element->node);
			if (window != NULL && window->motions_state != NULL)
				page_view_transition_forget(window->motions_state->motions, window->document);
			layout_transition_release(&entry->transition);
			entry->on = 0;
			entry->generation++;
		}
		if (step == 0)
			return 1;
		window0 = bind_frame_child(&element->node);
		epoch0 = element->child_loaded_epoch;
		error = frame_tree(page, element, 0, 0, 0.0f, NULL, 1, &record);
		if (error != 0 || record == NULL || record->tree.root == NULL) {
			page_child_tree_unref(record);
			return 0;
		}
		tree = &record->tree;

		/* Found again (a script the lend let run may have taken the iframe out, or shown another document in it: nothing is kept then). */
		window = bind_frame_child(&element->node);
		if (window == NULL || window != window0 || element->child_loaded_epoch != epoch0 || window->detached) {
			page_child_tree_unref(record);
			return 0;
		}
		entry = frame_cache_get(page, element);
		if (entry == NULL) {
			page_child_tree_unref(record);
			return 0;
		}
		entry->on = 1;
		entry->transition.framed = 1;
		entry->transition.heap = page->heap;
		entry->transition.serials = &page->transition_serial;
		error = layout_transition_measure(tree, &entry->transition, 1);
		if (error == 0)
			error = page_view_transition_capture(page, tree, &entry->transition);

		/* What the rules take of the old state, read while its boxes are held. */
		if (error == 0)
			error = page_view_transition_look(window->document, &entry->transition, tree->root, 1, &changed);
		page_child_tree_unref(record);
		if (error != 0) {
			layout_transition_release(&entry->transition);
			entry->on = 0;
			return 0;
		}
		entry->generation++;
		return 1;
	}

	/* The new state: measured without the tree, then shown. */
	if (!entry->on)
		return 0;
	entry->transition.show = 0;
	entry->generation++;
	error = frame_tree(page, element, 0, 0, 0.0f, &entry->transition, 0, &record);
	if (error != 0 || record == NULL || record->tree.root == NULL) {
		page_child_tree_unref(record);
		layout_transition_release(&entry->transition);
		entry->on = 0;
		return 0;
	}
	error = layout_transition_measure(&record->tree, &entry->transition, 0);

	/* The rules of the names, from the new state's styles. */
	window = bind_frame_child(&element->node);
	if (error == 0 && window != NULL)
		error = page_view_transition_look(window->document, &entry->transition, record->tree.root, 0, &changed);
	if (error == 0)
		error = page_view_transition_rules(&entry->transition, &changed);
	page_child_tree_unref(record);
	if (error != 0) {
		layout_transition_release(&entry->transition);
		entry->on = 0;
		return 0;
	}
	entry->transition.show = 1;
	entry->generation++;
	return 1;
}

/* page_frame_view_transition, with the page's frame cache held (no entry goes while it runs). */
int
page_frame_view_transition(
	void *context,
	struct dom_element *element,
	int step)
{
	struct page *page;
	int result;

	page = context;
	page->frame_cache_busy++;
	result = frame_view_transition_held(page, element, step);
	page->frame_cache_busy--;
	return result;
}

/* The view transition of a frame's document (NULL: it has none, or the document is no frame's). */
const struct layout_transition *
page_frame_transition(
	struct page *page,
	const struct dom_document *document)
{
	struct bind_window *window;
	struct frame_cache_entry *entry;

	window = page_frame_window(document);
	if (window == NULL || window->frame == NULL)
		return NULL;
	entry = frame_cache_find(page, window->frame);
	if (entry == NULL || !entry->on)
		return NULL;
	return &entry->transition;
}

/* Tells whether the page holds no frame at all (none of its own agent's, none of another's), so that nothing below it needs a look. */
static int
page_frames_none(
	const struct page *page)
{
	return page->frame_tally != NULL && bind_frame_tally_count(page->frame_tally) == 0;
}

/* Counts the frames between a window below the page's and the page's own window. */
static int
page_frame_depth_of(
	const struct page *page,
	struct bind_window *window)
{
	int frames;

	frames = 0;
	while (window != NULL && window != page->window && frames <= PAGE_FRAME_DEPTH) {
		window = bind_window_frame_parent(window);
		frames++;
	}
	return frames;
}

/*
 * Asks the observers of a window below the page's to measure again (what: PAGE_OBSERVERS_*), and those of the windows
 * below it.  The depth in the documents of a node is counted from each document's root; frames is how many frames the
 * window is below the page's own.
 */
static void
frame_observers_window(
	struct bind_window *window,
	int what,
	int frames);

/* Finds the iframes, objects and embeds below a node, and notes the windows they hold. */
static void
frame_observers_walk(
	const struct dom_node *node,
	int what,
	int depth,
	int frames)
{
	const struct dom_node *child;
	const struct dom_element *element;
	struct bind_window *window;
	int embeds;

	if (depth > 64)
		return;
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		embeds = page_frame_embeds(element);
		if (embeds) {
			window = bind_frame_child(&element->node);
			if (window != NULL)
				frame_observers_window(window, what, frames + 1);
		}
		if (element->shadow_root != NULL)
			frame_observers_walk(element->shadow_root, what, depth + 1, frames);
	}
	for (child = node->first_child; child != NULL; child = child->next)
		frame_observers_walk(child, what, depth + 1, frames);
}

static void
frame_observers_window(
	struct bind_window *window,
	int what,
	int frames)
{
	if (window->detached || window->document == NULL || frames > PAGE_FRAME_DEPTH)
		return;

	/* A new layout or a changed document moves every observer; a scroll or another view of the page, the ones that measure against more than the document. */
	if (what == PAGE_OBSERVERS_LAYOUT || what == PAGE_OBSERVERS_CHANGED)
		(void)bind_layout_observer_note(window);
	else
		(void)bind_intersection_frame_note(window, BIND_WATCH_IMPLICIT | BIND_WATCH_FOREIGN);
	frame_observers_walk(&window->document->node, what, 0, frames);
}

/*
 * Asks the observers of the windows of the frames below a window (from; NULL or the page's own: every frame of the
 * page, the page's own window too for a new layout and a changed view) to measure again, and tells the frames of
 * other agents the page holds what of them is seen.
 */
void
page_observers_note(
	struct page *page,
	struct bind_window *from,
	int what)
{
	const struct frame_element *found;
	struct bind_window *window;
	size_t index;

	if (page->window == NULL || page->document == NULL)
		return;
	if (what == PAGE_OBSERVERS_LAYOUT)
		(void)bind_layout_observer_note(page->window);
	if (what == PAGE_OBSERVERS_SEEN)
		(void)bind_intersection_frame_note(page->window, BIND_WATCH_IMPLICIT | BIND_WATCH_FOREIGN);

	/* A page that holds no frame has nothing below it to note. */
	if (page_frames_none(page))
		return;
	if (from == NULL || from == page->window) {
		frame_elements_refresh(page);
		if (page->frame_elements_valid) {
			for (index = 0; index < page->frame_elements.count; index++) {
				found = wb_vector_at(&page->frame_elements, index);
				window = bind_frame_child(&found->element->node);
				if (window != NULL)
					frame_observers_window(window, what, 1);
			}
		} else {
			frame_observers_walk(&page->document->node, what, 0, 0);
		}
	} else if (from->document != NULL) {
		frame_observers_walk(&from->document->node, what, 0, page_frame_depth_of(page, from));
	}
	if (what != PAGE_OBSERVERS_CHANGED && page->frame_calls != NULL && page->frame_calls->remote_seen != NULL)
		page->frame_calls->remote_seen(page->frame_calls_context, page);
}

/* The window's host tells that a document changed or scrolled (bind_host.frames_note). */
void
page_frames_note(
	void *context,
	struct bind_window *window,
	int what)
{
	page_observers_note(context, window, what == BIND_FRAMES_SCROLLED ? PAGE_OBSERVERS_SCROLLED : PAGE_OBSERVERS_CHANGED);
}

/* Takes what of its viewport the top-level viewport shows, as the page's parent gave it (a page a frame of another agent shows). */
void
page_set_frame_seen(
	struct page *page,
	const double edges[4],
	int any)
{
	if (page->frame_seen_given && page->frame_seen_any == any && memcmp(page->frame_seen, edges, sizeof(page->frame_seen)) == 0)
		return;
	page->frame_seen_given = 1;
	page->frame_seen_any = any;
	memcpy(page->frame_seen, edges, sizeof(page->frame_seen));
	page_observers_note(page, NULL, PAGE_OBSERVERS_SEEN);
}

/* Tells whether an animation frame of a window below a node waits for a present (the depth in the document; frames: the frames above it). */
static int
frame_waiting_walk(
	const struct dom_node *node,
	int depth,
	int frames)
{
	const struct dom_node *child;
	struct bind_window *window;

	if (depth > 64 || frames > PAGE_FRAME_DEPTH)
		return 0;
	window = bind_frame_child(node);
	if (window != NULL && !window->detached && window->document != NULL) {
		if (bind_frames_waiting(window))
			return 1;
		if (frame_waiting_walk(&window->document->node, 0, frames + 1))
			return 1;
	}
	if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->shadow_root != NULL && frame_waiting_walk(((const struct dom_element *)node)->shadow_root, depth + 1, frames))
		return 1;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (frame_waiting_walk(child, depth + 1, frames))
			return 1;
	}
	return 0;
}

/* Tells whether an animation frame of a window of a frame of the page waits for a present (the page's own window not looked at). */
int
page_frames_waiting(
	struct page *page)
{
	const struct frame_element *found;
	struct bind_window *window;
	size_t index;

	if (page->document == NULL || page_frames_none(page))
		return 0;
	frame_elements_refresh(page);
	if (!page->frame_elements_valid)
		return frame_waiting_walk(&page->document->node, 0, 0);
	for (index = 0; index < page->frame_elements.count; index++) {
		found = wb_vector_at(&page->frame_elements, index);
		window = bind_frame_child(&found->element->node);
		if (window == NULL || window->detached || window->document == NULL)
			continue;

		/* A frame with no box (not displayed) is not animated; the box is looked for only when something waits. */
		if (!bind_frames_waiting(window) && !frame_waiting_walk(&window->document->node, 0, 1))
			continue;
		if (page->laid_out && !page_node_has_box(page, &found->element->node))
			continue;
		return 1;
	}
	return 0;
}
