/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page's style sheets (ws074-p068): the <style> elements' text, the
 * sheets <link rel=stylesheet> elements name, and the sheets their @import
 * rules name, each parsed once and kept for the life of the page, then
 * lent to every style engine the page makes, in document order with each
 * sheet's imports before its own rules.
 *
 * An external sheet is kept by its location (one that could not be
 * fetched or parsed is remembered as failed, and not fetched again).
 * With the embedder's loader an http or https sheet is fetched without
 * blocking: the page is styled without it until the loader's callback
 * parses it and counts it in the page's sheets_generation, which styles
 * and lays the page out again.  A <style> element's sheet is kept by its
 * text, so a script that changes the document does not make the page
 * parse its sheets again; one no element has any more is dropped when the
 * page is next styled.  A change of a shadow tree's set of sheets takes only
 * the changed trees' sheets out of the page's engine and puts them in anew
 * (page_sheets_sync).  A <link>'s CSSOM sheet (link.sheet) is made from
 * the external sheet's text this table keeps; the cascade uses the text
 * it was edited to (a text entry of this table for the page's own link, a
 * sheet of its own engine for a frame's), or nothing when it is disabled.
 * The sheet of an @import has a CSSOM sheet of its own when a script asked
 * for it (rule.styleSheet); where the @import is in the importing sheet's text
 * names it, and the cascade uses its text the same way.
 */

#include "page/page.h"
#include "bind/internal.h"
#include "base/os-file.h"
#include "net/net.h"
#include "base/stats.h"
#include "base/job.h"
#include "css/css.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The deepest element nesting the walk descends (the parser caps nesting too). */
#define SHEETS_DEPTH		512

/* How deep @import rules are followed (a sheet importing itself stops here); less than CSS_MEDIA_CHAIN_MAX. */
#define SHEETS_IMPORT_DEPTH	8U

/*
 * Remembered @import resolution slots for an importing sheet.
 *
 * Each slot caches the external page_sheet chosen when that @import rule was
 * first judged, along with the owning window number at judgment time.
 * External sheets embed this directly; <style> and CSSOM-edited <link>
 * elements attach one to the element so elements sharing parsed sheet text
 * keep separate decisions.
 */
struct sheets_import_cache {
	struct page_sheet **entries;
	uint64_t *windows;
	size_t count;
	int is_element;
};

/*
 * One sheet of the page: an external one's location (NULL for a <style>
 * element's), or a <style> element's text and its hash; the parsed sheet
 * (NULL while it is fetched, or when it failed); whether it failed; the
 * number of the styling that last used it; and while it is fetched its
 * request and the page it is for.  An external sheet keeps its text and
 * where it came from, which a link's CSSOM sheet is made from; a sheet a
 * page's own link's CSSOM edited is a text entry like a <style> element's.
 */
struct page_sheet {
	char *location;
	uint16_t *text;
	size_t length;
	uint32_t hash;
	struct css_sheet *sheet;
	int failed;
	uint32_t used;
	struct page *page;
	struct net_request *request;
	/* The client of the thread that asked for it (its callback runs there). */
	struct net_loader_client *client;
	/* A parser's link or style element names it, or such a sheet imports it: the parser's scripts wait for it. */
	int blocking;
	/* Met by the style thread with a loader: the page's thread sends it once the lent work is back. */
	int deferred;
	/* The page's own document uses it (or a sheet it uses imports it); the others are only its frames'. */
	int top;
	/* A frame's document uses it (or a sheet it uses imports it): its arrival makes the frames' cascades again. */
	int frame;
	/* A link of the page's own document preloads it: its arrival styles the page again, which fires the link's load event. */
	int preload;
	/* What its resource entry names as the initiator: css when another sheet's @import first named it, else link. */
	const char *initiator;
	/*
	 * The CORS mode its link asked for (PAGE_CORS_NONE: a no-cors fetch, as every import's) and, for a CORS one or one
	 * with integrity metadata, the origin of the document that asked: with the location, what the table finds it by.
	 */
	int mode;
	struct bind_origin origin;
	/* The integrity attribute of the link that asked for it (NULL: none): links that ask differently have their own entries. */
	char *integrity;
	/* An external sheet's number in the page (from 1, never given again): how a frame's cascade names a sheet it waits for. */
	uint32_t number;
	/* A text entry (no location) made for the page's own link's sheet the CSSOM edited: the location its URLs and imports resolve against. */
	char *base;
	/* A <style> element's sheet: the base URL its URLs were resolved against when it was parsed (NULL: they stand as written). */
	char *style_base;
	/* An external sheet's text as it came (UTF-8, no byte order mark), for the CSSOM. */
	unsigned char *bytes;
	size_t bytes_length;
	/*
	 * Where the sheet came from (the URL it ended at after its redirects; NULL: not known) and its response's headers
	 * (NULL: none): each document that links it decides by its own origin whether it may read the rules.
	 */
	char *final_url;

	/* The redirects of its fetch that changed origin (net_response's origin_changes). */
	int origin_changes;
	/* Set when a CORS redirect tainted the request origin to opaque ("null"). */
	int origin_tainted;
	char *headers;
	size_t headers_length;
	/* The referrer policy of its request (a NET_REFERRER_*; 0: the document's): the link's referrerpolicy that first named it. */
	int referrer_policy;
	/* The window number of the document that first named it (0 when none); resolved through page->windows without keeping a raw pointer. */
	uint64_t owner_window;
	/* The window number under whose style-src-elem policy this sheet was judged (bind_csp_governs; 0: shared across ungoverned documents). */
	uint64_t governed;
	/* The governing window's policy count when this sheet was judged (0 when ungoverned). */
	size_t policies;
	/* Nonzero when a matching nonce on the linking element exempted the sheet from at least one policy. */
	int admitted_by_nonce;
	/* Nonzero when Content-Security-Policy refused the sheet at its initial URL before fetching (immutable cache key). */
	int initial_refused;
	/* Nonzero when Content-Security-Policy refused the sheet initially or on redirect. */
	int refused;
	/* Nonzero when any Content-Security-Policy (report-only included) was violated for this sheet. */
	int violated;
	/* Nonzero when an @import violation for this entry has already been queued. */
	int import_told;
	/* Where a redirect stopped or violated a report-only policy (NULL when the initial URL violated or none). */
	char *refused_url;
	/* Redirect hop rules written by bind_csp_element_rules or bind_csp_hop_rules (NULL when none). */
	char *rules;
	/* The page's preload of it it waits for, which has not ended (NULL for none). */
	struct page_prefetched *waiting_on;
	/*
	 * An external sheet whose text is another external entry's, its URLs resolved alike: that entry, whose parsed
	 * sheet this one lends instead of a copy of its own (NULL: the sheet is its own).  External entries live as long
	 * as the page, so the one lent from outlives this one.
	 */
	const struct page_sheet *same;
	/* An external sheet's URLs resolve alike against a location that differs only in its query and fragment (none was empty or a fragment alone). */
	int path_resolved;
	/* Remembered @import entries for an external sheet (location != NULL), populated once per @import index. */
	struct sheets_import_cache imports;
};

/*
 * What resolving a sheet's URLs needs: the page (its heap) and the
 * sheet's own location.
 */
struct sheets_resolving {
	struct page *page;
	const char *location;
	/* Set when a URL was empty or a fragment alone, which keeps the location's query. */
	int fragment;
};

/* The size of a sheet's text from which its parse begins on the parse thread. */
#define SHEETS_PREPARE_MIN	(32U * 1024U)

/* A sheet's job: the job (first, so that the job's pointer is the struct's), the text without its byte order mark (its own copy), the units it decodes to, the sheet prepared from them, how that ended, and whether the sheet took it. */
struct page_sheet_job {
	struct wb_job job;
	unsigned char *bytes;
	size_t length;
	struct wb_units units;
	struct css_prepared *prepared;
	int error;
	int taken;
};

/* A sheet collected from a changed shadow tree, until the engine takes it in (the page's table keeps the entry meanwhile). */
struct sheets_pending {
	struct page_sheet *entry;
	/* The element's media list, kept by the engine (NULL: none). */
	const struct css_media *media;
	/* The style element, or the owner of an adopted sheet. */
	struct dom_element *element;
	/* Set for an adopted sheet, and the shadow root that adopted it (NULL: the document did). */
	int adopted;
	struct dom_node *scope;
	/* The tree root the sheet was gathered from (the document node or a shadow root). */
	struct dom_node *root;
};

/*
 * The one-time stylesheet request decision cached on a connected <link>
 * element: resolved URL, CORS mode and origin, integrity metadata, referrer
 * policy, governing window number, policy snapshot, and redirect hop rules.
 */
struct sheets_link_judge {
	char *location;
	int mode;
	int has_origin;
	struct bind_origin origin;
	char *integrity;
	int referrer_policy;
	uint64_t governed;
	uint64_t owner_window;
	size_t policies;
	int has_nonce;
	char *nonce;
	int admitted_by_nonce;
	int initial_refused;
	int violated;
	char *rules;
};

/*
 * One walk of the page's document that collects sheets: all of them into a new engine, or those of the shadow trees whose
 * sets changed since the engine's were collected.
 */
struct sheets_gathering {
	struct page *page;
	/* The trees the engine has (NULL: it is new, and every sheet goes straight into it). */
	const struct bind_style_trees *before;
	/* The shadow trees met by the walk. */
	struct bind_style_trees *trees;
	/* The sheets of the changed trees (struct sheets_pending), when before is set. */
	struct wb_vector pending;
	/* Every place a sheet is added in, in order (struct bind_style_place). */
	struct wb_vector order;
	/* The tree being walked (the document's node, or a shadow root), and whether its sheets are collected. */
	struct dom_node *root;
	int take;
};

static int sheets_gather_document(struct sheets_gathering *gathering);
static int sheets_add_adopted(struct sheets_gathering *gathering, struct dom_node *root);
static int sheets_walk(struct sheets_gathering *gathering, struct dom_node *node, int depth);
static int sheets_walk_shadow(struct sheets_gathering *gathering, struct dom_node *root, int depth);
static int sheets_place(struct sheets_gathering *gathering, const struct dom_element *element);
static void sheets_note_wide(struct sheets_gathering *gathering, unsigned wide);
static int sheets_add_style(struct sheets_gathering *gathering, struct dom_element *element, int adopted);
static int sheets_put_style(struct page *page, const struct sheets_pending *pending);
static int sheets_style_entry(struct page *page, struct dom_element *element, struct page_sheet **found);
static int sheets_quirks(const struct page *page);
static int sheets_add_link(struct page *page, struct dom_element *element);
static int sheets_is_style_preload(const struct dom_element *element);
static int sheets_is_stylesheet_link(const struct dom_element *element);
static int sheets_is_alternate_stylesheet(const struct dom_element *element);
static int sheets_add_loaded(struct page *page, struct css_engine *engine, struct page_sheet *entry, struct page_sheet *import_entry, struct dom_element *owner, const struct css_media **chain, size_t depth, size_t within, size_t import, struct bind_sheet_waits *waits, struct bind_style_sheet *cssom, struct bind_window *window);
static int sheets_add_imports(struct page *page, struct css_engine *engine, struct page_sheet *parent_entry, struct dom_element *owner, const struct css_sheet *sheet, const char *base, int blocking, const struct css_media **chain, size_t depth, size_t layered, struct bind_sheet_waits *waits, struct bind_style_sheet *cssom, struct bind_window *window);
static int sheets_add_imported(struct page *page, struct css_engine *engine, struct bind_style_sheet *cssom, size_t start, struct page_sheet *imported, const struct css_media **chain, size_t depth, size_t within, size_t import, struct bind_sheet_waits *waits, struct bind_window *window);
static void sheets_import_cache_release(struct sheets_import_cache *cache);
static void sheets_import_cache_free(void *ptr);
static struct page_sheet *sheets_import_cache_get(const struct sheets_import_cache *cache, size_t count, size_t index, uint64_t window_number);
static int sheets_import_cache_put(struct sheets_import_cache *cache, size_t count, size_t index, struct page_sheet *imported, uint64_t window_number);
static int sheets_element_import_cache(struct dom_element *owner, int create, struct sheets_import_cache **out);
static int sheets_seed_element_imports(struct dom_element *element, const struct sheets_import_cache *source, struct bind_window *window);
static int sheets_import_url(const struct css_sheet *sheet, size_t index, const char *base, struct wb_buffer *location);
static int sheets_import_resolve(struct page *page, struct page_sheet *parent_entry, struct dom_element *owner, const struct css_sheet *sheet, size_t index, const char *base, struct bind_window *window, int blocking, struct page_sheet **found);
static struct page_sheet *sheets_import_find_remembered(const struct page *page, struct dom_element *element, const char *base, const char *location, struct bind_window *window);
static int sheets_import_base(struct page *page, const struct dom_element *element, const char *base, struct wb_buffer *out);
static int sheets_import_location(const char *base, const char *url, struct wb_buffer *location);
static int sheets_import_href(const char *location, struct wb_buffer *href);
static int sheets_readable(const struct page_sheet *entry, const struct dom_document *document);
static void sheets_note_wait(struct bind_sheet_waits *waits, const struct page_sheet *entry);
static int sheets_imports_settled(struct page *page, const struct page_sheet *entry, struct dom_element *owner, struct bind_window *window, size_t depth, int *failed);
static int sheets_external_entry(struct page *page, const char *location, int mode, const struct bind_origin *origin, const char *integrity, int policy, uint64_t owner_window, uint64_t governed, size_t policies, int admitted_by_nonce, int refused, int violated, const char *rules_text, int own_page, struct bind_window *window, struct dom_element *element, const char *initiator, int blocking, struct page_sheet **found);
static int sheets_external(struct page *page, const char *location, int mode, const struct bind_origin *origin, const char *integrity, int policy, struct bind_window *window, struct dom_element *element, const char *initiator, int blocking, struct page_sheet **found);
static void sheets_link_judge_free(void *ptr);
static int sheets_link_build_judge(struct page *page, struct dom_element *element, const char *location, struct bind_window *window, struct sheets_link_judge **out);
static int sheets_link_imports_before_meta(struct page *page, struct dom_element *element);
static int sheets_style_imports_before_meta(struct page *page, struct dom_element *element, const struct dom_element *meta);
static int sheets_links_walk_before_meta(struct page *page, struct dom_node *root, const struct dom_element *meta, struct dom_element *stop_at, int *stopped);
static int sheets_link_mode(struct page *page, const struct dom_element *element, const struct bind_origin **origin);
static struct bind_window *sheets_element_window(const struct page *page, const struct dom_element *element);
static struct bind_window *sheets_window_by_number(const struct page *page, uint64_t number);
static struct bind_window *sheets_governing_window(const struct page *page, const struct page_sheet *entry);
static int sheets_policy_url(const char *location, struct wb_buffer *buf, const char **out);
static int sheets_policy_check_snapshot(struct bind_window *window, struct dom_element *element, const char *location, const char *reached, int quiet, size_t policies, int has_nonce, const char *nonce, int *refused, int *violated, int *by_nonce);
static int sheets_policy_check(struct bind_window *window, struct dom_element *element, const char *location, const char *reached, int quiet, int *refused, int *violated, int *by_nonce);
static int sheets_queue_import_violation(struct page *page, struct bind_window *window, const char *location, const char *reached);
static int sheets_fire_import_violations(struct vm_cover cover, struct page *page);
static int sheets_tell_base_policies(struct page *page);
static int sheets_queue_link_event(struct page *page, struct dom_element *element, const struct page_sheet *entry, int failed);
static int sheets_rules_refuse(const char *rules, const char *reached, int *refused);
static int sheets_judge_reached(struct page *page, struct page_sheet *entry, const char *reached, int is_eperm);
static const struct net_send *sheets_send(const struct page_sheet *entry, struct net_send *send, char *header, size_t size);
static int sheets_cors_check(struct page *page, struct page_sheet *entry);
static struct page_sheet *sheets_find_location(const struct page *page, const char *location, int mode, const struct bind_origin *origin, const char *integrity, uint64_t governed, size_t policies, int admitted_by_nonce, int refused, const char *rules, int match_rules);
static int sheets_link_external(struct page *page, struct dom_element *element, const char *location, struct bind_window *window, int blocking, struct page_sheet **found);
static int sheets_link_find(struct page *page, struct dom_element *element, const char *location, struct bind_window *window, struct page_sheet **found);
static int sheets_integrity_check(struct page *page, const struct page_sheet *entry, const unsigned char *bytes, size_t length);
static int sheets_parse(struct page *page, struct page_sheet *entry, const unsigned char *bytes, size_t length);
static int sheets_share(struct page *page, struct page_sheet *entry, const unsigned char *bytes, size_t length);
static int sheets_same_base(const struct page_sheet *candidate, const char *location);
static int sheets_resolve_url(void *context, const struct vm_string *url, struct vm_string **resolved);
static int sheets_resolve_urls(struct sheets_resolving *resolving, struct css_sheet *sheet);
static int sheets_file_url(struct page *page, struct vm_string **url);
static void sheets_arrived(void *context, struct net_request *request);
static int sheets_request(struct page *page, struct page_sheet *entry);
static int sheets_read_blob(struct page *page, struct page_sheet *entry);
static int sheets_take_ahead(struct page *page, struct page_sheet *entry, const struct page_prefetched *ahead);
static int sheets_resolve_sheet(struct page *page, struct page_sheet *entry);
static int sheets_parse_prepared(struct page *page, struct page_sheet *entry, struct page_sheet_job *job);
static int sheets_css_mime(const struct wb_buffer *content_type);
static int sheets_type_taken(const struct page *page, const struct wb_buffer *headers, const struct wb_buffer *content_type);
static int sheets_css_mime_headers(const char *headers, size_t headers_length, const struct wb_buffer *content_type);
static void sheets_fetch_imports(struct page *page, struct page_sheet *entry, struct dom_element *owner, struct bind_window *window);
static void sheets_drop_unused(struct page *page);
static void sheets_free(struct page_sheet *entry);
static const char *sheets_base_url(const struct page_sheet *entry);
static const char *sheets_key_base(const struct page *page, const char *location);
static void sheets_origin(struct page_sheet *entry, const char *final_url, int origin_changes, int origin_tainted, const char *headers, size_t length);
static int sheets_edited_entry(struct page *page, struct wb_units *units, const char *base, struct page_sheet **found);
static int sheets_add_edited_owned(struct page *page, struct css_engine *engine, struct page_sheet *import_entry, struct dom_element *owner, const char *location, const struct wb_units *units, const struct css_media **chain, size_t depth, size_t within, size_t import, struct bind_sheet_waits *waits, struct bind_style_sheet *cssom, struct bind_window *window);
static int sheets_link_location(const struct dom_element *element, const char *base, struct wb_buffer *location);
static int sheets_collect_frame_links(struct page *page);
static int sheets_link_event_follows(const struct page *page, const struct dom_document *document, size_t left, size_t index, int loading);
static int sheets_frame_links_scan(struct page *page, struct dom_document *document);
static int sheets_frame_tree_scan(struct page *page, struct dom_node *root, const char *base);
static int sheets_frame_style_settle(struct page *page, struct dom_element *element, const char *base);
static int sheets_is_style_element(const struct dom_node *node);
static int sheets_add_link_sheet(struct page *page, struct css_engine *engine, struct dom_element *element, struct page_sheet *entry, const struct css_media **chain, struct bind_sheet_waits *waits);
static int sheets_start_imports(struct page *page, struct page_sheet *entry, struct dom_element *owner, struct bind_window *window, size_t depth);
static int sheets_frame_style(struct page *page, struct dom_element *element, const char *base, struct page_sheet **found);
static int sheets_frame_media_holds(struct dom_document *document, const struct dom_element *element);
static int sheets_style_changed(struct page *page, struct dom_element *element, int prior_removed);

/*
 * Starts a page's table of sheets empty.
 */
void
page_sheets_init(
	struct page *page)
{
	/* No sheet yet. */
	wb_vector_init(&page->sheets, sizeof(struct page_sheet *));
	wb_vector_init(&page->link_events, sizeof(struct page_link_event));
	wb_vector_init(&page->sheet_violations, sizeof(struct page_sheet_violation));
	page->sheets_generation = 0;
	page->frame_sheets_generation = 0;
	page->frame_links_stamp = 0;
	page->frame_links_scanned = 0;
	page->sheet_numbers = 0;
	page->sheets_reading = 0;
	page->styled_sheets = 0;
	page->styling = 0;
}

/*
 * Lends the page's sheets to its style engine in cascade order: every
 * <style> and <link rel=stylesheet> of the document in tree order, each
 * after the sheets its @import rules name.  Sheets not fetched yet start
 * fetching (the page is styled again when they arrive).  The shadow trees
 * whose sheets go in are noted in trees, which starts empty.
 */
int
page_sheets_add(
	struct page *page,
	struct bind_style_trees *trees)
{
	struct sheets_gathering gathering;
	size_t index;
	int error;

	/* A new styling: the sheets it uses are marked with its number. */
	page->styling++;
	page->styled_sheets = page->sheets_generation;

	/* The document's sheets in tree order, then the constructed ones it adopted, those of the shadow trees too. */
	memset(&gathering, 0, sizeof(gathering));
	gathering.page = page;
	gathering.trees = trees;
	wb_vector_init(&gathering.pending, sizeof(struct sheets_pending));
	wb_vector_init(&gathering.order, sizeof(struct bind_style_place));
	error = sheets_gather_document(&gathering);
	if (error == 0)
		bind_style_trees_note_order(trees, &gathering.order);

	/* The walk's lists go. */
	wb_vector_release(&gathering.order);
	wb_vector_release(&gathering.pending);
	if (error != 0)
		return error;

	/* The web fonts of the document's sheets, now that the engine holds them all with their trees. */
	error = page_fonts_gather_sheets(page);
	if (error != 0)
		return error;

	/* The custom properties the page's scripts registered come last: such a registration wins over an @property rule. */
	if (page->window != NULL && page->window->document == page->document) {
		for (index = 0; index < page->window->registered_sheets.count; index++) {
			error = css_engine_add_parsed(page->css, *(struct css_sheet **)wb_vector_at(&page->window->registered_sheets, index), NULL, 0);
			if (error != 0)
				return error;
		}
	}

	/* The <style> texts no element has any more. */
	sheets_drop_unused(page);

	/* Succeeded: the engine has the page's sheets. */
	return 0;
}

/*
 * Brings the page's engine up to the shadow trees whose sets of sheets changed
 * since they were collected: the sheets of the changed and gone trees are
 * taken out of the engine and the changed trees' are put in.  *why tells why
 * the engine is to be made again instead (NULL when it was brought up).  The
 * load events the new sheets queue wait for page_sheets_fire_links.
 */
void
page_sheets_sync(
	struct page *page,
	const char **why)
{
	struct sheets_gathering gathering;
	struct bind_style_trees now;
	const struct sheets_pending *pending;
	struct wb_vector gone;
	size_t index;
	int error;

	/* An engine not known to have just the noted trees' sheets is made again. */
	*why = NULL;
	if (page->style_trees_stale) {
		*why = "sheets";
		return;
	}

	/* The walk collects the changed trees' sheets and leaves the engine as it is. */
	memset(&now, 0, sizeof(now));
	memset(&gathering, 0, sizeof(gathering));
	gathering.page = page;
	gathering.before = &page->style_trees;
	gathering.trees = &now;
	wb_vector_init(&gathering.pending, sizeof(struct sheets_pending));
	wb_vector_init(&gathering.order, sizeof(struct bind_style_place));
	wb_vector_init(&gone, sizeof(const struct dom_node *));
	error = sheets_gather_document(&gathering);

	/* Whether the changed trees can be taken in and out alone, and which of them go. */
	if (error == 0) {
		bind_style_trees_note_order(&now, &gathering.order);
		error = bind_style_trees_compare(&page->style_trees, &now, &gone, why);
	}

	/* A walk that failed makes the engine again, which reports what fails again. */
	if (error != 0)
		*why = "sheets";

	/* Takes the old sheets out, then puts the new ones after the rest (else only the order inside one tree counts). */
	if (*why == NULL) {
		page->style_trees_stale = 1;
		error = css_engine_remove_scopes(page->css, gone.items, gone.count);

		/* Then the changed trees' sheets go in. */
		pending = gathering.pending.items;
		for (index = 0; error == 0 && index < gathering.pending.count; index++)
			error = sheets_put_style(page, &pending[index]);

		/* A sheet not taken out or put in leaves the engine to be made again. */
		if (error != 0)
			*why = "sheets";
	}

	/* The table it was brought up to takes the old one's place. */
	if (*why == NULL) {
		bind_style_trees_release(&page->style_trees);
		page->style_trees = now;
		page->style_trees_stale = 0;
		wb_stats_add(WB_STAT_STYLE_SHADOW_SWAPS_COUNT, 1);
	} else {
		bind_style_trees_release(&now);
	}

	/* The walk's lists go. */
	wb_vector_release(&gone);
	wb_vector_release(&gathering.order);
	wb_vector_release(&gathering.pending);
}

/*
 * Tells whether a sheet of the page's own document is still on its way:
 * the page, once styled, waits for the lot before it is
 * styled again (a frame's sheets are waited for by the frame's load).
 */
int
page_sheets_pending(
	const struct page *page)
{
	const struct page_sheet *entry;
	size_t index;

	/* Any entry with a request under way. */
	for (index = 0; index < page->sheets.count; index++) {
		entry = *(struct page_sheet *const *)wb_vector_at(&page->sheets, index);
		if ((entry->request != NULL || entry->deferred || entry->waiting_on != NULL) && (entry->top || entry->frame))
			return 1;
	}

	/* Every sheet is here, or failed. */
	return 0;
}

/*
 * Tells whether a sheet that blocks the parser's scripts is still on its
 * way for a client of the page's loader: one the client's thread asked for
 * (only that thread runs its callback, so only it can wait for it).  A sheet
 * waiting for the page's preload of it counts for the loader's own client,
 * whose thread runs that preload's end; for another client the wait is given
 * up and the sheet is asked for through that client, as a sheet with no
 * preload is.
 */
int
page_sheets_blocking_for(
	struct page *page,
	struct net_loader_client *client)
{
	struct page_sheet *entry;
	size_t index;
	int error;

	/* Any blocking entry with a request of the client under way. */
	for (index = 0; index < page->sheets.count; index++) {
		entry = *(struct page_sheet **)wb_vector_at(&page->sheets, index);
		if (entry->waiting_on != NULL && entry->blocking) {
			if (client == net_loader_own_client(page->loader))
				return 1;

			/* Not this client's to wait for: the preload is let go and the sheet is asked for here. */
			entry->waiting_on->sheet_waiter = NULL;
			entry->waiting_on->used = 0;
			entry->waiting_on = NULL;
			entry->client = client;
			error = sheets_request(page, entry);
			if (error != 0)
				entry->failed = 1;
		}
		if (entry->request != NULL && entry->blocking && entry->client == client)
			return 1;
	}

	/* Every such sheet is here, or failed, or another thread's. */
	return 0;
}

/*
 * Tells whether a sheet that blocks the parser's scripts is still on its
 * way: one a parser's link or style element names, or one such a sheet
 * imports (one a script links does not block them).
 */
int
page_sheets_blocking(
	const struct page *page)
{
	const struct page_sheet *entry;
	size_t index;

	/* Any blocking entry with a request under way. */
	for (index = 0; index < page->sheets.count; index++) {
		entry = *(struct page_sheet *const *)wb_vector_at(&page->sheets, index);
		if ((entry->request != NULL || entry->waiting_on != NULL) && entry->blocking)
			return 1;
	}

	/* Every such sheet is here, or failed. */
	return 0;
}

/*
 * Frees the page's sheets, cancelling the fetches under way.
 */
void
page_sheets_release(
	struct page *page)
{
	struct page_sheet *entry;
	struct page_link_event *event;
	struct page_sheet_violation *violation;
	size_t index;

	/* Each entry. */
	for (index = 0; index < page->sheets.count; index++) {
		entry = *(struct page_sheet **)wb_vector_at(&page->sheets, index);
		sheets_free(entry);
	}

	/* Queued link event strings and @import violation strings. */
	for (index = 0; index < page->link_events.count; index++) {
		event = wb_vector_at(&page->link_events, index);
		free(event->url);
		free(event->asked);
		free(event->nonce);
	}
	for (index = 0; index < page->sheet_violations.count; index++) {
		violation = wb_vector_at(&page->sheet_violations, index);
		free(violation->location);
		free(violation->reached);
	}

	/* The table itself, and that of the shadow trees. */
	bind_style_trees_release(&page->style_trees);
	wb_vector_release(&page->sheets);
	wb_vector_release(&page->link_events);
	wb_vector_release(&page->sheet_violations);
}

/* Walks the document's tree and its shadow trees, and collects the sheets the walk takes. */
static int
sheets_gather_document(
	struct sheets_gathering *gathering)
{
	struct dom_node *document;
	int error;

	/* The document's own sheets are collected into a new engine only. */
	document = &gathering->page->document->node;
	gathering->root = document;
	gathering->take = gathering->before == NULL;
	error = sheets_walk(gathering, document, 0);
	if (error != 0)
		return error;

	/* The constructed sheets the document adopted come after them. */
	error = sheets_add_adopted(gathering, document);
	return error;
}

/* Adds the sheets of the constructed style sheets a document or shadow root adopted, in the tree they belong to. */
static int
sheets_add_adopted(
	struct sheets_gathering *gathering,
	struct dom_node *root)
{
	const struct dom_adopted *adopted;
	size_t index;
	int error;

	/* Most trees adopted none. */
	adopted = dom_adopted_sheets(root);
	if (adopted == NULL)
		return 0;

	/* Their place in the order, whether or not the tree is collected. */
	error = sheets_place(gathering, NULL);
	if (error != 0 || !gathering->take)
		return error;

	/* Each sheet, in the order adopted. */
	for (index = 0; index < adopted->count; index++) {
		error = sheets_add_style(gathering, adopted->elements[index], 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the tree has the sheets it adopted. */
	return 0;
}

/* Collects the sheets of a node and its descendants in tree order. */
static int
sheets_walk(
	struct sheets_gathering *gathering,
	struct dom_node *node,
	int depth)
{
	struct dom_element *element;
	struct dom_node *child;
	int is_style;
	int is_link;
	int css;
	int error;

	/* Stops at the depth the parser stops at; the table then says nothing of the trees past it. */
	if (depth > SHEETS_DEPTH) {
		gathering->trees->lost = 1;
		return 0;
	}

	/* A <style> element's text is a sheet (an HTML one, or an SVG one by its exact local name) when its type is CSS; its children are not searched. */
	is_style = dom_element_is(node, DOM_NS_HTML, DOM_TAG_STYLE) ||
	    (dom_element_is(node, DOM_NS_SVG, DOM_TAG_STYLE) && vm_string_equal_ascii(((struct dom_element *)node)->local_name, "style"));
	if (is_style) {
		element = (struct dom_element *)node;
		error = sheets_place(gathering, element);

		/* A tree left as it is. */
		if (error != 0 || !gathering->take)
			return error;

		/* Another type contributes nothing. */
		css = bind_style_type_css(element);
		if (!css)
			return 0;

		/* A style element refused or awaiting initial Content-Security-Policy judgment gives no rules and fetches no @import. */
		if ((element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U)
			return 0;

		/* Its sheet. */
		error = sheets_add_style(gathering, element, 0);
		return error;
	}

	/*
	 * A <link> may name a sheet, fetched into a new engine only: a shadow tree with one is not taken in or out alone, as the
	 * sheet may not be there yet, or never come.
	 */
	is_link = dom_element_is(node, DOM_NS_HTML, DOM_TAG_LINK);
	if (is_link) {
		element = (struct dom_element *)node;
		error = sheets_place(gathering, element);
		if (error != 0)
			return error;

		/* Its tree's reason. */
		if (gathering->take)
			sheets_note_wide(gathering, CSS_SHEET_WIDE_LINK);

		/* Its sheet, in a new engine. */
		if (gathering->before == NULL) {
			error = sheets_add_link(gathering->page, element);
			if (error != 0)
				return error;
		}
	}

	/* The children, in document order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = sheets_walk(gathering, child, depth + 1);
		if (error != 0)
			return error;
	}

	/* An element's shadow tree has its own sheets. */
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->shadow_root != NULL) {
		error = sheets_walk_shadow(gathering, ((struct dom_element *)node)->shadow_root, depth);
		if (error != 0)
			return error;
	}

	/* Succeeded: the subtree's sheets are collected. */
	return 0;
}

/*
 * Walks a shadow tree: its sheets are collected into a new engine, or when its set changed since the engine's were; it is
 * noted with its stamp.
 */
static int
sheets_walk_shadow(
	struct sheets_gathering *gathering,
	struct dom_node *root,
	int depth)
{
	const struct bind_style_tree *old;
	struct dom_node *child;
	struct dom_node *outer;
	uint64_t stamp;
	unsigned wide;
	int take;
	int error;

	/* A new engine keeps each tree's sheets to the tree. */
	if (gathering->before == NULL)
		css_engine_set_shadow_scopes(gathering->page->css);

	/* A tree whose stamp is the one the engine collected it with is left as it is, with what its sheets reached. */
	stamp = dom_shadow_of(root)->sheets_stamp;
	old = NULL;
	if (gathering->before != NULL)
		old = bind_style_trees_find(gathering->before, root);

	/* Its entry of the walk. */
	wide = 0U;
	if (old != NULL && old->stamp == stamp)
		wide = old->wide;

	/* Notes it in the table of the walk. */
	error = bind_style_trees_put(gathering->trees, root, stamp, wide);
	if (error != 0)
		return error;

	/* Walks into it, keeping the outer tree's place. */
	outer = gathering->root;
	take = gathering->take;
	gathering->root = root;
	gathering->take = gathering->before == NULL || old == NULL || old->stamp != stamp;
	for (child = root->first_child; error == 0 && child != NULL; child = child->next)
		error = sheets_walk(gathering, child, depth + 1);

	/* The sheets it adopted come after those of its elements. */
	if (error == 0)
		error = sheets_add_adopted(gathering, root);

	/* Back to the outer tree. */
	gathering->root = outer;
	gathering->take = take;
	return error;
}

/* Notes a place a sheet is added in, in the tree being walked (element NULL: the sheets its root adopted). */
static int
sheets_place(
	struct sheets_gathering *gathering,
	const struct dom_element *element)
{
	struct bind_style_place place;
	int error;

	/* The walk's order. */
	place.root = gathering->root;
	place.element = element;
	error = wb_vector_push(&gathering->order, &place);
	return error;
}

/* Notes what of the sheets of the shadow tree being walked reaches past it (nothing for the document's tree). */
static void
sheets_note_wide(
	struct sheets_gathering *gathering,
	unsigned wide)
{
	struct bind_style_tree *tree;

	/* The document's tree has no entry. */
	tree = bind_style_trees_find(gathering->trees, gathering->root);
	if (tree != NULL)
		tree->wide |= wide;
}

/*
 * Takes a <style> element's sheet, or an adopted one's (adopted set), parsed
 * before or now: into a new engine, or among those to be put in.
 */
static int
sheets_add_style(
	struct sheets_gathering *gathering,
	struct dom_element *element,
	int adopted)
{
	struct page *page;
	struct sheets_pending pending;
	struct page_sheet *entry;
	const struct css_media *chain[CSS_MEDIA_CHAIN_MAX];
	int error;

	/* The element's sheet. */
	page = gathering->page;
	error = sheets_style_entry(page, element, &entry);
	if (error != 0)
		return error;
	if (entry == NULL)
		return 0;

	/* The element's media list. */
	error = page_sheets_element_media(page->css, element, chain);
	if (error != 0)
		return error;

	/* A parser's style element whose media hold makes its imports block the parser's scripts. */
	if ((element->node.flags & DOM_NODE_PARSER_CREATED) != 0U && css_engine_media_holds(page->css, chain[0]))
		entry->blocking = 1;

	/* What it reaches past its tree. */
	if (entry->sheet != NULL)
		sheets_note_wide(gathering, css_sheet_wide(entry->sheet));

	/* The sheet as it goes into the engine. */
	pending.entry = entry;
	pending.media = chain[0];
	pending.element = element;
	pending.adopted = adopted;
	pending.scope = NULL;
	pending.root = gathering->root;
	if (adopted && dom_shadow_of(gathering->root) != NULL)
		pending.scope = gathering->root;

	/* A new engine takes it now; one brought up takes it after the old ones are out. */
	if (gathering->before == NULL) {
		error = sheets_put_style(page, &pending);
	} else {
		error = wb_vector_push(&gathering->pending, &pending);
	}

	/* Reports 0, or the error that left the sheet in neither. */
	return error;
}

/* Adds a collected sheet after those of the engine, in the tree of its element or of the root that adopted it. */
static int
sheets_put_style(
	struct page *page,
	const struct sheets_pending *pending)
{
	struct dom_element *element;
	struct page_sheet *entry;
	struct bind_window *window;
	const struct css_media *chain[CSS_MEDIA_CHAIN_MAX];
	size_t first;
	int failed;
	int settled;
	int error;

	/* The sheet after its imports. */
	element = pending->element;
	entry = pending->entry;
	window = sheets_element_window(page, element);
	chain[0] = pending->media;
	first = css_engine_sheet_count(page->css);

	error = sheets_add_loaded(page, page->css, entry, NULL, element, chain, 1, 0, 0, NULL, (struct bind_style_sheet *)element->style_sheet, window);
	if (error != 0)
		return error;

	/* The sheet's (and its imports') implicit @scope is under the element's parent. */
	css_engine_set_owner_from(page->css, first, element);

	/* An adopted sheet is in its root's tree; one that could not be parsed is not added, and the last one is then another's. */
	if (pending->adopted && css_engine_sheet_count(page->css) != first)
		css_engine_set_scope(page->css, pending->scope);

	/* A <style> has its load (or error) event queued, once, when its imports (if it has any) have all arrived (or failed). */
	if ((element->node.flags & DOM_NODE_LINK_LOADED) == 0U && entry->sheet != NULL) {
		failed = 0;
		settled = css_sheet_import_count(entry->sheet) == 0 ||
		    sheets_imports_settled(page, entry, element, window, 1, &failed);
		if (settled) {
			error = sheets_queue_link_event(page, element, NULL, failed);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the sheet is the engine's last. */
	return 0;
}

/* Tells whether the page's document is in quirks mode, so its sheets take lengths without a unit and colors without a #. */
static int
sheets_quirks(
	const struct page *page)
{
	/* Limited quirks reads values as standards mode does. */
	if (page->document->quirks == DOM_QUIRKS)
		return 1;

	/* A document in standards mode. */
	return 0;
}

/*
 * Finds the parsed sheet of a <style> element's (or constructed sheet's
 * owner's) text in the page's table, or parses it into a new entry.
 */
static int
sheets_style_entry(
	struct page *page,
	struct dom_element *element,
	struct page_sheet **found)
{
	struct page_sheet *entry;
	struct page_sheet *candidate;
	struct wb_units units;
	struct sheets_resolving resolving;
	const char *style_base;
	uint32_t hash;
	size_t index;
	int differs;
	int quirks;
	int error;

	/* A style element refused or awaiting initial Content-Security-Policy judgment yields an empty entry without parsing its text. */
	if ((element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U) {
		*found = NULL;
		return 0;
	}

	/* The base URL the element's URLs belong to (NULL for a frame's document, or when it is not noted: they stand as written). */
	style_base = page_base_of(page, element);

	/* Inline source ownership is shared with child styling and later native CSSOM handles. */
	wb_units_init(&units);
	error = bind_style_sheet_source(element, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* A sheet parsed before from the same text. */
	hash = wb_hash_units(units.data, units.length);
	entry = NULL;
	for (index = 0; index < page->sheets.count; index++) {
		candidate = *(struct page_sheet **)wb_vector_at(&page->sheets, index);
		if (candidate->location != NULL || candidate->base != NULL || candidate->hash != hash || candidate->length != units.length)
			continue;

		/* The URLs of the sheet were resolved against the same base. */
		if ((candidate->style_base == NULL) != (style_base == NULL) ||
		    (style_base != NULL && strcmp(candidate->style_base, style_base) != 0))
			continue;

		/* The same hash and length: the texts themselves decide. */
		differs = 0;
		if (units.length != 0)
			differs = memcmp(candidate->text, units.data, units.length * sizeof(uint16_t));
		if (differs != 0)
			continue;
		entry = candidate;
		break;
	}

	/* Otherwise a new entry with the text, parsed now. */
	if (entry == NULL) {
		entry = calloc(1, sizeof(*entry));
		if (entry == NULL) {
			wb_units_release(&units);
			return ENOMEM;
		}

		/* The entry keeps the text (the units buffer is handed over) and its hash. */
		entry->text = units.data;
		entry->length = units.length;
		entry->hash = hash;
		entry->page = page;
		wb_units_init(&units);

		/* The parsed sheet, read as the document's mode reads values; a sheet that does not parse is an empty one. */
		quirks = sheets_quirks(page);
		error = css_sheet_create_quirks(&entry->sheet, page->heap, entry->text, entry->length, quirks);
		if (error == ENOMEM) {
			sheets_free(entry);
			return error;
		}

		/* Any other failure leaves the entry without a sheet. */
		if (error != 0)
			entry->failed = 1;

		/* Its URLs against the base they belong to, which the entry keeps. */
		if (error == 0 && style_base != NULL) {
			entry->style_base = strdup(style_base);
			if (entry->style_base == NULL) {
				sheets_free(entry);
				return ENOMEM;
			}
			resolving.page = page;
			resolving.location = entry->style_base;
			resolving.fragment = 0;
			error = sheets_resolve_urls(&resolving, entry->sheet);
			if (error != 0) {
				/* A partly resolved sheet must not be published after an asynchronous failure. */
				css_sheet_destroy(entry->sheet);
				entry->sheet = NULL;
				if (error == ENOMEM) {
					sheets_free(entry);
					return error;
				}
				entry->failed = 1;
			}
		}

		/* The entry goes into the table. */
		error = wb_vector_push(&page->sheets, &entry);
		if (error != 0) {
			sheets_free(entry);
			return error;
		}
	}

	/* The text, when a known entry matched it, is no longer needed. */
	wb_units_release(&units);

	/* Succeeded: the entry, with its sheet or marked failed. */
	*found = entry;
	return 0;
}

/* Releases arrays held by an @import cache without freeing the struct itself. */
static void
sheets_import_cache_release(
	struct sheets_import_cache *cache)
{
	/* Frees slot arrays and resets slot count to zero. */
	if (cache == NULL)
		return;
	free(cache->entries);
	free(cache->windows);
	cache->entries = NULL;
	cache->windows = NULL;
	cache->count = 0U;
}

/* Releases an element-owned @import cache struct. */
static void
sheets_import_cache_free(
	void *ptr)
{
	struct sheets_import_cache *cache;

	/* Releases the slot arrays and frees the wrapper struct. */
	cache = ptr;
	if (cache == NULL)
		return;
	sheets_import_cache_release(cache);
	free(cache);
}

/* Looks up a remembered external entry for an @import slot if valid for window_number. */
static struct page_sheet *
sheets_import_cache_get(
	const struct sheets_import_cache *cache,
	size_t count,
	size_t index,
	uint64_t window_number)
{
	struct page_sheet *imported;

	/* Rejects unallocated or mismatched slot tables. */
	if (cache == NULL || cache->count != count || index >= cache->count)
		return NULL;

	/* Returns NULL when this import index has not been judged yet. */
	imported = cache->entries[index];
	if (imported == NULL)
		return NULL;

	/* Element-owned caches belong exclusively to that element. */
	if (cache->is_element)
		return imported;

	/* Ungoverned imports and same-window imports are reused directly. */
	if (imported->governed == 0U)
		return imported;
	if (window_number == 0U || cache->windows[index] == window_number)
		return imported;

	/* Another window's governed decision is not reused across windows. */
	return NULL;
}

/* Stores a remembered external entry for an @import slot on first judgment. */
static int
sheets_import_cache_put(
	struct sheets_import_cache *cache,
	size_t count,
	size_t index,
	struct page_sheet *imported,
	uint64_t window_number)
{
	struct page_sheet **entries;
	uint64_t *windows;

	/* Guards against empty or out-of-range slots. */
	if (cache == NULL || count == 0U || index >= count)
		return 0;

	/* Allocates the slot arrays once per sheet import count. */
	if (cache->count != count) {
		sheets_import_cache_release(cache);
		entries = calloc(count, sizeof(*entries));
		if (entries == NULL)
			return ENOMEM;
		windows = calloc(count, sizeof(*windows));
		if (windows == NULL) {
			free(entries);
			return ENOMEM;
		}
		cache->entries = entries;
		cache->windows = windows;
		cache->count = count;
	}

	/* Preserves the first recorded decision for this slot. */
	if (cache->entries[index] == NULL) {
		cache->entries[index] = imported;
		cache->windows[index] = window_number;
	}

	/* Succeeded: the slot holds a remembered entry. */
	return 0;
}

/* Retrieves or allocates the @import cache owned by an element. */
static int
sheets_element_import_cache(
	struct dom_element *owner,
	int create,
	struct sheets_import_cache **out)
{
	struct sheets_import_cache *cache;

	/* Reports no cache when no owner element was supplied. */
	*out = NULL;
	if (owner == NULL)
		return 0;

	/* Allocates an element-owned import cache on demand. */
	if (owner->style_imports == NULL && create) {
		cache = calloc(1, sizeof(*cache));
		if (cache == NULL)
			return ENOMEM;
		cache->is_element = 1;
		owner->style_imports = cache;
		owner->style_imports_free = sheets_import_cache_free;
	}

	/* Succeeded: returns the element's cache pointer (or NULL if not created). */
	*out = owner->style_imports;
	return 0;
}

/* Copies remembered @import entries valid for window from an external sheet into an edited <link> element's cache. */
static int
sheets_seed_element_imports(
	struct dom_element *element,
	const struct sheets_import_cache *source,
	struct bind_window *window)
{
	struct sheets_import_cache *dest;
	struct page_sheet *imported;
	uint64_t window_number;
	size_t index;
	int error;

	/* Skips seeding when the source cache is empty or the element already owns a cache. */
	if (element == NULL || source == NULL || source->count == 0U || element->style_imports != NULL)
		return 0;

	/* Copies each remembered slot valid for window, allocating the element cache on the first hit. */
	window_number = 0U;
	if (window != NULL && !window->detached)
		window_number = window->number;
	dest = NULL;
	for (index = 0; index < source->count; index++) {
		imported = sheets_import_cache_get(source, source->count, index, window_number);
		if (imported == NULL)
			continue;

		/* Allocates the element-owned cache once the first reusable slot is found. */
		if (dest == NULL) {
			error = sheets_element_import_cache(element, 1, &dest);
			if (error != 0)
				return error;
		}

		/* Records the remembered external sheet in the matching slot. */
		error = sheets_import_cache_put(dest, source->count, index, imported, window_number);
		if (error != 0) {
			dom_element_reset_style_imports(element);
			return error;
		}
	}

	/* Succeeded: the element's cache holds every remembered import valid for window. */
	return 0;
}

/* Resolves the URL of an @import rule at index against base (EINVAL for blank or invalid URLs). */
static int
sheets_import_url(
	const struct css_sheet *sheet,
	size_t index,
	const char *base,
	struct wb_buffer *location)
{
	struct wb_buffer text;
	int blank;
	int error;

	/* Decodes the rule's URL string to UTF-8. */
	wb_buffer_init(&text);
	error = vm_string_to_utf8(css_sheet_import(sheet, index), &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}

	/* Skips blank import URLs. */
	blank = page_url_blank(wb_buffer_string(&text));
	if (blank) {
		wb_buffer_release(&text);
		return EINVAL;
	}

	/* Resolves relative URLs against base when present. */
	if (base != NULL) {
		error = page_resolve_location(base, wb_buffer_string(&text), location);
	} else {
		error = wb_buffer_append_string(location, wb_buffer_string(&text));
	}
	wb_buffer_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: location holds the resolved URL. */
	return 0;
}

/*
 * Returns the remembered external sheet for an @import slot, or judges and
 * fetches it once under window and remembers the resulting entry on the
 * importing external sheet (or on owner for a <style> / edited <link>).
 */
static int
sheets_import_resolve(
	struct page *page,
	struct page_sheet *parent_entry,
	struct dom_element *owner,
	const struct css_sheet *sheet,
	size_t index,
	const char *base,
	struct bind_window *window,
	int blocking,
	struct page_sheet **found)
{
	struct sheets_import_cache *cache;
	struct page_sheet *imported;
	struct wb_buffer location;
	uint64_t window_number;
	size_t count;
	int error;

	/* Computes the governing window number and locates any existing import cache. */
	*found = NULL;
	count = css_sheet_import_count(sheet);
	window_number = 0U;
	if (window != NULL && !window->detached)
		window_number = window->number;
	cache = NULL;
	if (parent_entry != NULL && parent_entry->location != NULL) {
		cache = &parent_entry->imports;
	} else if (owner != NULL) {
		cache = owner->style_imports;
	}

	/* Reuses the remembered import entry without re-evaluating policy. */
	imported = sheets_import_cache_get(cache, count, index, window_number);
	if (imported != NULL) {
		if (blocking && !imported->refused)
			imported->blocking = 1;
		*found = imported;
		return 0;
	}

	/* Resolves the import URL on first evaluation. */
	wb_buffer_init(&location);
	error = sheets_import_url(sheet, index, base, &location);
	if (error != 0) {
		wb_buffer_release(&location);
		return error;
	}

	/* Evaluates policy and starts or finds the imported sheet once. */
	error = sheets_external(page, wb_buffer_string(&location), PAGE_CORS_NONE, NULL, NULL, 0, window, NULL, "css", blocking, &imported);
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/* Remembers the chosen entry on the external importing sheet or owning element. */
	if (parent_entry != NULL && parent_entry->location != NULL) {
		error = sheets_import_cache_put(&parent_entry->imports, count, index, imported, window_number);
		if (error != 0)
			return error;
	} else if (owner != NULL) {
		error = sheets_element_import_cache(owner, 1, &cache);
		if (error != 0)
			return error;
		error = sheets_import_cache_put(cache, count, index, imported, window_number);
		if (error != 0)
			return error;
	}
	if (blocking && !imported->refused)
		imported->blocking = 1;

	/* Succeeded: *found holds the resolved external entry. */
	*found = imported;
	return 0;
}

/* Finds a remembered @import entry matching location for CSSOM import_sheet_state lookups. */
static struct page_sheet *
sheets_import_find_remembered(
	const struct page *page,
	struct dom_element *element,
	const char *base,
	const char *location,
	struct bind_window *window)
{
	const struct sheets_import_cache *cache;
	const struct page_sheet *parent_entry;
	const struct sheets_link_judge *judge;
	const struct bind_style_sheet *cssom;
	struct page_sheet *imported;
	uint64_t window_number;
	size_t i;
	size_t j;
	int same_link;
	int differs;

	/* Computes the owning window number for cross-window cache matching. */
	window_number = 0U;
	if (window != NULL && !window->detached)
		window_number = window->number;

	/* For a <style> element's own @import rule, searches the element's remembered import slots. */
	if (base == NULL) {
		if (element == NULL || element->style_imports == NULL)
			return NULL;
		cache = element->style_imports;
		for (i = 0; i < cache->count; i++) {
			imported = cache->entries[i];
			if (imported == NULL || imported->location == NULL)
				continue;
			differs = strcmp(imported->location, location);
			if (differs == 0)
				return imported;
		}
		return NULL;
	}

	/* For a CSSOM-edited <link> sheet, prefers the element's own remembered imports and skips unedited entries after import changes. */
	if (element != NULL && element->style_sheet != NULL) {
		cssom = (const struct bind_style_sheet *)element->style_sheet;
		if (cssom->link && cssom->changed && cssom->location != NULL) {
			differs = strcmp(cssom->location, base);
			if (differs == 0) {
				/* Searches the element's own remembered imports before consulting shared external entries. */
				if (element->style_imports != NULL) {
					cache = element->style_imports;
					for (i = 0; i < cache->count; i++) {
						imported = cache->entries[i];
						if (imported == NULL || imported->location == NULL)
							continue;
						differs = strcmp(imported->location, location);
						if (differs == 0)
							return imported;
					}
				}

				/* Stops here once CSSOM edits changed the link's @import rules so unedited entries are not reused. */
				if (cssom->imports_changed != 0)
					return NULL;
			}
		}
	}

	/* Resolves any cached link judgment so policy-count-partitioned external entries are matched accurately. */
	judge = NULL;
	same_link = 0;
	if (element != NULL && element->link_sheet_judge != NULL) {
		judge = element->link_sheet_judge;
		if (judge->location != NULL) {
			differs = strcmp(judge->location, base);
			if (differs == 0)
				same_link = 1;
		}
	}

	/* For an external sheet's @import rule, searches external entries matching base for a remembered import. */
	for (i = 0; i < page->sheets.count; i++) {
		parent_entry = *(struct page_sheet *const *)wb_vector_at(&page->sheets, i);
		if (parent_entry->location == NULL)
			continue;
		differs = strcmp(parent_entry->location, base);
		if (differs != 0)
			continue;
		if (same_link) {
			if (parent_entry->governed != judge->governed)
				continue;
			if (judge->governed != 0U &&
			    (parent_entry->policies != judge->policies ||
			     parent_entry->admitted_by_nonce != judge->admitted_by_nonce))
				continue;
		} else {
			if (parent_entry->governed != 0U && parent_entry->governed != window_number)
				continue;
			if (judge != NULL && judge->governed != 0U &&
			    parent_entry->governed == judge->governed &&
			    parent_entry->policies < judge->policies)
				continue;
		}
		cache = &parent_entry->imports;
		for (j = 0; j < cache->count; j++) {
			imported = sheets_import_cache_get(cache, cache->count, j, window_number);
			if (imported == NULL || imported->location == NULL)
				continue;
			differs = strcmp(imported->location, location);
			if (differs == 0)
				return imported;
		}
	}

	/* No remembered import entry matched this base and location. */
	return NULL;
}

/*
 * Tells whether every sheet a sheet imports (and the ones those import) has arrived or failed; failed is set when one
 * it imports itself failed (what failed further down is not told of, as in other browsers).
 */
static int
sheets_imports_settled(
	struct page *page,
	const struct page_sheet *entry,
	struct dom_element *owner,
	struct bind_window *window,
	size_t depth,
	int *failed)
{
	const struct sheets_import_cache *cache;
	const struct page_sheet *imported;
	struct wb_buffer held;
	struct wb_buffer location;
	const char *base;
	uint64_t window_number;
	uint64_t governed;
	size_t policies;
	size_t count;
	size_t index;
	int below_failed;
	int child_settled;
	int error;
	int settled;

	/* A sheet that is not there yet has not settled. */
	if (entry->sheet == NULL)
		return entry->failed ? 1 : 0;
	count = css_sheet_import_count(entry->sheet);
	if (count == 0U || depth >= SHEETS_IMPORT_DEPTH)
		return 1;

	/* Selects the remembered import cache for an external sheet or owning element. */
	cache = NULL;
	if (entry->location != NULL) {
		cache = &entry->imports;
	} else if (owner != NULL) {
		cache = owner->style_imports;
	}
	window_number = 0U;
	if (window != NULL && !window->detached)
		window_number = window->number;

	/* Resolves the fallback base URL only if an unremembered slot must check for blank/invalid URLs. */
	base = sheets_base_url(entry);
	wb_buffer_init(&held);
	settled = 1;
	for (index = 0; index < count && settled; index++) {
		imported = sheets_import_cache_get(cache, count, index, window_number);
		if (imported == NULL) {
			/* Loads document base lazily when checking whether an uncached import is blank or another window's. */
			if (base == NULL) {
				error = page_document_base(page, &base);
				if (error == 0 && base != NULL) {
					error = wb_buffer_append_string(&held, base);
					base = wb_buffer_string(&held);
				}
				if (error != 0) {
					wb_buffer_release(&held);
					return 0;
				}
			}
			if (base == NULL)
				break;
			wb_buffer_init(&location);
			error = sheets_import_url(entry->sheet, index, base, &location);
			if (error == EINVAL) {
				wb_buffer_release(&location);
				continue;
			}
			if (error == 0 && cache != NULL && cache->count == count && cache->entries[index] != NULL) {
				governed = bind_csp_governs(window, BIND_CSP_STYLE_ELEM);
				policies = 0U;
				if (governed != 0U && window != NULL)
					policies = window->csp_count;
				imported = sheets_find_location(page, wb_buffer_string(&location), PAGE_CORS_NONE, NULL, NULL, governed, policies, 0, -1, NULL, 0);
			}
			wb_buffer_release(&location);
			if (imported == NULL) {
				settled = 0;
				continue;
			}
		}
		if (imported->failed)
			*failed = 1;
		if (imported->sheet == NULL && !imported->failed) {
			settled = 0;
			continue;
		}
		below_failed = 0;
		child_settled = sheets_imports_settled(page, imported, NULL, window, depth + 1U, &below_failed);
		if (!child_settled)
			settled = 0;
	}
	wb_buffer_release(&held);

	/* Reports whether every imported sheet has arrived or failed. */
	return settled;
}

/*
 * Adds the sheet a <link rel=stylesheet href> names, fetching it the first
 * time.  A <link rel=preload as=style href> or <link rel="alternate stylesheet">
 * is checked against Content-Security-Policy and fetched without joining the
 * cascade, queuing its load or error event once settled.
 */
static int
sheets_add_link(
	struct page *page,
	struct dom_element *element)
{
	struct page_sheet *entry;
	struct bind_window *window;
	struct dom_attribute *attribute;
	struct vm_string *href_name;
	struct wb_buffer href;
	struct wb_buffer location;
	const struct css_media *chain[CSS_MEDIA_CHAIN_MAX];
	int blocking;
	size_t first;
	int is_sheet;
	int is_preload;
	int is_alternate;
	int settled;
	int failed;
	int error;

	/* Only a link to a style sheet, alternate stylesheet, or style preload counts. */
	is_sheet = sheets_is_stylesheet_link(element);
	is_preload = !is_sheet && sheets_is_style_preload(element);
	is_alternate = !is_sheet && !is_preload && sheets_is_alternate_stylesheet(element);
	if ((!is_sheet && !is_preload && !is_alternate) || page->base == NULL)
		return 0;

	/* Its href. */
	href_name = vm_atom_from_ascii(page->heap, "href");
	if (href_name == NULL)
		return ENOMEM;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, href_name);
	if (attribute == NULL)
		return 0;

	/* The location the href names against the page's. */
	wb_buffer_init(&href);
	wb_buffer_init(&location);
	error = vm_string_to_utf8(attribute->value, &href);

	/* An href that names nothing is not the page's own document. */
	if (error == 0 && page_url_blank(wb_buffer_string(&href)))
		error = EINVAL;
	if (error == 0)
		error = page_resolve_href(page, wb_buffer_string(&href), &location);
	wb_buffer_release(&href);
	if (error == EINVAL) {
		wb_buffer_release(&location);
		return 0;
	}

	/* Whether the sheet is one the parser's scripts wait for. */
	blocking = 0;
	if (error == 0 && is_sheet) {
		/* The link's media list; a parser's link whose media hold makes the sheet block the parser's scripts. */
		error = page_sheets_element_media(page->css, element, chain);
		if (error == 0 && (element->node.flags & DOM_NODE_PARSER_CREATED) != 0U && css_engine_media_holds(page->css, chain[0]))
			blocking = 1;
	}

	/* The location's sheet as the link asks for it, judged and fetched when new. */
	window = sheets_element_window(page, element);
	if (error == 0)
		error = sheets_link_external(page, element, wb_buffer_string(&location), window, blocking, &entry);
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/* A stylesheet link's sheet joins the cascade; preloads and alternates join none and block no script. */
	if (is_preload || is_alternate)
		entry->preload = 1;
	if (is_sheet) {
		if (blocking && !entry->refused)
			entry->blocking = 1;

		/* The sheet after its imports, once it is there. */
		first = css_engine_sheet_count(page->css);
		error = sheets_add_link_sheet(page, page->css, element, entry, chain, NULL);
		if (error != 0)
			return error;
		css_engine_set_owner_from(page->css, first, element);
	}

	/* A link whose sheet (and for stylesheets, its @import tree) is in or failed queues its load or error event once. */
	if ((element->node.flags & DOM_NODE_LINK_LOADED) == 0U && (entry->sheet != NULL || entry->failed)) {
		settled = 1;
		failed = entry->failed;
		if (is_sheet && !entry->failed && entry->sheet != NULL && css_sheet_import_count(entry->sheet) != 0U) {
			failed = 0;
			settled = sheets_imports_settled(page, entry, NULL, window, 1, &failed);
		}
		if (settled) {
			error = sheets_queue_link_event(page, element, entry, failed);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the link's sheet is in the engine, or on its way. */
	return 0;
}

/* Tells whether a <link> is an alternate stylesheet (rel has both alternate and stylesheet, non-empty title, not disabled). */
static int
sheets_is_alternate_stylesheet(
	const struct dom_element *element)
{
	struct vm_string *rel;
	struct vm_string *title;
	struct vm_string *disabled;
	int has_sheet;
	int has_alternate;

	/* Must name both stylesheet and alternate with a non-empty title and without disabled. */
	rel = dom_attribute_ascii(element, "rel");
	if (rel == NULL)
		return 0;
	has_sheet = page_word_in(rel, "stylesheet");
	if (!has_sheet)
		return 0;
	has_alternate = page_word_in(rel, "alternate");
	if (!has_alternate)
		return 0;
	title = dom_attribute_ascii(element, "title");
	if (title == NULL || title->length == 0U)
		return 0;
	disabled = dom_attribute_ascii(element, "disabled");
	if (disabled != NULL)
		return 0;

	/* Succeeded: alternate stylesheet link. */
	return 1;
}

/* Tells whether a <link> preloads a style sheet: its rel has the word preload, and its as is style. */
static int
sheets_is_style_preload(
	const struct dom_element *element)
{
	struct vm_string *rel;
	struct vm_string *as;

	/* The rel attribute must say preload. */
	rel = dom_attribute_ascii(element, "rel");
	if (rel == NULL || !page_word_in(rel, "preload"))
		return 0;

	/* And the destination must be a style sheet. */
	as = dom_attribute_ascii(element, "as");
	return as != NULL && page_word_in(as, "style");
}

/*
 * Tells whether a <link> names a style sheet in use: its rel has the word
 * stylesheet and not alternate, and it is not disabled.
 */
static int
sheets_is_stylesheet_link(
	const struct dom_element *element)
{
	struct vm_string *rel;
	struct vm_string *disabled;
	int has_word;

	/* The rel attribute's words. */
	rel = dom_attribute_ascii(element, "rel");
	if (rel == NULL)
		return 0;

	/* It must say stylesheet. */
	has_word = page_word_in(rel, "stylesheet");
	if (!has_word)
		return 0;

	/* An alternate sheet is not used until the user picks it. */
	has_word = page_word_in(rel, "alternate");
	if (has_word)
		return 0;

	/* A disabled link names no sheet in use. */
	disabled = dom_attribute_ascii(element, "disabled");
	if (disabled != NULL)
		return 0;

	/* The link names a style sheet. */
	return 1;
}

/* Tells whether a space-separated list has an ASCII word, ignoring ASCII case. */
int
page_word_in(
	const struct vm_string *list,
	const char *word)
{
	size_t start;
	size_t end;
	size_t index;
	size_t length;
	uint16_t unit;
	uint16_t wanted;

	/* Walks the words. */
	start = 0;
	while (start < list->length) {
		/* Skips whitespace. */
		unit = vm_string_at(list, start);
		if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r') {
			start++;
			continue;
		}

		/* Finds the end of the word. */
		end = start;
		while (end < list->length) {
			unit = vm_string_at(list, end);
			if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r')
				break;
			end++;
		}

		/* Compares it with the word wanted, folding ASCII upper case. */
		length = strlen(word);
		if (end - start == length) {
			for (index = 0; index < end - start; index++) {
				unit = vm_string_at(list, start + index);
				if (unit >= 'A' && unit <= 'Z')
					unit = (uint16_t)(unit + 0x20U);
				wanted = (unsigned char)word[index];
				if (unit != wanted)
					break;
			}

			/* The whole word matched. */
			if (index == end - start)
				return 1;
		}

		/* On to the next word. */
		start = end;
	}

	/* The word is not in the list. */
	return 0;
}

/*
 * Reads the media of a <style> or <link> into chain[0] (NULL without
 * one: the sheet applies to every medium).
 */
int
page_sheets_element_media(
	struct css_engine *engine,
	const struct dom_element *element,
	const struct css_media **chain)
{
	struct wb_units units;
	int present;
	int error;

	/* No media text is no list. */
	chain[0] = NULL;

	/* The text's characters: the media attribute's, or what the CSSOM set until the attribute changes. */
	wb_units_init(&units);
	error = bind_style_sheet_media((struct dom_element *)element, &units, &present);
	if (error != 0 || !present) {
		wb_units_release(&units);
		return error;
	}

	/* The list, kept by the engine. */
	error = css_engine_parse_media(engine, units.data, units.length, &chain[0]);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the element's list is read. */
	return 0;
}

/*
 * Lends the sheets a sheet's @import rules name to the engine, resolved
 * against base (the document's base URL when NULL), each after its own imports (a
 * sheet still fetched, or one that failed, adds nothing); they apply under
 * the depth media lists of chain (the sheet's element's and those of the
 * imports that led to it).  blocking is whether the imports block the
 * parser's scripts, as the importing sheet does.  layered is the sheet's
 * entry of css_engine_layers_begin.  cssom is the sheet's CSSOM sheet (NULL
 * when it has none), whose own sheets of its rules may have been edited.
 */
static int
sheets_add_imports(
	struct page *page,
	struct css_engine *engine,
	struct page_sheet *parent_entry,
	struct dom_element *owner,
	const struct css_sheet *sheet,
	const char *base,
	int blocking,
	const struct css_media **chain,
	size_t depth,
	size_t layered,
	struct bind_sheet_waits *waits,
	struct bind_style_sheet *cssom,
	struct bind_window *window)
{
	struct page_sheet *imported;
	struct wb_buffer held;
	size_t count;
	size_t index;
	int error;

	/* The imported sheets, resolved against the sheet's location (a copy of the document's base URL when it has none), not too deep. */
	count = css_sheet_import_count(sheet);
	wb_buffer_init(&held);
	if (base == NULL && count > 0) {
		error = page_document_base(page, &base);
		if (error == 0 && base != NULL) {
			error = wb_buffer_append_string(&held, base);
			base = wb_buffer_string(&held);
		}
		if (error != 0) {
			wb_buffer_release(&held);
			return error;
		}
	}
	for (index = 0; index < count && depth < SHEETS_IMPORT_DEPTH && base != NULL; index++) {
		error = css_engine_layers_import(engine, layered, index);

		/* Uses the remembered import entry or judges and fetches it once. */
		imported = NULL;
		if (error == 0)
			error = sheets_import_resolve(page, parent_entry, owner, sheet, index, base, window, blocking, &imported);
		if (error == EINVAL)
			continue;
		if (error != 0) {
			wb_buffer_release(&held);
			return error;
		}

		/* Its own imports and rules, under the import's media list too, as the CSSOM left its sheet when it has one. */
		chain[depth] = css_sheet_import_media(sheet, index);
		error = sheets_add_imported(page, engine, cssom, css_sheet_import_start(sheet, index), imported, chain, depth, layered, index, waits, window);
		if (error != 0) {
			wb_buffer_release(&held);
			return error;
		}
	}

	/* Succeeded: the imports are in the engine. */
	wb_buffer_release(&held);
	return 0;
}

/*
 * Lends a loaded sheet to the engine after the sheets its @import rules
 * name (a sheet still fetched, or one that failed, adds nothing); it
 * applies under the depth media lists of chain (its element's and those
 * of the imports that led to it).  within and import are the entry of
 * css_engine_layers_begin of the sheet that imports it and which of its
 * @import rules does (0 for a sheet of an element).
 */
static int
sheets_add_loaded(
	struct page *page,
	struct css_engine *engine,
	struct page_sheet *entry,
	struct page_sheet *import_entry,
	struct dom_element *owner,
	const struct css_media **chain,
	size_t depth,
	size_t within,
	size_t import,
	struct bind_sheet_waits *waits,
	struct bind_style_sheet *cssom,
	struct bind_window *window)
{
	struct page_sheet *cache_entry;
	struct bind_window *import_window;
	size_t layered;
	int error;

	/* The styling uses the entry, loaded or not (a fetch under way is kept). */
	entry->used = page->styling;
	if (engine == page->css)
		entry->top = 1;
	else
		entry->frame = 1;
	if (entry->sheet == NULL) {
		/* A frame's cascade made without a sheet on its way is made again when it comes. */
		if (waits != NULL && !entry->failed)
			sheets_note_wait(waits, entry);
		return 0;
	}

	/* The imported sheets first, whose layers are ordered among the sheet's. */
	error = css_engine_layers_begin(engine, entry->sheet, chain, depth, within, import, &layered);
	if (error != 0)
		return error;
	cache_entry = import_entry != NULL ? import_entry : entry;
	import_window = entry->governed != 0U ? sheets_governing_window(page, entry) : window;
	if (import_window != NULL && !import_window->detached) {
		error = sheets_add_imports(page, engine, cache_entry, owner, entry->sheet, sheets_base_url(entry), entry->blocking, chain, depth, layered, waits, cssom, import_window);
		if (error != 0)
			return error;
	} else if (entry->governed == 0U && entry->owner_window == 0U && page->window == NULL) {
		error = sheets_add_imports(page, engine, cache_entry, owner, entry->sheet, sheets_base_url(entry), entry->blocking, chain, depth, layered, waits, cssom, NULL);
		if (error != 0)
			return error;
	}

	/* Then the sheet's own rules. */
	error = css_engine_add_layered(engine, entry->sheet, chain, depth, layered);
	if (error != 0)
		return error;

	/* Succeeded: the sheet and its imports are in the engine. */
	return 0;
}

/*
 * Adds the sheet an @import names: as fetched, or, when the sheet made for that
 * rule's CSSOM was edited, the text it was edited to; nothing when the CSSOM
 * disabled it.  depth is the importing sheet's, and chain[depth] the import's
 * media list.
 */
static int
sheets_add_imported(
	struct page *page,
	struct css_engine *engine,
	struct bind_style_sheet *cssom,
	size_t start,
	struct page_sheet *imported,
	const struct css_media **chain,
	size_t depth,
	size_t within,
	size_t import,
	struct bind_sheet_waits *waits,
	struct bind_window *window)
{
	struct page_sheet *edited;
	struct page_sheet *import_entry;
	struct bind_style_sheet *child;
	struct wb_units units;
	enum bind_sheet_use use;
	int error;

	/* A sheet not there yet, or failed, is recorded as waited for and gives no rules. */
	if (imported->sheet == NULL) {
		error = sheets_add_loaded(page, engine, imported, NULL, NULL, chain, depth + 1U, within, import, waits, NULL, window);
		return error;
	}

	/* What the CSSOM made of the rule's sheet. */
	wb_units_init(&units);
	error = bind_import_sheet_use(cssom, start, imported->location, &units, &use, &child);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}
	if (use == BIND_SHEET_ORIGINAL) {
		wb_units_release(&units);
		error = sheets_add_loaded(page, engine, imported, NULL, NULL, chain, depth + 1U, within, import, waits, child, window);
		return error;
	}

	/* The styling uses the fetched entry either way, as it does when its own text is used. */
	imported->used = page->styling;
	if (engine == page->css)
		imported->top = 1;
	else
		imported->frame = 1;
	if (use == BIND_SHEET_DISABLED) {
		wb_units_release(&units);
		return 0;
	}

	/* Preserves remembered nested @import decisions when CSSOM edits left this sheet's @import rules intact. */
	import_entry = NULL;
	if (child != NULL && !child->imports_changed)
		import_entry = imported;

	/* A frame's edited sheet is its engine's own. */
	if (engine != page->css) {
		error = sheets_add_edited_owned(page, engine, import_entry, NULL, sheets_base_url(imported), &units, chain, depth + 1U, within, import, waits, child, window);
		wb_units_release(&units);
		return error;
	}

	/* The page's edited sheet is a text entry, kept like a <style> element's. */
	error = sheets_edited_entry(page, &units, sheets_base_url(imported), &edited);
	wb_units_release(&units);
	if (error != 0)
		return error;
	error = sheets_add_loaded(page, engine, edited, import_entry, NULL, chain, depth + 1U, within, import, waits, child, window);
	return error;
}

/*
 * Finds or creates an external sheet entry using precomputed policy and hop
 * rule parameters (shared by @import checks and cached <link> judgments).
 */
static int
sheets_external_entry(
	struct page *page,
	const char *location,
	int mode,
	const struct bind_origin *origin,
	const char *integrity,
	int policy,
	uint64_t owner_window,
	uint64_t governed,
	size_t policies,
	int admitted_by_nonce,
	int refused,
	int violated,
	const char *rules_text,
	int own_page,
	struct bind_window *window,
	struct dom_element *element,
	const char *initiator,
	int blocking,
	struct page_sheet **found)
{
	const struct page_prefetched *ahead;
	struct page_prefetched *taken;
	const struct net_send *with;
	struct page_sheet *entry;
	struct net_response response;
	struct net_send send;
	struct wb_buffer bytes;
	struct wb_buffer final_url;
	char header[BIND_ORIGIN_TEXT_MAX + 16];
	int64_t begun;
	int remote;
	int nosniff_refused;
	int blob;
	int error;

	/* A location loaded before in the same mode, origin, integrity, policy partition, and hop rules is not fetched again. */
	entry = sheets_find_location(page, location, mode, origin, integrity, governed, policies, admitted_by_nonce, refused, rules_text, 1);
	if (entry != NULL) {
		if (element == NULL && (entry->refused || entry->violated) && !entry->import_told) {
			error = sheets_queue_import_violation(page, window, entry->location, entry->refused_url);
			if (error != 0)
				return error;
			entry->import_told = 1;
		}
		*found = entry;
		return 0;
	}

	/* The table's entry for the location. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->page = page;
	entry->referrer_policy = policy;
	entry->owner_window = owner_window;
	entry->governed = governed;
	entry->policies = 0U;
	if (governed != 0U)
		entry->policies = policies;
	entry->admitted_by_nonce = admitted_by_nonce;
	entry->initial_refused = refused;
	entry->refused = refused;
	entry->violated = violated;
	entry->initiator = initiator;
	entry->blocking = refused ? 0 : blocking;
	entry->number = ++page->sheet_numbers;
	entry->mode = origin != NULL ? mode : PAGE_CORS_NONE;
	if (origin != NULL && (entry->mode != PAGE_CORS_NONE || integrity != NULL))
		entry->origin = *origin;
	entry->location = strdup(location);
	if (entry->location == NULL) {
		free(entry);
		return ENOMEM;
	}
	if (integrity != NULL) {
		entry->integrity = strdup(integrity);
		if (entry->integrity == NULL) {
			sheets_free(entry);
			return ENOMEM;
		}
	}

	/* Refused by Content-Security-Policy: record as failed without reading prefetch, preload, blob, data, or network. */
	if (refused) {
		entry->failed = 1;
		error = wb_vector_push(&page->sheets, &entry);
		if (error != 0) {
			sheets_free(entry);
			return error;
		}
		if (element == NULL) {
			error = sheets_queue_import_violation(page, window, entry->location, NULL);
			if (error != 0)
				return error;
			entry->import_told = 1;
		}
		*found = entry;
		return 0;
	}

	/* Keeps redirect hop rules computed above and queues any report-only @import violation. */
	if (rules_text != NULL) {
		entry->rules = strdup(rules_text);
		if (entry->rules == NULL) {
			sheets_free(entry);
			return ENOMEM;
		}
	}
	if (governed != 0U && violated && element == NULL) {
		error = sheets_queue_import_violation(page, window, entry->location, NULL);
		if (error != 0) {
			sheets_free(entry);
			return error;
		}
		entry->import_told = 1;
	}

	/* Only the page's own document reuses the view's prefetches or preloads; a redirect-stopped prefetch is retried. */
	ahead = NULL;
	taken = NULL;
	if (own_page) {
		if (entry->mode == PAGE_CORS_NONE)
			ahead = page_prefetched_find(page, entry->location);
		else
			ahead = page_prefetched_find_cors(page, entry->location, entry->mode, entry->origin.text);
		if (ahead != NULL && ahead->error == EPERM)
			ahead = NULL;
		if (ahead == NULL)
			taken = page_preload_take(page, entry->location, NET_FETCH_STYLE, entry->mode, entry->mode != PAGE_CORS_NONE ? entry->origin.text : NULL, 1);
		if (taken != NULL && !taken->pending && taken->error == EPERM) {
			wb_buffer_release(&taken->bytes);
			taken = NULL;
		}
		if (taken != NULL)
			ahead = taken;
	}
	remote = net_loader_takes(entry->location);
	blob = strncmp(entry->location, "blob:", 5U) == 0;
	with = sheets_send(entry, &send, header, sizeof(header));
	if (taken != NULL && taken->pending) {
		/* Its end parses the sheet (page_sheets_preload_end). */
		entry->waiting_on = taken;
		taken->sheet_waiter = entry;
	} else if (ahead != NULL) {
		error = sheets_take_ahead(page, entry, ahead);
		if (taken != NULL)
			wb_buffer_release(&taken->bytes);
		if (error == ENOMEM) {
			sheets_free(entry);
			return error;
		}
		if (error != 0)
			entry->failed = 1;
	} else if (blob || (page->loader != NULL && remote && vm_thread_is_borrower())) {
		/* The style thread starts no fetch, and a Blob comes from the script side, which no lent work runs: the page's thread does it after the lend (page_sheets_fetch_deferred). */
		entry->deferred = 1;
	} else if (page->loader != NULL && remote) {
		entry->client = page_client(page);
		error = sheets_request(page, entry);
		if (error != 0)
			entry->failed = 1;
	} else if (remote) {
		/* A web one of a page without a loader is read at once; its response says where it came from and whether the asking origin may have it. */
		net_response_init(&response);
		begun = wb_stats_now_us();
		net_http_set_kind(NET_FETCH_STYLE);
		error = net_http_fetch_send(page_cookies(page), entry->location, with, &response);
		net_http_set_kind(NET_FETCH_DOCUMENT);
		if (error == EPERM && entry->governed != 0U) {
			(void)sheets_judge_reached(page, entry, response.url.length != 0 ? wb_buffer_string(&response.url) : entry->location, 1);
		} else if (error == 0 && entry->governed != 0U && response.url.length != 0) {
			error = sheets_judge_reached(page, entry, wb_buffer_string(&response.url), 0);
		}
		if (error == 0 && own_page)
			page_resource_timing_sync(page, entry->initiator, entry->location, wb_buffer_string(&response.url), response.origin_changes, response.status,
			    (const char *)response.headers.data, response.headers.length, (const char *)response.content_type.data,
			    response.content_type.length, response.body.length, begun, entry->blocking);
		if (error == 0)
			sheets_origin(entry, response.url.length != 0 ? wb_buffer_string(&response.url) : entry->location,
			    response.origin_changes, response.origin_tainted, (const char *)response.headers.data, response.headers.length);
		if (error == 0 && !page_status_ok(response.status))
			error = EINVAL;
		if (error == 0)
			error = sheets_cors_check(page, entry);
		if (error == 0) {
			nosniff_refused = page_nosniff_judge(page->window, NET_FETCH_STYLE, response.url.length != 0 ? wb_buffer_string(&response.url) : entry->location,
			    wb_buffer_string(&response.content_type), response.content_type.length, (const char *)response.headers.data, response.headers.length);
			if (nosniff_refused)
				error = EINVAL;
		}
		if (error == 0 && !sheets_type_taken(page, &response.headers, &response.content_type))
			error = EINVAL;
		if (error == 0)
			error = sheets_integrity_check(page, entry, response.body.data, response.body.length);
		if (error == 0)
			error = sheets_parse(page, entry, response.body.data, response.body.length);
		net_response_release(&response);
		if (error == ENOMEM) {
			sheets_free(entry);
			return error;
		}
		if (error != 0)
			entry->failed = 1;
	} else {
		/* The bytes, then the parse; either failing marks the sheet failed. */
		wb_buffer_init(&bytes);
		wb_buffer_init(&final_url);
		begun = wb_stats_now_us();
		net_http_set_kind(NET_FETCH_STYLE);
		error = page_fetch(page_cookies(page), page_window_fetch_base(page, window), entry->location, &bytes, &final_url);
		net_http_set_kind(NET_FETCH_DOCUMENT);
		if (error == 0 && own_page)
			page_resource_timing_sync(page, entry->initiator, entry->location, wb_buffer_string(&final_url), 0, 200,
			    NULL, 0, NULL, 0, bytes.length, begun, entry->blocking);
		sheets_origin(entry, final_url.length != 0 ? wb_buffer_string(&final_url) : entry->location, 0, 0, NULL, 0);
		wb_buffer_release(&final_url);
		if (error == 0)
			error = sheets_integrity_check(page, entry, bytes.data, bytes.length);
		if (error == 0)
			error = sheets_parse(page, entry, bytes.data, bytes.length);
		wb_buffer_release(&bytes);
		if (error == ENOMEM) {
			sheets_free(entry);
			return error;
		}

		/* Any other failure is remembered. */
		if (error != 0)
			entry->failed = 1;
	}

	/* The entry goes into the table. */
	error = wb_vector_push(&page->sheets, &entry);
	if (error != 0) {
		sheets_free(entry);
		return error;
	}

	/* A Blob is read now, when nothing is lent. */
	*found = entry;
	if (entry->deferred && blob && !vm_thread_is_borrower() && page->lending == 0)
		page_sheets_fetch_deferred(page);

	/* Succeeded: the sheet is in the table. */
	return 0;
}

/*
 * Finds an external sheet by its location (with the CORS mode, origin,
 * integrity metadata, and governing policy state asked), or starts loading it
 * into a new entry: judged quietly against Content-Security-Policy first, then
 * from what the view fetched ahead when it fetched it, through the loader for
 * another http or https location, read at once otherwise.
 */
static int
sheets_external(
	struct page *page,
	const char *location,
	int mode,
	const struct bind_origin *origin,
	const char *integrity,
	int policy,
	struct bind_window *window,
	struct dom_element *element,
	const char *initiator,
	int blocking,
	struct page_sheet **found)
{
	struct wb_buffer rules;
	const char *rules_text;
	uint64_t governed;
	uint64_t owner_window;
	size_t policies;
	int refused;
	int violated;
	int admitted_by_nonce;
	int own_page;
	int error;

	/* Quiet Content-Security-Policy check before cache lookup, prefetch reuse, or any fetch. */
	governed = bind_csp_governs(window, BIND_CSP_STYLE_ELEM);
	policies = 0U;
	if (governed != 0U && window != NULL)
		policies = window->csp_count;
	refused = 0;
	violated = 0;
	admitted_by_nonce = 0;
	if (governed != 0U) {
		error = sheets_policy_check(window, element, location, NULL, 1, &refused, &violated, &admitted_by_nonce);
		if (error != 0)
			return error;
	}

	/* Builds redirect hop rules before cache lookup so entries with different redirect rules never share a slot. */
	wb_buffer_init(&rules);
	rules_text = NULL;
	if (governed != 0U && !refused) {
		if (element != NULL)
			error = bind_csp_element_rules(window, BIND_CSP_STYLE_ELEM, element, &rules);
		else
			error = bind_csp_hop_rules(window, BIND_CSP_STYLE_ELEM, &rules);
		if (error != 0) {
			wb_buffer_release(&rules);
			return error;
		}
		if (rules.length != 0U)
			rules_text = wb_buffer_string(&rules);
	}

	/* Delegates table lookup and entry creation to the shared helper. */
	owner_window = (window != NULL && !window->detached) ? window->number : 0U;
	own_page = (window == NULL || window == page->window);
	error = sheets_external_entry(page, location, mode, origin, integrity, policy, owner_window,
	    governed, policies, admitted_by_nonce, refused, violated, rules_text, own_page, window, element,
	    initiator, blocking, found);
	wb_buffer_release(&rules);
	if (error != 0)
		return error;

	/* Succeeded: the entry is in *found. */
	return 0;
}

/* Finds an external sheet of the table by its location, CORS/integrity parameters, policy partition, and hop rules. */
static struct page_sheet *
sheets_find_location(
	const struct page *page,
	const char *location,
	int mode,
	const struct bind_origin *origin,
	const char *integrity,
	uint64_t governed,
	size_t policies,
	int admitted_by_nonce,
	int initial_refused,
	const char *rules,
	int match_rules)
{
	struct page_sheet *entry;
	const char *entry_rules;
	const char *want_rules;
	size_t index;
	int differs;

	/* Each external entry of the table. */
	for (index = 0; index < page->sheets.count; index++) {
		entry = *(struct page_sheet **)wb_vector_at(&page->sheets, index);
		if (entry->location == NULL)
			continue;
		if (entry->governed != governed || entry->admitted_by_nonce != admitted_by_nonce)
			continue;
		if (governed != 0U && entry->policies != policies)
			continue;
		if (initial_refused >= 0 && entry->initial_refused != initial_refused)
			continue;
		if (match_rules && !entry->initial_refused) {
			entry_rules = entry->rules != NULL ? entry->rules : "";
			want_rules = rules != NULL ? rules : "";
			if (strcmp(entry_rules, want_rules) != 0)
				continue;
		}
		differs = strcmp(entry->location, location);
		if (differs != 0 || entry->mode != (origin != NULL ? mode : PAGE_CORS_NONE))
			continue;

		/* The same integrity metadata, or none on both. */
		if ((entry->integrity == NULL) != (integrity == NULL))
			continue;
		if (integrity != NULL && strcmp(entry->integrity, integrity) != 0)
			continue;

		/* The origin matters to a CORS one, and to one whose bytes are judged. */
		if ((entry->mode == PAGE_CORS_NONE && integrity == NULL) || bind_origin_same(&entry->origin, origin))
			return entry;
	}

	/* The location is not in the table. */
	return NULL;
}

/* Frees a cached stylesheet request judgment owned by a <link> element. */
static void
sheets_link_judge_free(
	void *ptr)
{
	struct sheets_link_judge *judge;

	/* Releases every duplicated string owned by the judgment record. */
	judge = ptr;
	if (judge == NULL)
		return;
	free(judge->location);
	free(judge->integrity);
	free(judge->nonce);
	free(judge->rules);
	free(judge);
}

/*
 * Computes the one-time request judgment (location, CORS mode/origin,
 * integrity, referrer policy, CSP decision, nonce snapshot, and hop rules)
 * for a <link> element and caches it on element->link_sheet_judge.
 */
static int
sheets_link_build_judge(
	struct page *page,
	struct dom_element *element,
	const char *location,
	struct bind_window *window,
	struct sheets_link_judge **out)
{
	struct sheets_link_judge *judge;
	const struct bind_origin *origin;
	struct wb_buffer nonce_buf;
	struct wb_buffer rules_buf;
	char *integrity;
	int error;

	/* Reuses an existing cached judgment without re-evaluating policy or reading live nonce. */
	if (element->link_sheet_judge != NULL) {
		*out = element->link_sheet_judge;
		return 0;
	}

	/* Allocates the judgment record and copies request parameters. */
	judge = calloc(1, sizeof(*judge));
	if (judge == NULL)
		return ENOMEM;
	judge->location = strdup(location);
	if (judge->location == NULL) {
		sheets_link_judge_free(judge);
		return ENOMEM;
	}
	judge->mode = sheets_link_mode(page, element, &origin);
	if (origin != NULL) {
		judge->has_origin = 1;
		judge->origin = *origin;
	}
	integrity = NULL;
	error = page_integrity_attribute(element, &integrity);
	if (error != 0) {
		sheets_link_judge_free(judge);
		return error;
	}
	judge->integrity = integrity;
	judge->referrer_policy = bind_element_referrer_policy(element);
	judge->owner_window = (window != NULL && !window->detached) ? window->number : 0U;
	judge->governed = bind_csp_governs(window, BIND_CSP_STYLE_ELEM);

	/* Evaluates style-src-elem policy and redirect hop rules once using a single nonce read. */
	if (judge->governed != 0U) {
		judge->policies = window->csp_count;
		wb_buffer_init(&nonce_buf);
		error = bind_csp_element_nonce(window, element, &nonce_buf);
		if (error == 0) {
			judge->has_nonce = 1;
			if (nonce_buf.length != 0U) {
				judge->nonce = strdup(wb_buffer_string(&nonce_buf));
				if (judge->nonce == NULL)
					error = ENOMEM;
			}
		}
		wb_buffer_release(&nonce_buf);
		if (error != 0) {
			sheets_link_judge_free(judge);
			return error;
		}
		error = sheets_policy_check_snapshot(window, element, judge->location, NULL, 1,
		    judge->policies, 1, judge->nonce, &judge->initial_refused, &judge->violated,
		    &judge->admitted_by_nonce);
		if (error != 0) {
			sheets_link_judge_free(judge);
			return error;
		}
		if (!judge->initial_refused) {
			wb_buffer_init(&rules_buf);
			error = bind_csp_element_rules_nonce(window, BIND_CSP_STYLE_ELEM, 1, judge->nonce, &rules_buf);
			if (error == 0 && rules_buf.length != 0U) {
				judge->rules = strdup(wb_buffer_string(&rules_buf));
				if (judge->rules == NULL)
					error = ENOMEM;
			}
			wb_buffer_release(&rules_buf);
			if (error != 0) {
				sheets_link_judge_free(judge);
				return error;
			}
		}
	}

	/* Attaches the immutable judgment to the element until detach or request-attribute change. */
	element->link_sheet_judge = judge;
	element->link_sheet_judge_free = sheets_link_judge_free;
	*out = judge;

	/* Succeeded: the link's request decision is cached on element. */
	return 0;
}

/*
 * Finds or starts the sheet of the location a <link> names, in the CORS mode
 * and with the integrity metadata the link asks for.  Returns 0, or the
 * error of sheets_external.
 */
static int
sheets_link_external(
	struct page *page,
	struct dom_element *element,
	const char *location,
	struct bind_window *window,
	int blocking,
	struct page_sheet **found)
{
	struct sheets_link_judge *judge;
	const struct bind_origin *origin;
	char *integrity;
	int mode;
	int own_page;
	int error;

	/* Policy-governed links judge once and reuse the cached element decision thereafter. */
	judge = element->link_sheet_judge;
	if (judge == NULL && bind_csp_governs(window, BIND_CSP_STYLE_ELEM) != 0U) {
		error = sheets_link_build_judge(page, element, location, window, &judge);
		if (error != 0)
			return error;
	}
	if (judge != NULL) {
		origin = judge->has_origin ? &judge->origin : NULL;
		own_page = (element->node.document == page->document);
		error = sheets_external_entry(page, judge->location, judge->mode, origin, judge->integrity,
		    judge->referrer_policy, judge->owner_window, judge->governed, judge->policies,
		    judge->admitted_by_nonce, judge->initial_refused, judge->violated, judge->rules,
		    own_page, window, element, "link", blocking, found);
		if (error != 0)
			return error;

		/* Succeeded: reused the link's cached request judgment. */
		return 0;
	}

	/* Ungoverned link without a pre-meta snapshot: fast path with no extra allocation. */
	mode = sheets_link_mode(page, element, &origin);
	error = page_integrity_attribute(element, &integrity);
	if (error != 0)
		return error;
	error = sheets_external(page, location, mode, origin, integrity, bind_element_referrer_policy(element), window, element, "link", blocking, found);
	free(integrity);
	return error;
}

/* Finds an already-created external entry for a <link> element using its cached request judgment. */
static int
sheets_link_find(
	struct page *page,
	struct dom_element *element,
	const char *location,
	struct bind_window *window,
	struct page_sheet **found)
{
	struct sheets_link_judge *judge;
	const struct bind_origin *origin;
	char *integrity;
	int mode;
	int error;

	/* Uses the element's cached request judgment (computing once if governed and not yet cached). */
	*found = NULL;
	judge = element->link_sheet_judge;
	if (judge == NULL && bind_csp_governs(window, BIND_CSP_STYLE_ELEM) != 0U) {
		error = sheets_link_build_judge(page, element, location, window, &judge);
		if (error != 0)
			return error;
	}
	if (judge != NULL) {
		origin = judge->has_origin ? &judge->origin : NULL;
		*found = sheets_find_location(page, judge->location, judge->mode, origin, judge->integrity,
		    judge->governed, judge->policies, judge->admitted_by_nonce, judge->initial_refused, judge->rules, 1);
		return 0;
	}

	/* Ungoverned link without a pre-meta snapshot: direct table lookup without policy checks. */
	mode = sheets_link_mode(page, element, &origin);
	error = page_integrity_attribute(element, &integrity);
	if (error != 0)
		return error;
	*found = sheets_find_location(page, location, mode, origin, integrity, 0U, 0U, 0, 0, NULL, 1);
	free(integrity);

	/* Succeeded: *found is the matching entry or NULL. */
	return 0;
}

/*
 * Fails a sheet whose text does not match the integrity metadata its link
 * asked for; where it came from must be kept (sheets_origin) before.  A
 * response that may not be read cannot be judged.  Returns 0 or EACCES.
 */
static int
sheets_integrity_check(
	struct page *page,
	const struct page_sheet *entry,
	const unsigned char *bytes,
	size_t length)
{
	int readable;

	/* No metadata, nothing to judge. */
	if (entry->integrity == NULL)
		return 0;

	/* A CORS one passed its check, a local one (a file, data: or blob:) is the page's to read, and else it has to be of the asking origin. */
	readable = entry->mode != PAGE_CORS_NONE || !net_loader_takes(entry->location);
	if (!readable && entry->final_url != NULL)
		readable = bind_origin_owns_response(&entry->origin, entry->final_url, entry->origin_changes);

	/* The bytes as they came, a byte order mark included. */
	return page_integrity_judge(page->window, entry->integrity, readable, entry->location, bytes, length);
}

/*
 * Parses an external sheet's bytes (UTF-8, a byte order mark dropped),
 * with its URLs resolved against where it came from.
 */
static int
sheets_parse(
	struct page *page,
	struct page_sheet *entry,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_units units;
	int quirks;
	int error;

	/* Drops a UTF-8 byte order mark. */
	if (length >= 3 && bytes[0] == 0xefU && bytes[1] == 0xbbU && bytes[2] == 0xbfU) {
		bytes += 3;
		length -= 3;
	}

	/* Keeps the text as it came, for the CSSOM of a link's sheet. */
	free(entry->bytes);
	entry->bytes = malloc(length != 0 ? length : 1U);
	if (entry->bytes == NULL) {
		entry->bytes_length = 0;
		return ENOMEM;
	}
	if (length != 0)
		memcpy(entry->bytes, bytes, length);
	entry->bytes_length = length;

	/* The parsed sheet of another location with the same text, when there is one. */
	if (sheets_share(page, entry, entry->bytes, length))
		return 0;

	/* Decodes the text. */
	wb_units_init(&units);
	error = wb_utf8_to_units(bytes, length, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Parses it, as the document's mode reads values. */
	quirks = sheets_quirks(page);
	error = css_sheet_create_quirks(&entry->sheet, page->heap, units.data, units.length, quirks);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the sheet is parsed. */
	return sheets_resolve_sheet(page, entry);
}

/*
 * Makes the URLs of a parsed sheet independent of where it came from.
 */
static int
sheets_resolve_sheet(
	struct page *page,
	struct page_sheet *entry)
{
	struct sheets_resolving resolving;
	int error;

	/* Its URLs no longer depend on where it came from. */
	resolving.page = page;
	resolving.location = sheets_base_url(entry);
	resolving.fragment = 0;
	error = sheets_resolve_urls(&resolving, entry->sheet);
	if (error != 0) {
		/* A partly resolved sheet must not be published after an asynchronous failure. */
		css_sheet_destroy(entry->sheet);
		entry->sheet = NULL;
		return error;
	}
	entry->path_resolved = !resolving.fragment;

	/* Succeeded: the sheet is parsed. */
	return 0;
}

/*
 * Lends an external sheet the parsed sheet of another external entry of the
 * page whose text (bytes, as kept) is the same and whose URLs resolved alike
 * against its location, rather than parsing the same text again.  Returns 1
 * when it lent one, 0 when the sheet is to be parsed (its text's hash kept).
 */
static int
sheets_share(
	struct page *page,
	struct page_sheet *entry,
	const unsigned char *bytes,
	size_t length)
{
	const struct page_sheet *candidate;
	const struct page_sheet *owner;
	size_t index;

	/* The hash the text is found by, kept for the entries after it. */
	entry->hash = wb_hash_bytes(bytes, length);

	/* An external entry parsed from the same text, at a location its URLs resolve alike against. */
	for (index = 0; index < page->sheets.count; index++) {
		candidate = *(struct page_sheet **)wb_vector_at(&page->sheets, index);
		if (candidate == entry || candidate->location == NULL || candidate->sheet == NULL || candidate->failed)
			continue;
		if (candidate->hash != entry->hash || candidate->bytes_length != length || candidate->bytes == NULL)
			continue;
		if (!sheets_same_base(candidate, sheets_base_url(entry)))
			continue;
		if (length != 0 && memcmp(candidate->bytes, bytes, length) != 0)
			continue;

		/* The parsed sheet is the one it was lent from. */
		owner = candidate->same != NULL ? candidate->same : candidate;
		entry->sheet = owner->sheet;
		entry->same = owner;
		entry->path_resolved = owner->path_resolved;
		return 1;
	}

	/* None: the text is parsed. */
	return 0;
}

/*
 * Tells whether a parsed sheet's URLs, resolved against candidate's base URL,
 * would resolve the same against location: the same one, or, for an
 * http, https or file one whose URLs had no fragment alone, one that differs
 * only in its query and fragment.
 */
static int
sheets_same_base(
	const struct page_sheet *candidate,
	const char *location)
{
	const char *base;
	size_t length;

	/* The same location. */
	base = sheets_base_url(candidate);
	if (strcmp(base, location) == 0)
		return 1;

	/* A location with a path its URLs resolve against, up to its query. */
	if (!candidate->path_resolved)
		return 0;
	if (strncmp(location, "http:", 5) != 0 && strncmp(location, "https:", 6) != 0 && strncmp(location, "file:", 5) != 0)
		return 0;
	length = strcspn(location, "?#");
	if (strcspn(base, "?#") != length)
		return 0;
	return memcmp(base, location, length) == 0;
}

/*
 * Resolves a URL a var() value ends with against the base of the declaration
 * that used var(), as an atom (EINVAL: as written).  A local file's path is
 * made its file: URL, which a registered custom property's value is read back
 * as (its tokens are written out as they are).
 */
int
page_style_base_url(
	void *context,
	const struct vm_string *base,
	const struct vm_string *url,
	struct vm_string **resolved)
{
	struct sheets_resolving resolving;
	struct wb_buffer location;
	int error;

	/* The base as the location of a sheet, which its URLs are resolved against. */
	wb_buffer_init(&location);
	error = vm_string_to_utf8(base, &location);
	if (error == 0) {
		resolving.page = context;
		resolving.location = wb_buffer_string(&location);
		resolving.fragment = 0;
		error = sheets_resolve_url(&resolving, url, resolved);
	}
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/* Succeeded: a path is written as its file: URL. */
	return sheets_file_url(context, resolved);
}

/* Resolves a URL of an element's style attribute against the base URL of the epoch it was set in, as an atom (EINVAL: as written). */
int
page_style_url(
	void *context,
	const struct dom_element *element,
	const struct vm_string *url,
	struct vm_string **resolved)
{
	struct sheets_resolving resolving;
	struct page *page;
	const char *base;

	/* The base of the element's epoch, when it is known. */
	page = context;
	base = page_base_of(page, element);
	if (base == NULL)
		return EINVAL;

	/* As a sheet's URL is resolved. */
	resolving.page = page;
	resolving.location = base;
	resolving.fragment = 0;
	return sheets_resolve_url(&resolving, url, resolved);
}

/* Resolves the URLs of a sheet a script made for an element against the base URL of the element's epoch (the sheet is as written when no base is known). */
int
page_sheets_resolve_for_element(
	struct page *page,
	const struct dom_element *element,
	struct css_sheet *sheet)
{
	struct sheets_resolving resolving;
	const char *base;

	base = page_base_of(page, element);
	if (base == NULL)
		return 0;
	resolving.page = page;
	resolving.location = base;
	resolving.fragment = 0;
	return sheets_resolve_urls(&resolving, sheet);
}

/* Resolves a URL of an external sheet against the sheet's base URL, as an atom. */
static int
sheets_resolve_url(
	void *context,
	const struct vm_string *url,
	struct vm_string **resolved)
{
	struct sheets_resolving *resolving;
	struct wb_buffer text;
	struct wb_buffer location;
	struct wb_units units;
	size_t lead;
	int error;

	/* A -webkit-cross-fade() names two URLs, each resolved here in its turn. */
	resolving = context;
	if (url->length > 0 && vm_string_at(url, 0) == 0)
		return bind_resolve_cross_fade(resolving->page->heap, url, sheets_resolve_url, context, resolved);

	/* The URL's text against the sheet's location. */
	wb_buffer_init(&text);
	wb_buffer_init(&location);
	wb_units_init(&units);
	error = vm_string_to_utf8(url, &text);

	/* A URL that names nothing stays as written, for its user to skip. */
	if (error == 0 && page_url_blank(wb_buffer_string(&text)))
		error = EINVAL;

	/* A fragment alone stays as written, for the reference to name an element of the document (a file location would lose it); an empty URL keeps the location's query. */
	if (error == 0) {
		lead = 0;
		while (lead < text.length && (unsigned char)text.data[lead] <= 0x20U)
			lead++;
		if (lead < text.length && text.data[lead] == '#')
			error = EINVAL;
		else if (lead == text.length)
			resolving->fragment = 1;
	}
	/* A local file's path, or a URL: a file: URL with a query or a fragment stays whole, for a reference to keep the name of its element. */
	if (error == 0 && strpbrk(wb_buffer_string(&text), "?#") != NULL)
		error = page_resolve_document(resolving->location, wb_buffer_string(&text), &location);
	else if (error == 0)
		error = page_resolve_location(resolving->location, wb_buffer_string(&text), &location);

	/* The resolved location as an atom. */
	if (error == 0)
		error = wb_utf8_to_units((const unsigned char *)location.data, location.length, &units);
	*resolved = NULL;
	if (error == 0) {
		*resolved = vm_atom_from_units(resolving->page->heap, units.data, units.length);
		if (*resolved == NULL)
			error = ENOMEM;
	}

	/* The buffers are no longer needed. */
	wb_buffer_release(&text);
	wb_buffer_release(&location);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the URL is absolute. */
	return 0;
}

/*
 * Resolves a sheet's URLs against the location resolving names, which the
 * sheet's var() and custom declarations keep, as an atom, for the URLs
 * their values end with.
 */
static int
sheets_resolve_urls(
	struct sheets_resolving *resolving,
	struct css_sheet *sheet)
{
	struct wb_units units;
	struct vm_string *base;
	int error;

	/* The location as an atom; one that does not decode leaves those URLs to the element's base. */
	base = NULL;
	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)resolving->location, strlen(resolving->location), &units);
	if (error == 0) {
		base = vm_atom_from_units(resolving->page->heap, units.data, units.length);
		if (base == NULL)
			error = ENOMEM;
	}
	wb_units_release(&units);
	if (error == ENOMEM)
		return error;

	/* The sheet's own URLs. */
	return css_sheet_resolve_urls(sheet, base, sheets_resolve_url, resolving);
}

/* Makes a resolved URL that is a local file's path its file: URL (an atom); one that is not stays. */
static int
sheets_file_url(
	struct page *page,
	struct vm_string **url)
{
	struct wb_buffer text;
	struct wb_buffer location;
	struct wb_units units;
	int absolute;
	int error;

	/* Only an absolute path, not a cross-fade's parts. */
	if ((*url)->length == 0 || vm_string_at(*url, 0) == 0)
		return 0;
	wb_buffer_init(&text);
	wb_buffer_init(&location);
	wb_units_init(&units);
	error = vm_string_to_utf8(*url, &text);
	absolute = error == 0 && wb_os_path_is_absolute(wb_buffer_string(&text));
	if (absolute)
		error = net_url_from_file_path(wb_buffer_string(&text), &location);
	if (absolute && error == 0)
		error = wb_utf8_to_units((const unsigned char *)location.data, location.length, &units);
	if (absolute && error == 0) {
		*url = vm_atom_from_units(page->heap, units.data, units.length);
		if (*url == NULL)
			error = ENOMEM;
	}
	wb_units_release(&units);
	wb_buffer_release(&location);
	wb_buffer_release(&text);
	return error == ENOMEM ? error : 0;
}

/*
 * Sends a sheet's request through the page's loader: a CORS sheet's Origin
 * and credentials, and the referrer, which is the document of the window
 * that first named it (the page's when it is not a frame's).
 */
static int
sheets_request(
	struct page *page,
	struct page_sheet *entry)
{
	struct bind_window *window;
	struct net_send send;
	struct wb_buffer text;
	char header[BIND_ORIGIN_TEXT_MAX + 16];
	int error;

	/* Populates CORS options and CSP redirect hop rules when present. */
	memset(&send, 0, sizeof(send));
	sheets_send(entry, &send, header, sizeof(header));

	/* Resolves the originating document's window by number for referrer and cookies. */
	window = sheets_window_by_number(page, entry->owner_window);
	wb_buffer_init(&text);
	error = page_referrer_send(page, window, &text, &send);
	if (entry->referrer_policy != 0)
		send.referrer_policy = entry->referrer_policy;
	if (error == 0)
		error = net_loader_client_send(entry->client, entry->location, NET_FETCH_STYLE, &send, sheets_arrived, entry, &entry->request);
	wb_buffer_release(&text);
	return error;
}

/*
 * Reads and parses the sheet an object URL (blob:...) names, for the window
 * that first named it (the page's when it is not a frame's), on the page's
 * thread with nothing lent.  In a standards-mode HTML document a type the
 * Blob has is CSS.  Returns 0, ENOENT for a URL that names no Blob the window
 * may read, EINVAL for another type, or the parse's error.
 */
static int
sheets_read_blob(
	struct page *page,
	struct page_sheet *entry)
{
	struct bind_window *window;
	struct wb_buffer bytes;
	struct wb_buffer final_url;
	struct wb_buffer mime;
	int status;
	int error;

	/* Resolves the live window whose object URLs are read. */
	window = sheets_governing_window(page, entry);
	if (window == NULL)
		return ENOENT;

	/* The Blob's bytes and its type; the sheet is of the URL itself. */
	wb_buffer_init(&bytes);
	wb_buffer_init(&final_url);
	wb_buffer_init(&mime);
	error = page_script_fetch_blob(page, window, entry->location, &bytes, &final_url, &mime, &status);
	sheets_origin(entry, entry->location, 0, 0, NULL, 0);
	if (error == 0 && !sheets_type_taken(page, NULL, &mime))
		error = EINVAL;
	if (error == 0)
		error = sheets_integrity_check(page, entry, bytes.data, bytes.length);
	if (error == 0)
		error = sheets_parse(page, entry, bytes.data, bytes.length);
	wb_buffer_release(&mime);
	wb_buffer_release(&final_url);
	wb_buffer_release(&bytes);

	/* Reports 0, or why there is no sheet. */
	return error;
}

/*
 * The loader's callback for a sheet: its body parsed when it came (a
 * failure, or a status other than 2xx, marks the sheet failed), and the
 * page told to style itself again.
 */
static void
sheets_arrived(
	void *context,
	struct net_request *request)
{
	const struct net_response *response;
	const char *stopped;
	struct page_sheet *entry;
	int refused;
	int error;

	/* The sheet, which waits no longer. */
	entry = context;
	entry->request = NULL;

	/* A response with the sheet's text, parsed. */
	error = net_request_error(request);
	response = net_request_response(request);

	/* Checks Content-Security-Policy on redirect stops (EPERM) or redirected final URLs before recording origin. */
	if (error == EPERM && entry->governed != 0U) {
		stopped = net_request_stopped(request);
		if (stopped == NULL || stopped[0] == '\0')
			stopped = response->url.length != 0 ? wb_buffer_string(&response->url) : entry->location;
		(void)sheets_judge_reached(entry->page, entry, stopped, 1);
		entry->failed = 1;
	} else {
		if (error == 0 && entry->governed != 0U && response->url.length != 0)
			error = sheets_judge_reached(entry->page, entry, wb_buffer_string(&response->url), 0);

		/* The page's own document sees the fetch in its resource timeline (a frame's sheet is its frame's). */
		if (error != EPERM && (entry->top || entry->preload))
			page_resource_timing_request(entry->page, entry->initiator, entry->location, 0, request, entry->blocking);

		/* Where it came from is kept before its rules can be seen (left NULL when refused by policy). */
		if (error != EPERM) {
			sheets_origin(entry, response->url.length != 0 ? wb_buffer_string(&response->url) : entry->location,
			    response->origin_changes, response->origin_tainted, (const char *)response->headers.data, response->headers.length);
		}
		if (error == 0 && !page_status_ok(response->status))
			error = EINVAL;
		if (error == 0)
			error = sheets_cors_check(entry->page, entry);

		/* A response that forbids sniffing its type is a style sheet only as CSS. */
		if (error == 0) {
			refused = page_nosniff_judge(entry->page->window, NET_FETCH_STYLE, response->url.length != 0 ? wb_buffer_string(&response->url) : entry->location,
			    wb_buffer_string(&response->content_type), response->content_type.length, (const char *)response->headers.data, response->headers.length);
			if (refused)
				error = EINVAL;
		}

		/* In a standards-mode HTML document a type it has is CSS; one that forbids sniffing was judged above. */
		if (error == 0 && !sheets_type_taken(entry->page, &response->headers, &response->content_type))
			error = EINVAL;
		if (error == 0)
			error = sheets_integrity_check(entry->page, entry, response->body.data, response->body.length);
		if (error == 0)
			error = sheets_parse(entry->page, entry, response->body.data, response->body.length);
		if (error != 0)
			entry->failed = 1;

		/* The sheets it imports start on their way now, not at the next styling. */
		if (error == 0)
			sheets_fetch_imports(entry->page, entry, NULL, sheets_governing_window(entry->page, entry));
	}

	/* The page is styled and laid out again with it; a sheet a frame uses lays out the frames again. */
	if (entry->frame) {
		entry->page->frame_sheets_generation++;
		(void)sheets_collect_frame_links(entry->page);
	}
	if (entry->top || entry->preload)
		entry->page->sheets_generation++;
}

/*
 * Ends a sheet's wait for the page's preload of it: parsed with the checks
 * of one that arrived when it came (its bytes are given up then), fetched by
 * the sheet itself when it ended badly (or was let go).  The page is styled
 * again with it.
 */
void
page_sheets_preload_end(
	struct page_sheet *entry,
	struct page_prefetched *ahead)
{
	struct page *page;
	int error;

	/* The sheet waits no longer. */
	page = entry->page;
	entry->waiting_on = NULL;

	/* One that ended badly: the sheet's own fetch (one that cannot start failed). */
	if (ahead->error != 0 || !page_status_ok(ahead->status)) {
		error = EINVAL;
		if (page->loader != NULL) {
			entry->client = page_client(page);
			error = sheets_request(page, entry);
		}
		if (error == 0)
			return;
	} else {
		/* One that came: parsed, then given up; the sheets it imports start on their way. */
		error = sheets_take_ahead(page, entry, ahead);
		wb_buffer_release(&ahead->bytes);
		if (error == 0)
			sheets_fetch_imports(page, entry, NULL, sheets_governing_window(page, entry));
	}
	if (error != 0)
		entry->failed = 1;

	/* The page is styled again with it. */
	if (entry->frame) {
		page->frame_sheets_generation++;
		(void)sheets_collect_frame_links(page);
	}
	if (entry->top || entry->preload)
		page->sheets_generation++;
}

/*
 * Parses a sheet the view fetched ahead, with the checks of one that
 * arrived (sheets_arrived): the fetch succeeded with a 2xx status, a CORS
 * one's response lets the asking origin read it, and in a standards-mode
 * HTML document a Content-Type it has is CSS (a response that forbids sniffing
 * has to be CSS in any document).  Returns EINVAL (EACCES for
 * CORS, EPERM for CSP) for a sheet that fails them, or the parse's error.
 */
static int
sheets_take_ahead(
	struct page *page,
	struct page_sheet *entry,
	const struct page_prefetched *ahead)
{
	int refused;
	int error;

	/* How the fetch ended, and Content-Security-Policy on any redirected final URL. */
	error = ahead->error;
	if (error == 0 && entry->governed != 0U && ahead->final_url != NULL) {
		error = sheets_judge_reached(page, entry, ahead->final_url, 0);
		if (error != 0)
			return error;
	}

	/* Where it came from, and its response's headers. */
	sheets_origin(entry, ahead->final_url != NULL ? ahead->final_url : entry->location,
	    ahead->origin_changes, ahead->origin_tainted, (const char *)ahead->headers.data, ahead->headers.length);
	if (error == 0 && !page_status_ok(ahead->status))
		error = EINVAL;
	if (error == 0)
		error = sheets_cors_check(page, entry);

	/* A response that forbids sniffing its type is a style sheet only as CSS. */
	if (error == 0) {
		refused = page_nosniff_judge(page->window, NET_FETCH_STYLE, ahead->final_url != NULL ? ahead->final_url : entry->location,
		    wb_buffer_string(&ahead->mime), ahead->mime.length, (const char *)ahead->headers.data, ahead->headers.length);
		if (refused)
			error = EINVAL;
	}

	/* In a standards-mode HTML document a type it has is CSS; one that forbids sniffing was judged above. */
	if (error == 0 && !sheets_type_taken(page, &ahead->headers, &ahead->mime))
		error = EINVAL;
	if (error == 0)
		error = sheets_integrity_check(page, entry, ahead->bytes.data, ahead->bytes.length);
	if (error != 0)
		return error;

	/* The sheet: the first part of its parse was made when it arrived, unless this is its second use. */
	if (ahead->sheet_job != NULL && !ahead->sheet_job->taken)
		return sheets_parse_prepared(page, entry, ahead->sheet_job);
	error = sheets_parse(page, entry, ahead->bytes.data, ahead->bytes.length);
	return error;
}

/*
 * Parses a sheet whose first part the parse thread made (or makes now, when
 * it did not begin): the rest is made here, on the page's thread.
 */
static int
sheets_parse_prepared(
	struct page *page,
	struct page_sheet *entry,
	struct page_sheet_job *job)
{
	int quirks;
	int error;

	/* The first part, waited for. */
	wb_job_wait(&job->job);
	job->taken = 1;

	/* Keeps the text as it came, for the CSSOM of a link's sheet (the job's copy, which is no longer its own). */
	free(entry->bytes);
	entry->bytes = job->bytes;
	entry->bytes_length = job->length;
	job->bytes = NULL;
	job->length = 0;

	/* The parsed sheet of another location with the same text, when there is one; the first part is not needed then. */
	error = job->error;
	if (error == 0 && sheets_share(page, entry, entry->bytes, entry->bytes_length)) {
		css_prepared_destroy(job->prepared);
		job->prepared = NULL;
		wb_units_release(&job->units);
		return 0;
	}

	/* The rest of it, whatever the first part's result was, as the document's mode reads values. */
	if (error == 0) {
		quirks = sheets_quirks(page);
		error = css_sheet_finish(job->prepared, page->heap, quirks, &entry->sheet);
		job->prepared = NULL;
	}
	wb_units_release(&job->units);
	if (error != 0)
		return error;

	/* Succeeded: the sheet is parsed. */
	return sheets_resolve_sheet(page, entry);
}

/* Whether a sheet's job was dropped meanwhile (so the parse may stop). */
static int
sheets_job_stop(
	void *context)
{
	return wb_job_dropped(context);
}

/*
 * The work of a sheet's job: the text decoded, and the first part of the
 * parse made, on the parse thread.
 */
static void
sheets_job_work(
	struct wb_job *job)
{
	struct page_sheet_job *sheet;

	sheet = (struct page_sheet_job *)job;
	wb_units_init(&sheet->units);
	sheet->error = wb_utf8_to_units(sheet->bytes, sheet->length, &sheet->units);
	if (sheet->error == 0 && wb_job_dropped(job))
		sheet->error = ECANCELED;
	if (sheet->error == 0)
		sheet->error = css_sheet_prepare(sheet->units.data, sheet->units.length, sheets_job_stop, job, &sheet->prepared);
}

/* Frees a sheet's job: its text, the decoded units and the prepared sheet. */
static void
sheets_job_free(
	struct wb_job *job)
{
	struct page_sheet_job *sheet;

	sheet = (struct page_sheet_job *)job;
	free(sheet->bytes);
	wb_units_release(&sheet->units);
	css_prepared_destroy(sheet->prepared);
	free(sheet);
}

/*
 * Begins the parse of a sheet that arrived on the parse thread, with a copy
 * of its text; mime is its response's Content-Type (empty for none).  A small
 * sheet, one whose Content-Type is not CSS, or one the thread cannot take, begins nothing
 * (*job is NULL; the sheet is parsed on the page's thread when it is used).
 * Returns 0, or ENOMEM only for what the page can do without.
 */
int
page_sheet_job_start(
	const struct wb_buffer *mime,
	const unsigned char *bytes,
	size_t length,
	struct page_sheet_job **job)
{
	struct page_sheet_job *made;

	*job = NULL;

	/* A response whose Content-Type is not CSS is not one a sheet is likely to use. */
	if (mime->length != 0 && !sheets_css_mime(mime))
		return 0;

	/* Drops a UTF-8 byte order mark. */
	if (length >= 3 && bytes[0] == 0xefU && bytes[1] == 0xbbU && bytes[2] == 0xbfU) {
		bytes += 3;
		length -= 3;
	}
	if (length < SHEETS_PREPARE_MIN)
		return 0;

	/* The job, with its own copy of the text. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->bytes = malloc(length);
	if (made->bytes == NULL) {
		free(made);
		return ENOMEM;
	}
	memcpy(made->bytes, bytes, length);
	made->length = length;
	made->job.work = sheets_job_work;
	made->job.free = sheets_job_free;

	/* Queued; one the thread cannot take is not kept. */
	if (wb_job_queue(&made->job) != 0) {
		sheets_job_free(&made->job);
		return 0;
	}
	*job = made;
	return 0;
}

/* Lets a sheet's job go (NULL is none). */
void
page_sheet_job_drop(
	struct page_sheet_job *job)
{
	if (job != NULL)
		wb_job_drop(&job->job);
}

/* Tells whether a byte is an HTTP token code point (Fetch / RFC 9110). */
static int
sheets_http_token_byte(
	unsigned char byte)
{
	if ((byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z'))
		return 1;
	switch (byte) {
	case '!': case '#': case '$': case '%': case '&': case '\'':
	case '*': case '+': case '-': case '.': case '^': case '_':
	case '`': case '|': case '~':
		return 1;
	default:
		return 0;
	}
}

/* Tells whether a byte is HTTP whitespace. */
static int
sheets_http_space(
	unsigned char byte)
{
	return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n';
}

/* Compares a byte slice case-insensitively with a lowercase ASCII string. */
static int
sheets_ascii_equal_lower(
	const unsigned char *bytes,
	size_t length,
	const char *lower)
{
	size_t index;
	unsigned char byte;

	for (index = 0; index < length; index++) {
		if (lower[index] == '\0')
			return 0;
		byte = bytes[index];
		if (byte >= 'A' && byte <= 'Z')
			byte = (unsigned char)(byte + ('a' - 'A'));
		if (byte != (unsigned char)lower[index])
			return 0;
	}
	return lower[length] == '\0';
}

/* Parses one candidate MIME type value; returns 1 if valid and not wildcard, setting *is_css. */
static int
sheets_mime_parse_one(
	const unsigned char *bytes,
	size_t start,
	size_t end,
	int *is_css)
{
	size_t slash;
	size_t sub_end;
	size_t index;

	while (start < end && sheets_http_space(bytes[start]))
		start++;
	while (end > start && sheets_http_space(bytes[end - 1]))
		end--;
	if (start == end)
		return 0;

	/* Type before '/'. */
	slash = start;
	while (slash < end && bytes[slash] != '/') {
		if (!sheets_http_token_byte(bytes[slash]))
			return 0;
		slash++;
	}
	if (slash == start || slash >= end)
		return 0;

	/* Subtype after '/', up to ';' or end, without trailing HTTP whitespace. */
	sub_end = slash + 1;
	while (sub_end < end && bytes[sub_end] != ';')
		sub_end++;
	while (sub_end > slash + 1 && sheets_http_space(bytes[sub_end - 1]))
		sub_end--;
	if (sub_end == slash + 1)
		return 0;
	for (index = slash + 1; index < sub_end; index++) {
		if (!sheets_http_token_byte(bytes[index]))
			return 0;
	}

	/* Ignore the wildcard essence. */
	if (slash - start == 1 && bytes[start] == '*' &&
	    sub_end - (slash + 1) == 1 && bytes[slash + 1] == '*')
		return 0;

	*is_css = sheets_ascii_equal_lower(bytes + start, slash - start, "text") &&
	    sheets_ascii_equal_lower(bytes + slash + 1, sub_end - (slash + 1), "css");
	return 1;
}

/* Scans one Content-Type header value, splitting on commas outside double quotes. */
static void
sheets_mime_scan_value(
	const unsigned char *bytes,
	size_t length,
	int *has_mime,
	int *last_is_css)
{
	size_t start;
	size_t index;
	int quoted;
	int escaped;
	int is_css;

	start = 0;
	quoted = 0;
	escaped = 0;
	for (index = 0; index <= length; index++) {
		if (index < length) {
			if (escaped) {
				escaped = 0;
				continue;
			}
			if (quoted && bytes[index] == '\\') {
				escaped = 1;
				continue;
			}
			if (bytes[index] == '"') {
				quoted = !quoted;
				continue;
			}
			if (quoted || bytes[index] != ',')
				continue;
		}
		if (sheets_mime_parse_one(bytes, start, index, &is_css)) {
			*has_mime = 1;
			*last_is_css = is_css;
		}
		start = index + 1;
	}
}

/*
 * Tells whether the type of a response (its headers, NULL for none, and its
 * Content-Type) lets it be a style sheet of the page: in a standards-mode
 * HTML document a type it has is CSS.  A response that forbids sniffing is
 * judged by page_nosniff_judge instead.
 */
static int
sheets_type_taken(
	const struct page *page,
	const struct wb_buffer *headers,
	const struct wb_buffer *content_type)
{
	int nosniff;

	/* Any type will do elsewhere, and so does none. */
	if (page->document->content != DOM_CONTENT_HTML || page->document->quirks == DOM_QUIRKS || content_type->length == 0)
		return 1;

	/* No headers: the type alone. */
	if (headers == NULL)
		return sheets_css_mime(content_type);
	nosniff = page_policy_nosniff((const char *)headers->data, headers->length);
	if (nosniff)
		return 1;
	return sheets_css_mime_headers((const char *)headers->data, headers->length, content_type);
}

/* Checks the extracted MIME essence of an HTTP stylesheet Content-Type value. */
static int
sheets_css_mime(
	const struct wb_buffer *content_type)
{
	int has_mime;
	int last_is_css;

	has_mime = 0;
	last_is_css = 0;
	sheets_mime_scan_value(content_type->data, content_type->length, &has_mime, &last_is_css);
	return has_mime && last_is_css;
}

/* Extracts the MIME type across all Content-Type header lines (Fetch extract a MIME type). */
static int
sheets_css_mime_headers(
	const char *headers,
	size_t headers_length,
	const struct wb_buffer *content_type)
{
	const unsigned char *bytes;
	size_t line_start;
	size_t line_end;
	size_t colon;
	int seen_header;
	int has_mime;
	int last_is_css;

	if (headers == NULL || headers_length == 0)
		return sheets_css_mime(content_type);
	bytes = (const unsigned char *)headers;
	seen_header = 0;
	has_mime = 0;
	last_is_css = 0;
	line_start = 0;
	while (line_start < headers_length) {
		line_end = line_start;
		while (line_end < headers_length && bytes[line_end] != '\n')
			line_end++;
		colon = line_start;
		while (colon < line_end && bytes[colon] != ':')
			colon++;
		if (colon < line_end &&
		    sheets_ascii_equal_lower(bytes + line_start, colon - line_start, "content-type")) {
			seen_header = 1;
			sheets_mime_scan_value(bytes + colon + 1, line_end - (colon + 1), &has_mime, &last_is_css);
		}
		line_start = line_end < headers_length ? line_end + 1 : headers_length;
	}
	if (!seen_header)
		return sheets_css_mime(content_type);
	return has_mime && last_is_css;
}

/*
 * Starts fetching the sheets a sheet that arrived imports, so that a chain of
 * imports arrives in one wait; a failure only leaves an import for the next styling to try.
 */
static void
sheets_fetch_imports(
	struct page *page,
	struct page_sheet *entry,
	struct dom_element *owner,
	struct bind_window *window)
{
	struct page_sheet *imported;
	struct wb_buffer held;
	const char *base;
	size_t count;
	size_t index;
	int error;

	/* Never starts imports when a governed or window-owned entry's window is unknown or detached. */
	if ((entry->governed != 0U || entry->owner_window != 0U || page->window != NULL) &&
	    (window == NULL || window->detached))
		return;

	/* Resolves the base URL for relative @import URLs. */
	count = css_sheet_import_count(entry->sheet);
	base = sheets_base_url(entry);
	wb_buffer_init(&held);
	if (base == NULL && count > 0) {
		error = page_document_base(page, &base);
		if (error == 0 && base != NULL) {
			error = wb_buffer_append_string(&held, base);
			base = wb_buffer_string(&held);
		}
		if (error != 0) {
			wb_buffer_release(&held);
			return;
		}
	}

	/* Each import's location, remembered or judged and fetched when it is new. */
	for (index = 0; index < count; index++) {
		imported = NULL;
		error = sheets_import_resolve(page, entry, owner, entry->sheet, index, base, window, entry->blocking, &imported);
		if (error == EINVAL)
			continue;
		if (error != 0)
			break;
		if (entry->top)
			imported->top = 1;
		if (entry->frame)
			imported->frame = 1;
	}
	wb_buffer_release(&held);
}

/*
 * Frees the text entries nothing uses: the page's own the last styling did
 * not use, and a frame's no engine holds (external ones are kept).
 */
static void
sheets_drop_unused(
	struct page *page)
{
	struct page_sheet **entries;
	size_t index;
	size_t kept;
	int used;

	/* Keeps the used entries and the external ones, in order. */
	entries = page->sheets.items;
	kept = 0;
	for (index = 0; index < page->sheets.count; index++) {
		used = entries[index]->used == page->styling;
		if (!entries[index]->top && entries[index]->frame)
			used = entries[index]->sheet != NULL && css_sheet_holds(entries[index]->sheet) > 1U;
		if (entries[index]->location == NULL && !used) {
			sheets_free(entries[index]);
			continue;
		}

		/* The entry stays. */
		entries[kept] = entries[index];
		kept++;
	}

	/* The table holds the kept entries. */
	page->sheets.count = kept;
}

/* Frees one entry: its fetch, sheet, text and location. */
static void
sheets_free(
	struct page_sheet *entry)
{
	/* The fetch under way is cancelled (its callback is not called), and a preload it waits for forgets it. */
	net_request_cancel(entry->request);
	if (entry->waiting_on != NULL) {
		entry->waiting_on->sheet_waiter = NULL;
		entry->waiting_on->used = 0;
	}
	if (entry->same == NULL)
		css_sheet_destroy(entry->sheet);
	free(entry->text);
	free(entry->location);
	free(entry->integrity);
	free(entry->base);
	free(entry->style_base);
	free(entry->bytes);
	free(entry->final_url);
	free(entry->headers);
	free(entry->refused_url);
	free(entry->rules);
	sheets_import_cache_release(&entry->imports);
	free(entry);
}

/*
 * Scans a frame's document for stylesheet links, and style elements that import others, whose sheets have not yet
 * fired load/error, starting fetches and queuing the event of the settled ones.
 */
static int
sheets_frame_links_scan(
	struct page *page,
	struct dom_document *document)
{
	struct net_url url;
	struct wb_buffer base;
	int error;

	if (document == NULL)
		return 0;
	wb_buffer_init(&base);
	error = bind_reflection_base(document, &url);
	if (error == 0) {
		error = net_url_serialize(&url, 1, &base);
		net_url_release(&url);
	}
	if (error != 0) {
		wb_buffer_release(&base);
		return error == ENOMEM ? error : 0;
	}

	/* The document's own tree, and the shadow trees in it. */
	error = sheets_frame_tree_scan(page, &document->node, wb_buffer_string(&base));
	wb_buffer_release(&base);
	if (error != 0)
		return error;

	/* Succeeded: what has settled is queued. */
	return 0;
}

/* Scans one tree of a frame's document, and the shadow trees in it, as sheets_frame_links_scan says. */
static int
sheets_frame_tree_scan(
	struct page *page,
	struct dom_node *root,
	const char *base)
{
	struct wb_buffer location;
	struct dom_node *walk;
	struct dom_element *element;
	struct bind_window *elem_window;
	struct page_sheet *entry;
	int style;
	int settled;
	int failed;
	int error;

	/* Each element of the tree, in order. */
	walk = bind_following(root, root);
	while (walk != NULL) {
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;

			/* A style element's event waits for its imports (one that imports nothing had its own queued). */
			style = 0;
			if ((element->node.flags & DOM_NODE_LINK_LOADED) == 0U)
				style = sheets_is_style_element(walk);
			if (style) {
				error = sheets_frame_style_settle(page, element, base);
				if (error == ENOMEM)
					return error;
			}

			/* Its shadow tree. */
			if (element->shadow_root != NULL) {
				error = sheets_frame_tree_scan(page, element->shadow_root, base);
				if (error != 0)
					return error;
			}

			/* A link's sheet. */
			if (dom_element_is(walk, DOM_NS_HTML, DOM_TAG_LINK) &&
			    (element->node.flags & DOM_NODE_LINK_LOADED) == 0U) {
				wb_buffer_init(&location);
				entry = NULL;
				elem_window = sheets_element_window(page, element);
				error = sheets_link_location(element, base, &location);
				if (error == 0) {
					error = sheets_link_external(page, element, wb_buffer_string(&location), elem_window, 0, &entry);
					if (error == 0 && entry != NULL) {
						entry->frame = 1;
						if (entry->sheet != NULL || entry->failed) {
							settled = 1;
							failed = entry->failed;
							if (!entry->failed && entry->sheet != NULL && css_sheet_import_count(entry->sheet) != 0U) {
								failed = 0;
								settled = sheets_imports_settled(page, entry, NULL, elem_window, 1, &failed);
								if (!settled) {
									error = sheets_start_imports(page, entry, NULL, elem_window, 1);
									if (error == 0) {
										failed = 0;
										settled = sheets_imports_settled(page, entry, NULL, elem_window, 1, &failed);
									}
								}
							}
							if (error == 0 && settled)
								error = sheets_queue_link_event(page, element, entry, failed);
						}
					}
				}
				wb_buffer_release(&location);
				if (error == ENOMEM)
					return error;
			}
		}
		walk = bind_following(walk, root);
	}

	/* Succeeded: what has settled is queued. */
	return 0;
}

/* Starts what a style element of a frame's document imports, and queues its load (or error) event once all of it has arrived or failed. */
static int
sheets_frame_style_settle(
	struct page *page,
	struct dom_element *element,
	const char *base)
{
	struct page_sheet *entry;
	struct bind_window *window;
	int failed;
	int settled;
	int error;

	/* The element's sheet; none when it imports nothing. */
	error = sheets_frame_style(page, element, base, &entry);
	if (error != 0)
		return error;
	if (entry == NULL)
		return 0;

	/* Something it imports is still on its way. */
	window = sheets_element_window(page, element);
	failed = 0;
	settled = sheets_imports_settled(page, entry, element, window, 1, &failed);
	if (!settled)
		return 0;

	/* The event, once. */
	error = sheets_queue_link_event(page, element, NULL, failed);
	if (error != 0)
		return error;

	/* Succeeded: the event waits. */
	return 0;
}

/* Scans live same-agent iframe windows for pending stylesheet links when an iframe exists and its document or sheet state changed. */
static int
sheets_collect_frame_links(
	struct page *page)
{
	struct bind_window *window;
	uint64_t stamp;
	size_t count;
	int error;

	count = 0;
	stamp = ((uint64_t)page->frame_sheets_generation << 32) ^ (uint64_t)page->sheets_generation;
	for (window = page->windows; window != NULL; window = window->list_next) {
		if (window == page->window || window->frame == NULL || window->detached || window->document == NULL)
			continue;
		count++;
		stamp = stamp * 1315423911ULL + (uintptr_t)window;
		stamp = stamp * 1315423911ULL + (uintptr_t)window->document;
		stamp = stamp * 1315423911ULL + (uint64_t)window->document->generation;
	}
	if (count == 0) {
		page->frame_links_scanned = 0;
		return 0;
	}
	stamp = stamp * 1315423911ULL + (uint64_t)count;
	if (page->frame_links_scanned && page->frame_links_stamp == stamp)
		return 0;
	for (window = page->windows; window != NULL; window = window->list_next) {
		if (window == page->window || window->frame == NULL || window->detached || window->document == NULL)
			continue;
		error = sheets_frame_links_scan(page, window->document);
		if (error != 0)
			return error;
	}
	page->frame_links_stamp = stamp;
	page->frame_links_scanned = 1;
	return 0;
}

/* Tells whether a style element's text contains an ASCII case-insensitive "@import". */
static int
sheets_style_has_import(
	struct dom_element *element)
{
	static const char needle[] = "@import";
	struct wb_units units;
	size_t index;
	size_t match;
	uint16_t ch;
	int found;

	wb_units_init(&units);
	if (bind_style_sheet_source(element, &units) != 0) {
		wb_units_release(&units);
		return 0;
	}
	found = 0;
	match = 0;
	for (index = 0; index < units.length; index++) {
		ch = units.data[index];
		if (ch >= 'A' && ch <= 'Z')
			ch = (uint16_t)(ch - 'A' + 'a');
		if (ch == (uint16_t)(unsigned char)needle[match]) {
			match++;
			if (match == sizeof(needle) - 1U) {
				found = 1;
				break;
			}
		} else {
			match = (ch == '@') ? 1U : 0U;
		}
	}
	wb_units_release(&units);
	return found;
}

/* Tells whether a node is an HTML or SVG <style> element. */
static int
sheets_is_style_element(
	const struct dom_node *node)
{
	return dom_element_is(node, DOM_NS_HTML, DOM_TAG_STYLE) ||
	    (dom_element_is(node, DOM_NS_SVG, DOM_TAG_STYLE) &&
	    vm_string_equal_ascii(((const struct dom_element *)node)->local_name, "style"));
}

/* Evaluates a connected <style> element's block and queues its load or error event. */
static int
sheets_style_changed(
	struct page *page,
	struct dom_element *element,
	int prior_removed)
{
	struct bind_window *window;
	struct dom_node *top;
	struct page_link_event event;
	int was_blocked;
	int is_blocked;
	int admitted;
	int connected;
	int has_import;
	int error;

	/* Only a connected HTML or SVG <style> element with a CSS type updates a style block. */
	if (page == NULL || element == NULL || !sheets_is_style_element(&element->node))
		return 0;
	if (!bind_style_type_css(element)) {
		element->node.flags &= ~(uint32_t)DOM_NODE_STYLE_PENDING;
		return 0;
	}
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;

	/* Discards remembered @import decisions because this style element's block is being rebuilt. */
	dom_element_reset_style_imports(element);

	/* Records whether the element was held out of sheets before this judgment. */
	was_blocked = 0;
	if ((element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U)
		was_blocked = 1;

	/* Evaluates inline style policy against the owning document's live window. */
	window = element->node.document->view;
	admitted = 1;
	if (window != NULL && !window->detached && window->csp_count != 0U) {
		error = bind_csp_style_element(window, element, &admitted);
		if (error != 0) {
			element->node.flags &= ~(uint32_t)DOM_NODE_STYLE_PENDING;
			element->node.flags |= DOM_NODE_STYLE_REFUSED;
			element->style_sheet = NULL;
			if (!was_blocked) {
				top = dom_tree_root(&element->node);
				if (dom_shadow_of(top) != NULL)
					dom_note_change(top, DOM_CHANGE_SHADOW_SHEETS, NULL, NULL);
				else
					dom_note_change(&element->node.document->node, DOM_CHANGE_SHEETS, NULL, NULL);
				if (element->node.document == page->document)
					page->sheets_generation++;
				else
					page->frame_sheets_generation++;
			}
			return error;
		}
	}

	/* Clears the pending-judgment state and applies the new refusal decision. */
	element->node.flags &= ~(uint32_t)DOM_NODE_STYLE_PENDING;
	if (!admitted) {
		element->node.flags |= DOM_NODE_STYLE_REFUSED;
		element->style_sheet = NULL;
	} else {
		element->node.flags &= ~(uint32_t)DOM_NODE_STYLE_REFUSED;
	}

	/* Notifies the style engines and advances sheet generations when sheet availability flipped. */
	is_blocked = 0;
	if ((element->node.flags & DOM_NODE_STYLE_REFUSED) != 0U)
		is_blocked = 1;
	if (was_blocked != is_blocked) {
		top = dom_tree_root(&element->node);
		if (dom_shadow_of(top) != NULL)
			dom_note_change(top, DOM_CHANGE_SHADOW_SHEETS, NULL, NULL);
		else
			dom_note_change(&element->node.document->node, DOM_CHANGE_SHEETS, NULL, NULL);
		if (element->node.document == page->document)
			page->sheets_generation++;
		else
			page->frame_sheets_generation++;
	}

	/* A refused style element queues an error event immediately and fetches no imports. */
	if (!admitted) {
		memset(&event, 0, sizeof(event));
		event.element = element;
		event.failed = 1;
		element->node.flags |= DOM_NODE_LINK_LOADED;
		error = wb_vector_push(&page->link_events, &event);
		if (error != 0)
			return error;

		/* Succeeded: the style element was refused and its error event queued. */
		return 0;
	}

	/* Queues the removal-phase load event when previously admitted children were replaced by admitted content. */
	if (prior_removed != 0 && !was_blocked) {
		memset(&event, 0, sizeof(event));
		event.element = element;
		event.failed = 0;
		error = wb_vector_push(&page->link_events, &event);
		if (error != 0)
			return error;
	}

	/* Admitted sheets with @import fire load or error once their imports settle. */
	has_import = sheets_style_has_import(element);
	if (has_import) {
		element->node.flags &= ~(uint32_t)DOM_NODE_LINK_LOADED;
		return 0;
	}

	/* Queues a load event for the admitted inline style sheet. */
	memset(&event, 0, sizeof(event));
	event.element = element;
	event.failed = 0;
	element->node.flags |= DOM_NODE_LINK_LOADED;
	error = wb_vector_push(&page->link_events, &event);
	if (error != 0)
		return error;

	/* Succeeded: the style element was admitted and its load event queued. */
	return 0;
}

/*
 * Updates a connected <style> element's block: judges it against the owning
 * window's Content-Security-Policy (style-src-elem), clears
 * DOM_NODE_STYLE_PENDING, sets or clears DOM_NODE_STYLE_REFUSED, advances
 * sheet generations when availability changes, and queues its load or error
 * event.  Admitted sheets with @import wait for sheets_put_style so load/error
 * fires once their imports settle; refused sheets queue error immediately and
 * fetch no imports.
 */
int
page_sheets_style_changed(
	struct page *page,
	struct dom_element *element)
{
	int error;

	/* Runs a single style-block update without a separate removal-phase load event. */
	error = sheets_style_changed(page, element, 0);
	if (error != 0)
		return error;

	/* Succeeded: the style element was updated. */
	return 0;
}

/*
 * Updates a connected <style> element whose prior children were removed before
 * replacement children were inserted, queuing the removal-phase load event
 * without duplicating policy checks or adding load events for refused content.
 */
int
page_sheets_style_replaced(
	struct page *page,
	struct dom_element *element)
{
	int error;

	/* Runs a replacement style-block update with one policy check. */
	error = sheets_style_changed(page, element, 1);
	if (error != 0)
		return error;

	/* Succeeded: the replaced style element was updated. */
	return 0;
}

/*
 * Updates connected <style> elements in a newly inserted subtree, including
 * any shadow trees attached to elements in that subtree.
 */
int
page_sheets_style_inserted(
	struct page *page,
	struct dom_node *root)
{
	struct dom_node *node;
	struct dom_element *element;
	int error;

	/* Walks the subtree, skipping inert template contents and descending into attached shadow roots. */
	if (page == NULL || root == NULL)
		return 0;
	node = root;
	while (node != NULL) {
		if (sheets_is_style_element(node)) {
			error = page_sheets_style_changed(page, (struct dom_element *)node);
			if (error != 0)
				return error;
		}
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			if (element->shadow_root != NULL) {
				error = page_sheets_style_inserted(page, element->shadow_root);
				if (error != 0)
					return error;
			}
		}
		if (node->first_child != NULL && !dom_element_is(node, DOM_NS_HTML, DOM_TAG_TEMPLATE)) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}

	/* Succeeded: every style element in the subtree was updated. */
	return 0;
}

/*
 * Captures the one-time request judgment for a connected <link> element if it
 * currently names an eligible stylesheet, alternate stylesheet, or style
 * preload and has not already been judged.
 */
int
page_sheets_link_judge(
	struct page *page,
	struct dom_element *element)
{
	struct sheets_link_judge *judge;
	struct bind_window *window;
	struct dom_attribute *attribute;
	struct vm_string *href_name;
	struct net_url url;
	struct wb_buffer base;
	struct wb_buffer href;
	struct wb_buffer location;
	int is_sheet;
	int is_preload;
	int is_alternate;
	int connected;
	int error;

	/* Only connected HTML <link> elements without an existing judgment are evaluated. */
	if (page == NULL || element == NULL || !dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_LINK))
		return 0;
	if (element->link_sheet_judge != NULL || page->base == NULL)
		return 0;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;

	/* Checks whether this link currently names a stylesheet, alternate stylesheet, or style preload. */
	is_sheet = sheets_is_stylesheet_link(element);
	is_preload = 0;
	is_alternate = 0;
	if (!is_sheet && element->node.document == page->document) {
		is_preload = sheets_is_style_preload(element);
		if (!is_preload)
			is_alternate = sheets_is_alternate_stylesheet(element);
	}
	if (!is_sheet && !is_preload && !is_alternate)
		return 0;

	/* Resolves the link's href against its document's current base URL. */
	wb_buffer_init(&location);
	if (element->node.document == page->document) {
		href_name = vm_atom_from_ascii(page->heap, "href");
		if (href_name == NULL) {
			wb_buffer_release(&location);
			return ENOMEM;
		}
		attribute = dom_element_find_attribute(element, DOM_NS_NONE, href_name);
		if (attribute == NULL) {
			wb_buffer_release(&location);
			return 0;
		}
		wb_buffer_init(&href);
		error = vm_string_to_utf8(attribute->value, &href);
		if (error == 0 && page_url_blank(wb_buffer_string(&href)))
			error = EINVAL;
		if (error == 0)
			error = page_resolve_href(page, wb_buffer_string(&href), &location);
		wb_buffer_release(&href);
	} else {
		wb_buffer_init(&base);
		error = bind_reflection_base(element->node.document, &url);
		if (error == 0) {
			error = net_url_serialize(&url, 1, &base);
			net_url_release(&url);
		}
		if (error == 0)
			error = sheets_link_location(element, wb_buffer_string(&base), &location);
		wb_buffer_release(&base);
	}
	if (error != 0) {
		wb_buffer_release(&location);
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* Snapshots and caches the link's request and policy decision on the element. */
	window = sheets_element_window(page, element);
	judge = NULL;
	error = sheets_link_build_judge(page, element, wb_buffer_string(&location), window, &judge);
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/* Succeeded: the link's request judgment is cached. */
	return 0;
}

/*
 * Captures one-time request judgments for connected <link> elements inside a
 * newly inserted subtree, including any attached shadow trees.
 */
int
page_sheets_link_inserted(
	struct page *page,
	struct dom_node *root)
{
	struct dom_node *node;
	struct dom_element *element;
	int error;

	/* Walks the subtree, skipping inert template contents and descending into attached shadow roots. */
	if (page == NULL || root == NULL)
		return 0;
	node = root;
	while (node != NULL) {
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_LINK)) {
			error = page_sheets_link_judge(page, (struct dom_element *)node);
			if (error != 0)
				return error;
		}
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			if (element->shadow_root != NULL) {
				error = page_sheets_link_inserted(page, element->shadow_root);
				if (error != 0)
					return error;
			}
		}
		if (node->first_child != NULL && !dom_element_is(node, DOM_NS_HTML, DOM_TAG_TEMPLATE)) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}

	/* Succeeded: every eligible link in the subtree was judged. */
	return 0;
}

/* Starts and remembers imports for an already-loaded <link> sheet before a <meta> policy applies. */
static int
sheets_link_imports_before_meta(
	struct page *page,
	struct dom_element *element)
{
	struct bind_window *window;
	struct page_sheet *entry;
	struct sheets_link_judge *judge;
	const struct bind_origin *origin;
	size_t count;
	int error;

	/* Only links that captured a request judgment can already have a loaded sheet to inspect. */
	judge = element->link_sheet_judge;
	if (judge == NULL || judge->initial_refused)
		return 0;

	/* Looks up the existing external sheet without starting a new link fetch. */
	origin = NULL;
	if (judge->has_origin)
		origin = &judge->origin;
	entry = sheets_find_location(page, judge->location, judge->mode, origin, judge->integrity, judge->governed, judge->policies, judge->admitted_by_nonce, judge->initial_refused, judge->rules, 1);
	if (entry == NULL || entry->sheet == NULL)
		return 0;
	count = css_sheet_import_count(entry->sheet);
	if (count == 0U)
		return 0;

	/* Records its imports under the policies currently in force. */
	window = sheets_element_window(page, element);
	error = sheets_start_imports(page, entry, NULL, window, 1);
	if (error != 0)
		return error;

	/* Succeeded: loaded link imports are recorded. */
	return 0;
}

/* Starts and remembers @import entries of an admitted connected <style> element before a <meta> policy applies. */
static int
sheets_style_imports_before_meta(
	struct page *page,
	struct dom_element *element,
	const struct dom_element *meta)
{
	struct dom_node *ancestor;
	struct bind_window *window;
	struct page_sheet *entry;
	struct net_url url;
	struct wb_buffer base;
	size_t count;
	int is_style;
	int is_css;
	int connected;
	int has_import;
	int error;

	/* Skips disconnected, refused, pending, or non-CSS style elements. */
	if (page == NULL || element == NULL)
		return 0;
	is_style = sheets_is_style_element(&element->node);
	if (!is_style)
		return 0;
	if ((element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U)
		return 0;
	is_css = bind_style_type_css(element);
	if (!is_css)
		return 0;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;

	/* Skips an open ancestor <style> enclosing the <meta> element itself. */
	if (meta != NULL) {
		for (ancestor = meta->node.parent; ancestor != NULL; ancestor = ancestor->parent) {
			if (ancestor == &element->node)
				return 0;
		}
	}

	/* Skips style elements that contain no @import rule. */
	has_import = sheets_style_has_import(element);
	if (!has_import)
		return 0;

	/* Resolves and remembers imports for a top-level document's style element. */
	window = sheets_element_window(page, element);
	if (element->node.document == page->document) {
		entry = NULL;
		error = sheets_style_entry(page, element, &entry);
		if (error != 0)
			return error;
		if (entry == NULL || entry->sheet == NULL)
			return 0;
		count = css_sheet_import_count(entry->sheet);
		if (count == 0U)
			return 0;
		entry->top = 1;
		error = sheets_start_imports(page, entry, element, window, 1);
		if (error != 0)
			return error;

		/* Succeeded: top-level style element imports are recorded. */
		return 0;
	}

	/* Resolves and remembers imports for a frame document's style element. */
	wb_buffer_init(&base);
	error = bind_reflection_base(element->node.document, &url);
	if (error == 0) {
		error = net_url_serialize(&url, 1, &base);
		net_url_release(&url);
	}
	if (error != 0) {
		wb_buffer_release(&base);
		if (error == ENOMEM)
			return error;
		return 0;
	}
	entry = NULL;
	error = sheets_frame_style(page, element, wb_buffer_string(&base), &entry);
	wb_buffer_release(&base);
	if (error != 0)
		return error;

	/* Succeeded: frame style element imports are recorded. */
	return 0;
}

/* Walks a tree snapshotting unjudged <link> elements and @import rules before a <meta> policy applies (stopping at stop_at when set). */
static int
sheets_links_walk_before_meta(
	struct page *page,
	struct dom_node *root,
	const struct dom_element *meta,
	struct dom_element *stop_at,
	int *stopped)
{
	struct dom_node *node;
	struct dom_element *element;
	int error;

	/* Walks tree order, skipping inert templates and descending into shadow trees. */
	node = root;
	while (node != NULL && !*stopped) {
		if (stop_at != NULL && node == &stop_at->node) {
			*stopped = 1;
			return 0;
		}
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_LINK)) {
			error = page_sheets_link_judge(page, (struct dom_element *)node);
			if (error != 0)
				return error;
			error = sheets_link_imports_before_meta(page, (struct dom_element *)node);
			if (error != 0)
				return error;
		} else if (sheets_is_style_element(node)) {
			error = sheets_style_imports_before_meta(page, (struct dom_element *)node, meta);
			if (error != 0)
				return error;
		}
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			if (element->shadow_root != NULL) {
				error = sheets_links_walk_before_meta(page, element->shadow_root, meta, stop_at, stopped);
				if (error != 0 || *stopped)
					return error;
			}
		}
		if (node->first_child != NULL && !dom_element_is(node, DOM_NS_HTML, DOM_TAG_TEMPLATE)) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}

	/* Succeeded: tree walk completed. */
	return 0;
}

/*
 * Snapshots connected <link> elements and active @import rules under the
 * policies currently in force before a <meta> Content-Security-Policy element
 * adds a new policy.
 */
int
page_sheets_links_before_meta(
	struct page *page,
	struct dom_document *document,
	struct dom_element *meta)
{
	struct dom_element *stop_at;
	int stopped;
	int error;

	/* Skips quickly when the document contains neither style/link elements nor shadow roots. */
	if (page == NULL || document == NULL || page->base == NULL)
		return 0;
	if ((document->node.flags & DOM_NODE_HAS_STYLE) == 0U && !document->shadow_attached)
		return 0;

	/* During XML document-order execution, stop at meta so later links see the new policy. */
	stop_at = NULL;
	if (document->xml_scripts_running)
		stop_at = meta;
	stopped = 0;
	error = sheets_links_walk_before_meta(page, &document->node, meta, stop_at, &stopped);
	if (error != 0)
		return error;

	/* Succeeded: prior links and imports were frozen under the pre-meta policies. */
	return 0;
}

/*
 * Parser hook called when an HTML or SVG <style> element closes or a
 * policy-governed <link> element is inserted in a live document.
 */
int
page_style_parsed(
	void *context,
	struct dom_element *style)
{
	struct page *page;
	int error;

	/* Routes to the page that owns the parsed document. */
	if (context == NULL || style == NULL)
		return 0;
	page = page_of_document(context, style->node.document);
	if (dom_element_is(&style->node, DOM_NS_HTML, DOM_TAG_LINK)) {
		error = page_sheets_link_judge(page, style);
		if (error != 0)
			return error;

		/* Succeeded: the parsed link element captured its one-time judgment. */
		return 0;
	}
	error = page_sheets_style_changed(page, style);
	if (error != 0)
		return error;

	/* Succeeded: the parsed style element was judged once. */
	return 0;
}

/*
 * Fires the load (or error) event of the links whose sheets arrived since
 * the last styling; a handler may change the document, which styles it again.
 * A layout or a script of the page that styled them in (a geometry or style
 * query) runs no handler: the events wait for page_set_time.  A caller that keeps
 * a cell in no root and no pin gives no cover.
 */
int
page_sheets_fire_links(
	struct vm_cover cover,
	struct page *page)
{
	struct page_link_event *events;
	struct page_link_event event;
	struct bind_window *target_window;
	struct vm_cell *root;
	vm_value kept_realm;
	size_t count;
	size_t skip;
	size_t mark;
	int loading;
	int canceled;
	int dummy_refused;
	int unheard;
	const char *type;
	int error;

	/* This is not the time for a handler. */
	if (page->laying_out || vm_script_depth(page->heap) != 0)
		return 0;

	/* The base elements the windows' base-uri refused are told of. */
	error = sheets_tell_base_policies(page);
	if (error != 0)
		return error;

	/* Picks up stylesheet links inserted into live same-agent iframes. */
	error = sheets_collect_frame_links(page);
	if (error != 0)
		return error;

	/* Emits queued @import Content-Security-Policy violations before any link events. */
	error = sheets_fire_import_violations(cover, page);
	if (error != 0)
		return error;

	/* None waits. */
	count = page->link_events.count;
	if (count == 0)
		return 0;

	/* Preload links do not block parsing scripts; defer their events until parsing finishes. */
	loading = page->window != NULL && strcmp(page->window->ready_state, "loading") == 0;

	/*
	 * The events that wait now, each taken out of the page just before it is fired: the ones after it stay there, where
	 * the page keeps their elements alive (a handler may take them out of the document), and the ones a handler's
	 * styling adds go behind them, for the next time.
	 */
	skip = 0;
	error = 0;
	while (count > 0 && skip < page->link_events.count && error == 0) {
		events = page->link_events.items;
		event = events[skip];
		count--;
		if (loading && sheets_is_style_preload(event.element)) {
			skip++;
			continue;
		}
		page->link_events.count--;
		memmove(events + skip, events + skip + 1, (page->link_events.count - skip) * sizeof(*events));
		target_window = event.element->node.document != NULL && event.element->node.document->view != NULL
		    ? event.element->node.document->view : page->window;
		if (target_window != NULL && !target_window->detached) {
			/* Roots the element across violation reporting and event dispatch once popped from link_events, and its window, which a handler may detach. */
			mark = vm_pin_enter(page->heap);
			vm_pin_local(page->heap, &kept_realm);
			if (target_window->realm->managed)
				vm_keep(&kept_realm, target_window->realm);
			root = &event.element->node.cell;
			error = vm_heap_add_root(page->heap, &root);
			if (error == 0) {
				if (event.tell && event.url != NULL) {
					error = sheets_policy_check_snapshot(target_window, event.element,
					    event.asked != NULL ? event.asked : event.url,
					    event.redirected ? event.url : NULL,
					    0, event.policies, event.has_nonce, event.nonce,
					    &dummy_refused, NULL, NULL);
				}

				/* Delivers any queued CSP violation events before the element's load or error event. */
				if (error == 0 && !target_window->detached)
					error = bind_run_style_violations(target_window);
				unheard = 0;
				if (error == 0 && !target_window->detached) {
					type = event.failed ? "error" : "load";
					unheard = bind_event_skip(target_window, &event.element->node, type);
					if (!unheard)
						error = bind_fire_event_covered(cover, target_window, &event.element->node, type, 0, &canceled);
				}

				/* An event nobody hears left no work: its checkpoint is the next event's of the same document, if one follows. */
				if (!unheard || !sheets_link_event_follows(page, event.element->node.document, count, skip, loading)) {
					if (error == 0 && !target_window->detached)
						error = bind_checkpoint_covered(cover, target_window);
					if (error == 0 && target_window != page->window && page->window != NULL && !page->window->detached)
						error = bind_checkpoint_covered(cover, page->window);
				}
				vm_heap_remove_root(page->heap, &root);
			}
			vm_pin_leave(page->heap, mark);
		}

		/* The sheet came or failed: the rendering waits for it no more (the address alone is looked up). */
		page_render_block_done(page, event.element);
		free(event.url);
		free(event.asked);
		free(event.nonce);
	}

	/* A handler (or its microtasks) may have inserted new stylesheet links into an iframe. */
	if (error == 0)
		error = sheets_collect_frame_links(page);
	return error;
}

/*
 * Tells whether the next event of a pass over the page's link events (left
 * of them, the one at index first) is fired in this pass and is of an
 * element of document.
 */
static int
sheets_link_event_follows(
	const struct page *page,
	const struct dom_document *document,
	size_t left,
	size_t index,
	int loading)
{
	const struct page_link_event *next;

	/* The pass ends with none left. */
	if (left == 0U || index >= page->link_events.count)
		return 0;

	/* A preload's event waits for the end of the parse, and another document's is of another window. */
	next = (const struct page_link_event *)page->link_events.items + index;
	if (loading && sheets_is_style_preload(next->element))
		return 0;
	if (next->element->node.document != document)
		return 0;

	/* The next event is fired after this one. */
	return 1;
}

/*
 * Tells the location a <link> of a document names against base (the
 * document's base URL): EINVAL when it names no style sheet in use, or
 * names nothing.
 */
static int
sheets_link_location(
	const struct dom_element *element,
	const char *base,
	struct wb_buffer *location)
{
	struct vm_string *href;
	struct wb_buffer text;
	int error;

	/* Only a link to a style sheet counts. */
	if (!sheets_is_stylesheet_link(element))
		return EINVAL;
	href = dom_attribute_ascii(element, "href");
	if (href == NULL)
		return EINVAL;

	/* An href that names nothing is not the document itself. */
	wb_buffer_init(&text);
	error = vm_string_to_utf8(href, &text);
	if (error == 0 && page_url_blank(wb_buffer_string(&text)))
		error = EINVAL;
	if (error == 0)
		error = page_resolve_location(base, wb_buffer_string(&text), location);
	if (error == 0)
		error = bind_csp_upgrade(element->node.document->view, location);
	wb_buffer_release(&text);
	return error;
}

/*
 * Finds the sheet of a <style> element of a frame's document that may have
 * @import rules (NULL for any other element), kept in the page's table by its
 * text and base (the document's base URL) or parsed into it, and starts the
 * sheets it imports.
 */
static int
sheets_frame_style(
	struct page *page,
	struct dom_element *element,
	const char *base,
	struct page_sheet **found)
{
	struct bind_window *window;
	struct wb_units units;
	int error;

	/* Most style elements import nothing: the frame's window keeps their sheets. */
	*found = NULL;
	if (!sheets_is_style_element(&element->node) ||
	    (element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U ||
	    !bind_style_type_css(element) || !sheets_style_has_import(element))
		return 0;

	/* The entry of its text, as the CSSOM left it. */
	wb_units_init(&units);
	error = bind_style_sheet_source(element, &units);
	if (error == 0)
		error = sheets_edited_entry(page, &units, base, found);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Its imports are judged and fetched under the frame element's own window. */
	window = sheets_element_window(page, element);
	(*found)->frame = 1;
	if ((*found)->sheet != NULL)
		sheets_fetch_imports(page, *found, element, window);
	return sheets_start_imports(page, *found, element, window, 1);
}

/* Puts the sheet of a frame's <style> element with @import rules into the frame's engine after the sheets it imports (ENOENT: it has none). */
static int
sheets_frame_add_style(
	struct page *page,
	struct css_engine *engine,
	struct dom_element *element,
	const char *base,
	struct bind_sheet_waits *waits)
{
	struct page_sheet *entry;
	const struct css_media *chain[CSS_MEDIA_CHAIN_MAX];
	size_t first;
	int error;

	/* The element's sheet and media list, then the sheet after its imports. */
	if ((element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U)
		return ENOENT;
	error = sheets_frame_style(page, element, base, &entry);
	if (error == 0 && entry == NULL)
		return ENOENT;
	if (error == 0)
		error = page_sheets_element_media(engine, element, chain);
	first = css_engine_sheet_count(engine);
	if (error == 0)
		error = sheets_add_loaded(page, engine, entry, NULL, element, chain, 1, 0, 0, waits, (struct bind_style_sheet *)element->style_sheet, sheets_element_window(page, element));
	if (error != 0)
		return error;
	css_engine_set_owner_from(engine, first, element);

	/* The sheets of the texts it had before go once no engine holds them. */
	sheets_drop_unused(page);
	return 0;
}

/*
 * The host's callback for a <link> or <style> of a frame's document (struct
 * bind_host's link_sheet): the sheet it names or has, and the ones that sheet
 * imports, go into the frame's engine, fetched when they are new.  ENOENT for
 * a style element that imports nothing.
 */
int
page_sheets_link(
	void *context,
	struct css_engine *engine,
	struct dom_element *element,
	const char *base,
	struct bind_sheet_waits *waits)
{
	struct page *page;
	struct page_sheet *entry;
	struct wb_buffer location;
	const struct css_media *chain[CSS_MEDIA_CHAIN_MAX];
	size_t first;
	int settled;
	int failed;
	int error;

	/* A style element's own sheet. */
	page = context;
	if (sheets_is_style_element(&element->node))
		return sheets_frame_add_style(page, engine, element, base, waits);

	/* The location the link names; a link that names no sheet adds none. */
	wb_buffer_init(&location);
	error = sheets_link_location(element, base, &location);
	if (error == EINVAL) {
		wb_buffer_release(&location);
		return 0;
	}

	/* The location's sheet as the link asks for it, fetched when it is new. */
	if (error == 0)
		error = sheets_link_external(page, element, wb_buffer_string(&location), sheets_element_window(page, element), 0, &entry);
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/* The link's media list (the frame's viewport decides it), then the sheet after its imports. */
	error = page_sheets_element_media(engine, element, chain);
	if (error != 0)
		return error;
	first = css_engine_sheet_count(engine);
	error = sheets_add_link_sheet(page, engine, element, entry, chain, waits);
	if (error != 0)
		return error;
	css_engine_set_owner_from(engine, first, element);

	/* A link whose sheet (and its @import tree) is in or failed has its load or error event queued, once. */
	if ((element->node.flags & DOM_NODE_LINK_LOADED) == 0U && (entry->sheet != NULL || entry->failed)) {
		settled = 1;
		failed = entry->failed;
		if (!entry->failed && entry->sheet != NULL && css_sheet_import_count(entry->sheet) != 0U) {
			failed = 0;
			settled = sheets_imports_settled(page, entry, NULL, sheets_element_window(page, element), 1, &failed);
		}
		if (settled) {
			error = sheets_queue_link_event(page, element, entry, failed);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the link's sheet is in the engine, or on its way. */
	return 0;
}

/*
 * Tells the number that changes whenever a sheet of a frame's link came
 * or failed (struct bind_host's sheets_generation).
 */
uint32_t
page_sheets_frame_generation(
	void *context)
{
	/* The page's count. */
	return ((struct page *)context)->frame_sheets_generation;
}

/*
 * Tells whether a sheet a frame's cascade waits for (numbers, as
 * page_sheets_link noted them) came or failed (struct bind_host's
 * sheets_came); a number the table no longer has counts as one that came.
 */
int
page_sheets_came(
	void *context,
	const struct wb_vector *numbers)
{
	struct page *page;
	struct page_sheet *entry;
	uint32_t number;
	size_t wait;
	size_t index;

	/* Each sheet waited for, found by its number. */
	page = context;
	for (wait = 0; wait < numbers->count; wait++) {
		number = *(const uint32_t *)wb_vector_at(numbers, wait);
		entry = NULL;
		for (index = 0; index < page->sheets.count; index++) {
			entry = *(struct page_sheet **)wb_vector_at(&page->sheets, index);
			if (entry->number == number)
				break;
			entry = NULL;
		}
		if (entry == NULL || entry->sheet != NULL || entry->failed)
			return 1;
	}

	/* All are still on their way. */
	return 0;
}

/* Notes that a frame's cascade was made without a sheet on its way (once; one that cannot be noted makes any arrival count). */
static void
sheets_note_wait(
	struct bind_sheet_waits *waits,
	const struct page_sheet *entry)
{
	size_t index;

	/* A sheet noted already (two links, or two imports, name it). */
	for (index = 0; index < waits->numbers.count; index++) {
		if (*(const uint32_t *)wb_vector_at(&waits->numbers, index) == entry->number)
			return;
	}
	if (wb_vector_push(&waits->numbers, &entry->number) != 0)
		waits->lost = 1;
}

/*
 * Sends the fetches the style thread met (sheets_external), once the
 * page's thread has its lent work back.
 */
void
page_sheets_fetch_deferred(
	struct page *page)
{
	struct page_sheet *entry;
	struct bind_window *window;
	size_t index;
	int blob;
	int error;

	/* A Blob's sheet that imports others comes here again: the walk under way meets those at the table's end, however long the chain is. */
	if (page->sheets_reading)
		return;
	page->sheets_reading = 1;

	/* Each entry waiting to be sent. */
	for (index = 0; index < page->sheets.count; index++) {
		entry = *(struct page_sheet **)wb_vector_at(&page->sheets, index);
		if (!entry->deferred)
			continue;

		/* A Blob is read now; anything else is asked of the network. */
		entry->deferred = 0;
		blob = strncmp(entry->location, "blob:", 5U) == 0;
		if (blob) {
			window = sheets_governing_window(page, entry);
			error = sheets_read_blob(page, entry);
			if (error == 0)
				sheets_fetch_imports(page, entry, NULL, window);
		} else {
			entry->client = page_client(page);
			error = sheets_request(page, entry);
		}

		/* A fetch that cannot be sent failed, which the styling learns, as it does of a Blob's sheet, as for one that came back. */
		if (error != 0)
			entry->failed = 1;
		if (error != 0 || blob) {
			if (entry->frame) {
				page->frame_sheets_generation++;
				(void)sheets_collect_frame_links(page);
			}
			if (entry->top || entry->preload)
				page->sheets_generation++;
		}
	}

	/* The walk is over. */
	page->sheets_reading = 0;
}

/*
 * Starts the sheets a loaded sheet imports (and theirs, not too deep).
 * A sheet read at once parses without fetching its imports, which are
 * the frame's load to wait for.
 */
static int
sheets_start_imports(
	struct page *page,
	struct page_sheet *entry,
	struct dom_element *owner,
	struct bind_window *window,
	size_t depth)
{
	struct bind_window *import_window;
	struct page_sheet *imported;
	struct wb_buffer held;
	const char *base;
	size_t count;
	size_t index;
	int error;

	/* Only a parsed sheet has imports. */
	if (entry->sheet == NULL || depth >= SHEETS_IMPORT_DEPTH)
		return 0;

	/* Uses the entry's governing window when policy-governed, else the caller's window. */
	if (entry->governed != 0U)
		import_window = sheets_governing_window(page, entry);
	else
		import_window = window;

	/* Without a live window to judge against, starts no imports. */
	if (import_window == NULL || import_window->detached)
		return 0;

	/* Resolves the base URL for relative @import rules. */
	count = css_sheet_import_count(entry->sheet);
	base = sheets_base_url(entry);
	wb_buffer_init(&held);
	if (base == NULL && count > 0) {
		error = page_document_base(page, &base);
		if (error == 0 && base != NULL) {
			error = wb_buffer_append_string(&held, base);
			base = wb_buffer_string(&held);
		}
		if (error != 0) {
			wb_buffer_release(&held);
			return error;
		}
	}

	/* Each import, remembered or judged and fetched when it is new (one that names no URL is skipped). */
	for (index = 0; index < count; index++) {
		imported = NULL;
		error = sheets_import_resolve(page, entry, owner, entry->sheet, index, base, import_window, entry->blocking, &imported);
		if (error == ENOMEM) {
			wb_buffer_release(&held);
			return error;
		}
		if (error != 0)
			continue;
		if (entry->top)
			imported->top = 1;
		if (entry->frame)
			imported->frame = 1;

		/* Its own imports. */
		error = sheets_start_imports(page, imported, NULL, import_window, depth + 1U);
		if (error == ENOMEM) {
			wb_buffer_release(&held);
			return error;
		}
	}
	wb_buffer_release(&held);

	/* Succeeded: what could start has. */
	return 0;
}

/* What sheets_frame_walk does with each link and style element of a frame's document. */
#define SHEETS_FRAME_START	0
#define SHEETS_FRAME_PENDING	1
#define SHEETS_FRAME_FIRE	2
#define SHEETS_FRAME_BLOCKING	3

/*
 * Goes through the links of a frame's document that name a style sheet, and
 * its style elements that import others: starts their sheets
 * (SHEETS_FRAME_START), tells whether any is still on its way
 * (SHEETS_FRAME_PENDING, *pending), or fires the load (or error) event of
 * those whose sheet is in or failed (SHEETS_FRAME_FIRE, in window).
 * SHEETS_FRAME_BLOCKING starts them too and tells whether one the parser's
 * scripts wait for is still on its way (*pending): one a parser's link or
 * style element names or imports, whose media hold.
 */
static int
sheets_frame_walk(
	struct page *page,
	struct dom_document *document,
	struct bind_window *window,
	int mode,
	int *pending)
{
	struct net_url url;
	struct wb_buffer base;
	struct wb_buffer location;
	struct dom_node *walk;
	struct dom_element *element;
	struct bind_window *elem_window;
	struct sheets_link_judge *judge;
	struct page_sheet *entry;
	int failed;
	int settled;
	int canceled;
	int style;
	int skipped;
	int imports;
	int asked;
	int on_way;
	int dummy_refused;
	uint32_t generation;
	int error;

	/* Emits queued @import violations before firing frame link events. */
	*pending = 0;
	if (mode == SHEETS_FRAME_FIRE) {
		error = sheets_fire_import_violations(VM_COVER_NONE, page);
		if (error != 0)
			return error;
	}

	/* The document's base URL, which the links' hrefs resolve against. */
	wb_buffer_init(&base);
	error = bind_reflection_base(document, &url);
	if (error == 0) {
		error = net_url_serialize(&url, 1, &base);
		net_url_release(&url);
	}
	if (error != 0) {
		wb_buffer_release(&base);
		return error == ENOMEM ? error : 0;
	}

	/* The style elements are left out when none imported and nothing changed the document (or the CSSOM a sheet) since. */
	generation = document->generation;
	imports = 0;
	skipped = document->style_imports_none && document->style_imports_generation == generation;

	/* Each link and style element of the connected document, in order. */
	walk = bind_following(&document->node, &document->node);
	while (walk != NULL) {
		style = !skipped && sheets_is_style_element(walk);
		if (!style && !dom_element_is(walk, DOM_NS_HTML, DOM_TAG_LINK)) {
			walk = bind_following(walk, &document->node);
			continue;
		}
		element = (struct dom_element *)walk;

		/* The sheet the link names, found or started, or the style element's, whose imports are started. */
		wb_buffer_init(&location);
		entry = NULL;
		if (style)
			error = sheets_frame_style(page, element, wb_buffer_string(&base), &entry);
		else
			error = sheets_link_location(element, wb_buffer_string(&base), &location);
		if (style && (error != 0 || entry != NULL))
			imports = 1;
		if (error == 0 && !style && (mode == SHEETS_FRAME_START || mode == SHEETS_FRAME_BLOCKING)) {
			elem_window = sheets_element_window(page, element);
			error = sheets_link_external(page, element, wb_buffer_string(&location), elem_window, 0, &entry);
			if (error == 0) {
				entry->frame = 1;
				error = sheets_start_imports(page, entry, NULL, elem_window, 1);
			}
		} else if (error == 0 && !style) {
			error = sheets_link_find(page, element, wb_buffer_string(&location), sheets_element_window(page, element), &entry);
		}
		wb_buffer_release(&location);
		if (error == ENOMEM) {
			wb_buffer_release(&base);
			return error;
		}
		walk = bind_following(walk, &document->node);
		if (entry == NULL)
			continue;

		/*
		 * Still on its way: itself, or a sheet it imports.  Only the parser's elements make a script wait; the first found is
		 * enough, but for one whose media no script asked of yet.
		 */
		asked = mode == SHEETS_FRAME_PENDING;
		if (mode == SHEETS_FRAME_BLOCKING && (element->node.flags & DOM_NODE_PARSER_CREATED) != 0U &&
		    (!*pending || (element->node.flags & DOM_NODE_SHEET_AWAITED) == 0U))
			asked = 1;
		if (asked) {
			failed = 0;
			on_way = entry->request != NULL || entry->deferred || entry->waiting_on != NULL ||
			    !sheets_imports_settled(page, entry, style ? element : NULL, sheets_element_window(page, element), 1, &failed);

			/*
			 * A sheet whose media do not hold when a script first asks blocks none, then or later, and one whose media held
			 * blocks until it is in (asking may free the entry of a style's text, which is not used after).
			 */
			if (on_way && mode == SHEETS_FRAME_BLOCKING && (element->node.flags & DOM_NODE_SHEET_AWAITED) == 0U) {
				on_way = sheets_frame_media_holds(document, element);
				if (on_way)
					element->node.flags |= DOM_NODE_SHEET_AWAITED;
				else
					element->node.flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
			}
			if (on_way)
				*pending = 1;
		}

		/* In, or failed: the link's violation and event, once (the next node is taken first, a handler may change the document). */
		if (mode == SHEETS_FRAME_FIRE && (element->node.flags & DOM_NODE_LINK_LOADED) == 0U &&
		    (entry->sheet != NULL || entry->failed)) {
			settled = 1;
			failed = entry->failed;
			if (!entry->failed && entry->sheet != NULL && css_sheet_import_count(entry->sheet) != 0U) {
				failed = 0;
				settled = sheets_imports_settled(page, entry, style ? element : NULL, window, 1, &failed);
			}
			if (settled) {
				element->node.flags |= DOM_NODE_LINK_LOADED;
				if (entry->refused || entry->violated) {
					judge = element->link_sheet_judge;
					error = sheets_policy_check_snapshot(window, element, entry->location, entry->refused_url, 0,
					    judge != NULL ? judge->policies : 0U,
					    judge != NULL ? judge->has_nonce : 0,
					    judge != NULL ? judge->nonce : NULL,
					    &dummy_refused, NULL, NULL);
					if (error != 0) {
						wb_buffer_release(&base);
						return error;
					}
				}
				error = bind_run_style_violations(window);
				if (error != 0 || window->detached) {
					wb_buffer_release(&base);
					return error;
				}
				error = bind_fire_event(window, &element->node, failed ? "error" : "load", 0, &canceled);
				if (error != 0 || window->detached) {
					wb_buffer_release(&base);
					return error;
				}
			}
		}
	}

	/* None of the style elements imports as the document is now. */
	if (!skipped && !imports) {
		document->style_imports_none = 1;
		document->style_imports_generation = generation;
	}

	/* Succeeded. */
	wb_buffer_release(&base);
	return 0;
}

/* Starts the sheets the links of a frame's document name (its load waits for them). */
int
page_sheets_frame_start(
	struct page *page,
	struct dom_document *document)
{
	int pending;

	/* The links' sheets. */
	return sheets_frame_walk(page, document, NULL, SHEETS_FRAME_START, &pending);
}

/* Tells whether a sheet the links of a frame's document name is still on its way. */
int
page_sheets_frame_pending(
	struct page *page,
	struct dom_document *document)
{
	int pending;

	/* The links' sheets. */
	(void)sheets_frame_walk(page, document, NULL, SHEETS_FRAME_PENDING, &pending);
	return pending;
}

/*
 * Tells whether a sheet a script of a frame's document waits for is on its
 * way (*blocking); the sheets its links name start as page_sheets_frame_start
 * starts them.
 *
 * Returns 0, or ENOMEM.
 */
int
page_sheets_frame_blocking(
	struct page *page,
	struct dom_document *document,
	int *blocking)
{
	int error;

	/* The parser's links and styles. */
	error = sheets_frame_walk(page, document, NULL, SHEETS_FRAME_BLOCKING, blocking);
	return error;
}

/*
 * Tells whether the media of a link or style element of a frame's document
 * hold in its viewport.  One without a media attribute, and one whose frame
 * has no styles to ask, holds.
 */
static int
sheets_frame_media_holds(
	struct dom_document *document,
	const struct dom_element *element)
{
	struct css_engine *engine;
	const struct css_media *chain[CSS_MEDIA_CHAIN_MAX];
	int viewport_width;
	int viewport_height;
	int error;

	/* No media attribute holds, and the frame's styles are not made for it. */
	if (dom_attribute_ascii(element, "media") == NULL || document->view == NULL)
		return 1;

	/* The frame's engine knows its viewport. */
	engine = NULL;
	error = bind_window_child_styles(document->view, &engine, &viewport_width, &viewport_height);
	if (error != 0 || engine == NULL)
		return 1;
	error = page_sheets_element_media(engine, element, chain);
	if (error != 0)
		return 1;

	/* The list decides. */
	return css_engine_media_holds(engine, chain[0]);
}

/* Fires the load (or error) event of the links of a frame's document, and of its style elements that import others, whose sheets are in or failed. */
int
page_sheets_frame_fire(
	struct page *page,
	struct bind_window *window)
{
	int pending;
	int error;

	/* The events queued as the sheets arrived come before the document's own load. */
	error = page_sheets_fire_links(VM_COVER_NONE, page);
	if (error != 0 || window->detached)
		return error;

	/* The links' and the styles' events that none queued. */
	return sheets_frame_walk(page, window->document, window, SHEETS_FRAME_FIRE, &pending);
}

/*
 * Tells the CORS mode a link asks for its sheet with (its crossorigin
 * attribute), and the origin of the document that asks: the frame's window's
 * for a frame's document, the page's otherwise.
 */
static int
sheets_link_mode(
	struct page *page,
	const struct dom_element *element,
	const struct bind_origin **origin)
{
	*origin = element->node.document->view != NULL ? bind_window_origin(element->node.document->view) : &page->origin;
	return page_cors_mode(element);
}

/* Tells the live window an element's document makes its requests from (NULL when absent or detached). */
static struct bind_window *
sheets_element_window(
	const struct page *page,
	const struct dom_element *element)
{
	struct bind_window *window;

	if (element == NULL)
		return page->window != NULL && !page->window->detached ? page->window : NULL;
	window = element->node.document != NULL ? element->node.document->view : NULL;
	if (window == NULL || window->detached)
		return NULL;
	return window;
}

/* Finds a live window of the page by its unique window number (NULL when absent or detached). */
static struct bind_window *
sheets_window_by_number(
	const struct page *page,
	uint64_t number)
{
	struct bind_window *window;

	/* Zero names no window. */
	if (number == 0U)
		return NULL;

	/* Searches the page's window list for a live matching window. */
	for (window = page->windows; window != NULL; window = window->list_next) {
		if (!window->detached && window->number == number)
			return window;
	}

	/* Falls back to the top-level window when it matches directly. */
	if (page->window != NULL && !page->window->detached && page->window->number == number)
		return page->window;

	/* Not found among live windows. */
	return NULL;
}

/*
 * Resolves the live window governing an external sheet entry: by entry->governed
 * when policy-governed, else by entry->owner_window (returning NULL if detached
 * or unknown; never falls back to another window).
 */
static struct bind_window *
sheets_governing_window(
	const struct page *page,
	const struct page_sheet *entry)
{
	struct bind_window *window;

	/* A governed entry resolves strictly to its governing window (or NULL if detached). */
	if (entry->governed != 0U) {
		window = sheets_window_by_number(page, entry->governed);
		return window;
	}

	/* An entry with an originating window resolves strictly to that window. */
	if (entry->owner_window != 0U) {
		window = sheets_window_by_number(page, entry->owner_window);
		return window;
	}

	/* No originating window is known for this entry. */
	return NULL;
}

/* Converts a sheet location into a URL suitable for CSP evaluation (absolute file paths become file: URLs). */
static int
sheets_policy_url(
	const char *location,
	struct wb_buffer *buf,
	const char **out)
{
	int local;
	int error;

	/* Keeps non-path URLs as written; converts local absolute paths to file: URLs. */
	*out = location;
	if (location == NULL)
		return 0;
	local = wb_os_path_is_absolute(location);
	if (!local)
		return 0;
	error = net_url_from_file_path(location, buf);
	if (error != 0)
		return error;
	*out = wb_buffer_string(buf);

	/* Succeeded: *out names a URL string. */
	return 0;
}

/*
 * Checks a stylesheet URL (or a redirect from location to reached) against
 * window's style-src-elem Content-Security-Policy, optionally using a saved
 * policy count and nonce snapshot captured at request time.  When quiet is
 * zero, reports violations with document as the event target.  Returns 0, or
 * ENOMEM (failing closed with *refused = 1).
 */
static int
sheets_policy_check_snapshot(
	struct bind_window *window,
	struct dom_element *element,
	const char *location,
	const char *reached,
	int quiet,
	size_t policies,
	int has_nonce,
	const char *nonce,
	int *refused,
	int *violated,
	int *by_nonce)
{
	struct bind_csp_request request;
	struct wb_buffer loc_buf;
	struct wb_buffer reach_buf;
	struct vm_heap *heap;
	struct vm_cell *root;
	const char *loc_url;
	const char *reach_url;
	int allowed;
	int did_violate;
	int rooted;
	int error;

	/* Defaults to allowed when no live window carries policies. */
	if (refused != NULL)
		*refused = 0;
	if (violated != NULL)
		*violated = 0;
	if (by_nonce != NULL)
		*by_nonce = 0;
	if (window == NULL || window->detached || window->csp_count == 0 || location == NULL)
		return 0;

	/* Normalizes local file paths to file: URLs before asking the policy engine. */
	wb_buffer_init(&loc_buf);
	wb_buffer_init(&reach_buf);
	loc_url = NULL;
	reach_url = NULL;
	error = sheets_policy_url(location, &loc_buf, &loc_url);
	if (error == 0 && reached != NULL)
		error = sheets_policy_url(reached, &reach_buf, &reach_url);
	if (error != 0) {
		wb_buffer_release(&reach_buf);
		wb_buffer_release(&loc_buf);
		if (refused != NULL)
			*refused = 1;
		return error;
	}

	/* Roots element across non-quiet violation event allocation. */
	heap = NULL;
	root = NULL;
	rooted = 0;
	if (!quiet && element != NULL && element->node.document != NULL) {
		heap = element->node.document->heap;
		root = &element->node.cell;
		error = vm_heap_add_root(heap, &root);
		if (error != 0) {
			wb_buffer_release(&reach_buf);
			wb_buffer_release(&loc_buf);
			if (refused != NULL)
				*refused = 1;
			return error;
		}
		rooted = 1;
	}

	/* Evaluates style-src-elem against the policy set with document as the violation target. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_STYLE_ELEM;
	request.element = element;
	request.target_document = 1;
	request.quiet = quiet;
	request.policies = policies;
	request.has_nonce = has_nonce;
	request.nonce = nonce;
	did_violate = 0;
	request.violated = &did_violate;
	request.by_nonce = by_nonce;
	if (reach_url != NULL) {
		request.url = reach_url;
		request.asked = loc_url;
		request.redirected = 1;
	} else {
		request.url = loc_url;
	}
	allowed = 0;
	error = bind_csp_check(window, &request, &allowed, NULL);
	if (rooted)
		vm_heap_remove_root(heap, &root);
	wb_buffer_release(&reach_buf);
	wb_buffer_release(&loc_buf);
	if (error != 0) {
		if (refused != NULL)
			*refused = 1;
		return error;
	}
	if (refused != NULL)
		*refused = !allowed;
	if (violated != NULL)
		*violated = did_violate;

	/* Succeeded: decision recorded. */
	return 0;
}

/*
 * Checks a stylesheet URL (or a redirect from location to reached) against
 * window's current style-src-elem Content-Security-Policy.
 */
static int
sheets_policy_check(
	struct bind_window *window,
	struct dom_element *element,
	const char *location,
	const char *reached,
	int quiet,
	int *refused,
	int *violated,
	int *by_nonce)
{
	int error;

	/* Evaluates against all current policies using the element's live nonce when needed. */
	error = sheets_policy_check_snapshot(window, element, location, reached, quiet, 0U, 0, NULL, refused, violated, by_nonce);
	if (error != 0)
		return error;

	/* Succeeded: decision recorded. */
	return 0;
}

/*
 * Queues an @import Content-Security-Policy violation for delivery on the page
 * thread (up to PAGE_SHEET_VIOLATIONS_MAX; past that limit logs to console only).
 */
static int
sheets_queue_import_violation(
	struct page *page,
	struct bind_window *window,
	const char *location,
	const char *reached)
{
	struct page_sheet_violation item;
	struct wb_buffer message;
	int error;

	/* Nothing to queue without a live governed window. */
	if (window == NULL || window->detached || window->csp_count == 0 || location == NULL)
		return 0;

	/* Caps queued @import violation events to bound memory; reports overflow to console only. */
	if (page->sheet_violations.count >= PAGE_SHEET_VIOLATIONS_MAX) {
		wb_buffer_init(&message);
		error = wb_buffer_printf(&message, "Refused to load the stylesheet '%s' because it violates Content Security Policy.", location);
		if (error == 0)
			bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
		wb_buffer_release(&message);
		return 0;
	}

	/* Duplicates the URLs so the queued entry owns its storage until drained. */
	item.window_number = window->number;
	item.location = strdup(location);
	item.reached = reached != NULL ? strdup(reached) : NULL;
	if (item.location == NULL || (reached != NULL && item.reached == NULL)) {
		free(item.location);
		free(item.reached);
		return ENOMEM;
	}
	error = wb_vector_push(&page->sheet_violations, &item);
	if (error != 0) {
		free(item.location);
		free(item.reached);
		return error;
	}

	/* Succeeded: the @import violation is queued. */
	return 0;
}

/* Tells each of the page's windows of a violation its base element caused (bind_base_policy_tell).  0 or ENOMEM. */
static int
sheets_tell_base_policies(
	struct page *page)
{
	struct bind_window *window;
	int error;

	/* The page's own window, then every other that lives. */
	error = bind_base_policy_tell(page->window);
	for (window = page->windows; window != NULL && error == 0; window = window->list_next)
		error = bind_base_policy_tell(window);
	return error;
}

/*
 * Drains queued @import Content-Security-Policy violations on the page thread,
 * reporting each to its governing window's console and dispatching its
 * securitypolicyviolation event.
 */
static int
sheets_fire_import_violations(
	struct vm_cover cover,
	struct page *page)
{
	struct page_sheet_violation *items;
	struct page_sheet_violation violation;
	struct bind_window *window;
	size_t count;
	int dummy_refused;
	int error;

	/* Nothing queued. */
	count = page->sheet_violations.count;
	if (count == 0)
		return 0;

	/* Pops each entry from the front before firing so listeners cannot replay it. */
	error = 0;
	while (count > 0 && page->sheet_violations.count != 0 && error == 0) {
		items = page->sheet_violations.items;
		violation = items[0];
		count--;
		page->sheet_violations.count--;
		if (page->sheet_violations.count != 0)
			memmove(items, items + 1, page->sheet_violations.count * sizeof(*items));
		window = sheets_window_by_number(page, violation.window_number);
		if (window != NULL && !window->detached) {
			error = sheets_policy_check(window, NULL, violation.location, violation.reached, 0, &dummy_refused, NULL, NULL);
			if (error == 0 && !window->detached)
				error = bind_run_style_violations(window);
			if (error == 0 && !window->detached)
				error = bind_checkpoint_covered(cover, window);
			if (error == 0 && window != page->window && page->window != NULL && !page->window->detached)
				error = bind_checkpoint_covered(cover, page->window);
		}
		free(violation.location);
		free(violation.reached);
	}
	if (error != 0)
		return error;

	/* Succeeded: queued @import violations were delivered. */
	return 0;
}

/*
 * Marks a <link> or <style> element as settled and queues its load or error
 * event, carrying violation metadata when its external entry broke CSP.
 */
static int
sheets_queue_link_event(
	struct page *page,
	struct dom_element *element,
	const struct page_sheet *entry,
	int failed)
{
	struct sheets_link_judge *judge;
	struct page_link_event event;
	int error;

	/* Fills event fields; entries that violated CSP also record URLs and request-time snapshot to report before load/error. */
	memset(&event, 0, sizeof(event));
	event.element = element;
	event.failed = failed;
	if (entry != NULL && (entry->refused || entry->violated) && entry->location != NULL) {
		event.tell = 1;
		if (entry->refused_url != NULL) {
			event.redirected = 1;
			event.url = strdup(entry->refused_url);
			event.asked = strdup(entry->location);
			if (event.url == NULL || event.asked == NULL) {
				free(event.url);
				free(event.asked);
				return ENOMEM;
			}
		} else {
			event.url = strdup(entry->location);
			if (event.url == NULL)
				return ENOMEM;
		}
		if (element != NULL && element->link_sheet_judge != NULL) {
			judge = element->link_sheet_judge;
			event.policies = judge->policies;
			event.has_nonce = judge->has_nonce;
			if (judge->nonce != NULL) {
				event.nonce = strdup(judge->nonce);
				if (event.nonce == NULL) {
					free(event.url);
					free(event.asked);
					return ENOMEM;
				}
			}
		}
	}

	/* Pushes before setting DOM_NODE_LINK_LOADED so OOM does not lose the event. */
	error = wb_vector_push(&page->link_events, &event);
	if (error != 0) {
		free(event.url);
		free(event.asked);
		free(event.nonce);
		return error;
	}
	element->node.flags |= DOM_NODE_LINK_LOADED;

	/* Succeeded: the event is queued. */
	return 0;
}

/* Evaluates saved CSP hop rules against a reached URL string, failing closed on parse error. */
static int
sheets_rules_refuse(
	const char *rules,
	const char *reached,
	int *refused)
{
	struct wb_buffer url_buf;
	struct net_url parsed;
	const char *check_url;
	int error;

	/* Empty rules refuse nothing. */
	*refused = 0;
	if (rules == NULL || rules[0] == '\0')
		return 0;

	/* Normalizes and parses the reached URL before evaluating hop rules. */
	wb_buffer_init(&url_buf);
	check_url = NULL;
	error = sheets_policy_url(reached, &url_buf, &check_url);
	if (error != 0) {
		wb_buffer_release(&url_buf);
		*refused = 1;
		return error;
	}
	memset(&parsed, 0, sizeof(parsed));
	error = net_url_parse(check_url, strlen(check_url), NULL, &parsed);
	wb_buffer_release(&url_buf);
	if (error != 0) {
		net_url_release(&parsed);
		*refused = 1;
		return 0;
	}
	*refused = bind_csp_hop_refused(rules, &parsed);
	net_url_release(&parsed);

	/* Succeeded: *refused says whether the saved hop rules reject reached. */
	return 0;
}

/*
 * Judges the URL an external sheet's redirects stopped at or reached against
 * its governing window's Content-Security-Policy (style-src-elem).
 *
 * When is_eperm is nonzero the network layer already stopped the redirect
 * against entry->rules.  Otherwise a reached URL that differs from
 * entry->location is checked against entry->rules (for nonce-exempted links)
 * or the governing window's policies (including report-only).  Records
 * refusal/violation metadata on entry and queues an @import violation when
 * entry originated from CSS.  Returns 0, EPERM when refused, or ENOMEM.
 */
static int
sheets_judge_reached(
	struct page *page,
	struct page_sheet *entry,
	const char *reached,
	int is_eperm)
{
	struct bind_window *window;
	char *copy;
	int differs;
	int is_css;
	int refused;
	int violated;
	int error;

	/* Ungoverned entries and empty URLs need no redirect check. */
	if (entry->governed == 0U || reached == NULL || reached[0] == '\0') {
		if (is_eperm)
			return EPERM;
		return 0;
	}

	/* When the request was not stopped by hop_check, ignore non-redirected arrivals. */
	if (!is_eperm) {
		differs = strcmp(entry->location, reached);
		if (differs == 0)
			return 0;
	}

	/* Evaluates refusal and violation state according to stop reason, nonce exemption, and window state. */
	window = sheets_governing_window(page, entry);
	refused = 0;
	violated = 0;
	if (is_eperm) {
		refused = 1;
		violated = 1;
	} else if (entry->admitted_by_nonce) {
		error = sheets_rules_refuse(entry->rules, reached, &refused);
		if (error != 0) {
			entry->refused = 1;
			return error;
		}
		if (refused)
			violated = 1;

		/* With multiple policies, another (e.g. report-only) policy may still violate on redirect. */
		if (!violated && window != NULL && window->csp_count > 1U)
			violated = 1;
	} else if (window != NULL) {
		/* Non-nonce entry: check both enforced and report-only policies quietly. */
		error = sheets_policy_check(window, NULL, entry->location, reached, 1, &refused, &violated, NULL);
		if (error != 0) {
			entry->refused = 1;
			return error;
		}
	} else {
		/* Governing window detached: still enforce saved hop rules against prefetched redirects. */
		error = sheets_rules_refuse(entry->rules, reached, &refused);
		if (error != 0) {
			entry->refused = 1;
			return error;
		}
	}

	/* Records refusal and/or violation metadata and queues @import violations when applicable. */
	if (refused)
		entry->refused = 1;
	if (violated)
		entry->violated = 1;
	if (refused || violated) {
		copy = strdup(reached);
		if (copy == NULL)
			return ENOMEM;
		free(entry->refused_url);
		entry->refused_url = copy;
		is_css = 0;
		if (entry->initiator != NULL)
			is_css = strcmp(entry->initiator, "css") == 0;
		if (is_css && !entry->import_told && window != NULL) {
			error = sheets_queue_import_violation(page, window, entry->location, entry->refused_url);
			if (error != 0)
				return error;
			entry->import_told = 1;
		}
	}

	/* Refused by policy. */
	if (refused)
		return EPERM;

	/* Succeeded: the redirect target is allowed. */
	return 0;
}

/*
 * Populates a sheet request's CORS options and Content-Security-Policy
 * redirect rules (NULL when neither applies): for CORS, the asking origin
 * and credentials; for governed sheets, hop_check and hop_rules.
 */
static const struct net_send *
sheets_send(
	const struct page_sheet *entry,
	struct net_send *send,
	char *header,
	size_t size)
{
	int has_rules;
	int same_origin;

	/* Neither CORS nor redirect rules: a plain no-cors fetch. */
	has_rules = entry->rules != NULL && entry->rules[0] != '\0';
	if (entry->mode == PAGE_CORS_NONE && !has_rules)
		return NULL;

	/* Populates CORS headers/credentials and/or CSP redirect hop rules while preserving NET_FETCH_STYLE. */
	memset(send, 0, sizeof(*send));
	send->keep_kind = 1;
	if (entry->mode != PAGE_CORS_NONE) {
		snprintf(header, size, "Origin: %s\r\n", entry->origin.text);
		send->headers = header;
		send->mode = NET_MODE_CORS;
		if (entry->mode == PAGE_CORS_ANONYMOUS) {
			same_origin = bind_origin_owns_url(&entry->origin, entry->location);
			send->credentials = same_origin ? NET_CREDENTIALS_SAME_ORIGIN : NET_CREDENTIALS_OMIT;
		}
	}
	if (has_rules) {
		send->hop_check = bind_csp_hop_refused;
		send->hop_rules = entry->rules;
	}

	/* Succeeded: send options populated. */
	return send;
}

/*
 * Fails a CORS sheet whose response does not let the asking origin read it,
 * as any CORS request fails then, and says so in the console.  Returns 0
 * for a sheet that may be used, EACCES otherwise.
 */
static int
sheets_cors_check(
	struct page *page,
	struct page_sheet *entry)
{
	struct wb_buffer message;

	/* A no-cors sheet, or one of the asking origin, needs no leave. */
	if (entry->mode == PAGE_CORS_NONE || (entry->final_url != NULL && bind_origin_owns_response(&entry->origin, entry->final_url, entry->origin_changes)))
		return 0;
	if (page_cors_allows_origin(entry->origin_tainted ? "null" : entry->origin.text, entry->headers, entry->headers_length, entry->mode == PAGE_CORS_CREDENTIALS))
		return 0;

	/* The console's line. */
	if (page->window != NULL) {
		wb_buffer_init(&message);
		if (wb_buffer_printf(&message, "Access to the style sheet at %s from origin %s was blocked: the response does not allow it (Access-Control-Allow-Origin)",
		    entry->location, entry->origin.text) == 0)
			bind_console(page->window, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
		wb_buffer_release(&message);
	}
	return EACCES;
}

/*
 * Returns the URL a sheet's URLs and imports are written against: for one
 * from the web, where its redirects ended; its location otherwise, or the
 * base of a text entry made from an edited sheet (NULL for a <style>'s).
 */
static const char *
sheets_base_url(
	const struct page_sheet *entry)
{
	/* No location of its own. */
	if (entry->location == NULL)
		return entry->base;

	/* A web one that came; a local file is named by its path, which its location is. */
	if (entry->final_url != NULL && net_loader_takes(entry->location))
		return entry->final_url;

	/* Not redirected, as far as is known. */
	return entry->location;
}

/*
 * Returns the base URL of the external sheet of a location, or the location
 * when the table has none.  One location fetched in several CORS modes is
 * taken to have been redirected alike.
 */
static const char *
sheets_key_base(
	const struct page *page,
	const char *location)
{
	const struct page_sheet *entry;
	size_t index;
	int differs;

	/* Each external sheet that came. */
	for (index = 0; index < page->sheets.count; index++) {
		entry = *(struct page_sheet *const *)wb_vector_at(&page->sheets, index);
		if (entry->location == NULL || entry->final_url == NULL)
			continue;
		differs = strcmp(entry->location, location);
		if (differs == 0)
			return sheets_base_url(entry);
	}

	/* Not one of the table's. */
	return location;
}

/*
 * Keeps where an external sheet came from (the URL it ended at after its
 * redirects) and its response's headers: what a link's CSSOM sheet needs
 * to know whether the linking document's origin may read the sheet's
 * rules.  Out of memory, what is not kept reads as another origin's.
 */
static void
sheets_origin(
	struct page_sheet *entry,
	const char *final_url,
	int origin_changes,
	int origin_tainted,
	const char *headers,
	size_t length)
{
	/* What an earlier response left. */
	free(entry->final_url);
	free(entry->headers);
	entry->headers = NULL;
	entry->headers_length = 0;

	/* The place, the way there, and the headers. */
	entry->final_url = strdup(final_url);
	entry->origin_changes = origin_changes;
	entry->origin_tainted = origin_tainted;
	if (headers != NULL && length != 0) {
		entry->headers = malloc(length);
		if (entry->headers != NULL) {
			memcpy(entry->headers, headers, length);
			entry->headers_length = length;
		}
	}
}

/*
 * Finds or makes the text entry for the text a page's own link's CSSOM
 * sheet was edited to (a <style> element's sheet is kept the same way),
 * its URLs and imports resolved against base, where the link's sheet
 * came from.  units is handed over when a new entry is made.
 */
static int
sheets_edited_entry(
	struct page *page,
	struct wb_units *units,
	const char *base,
	struct page_sheet **found)
{
	struct page_sheet *entry;
	struct page_sheet *candidate;
	struct sheets_resolving resolving;
	uint32_t hash;
	size_t index;
	int quirks;
	int error;

	/* An entry made before from the same text and base. */
	hash = wb_hash_units(units->data, units->length);
	for (index = 0; index < page->sheets.count; index++) {
		candidate = *(struct page_sheet **)wb_vector_at(&page->sheets, index);
		if (candidate->location != NULL || candidate->base == NULL || candidate->hash != hash || candidate->length != units->length)
			continue;
		if (strcmp(candidate->base, base) != 0)
			continue;
		if (units->length != 0 && memcmp(candidate->text, units->data, units->length * sizeof(uint16_t)) != 0)
			continue;
		candidate->used = page->styling;
		*found = candidate;
		return 0;
	}

	/* Otherwise a new entry that keeps the text and where its URLs are against. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->base = strdup(base);
	if (entry->base == NULL) {
		free(entry);
		return ENOMEM;
	}
	entry->text = units->data;
	entry->length = units->length;
	entry->hash = hash;
	entry->page = page;
	entry->used = page->styling;
	wb_units_init(units);

	/* The parsed sheet, its URLs against the link's sheet's location. */
	quirks = sheets_quirks(page);
	error = css_sheet_create_quirks(&entry->sheet, page->heap, entry->text, entry->length, quirks);
	if (error == 0) {
		resolving.page = page;
		resolving.location = entry->base;
		error = sheets_resolve_urls(&resolving, entry->sheet);
		if (error != 0) {
			css_sheet_destroy(entry->sheet);
			entry->sheet = NULL;
		}
	}
	if (error == ENOMEM) {
		sheets_free(entry);
		return error;
	}

	/* Any other failure leaves the entry without a sheet. */
	if (error != 0)
		entry->failed = 1;
	error = wb_vector_push(&page->sheets, &entry);
	if (error != 0) {
		sheets_free(entry);
		return error;
	}
	*found = entry;
	return 0;
}

/*
 * Adds the text a frame's link's or @import's CSSOM sheet was edited to: parsed
 * for this engine alone and owned by it, so the page's table keeps nothing of
 * it, its URLs and imports resolved against location, the one the sheet came
 * from (a text that does not parse adds nothing).  depth, within and import are
 * as sheets_add_loaded's.
 */
static int
sheets_add_edited_owned(
	struct page *page,
	struct css_engine *engine,
	struct page_sheet *import_entry,
	struct dom_element *owner,
	const char *location,
	const struct wb_units *units,
	const struct css_media **chain,
	size_t depth,
	size_t within,
	size_t import,
	struct bind_sheet_waits *waits,
	struct bind_style_sheet *cssom,
	struct bind_window *window)
{
	struct sheets_resolving resolving;
	struct css_sheet *sheet;
	size_t layered;
	int quirks;
	int error;

	/* The parsed sheet, its URLs against the link's sheet's location. */
	quirks = sheets_quirks(page);
	error = css_sheet_create_quirks(&sheet, page->heap, units->data, units->length, quirks);
	if (error != 0)
		return error == ENOMEM ? error : 0;
	resolving.page = page;
	resolving.location = location;
	resolving.fragment = 0;
	error = sheets_resolve_urls(&resolving, sheet);
	if (error != 0) {
		css_sheet_destroy(sheet);
		return error == ENOMEM ? error : 0;
	}

	/* The sheets it imports, then its own rules, which the engine owns from here. */
	layered = 0;
	error = css_engine_layers_begin(engine, sheet, chain, depth, within, import, &layered);
	if (error == 0)
		error = sheets_add_imports(page, engine, import_entry, owner, sheet, location, 0, chain, depth, layered, waits, cssom, window);
	if (error == 0)
		error = css_engine_add_owned(engine, sheet, chain, depth, layered);
	if (error != 0) {
		css_engine_layers_drop(engine, layered);
		css_sheet_destroy(sheet);
		return error;
	}

	/* Succeeded: the engine has the sheet. */
	return 0;
}

/*
 * Adds the sheet of a <link> that names the external entry: the sheet as
 * fetched, or, when the link's CSSOM sheet was edited, the text it was
 * edited to; nothing when the CSSOM disabled it.
 */
static int
sheets_add_link_sheet(
	struct page *page,
	struct css_engine *engine,
	struct dom_element *element,
	struct page_sheet *entry,
	const struct css_media **chain,
	struct bind_sheet_waits *waits)
{
	struct page_sheet *edited;
	struct bind_style_sheet *cssom;
	struct bind_window *window;
	struct wb_units units;
	enum bind_sheet_use use;
	int error;

	/* What the CSSOM made of the link's sheet. */
	window = sheets_element_window(page, element);
	wb_units_init(&units);
	error = bind_link_sheet_use(element, entry->location, &units, &use, &cssom);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}
	entry->used = page->styling;
	if (engine != page->css)
		entry->frame = 1;
	if (use == BIND_SHEET_DISABLED) {
		wb_units_release(&units);
		return 0;
	}
	if (use == BIND_SHEET_ORIGINAL) {
		wb_units_release(&units);
		return sheets_add_loaded(page, engine, entry, NULL, NULL, chain, 1, 0, 0, waits, cssom, window);
	}

	/* Preserves remembered @import decisions from the original external sheet when CSSOM edits kept them intact. */
	if (element->style_imports == NULL && cssom != NULL && !cssom->imports_changed && entry->imports.count != 0U) {
		error = sheets_seed_element_imports(element, &entry->imports, window);
		if (error != 0) {
			wb_units_release(&units);
			return error;
		}
	}

	/* A frame's edited sheet is its engine's own. */
	if (engine != page->css) {
		error = sheets_add_edited_owned(page, engine, NULL, element, sheets_base_url(entry), &units, chain, 1, 0, 0, waits, cssom, window);
		wb_units_release(&units);
		return error;
	}

	/* The page's edited sheet is a text entry, kept like a <style> element's. */
	error = sheets_edited_entry(page, &units, sheets_base_url(entry), &edited);
	wb_units_release(&units);
	if (error != 0)
		return error;
	return sheets_add_loaded(page, engine, edited, NULL, element, chain, 1, 0, 0, NULL, cssom, window);
}

/*
 * The host's callback for the CSSOM sheet of a <link> of a document (struct
 * bind_host's link_sheet_state): what the sheet it names is now, fetched
 * when it is new (a sheet read at once is there when this returns).  It is
 * called from the thread that runs the document's scripts, never from the
 * style thread.
 */
int
page_sheets_link_state(
	void *context,
	struct dom_element *element,
	struct bind_link_state *state)
{
	struct page *page;
	struct bind_window *elem_window;
	struct page_sheet *entry;
	struct net_url url;
	struct wb_buffer base;
	const char *text;
	struct wb_buffer location;
	int failed;
	int settled;
	int error;

	/* A link that names no sheet in use has none. */
	page = page_of_document(context, element->node.document);
	state->status = BIND_LINK_NONE;
	if (page->base == NULL)
		return 0;

	/* The document's base URL: the page's, or a frame document's own. */
	wb_buffer_init(&base);
	wb_buffer_init(&location);
	error = 0;
	if (element->node.document == page->document) {
		error = page_document_base(page, &text);
		if (error == 0)
			error = wb_buffer_append(&base, text, strlen(text));
	} else {
		error = bind_reflection_base(element->node.document, &url);
		if (error == 0) {
			error = net_url_serialize(&url, 1, &base);
			net_url_release(&url);
		}
	}
	if (error == 0)
		error = sheets_link_location(element, wb_buffer_string(&base), &location);
	wb_buffer_release(&base);
	if (error != 0) {
		wb_buffer_release(&location);
		return error == ENOMEM ? error : 0;
	}

	/* The location's sheet, fetched when it is new. */
	entry = NULL;
	elem_window = sheets_element_window(page, element);
	error = sheets_link_external(page, element, wb_buffer_string(&location), elem_window, 0, &entry);
	wb_buffer_release(&location);
	if (error != 0)
		return error == ENOMEM ? error : 0;

	/* On its way, or waiting for a sheet it imports (those start now). */
	state->status = BIND_LINK_PENDING;
	if (entry->sheet == NULL && !entry->failed)
		return 0;
	failed = 0;
	if (entry->sheet != NULL) {
		settled = sheets_imports_settled(page, entry, NULL, elem_window, 1, &failed);
		if (!settled) {
			error = sheets_start_imports(page, entry, NULL, elem_window, 1);
			if (error != 0)
				return error;
			failed = 0;
			settled = sheets_imports_settled(page, entry, NULL, elem_window, 1, &failed);
		}
		if (!settled)
			return 0;
	}

	/* Came, or failed; the document may read the rules of its own origin's sheet, or of one that allowed it. */
	state->status = entry->failed ? BIND_LINK_FAILED : BIND_LINK_LOADED;
	state->location = entry->location;
	state->bytes = entry->bytes;
	state->length = entry->bytes_length;
	state->clean = sheets_readable(entry, element->node.document);
	return 0;
}

/*
 * The host's callback for the CSSOM sheet of an @import rule (struct
 * bind_host's import_sheet_state): what the sheet url names is now, against
 * base (NULL: a <style> element's own rule), fetched when it is new, as the
 * cascade fetches it.  Whether the document may read its rules is judged by
 * the document's origin and where the sheet came from, not by the importing
 * sheet.  It is called from the thread that runs the document's scripts.
 */
int
page_sheets_import_state(
	void *context,
	struct dom_element *element,
	const char *base,
	const char *url,
	struct bind_link_state *state,
	struct wb_buffer *href)
{
	struct page *page;
	struct page_sheet *entry;
	struct wb_buffer held;
	struct wb_buffer location;
	int error;

	/* Nothing without a page's location. */
	page = page_of_document(context, element->node.document);
	state->status = BIND_LINK_NONE;
	if (page->base == NULL)
		return 0;

	/* Where the URL is, as the cascade reads it. */
	wb_buffer_init(&held);
	wb_buffer_init(&location);
	error = sheets_import_base(page, element, base, &held);
	if (error == 0)
		error = sheets_import_location(wb_buffer_string(&held), url, &location);
	wb_buffer_release(&held);
	if (error != 0) {
		wb_buffer_release(&location);
		return error == ENOMEM ? error : 0;
	}

	/* The location's sheet (a no-cors fetch, as every import's), reusing a remembered import or judging once when new. */
	entry = sheets_import_find_remembered(page, element, base, wb_buffer_string(&location), sheets_element_window(page, element));
	error = 0;
	if (entry == NULL)
		error = sheets_external(page, wb_buffer_string(&location), PAGE_CORS_NONE, NULL, NULL, 0, sheets_element_window(page, element), NULL, "css", 0, &entry);
	wb_buffer_release(&location);
	if (error != 0)
		return error == ENOMEM ? error : 0;

	/* On its way. */
	state->status = BIND_LINK_PENDING;
	if (entry->sheet == NULL && !entry->failed)
		return 0;

	/* Came, or failed. */
	state->status = entry->failed ? BIND_LINK_FAILED : BIND_LINK_LOADED;
	state->location = entry->location;
	state->bytes = entry->bytes;
	state->length = entry->bytes_length;
	state->clean = sheets_readable(entry, element->node.document);

	/* The URL the CSSOM shows is the one the rule asked, not where a redirect ended. */
	error = sheets_import_href(entry->location, href);
	if (error == ENOMEM)
		return error;

	/* Succeeded: the sheet's state. */
	return 0;
}

/* Copies the base URL an @import of a <style> element's own rule is written against (base, the importing sheet's key in the page's table, when it has one). */
static int
sheets_import_base(
	struct page *page,
	const struct dom_element *element,
	const char *base,
	struct wb_buffer *out)
{
	struct net_url url;
	const char *text;
	int error;

	/* Where the importing sheet came from. */
	if (base != NULL) {
		error = wb_buffer_append_string(out, sheets_key_base(page, base));
		return error;
	}

	/* A frame document's base is its own. */
	if (element->node.document != page->document) {
		error = bind_reflection_base(element->node.document, &url);
		if (error != 0)
			return error;
		error = net_url_serialize(&url, 1, out);
		net_url_release(&url);
		return error;
	}

	/* The element's base, as noted for its epoch; the document's now otherwise. */
	text = page_base_of(page, element);
	if (text == NULL) {
		error = page_document_base(page, &text);
		if (error != 0)
			return error;
	}
	error = wb_buffer_append_string(out, text);

	/* Succeeded: the base is copied. */
	return error;
}

/*
 * Appends the location an @import's URL names against base, resolved in the two
 * steps the cascade takes: first as the importing sheet's URLs are resolved
 * (sheets_resolve_url), then as an import is.  EINVAL for a URL that names
 * nothing.
 */
static int
sheets_import_location(
	const char *base,
	const char *url,
	struct wb_buffer *location)
{
	struct wb_buffer resolved;
	const char *text;
	size_t lead;
	int blank;
	int error;

	/* An empty URL names no sheet (the cascade skips it too). */
	blank = page_url_blank(url);
	if (blank)
		return EINVAL;

	/* A fragment alone stays as written, and so does a URL that does not resolve. */
	lead = 0;
	while (url[lead] != '\0' && (unsigned char)url[lead] <= 0x20U)
		lead++;
	wb_buffer_init(&resolved);
	text = url;
	if (url[lead] != '#') {
		if (strpbrk(url, "?#") != NULL)
			error = page_resolve_document(base, url, &resolved);
		else
			error = page_resolve_location(base, url, &resolved);
		if (error == ENOMEM) {
			wb_buffer_release(&resolved);
			return error;
		}
		if (error == 0)
			text = wb_buffer_string(&resolved);
	}
	error = page_resolve_location(base, text, location);
	wb_buffer_release(&resolved);

	/* Reports 0, or why the URL names no location. */
	return error;
}

/* Appends the URL of an external sheet's location, without a fragment. */
static int
sheets_import_href(
	const char *location,
	struct wb_buffer *href)
{
	struct net_url url;
	int local;
	int error;

	/* A local file's path is named by its file: URL. */
	local = wb_os_path_is_absolute(location);
	if (local) {
		error = net_url_from_file_path(location, href);
		return error;
	}

	/* Any other location is a URL already. */
	error = net_url_parse(location, strlen(location), NULL, &url);
	if (error != 0)
		return error;
	error = net_url_serialize(&url, 1, href);
	net_url_release(&url);

	/* Reports 0, or ENOMEM. */
	return error;
}

/*
 * Tells whether a document may read the rules of an external sheet: the sheet
 * is of the document's origin (where it came from, and every redirect on the
 * way), or, for one a link asked for with CORS, its response allowed the
 * document's origin.  A no-cors sheet's headers are not looked at, so an
 * Access-Control-Allow-Origin alone does not make it readable.
 */
static int
sheets_readable(
	const struct page_sheet *entry,
	const struct dom_document *document)
{
	const struct bind_origin *origin;
	int owned;
	int allowed;

	/* A document without a window has no origin to judge by. */
	if (document->view == NULL)
		return 0;
	origin = bind_window_origin(document->view);
	owned = 0;
	if (entry->final_url != NULL)
		owned = bind_origin_owns_response(origin, entry->final_url, entry->origin_changes);
	if (owned)
		return 1;

	/* Only a link with a crossorigin attribute is a CORS fetch; its mode says which answer lets it read. */
	if (entry->mode == PAGE_CORS_NONE)
		return 0;
	allowed = page_cors_allows_origin(entry->origin_tainted ? "null" : origin->text, entry->headers, entry->headers_length, entry->mode == PAGE_CORS_CREDENTIALS);

	/* Succeeded: whether the response allowed the origin. */
	return allowed;
}
