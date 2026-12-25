/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Computes styles in initial child Documents without a page host. */

#include "bind/internal.h"
#include "base/stats.h"
#include "base/watch.h"
#include "css/css.h"

#include "net/net.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* What a size in device pixels may fall short of a whole pixel by and still count as it (as the frame's layout rounds). */
#define STYLE_CONTEXT_PIXEL_SLACK 1e-6

/*
 * A kept engine is made again when it has grown much past one set of its
 * styles (the values it keeps stay until it goes): by this much more than that
 * set, for one frame; or, when the engines of all the frames of the process
 * have grown past the total, by the least growth and half of that set.
 */
#define STYLE_CONTEXT_GROWTH_MAX	(4ULL * 1024ULL * 1024ULL)
#define STYLE_CONTEXT_GROWTH_TOTAL_MAX	(32ULL * 1024ULL * 1024ULL)
#define STYLE_CONTEXT_GROWTH_TOTAL_MIN	(1ULL * 1024ULL * 1024ULL)

/*
 * One shadow tree whose sheets a cascade holds: its root (compared only, never read), the stamp of its set of sheets when they
 * were collected, and what of them reaches past the tree (CSS_SHEET_WIDE_*), which keeps them from being taken in or out
 * alone.
 */
struct style_context_tree {
	const struct dom_node *root;
	uint64_t stamp;
	unsigned wide;
};

/*
 * A place in the order a walk adds sheets in: the style or link element and the root of its tree (element NULL: the sheets the
 * root adopted, at its end).  Both are compared only, never read.
 */
struct style_context_place {
	const struct dom_node *root;
	const struct dom_element *element;
};

/* The shadow trees of a cascade, a table of open addressing by their roots (capacity places, a power of two; count taken). */
struct style_context_trees {
	struct style_context_tree *entries;
	size_t capacity;
	size_t count;
};

/* A sheet collected from a tree, until the cascade takes it in: the sheet (held that long), its media, its element and tree. */
struct style_context_pending {
	struct css_sheet *sheet;
	const struct css_media *media;
	struct dom_element *owner;
	/* The shadow root that adopted it (NULL: the element's own tree). */
	struct dom_node *scope;
};

/*
 * One walk of a Document's trees that collects sheets: all of them into a new cascade, or those of the shadow trees whose
 * sets changed since a cascade collected them.
 */
struct style_context_gathering {
	struct bind_style_context *context;
	struct bind_window *window;
	/* The trees the cascade has (NULL: it is new, and every sheet goes straight into its engine). */
	const struct style_context_trees *before;
	/* The shadow trees met by the walk, which the cascade keeps. */
	struct style_context_trees *trees;
	/* The sheets of the changed trees (struct style_context_pending), when before is set. */
	struct wb_vector pending;
	/* Every place a sheet is added in, in order (struct style_context_place). */
	struct wb_vector order;
	/* The tree being walked (the document's node, or a shadow root), and whether its sheets are collected. */
	struct dom_node *root;
	int take;
};

/* One Window owns this C cache; the engine holds the sheets it was made with. */
struct bind_style_context {
	struct css_engine *engine;
	/* The window whose table of parsed sheets the cascade takes them from. */
	struct bind_window *window;
	/* Set for a cascade made to verify: it takes sheets from the window's table and puts none there. */
	int verification;
	uint32_t generation;
	uint32_t sheets_generation;
	/* The sheets of its links still on their way when it was made: it is made again when one of them comes. */
	struct bind_sheet_waits waits;
	struct vm_heap *heap;
	struct net_url base;
	int has_base;
	/* The base URL written out without its fragment (empty without one): what the links resolve against and the shared sheets are told apart by. */
	struct wb_buffer base_text;
	/* The color schemes the Document's color-scheme meta asked for when it was last read (CSS_COLOR_SCHEME_ bits, 0: none). */
	unsigned scheme_bits;
	/* The Document it was made of (compared only). */
	const struct dom_document *document;
	/* The engine's size at the first change after it was made (one set of its styles; 0: not yet), and how far it has grown since. */
	uint64_t arena_first;
	uint64_t growth;
	/* The shadow trees whose sheets the engine has, with their stamps. */
	struct style_context_trees trees;
	/* The order of the sheets that reach past their trees (style_context_order). */
	uint64_t order;
	/* Set while the engine's sheets are changed, and left set when a change failed: the cascade is then made again. */
	int stale;
	/* The next of the window's retired ones (style_retired). */
	struct bind_style_context *next;
};

/* The growth of all the kept engines of the process's frames (the sum of their contexts' growth). */
static uint64_t style_context_growth_total;

static int style_context_follow(struct bind_window *window, struct bind_style_context *context, uint32_t sheets, const char **why);
static int style_context_sheets_came(struct bind_window *window, struct bind_style_context *context, uint32_t sheets);
static int style_context_base_moved(struct bind_window *window, const struct bind_style_context *context, int *moved);
static int style_context_grown(struct bind_style_context *context);
static unsigned style_context_change_scope(void *argument, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
static void style_context_change_removed(void *argument, struct dom_node *node);
static void style_context_changed(void *context, struct dom_element *element);
static int style_context_resolve_url(void *argument, const struct vm_string *url, struct vm_string **resolved);
static float style_context_viewport(double exact, double scale);

/*
 * The cascade of an element's ancestors down to it, lent to the style thread
 * (style_context_compute_once): the engine, the ancestors (the element
 * first), the scratch inheritance, the style it writes, the pseudo-element
 * asked for and whether a query container was asked for.
 */
struct style_context_args {
	struct css_engine *engine;
	struct wb_vector *ancestors;
	struct css_style *inherited;
	struct css_style *style;
	/* The pseudo-element asked for (CSS_PSEUDO_ELEMENT_*; 0: the element itself), and a view transition's name. */
	int pseudo;
	const struct vm_string *name;
	/* Set when a style computed asked for a query container. */
	int contained;
};

static int style_context_create(struct bind_window *window, uint32_t sheets, int verification, struct bind_style_context **made);
static void style_context_tell(struct bind_window *window, struct bind_style_context *context);
static void style_context_told(const struct bind_style_context *old, const char *why, int64_t from_us);
static void style_context_destroy(struct bind_style_context *context);
static void style_context_retired_release(struct bind_window *window);
static int style_context_control_validity(void *argument, struct dom_element *element);
static int style_context_compute_for(struct bind_window *window, struct dom_element *element, int pseudo, const struct vm_string *name, struct css_style *style);
static int style_context_compute_once(struct bind_window *window, struct dom_element *element, int pseudo, const struct vm_string *name, struct css_style *style, int *contained);
static int style_context_compute_work(void *argument);
static void style_context_sync(struct bind_window *window, struct bind_style_context *context, const char **why);
static void style_context_sync_trees(struct style_context_gathering *gathering, const char **why);
static const char *style_context_wide_why(unsigned wide);
static int style_context_gather(struct style_context_gathering *gathering);
static int style_context_enter(struct style_context_gathering *gathering, struct dom_node *root);
static int style_context_element(struct style_context_gathering *gathering, struct dom_element *element);
static int style_context_adopted(struct style_context_gathering *gathering);
static int style_context_place(struct style_context_gathering *gathering, const struct dom_element *element);
static uint64_t style_context_order(const struct style_context_gathering *gathering);
static int style_context_add(struct style_context_gathering *gathering, struct dom_element *element, struct dom_node *scope);
static int style_context_put(struct bind_style_context *context, const struct style_context_pending *pending);
static void style_context_note_wide(struct style_context_gathering *gathering, unsigned wide);
static struct style_context_tree *style_context_trees_find(const struct style_context_trees *trees, const struct dom_node *root);
static int style_context_trees_put(struct style_context_trees *trees, const struct dom_node *root, uint64_t stamp, unsigned wide);
static size_t style_context_trees_place(const struct style_context_trees *trees, const struct dom_node *root);
static int style_context_media(struct bind_style_context *context, struct dom_element *element, const struct css_media **media);
static int style_context_sheet(struct bind_style_context *context, struct dom_element *element, struct wb_units *units, struct css_sheet **sheet, int *mine);
static struct css_sheet *style_context_shared_find(const struct bind_style_context *context, uint32_t hash, const struct wb_units *units);
static int style_context_shared_keep(struct bind_style_context *context, uint32_t hash, struct wb_units *units, struct css_sheet *sheet);
static void style_context_shared_free(struct bind_shared_sheet *shared);
static void style_context_shared_trim(struct bind_window *window);
static void style_context_shared_release(struct bind_window *window);

/*
 * Supplies active child styling to the Page host's synchronous layout observation.
 */
int
bind_window_child_styles(
	struct bind_window *window,
	struct css_engine **engine,
	int *width,
	int *height)
{
	int status;

	/* No borrowed engine may outlive a retired or unrelated binding context. */
	*engine = NULL;
	*width = 0;
	*height = 0;

	/* A retired Window supplies no child cascade or viewport. */
	if (window == NULL || window->detached)
		return 0;

	/* Refreshes the cascade before lending it to the page's layout observer. */
	status = bind_style_context_engine(window, engine);
	if (status != 0)
		return status;

	/* Parent geometry callbacks can retire the child while its viewport is refreshed. */
	if (window->detached || *engine == NULL) {
		*engine = NULL;
		return 0;
	}

	/* Preserve exact zero dimensions instead of substituting the parent viewport. */
	*width = window->viewport_width;
	*height = window->viewport_height;

	/* Succeeded: this synchronous caller can lay out the actual child Document. */
	return 0;
}

/*
 * Obtains the current child Document's cascade and selector engine.
 *
 * The engine made before follows the changes of the Document since (with the
 * cache of style and layout on), and is made again when they need it.  A
 * replacement is published only after all connected inline sheets are ready.
 */
int
bind_style_context_engine(
	struct bind_window *window,
	struct css_engine **engine)
{
	struct bind_style_context *context;
	struct bind_style_context *old;
	const char *why;
	int64_t started;
	uint32_t sheets;
	int came;
	int error;

	/* Primary hosts and retired child Documents have no fallback cascade. */
	*engine = NULL;

	/* Only an active managed child owns this fallback cache. */
	if (!window->owned ||
	    window->context_depth == 0 ||
	    window->detached)
		return 0;

	/* Parent layout changes can resize this child without changing its own Document generation. */
	error = bind_frame_viewport(window);
	if (error != 0)
		return error;

	/* The parent's geometry callback may have retired this managed child. */
	if (window->detached)
		return 0;

	/*
	 * Whether the cache stands (why NULL) or is made again, and what the lines of BROWSER_WATCH say made it so.
	 * A Document of the same generation keeps it whatever else holds (a caller may hold a style the engine gave
	 * while it asks again); only a sheet that came makes it again then.
	 */
	context = window->style_context;
	sheets = window->host.sheets_generation != NULL ? window->host.sheets_generation(window->host.context) : 0U;
	why = NULL;
	if (context == NULL) {
		why = "new";
	} else if (context->document != window->document) {
		why = "changed";
	} else if (context->generation == window->document->generation) {
		came = style_context_sheets_came(window, context, sheets);
		if (came)
			why = "late";
	} else {
		error = style_context_follow(window, context, sheets, &why);
		if (error != 0)
			return error;
	}
	if (why != NULL) {
		/* Makes the replacement without disturbing the current C cache. */
		started = wb_stats_now_us();
		error = style_context_create(window, sheets, 0, &context);
		if (error != 0)
			return error;
		wb_stats_add(WB_STAT_STYLE_FRAME_ENGINES_COUNT, 1);

		/* Retires the prior C cache after the complete replacement is published. */
		old = window->style_context;
		window->style_context = context;
		style_context_told(old, why, started);
		if (old != NULL) {
			old->next = window->style_retired;
			window->style_retired = old;
		}

		/* It goes now, unless a caller still reads the styles it computed from it. */
		if (window->style_holds == 0U)
			style_context_retired_release(window);

		/* The parsed sheets no cascade holds any more go with it (those of a retired one stay until it does). */
		style_context_shared_trim(window);

		/* A kept engine is told what each change reaches and what leaves the tree; the marks made before it are of no use to it. */
		if (window->host.keep_styles) {
			(void)dom_changes_take_style(window->document, NULL, NULL);

			/* The elements whose styles come out different are marked for a new layout, and the stale ones for a walk. */
			css_engine_set_changed(context->engine, style_context_changed, NULL);
			css_engine_set_marks(context->engine, 1);
			window->document->change_scope = style_context_change_scope;
			window->document->change_scope_context = window;
			window->document->change_removed = style_context_change_removed;
		}

		/* A change of a control is told when its answer in this cascade changes (the Document keeps the Window alive). */
		window->document->control_validity_context = window;
		window->document->control_validity = style_context_control_validity;
	}

	/* What the cascade is told of the window it is in. */
	style_context_tell(window, context);

	/* The states of the user's doings the sheets name, which a change of one is told for. */
	window->document->user_states = css_engine_user_states(context->engine);
	*engine = context->engine;

	/* Succeeded: the caller can query the child's current cascade. */
	return 0;
}

/*
 * Tells the engine a child window has now (NULL: none), as it stands: nothing
 * is made, brought up to the Document or asked of the parent.
 */
struct css_engine *
bind_style_context_current(
	const struct bind_window *window)
{
	/* A window retired, or whose Document was not styled yet, has none. */
	if (window == NULL || window->detached || window->style_context == NULL)
		return NULL;
	return window->style_context->engine;
}

/* Keeps the values a caller's computed styles point at until its bind_style_context_let_go: a cascade made again meanwhile is retired, not destroyed. */
void
bind_style_context_hold(
	struct bind_window *window)
{
	window->style_holds++;
}

/* Ends a bind_style_context_hold: with the last one the retired cascades go, and the parsed sheets only they held. */
void
bind_style_context_let_go(
	struct bind_window *window)
{
	/* Another caller still holds styles. */
	window->style_holds--;
	if (window->style_holds != 0U)
		return;

	/* Nothing was retired while they were held. */
	if (window->style_retired == NULL)
		return;

	/* The retired cascades go, and the sheets no cascade holds any more with them. */
	style_context_retired_release(window);
	style_context_shared_trim(window);
}

/*
 * Makes a cascade of a child Document as its sheets and tree are now, apart
 * from the one its window keeps, with the engine told what the window's own
 * is told: what the verification of a frame's layout compares with.  The
 * window's cache and the Document's hooks are not touched, and the window's
 * viewport is not asked of the parent again.  *engine is NULL (and *holder)
 * for a window with no cascade.  The holder goes with
 * bind_window_child_styles_discard.
 */
int
bind_window_child_styles_fresh(
	struct bind_window *window,
	struct css_engine **engine,
	struct bind_style_context **holder)
{
	struct bind_style_context *context;
	uint32_t sheets;
	int error;

	/* Only an active managed child has a cascade of this kind. */
	*engine = NULL;
	*holder = NULL;
	if (window == NULL ||
	    !window->owned ||
	    window->context_depth == 0 ||
	    window->detached)
		return 0;

	/* A cascade made from nothing, with the sheets as they are now. */
	sheets = window->host.sheets_generation != NULL ? window->host.sheets_generation(window->host.context) : 0U;
	error = style_context_create(window, sheets, 1, &context);
	if (error != 0)
		return error;
	style_context_tell(window, context);

	/* Succeeded: the engine is the holder's until it is discarded. */
	*engine = context->engine;
	*holder = context;
	return 0;
}

/* Releases a cascade made by bind_window_child_styles_fresh (NULL: nothing). */
void
bind_window_child_styles_discard(
	struct bind_style_context *holder)
{
	/* The engine lets go of the sheets it holds. */
	style_context_destroy(holder);
}

/*
 * Makes the C cache of a child Document's cascade as it is now: the engine,
 * the base URL and the author sheets.  Publishes nothing; a failure leaves
 * nothing.
 */
static int
style_context_create(
	struct bind_window *window,
	uint32_t sheets,
	int verification,
	struct bind_style_context **made)
{
	struct bind_style_context *context;
	struct style_context_gathering gathering;
	int error;

	/* Allocates the cache. */
	*made = NULL;
	context = calloc(1, sizeof(*context));
	if (context == NULL)
		return ENOMEM;

	/* The window it is made for, whose table of parsed sheets it takes them from. */
	context->window = window;
	context->verification = verification;
	wb_vector_init(&context->waits.numbers, sizeof(uint32_t));
	wb_buffer_init(&context->base_text);
	context->document = window->document;
	context->generation = window->document->generation;
	context->sheets_generation = sheets;

	/* Creates the existing engine with its ordinary UA defaults. */
	error = css_engine_create(&context->engine, window->realm->heap);
	if (error != 0) {
		style_context_destroy(context);
		return error;
	}
	context->heap = window->realm->heap;
	css_engine_set_control_check(context->engine, bind_control_check, NULL);
	css_engine_set_container_lookup(context->engine, css_engine_container_size, context->engine);

	/* The document's base URL, which the sheets' url() values name things by. */
	error = bind_reflection_base(window->document, &context->base);
	if (error == ENOMEM) {
		style_context_destroy(context);
		return error;
	}
	if (error == 0) {
		context->has_base = 1;
		css_engine_set_url_resolver(context->engine, style_context_resolve_url, context);
		error = net_url_serialize(&context->base, 1, &context->base_text);
		if (error != 0) {
			style_context_destroy(context);
			return error;
		}
	}

	/* Collects this Document's author sheets in connected tree order, noting the shadow trees and their stamps. */
	memset(&gathering, 0, sizeof(gathering));
	gathering.context = context;
	gathering.window = window;
	gathering.trees = &context->trees;
	wb_vector_init(&gathering.pending, sizeof(struct style_context_pending));
	wb_vector_init(&gathering.order, sizeof(struct style_context_place));
	error = style_context_gather(&gathering);
	if (error == 0)
		context->order = style_context_order(&gathering);

	/* The walk's lists go; a cascade the walk failed for goes too. */
	wb_vector_release(&gathering.pending);
	wb_vector_release(&gathering.order);
	if (error != 0) {
		style_context_destroy(context);
		return error;
	}

	/* The color scheme its meta asks for (read again as the cache follows the Document). */
	context->scheme_bits = bind_document_color_scheme(window->document);

	/* Succeeded: the cache is the caller's. */
	*made = context;
	return 0;
}

/*
 * Brings the cache up to the Document of a new generation: drops from the
 * engine's kept styles what the changes since reach, or leaves it as it is and
 * gives why it is to be made again (*why, NULL when it was brought up).
 * Returns 0 or ENOMEM.
 */
static int
style_context_follow(
	struct bind_window *window,
	struct bind_style_context *context,
	uint32_t sheets,
	const char **why)
{
	struct dom_document *document;
	int needs;
	int moved;
	int grown;
	int crowded;
	int came;
	int error;

	/* Without the cache, each change makes the engine again. */
	document = window->document;
	*why = NULL;
	if (!window->host.keep_styles) {
		*why = "off";
		return 0;
	}

	/* A sheet of the document that may be new, gone or changed, or a change of the engine's sheets that did not finish. */
	needs = dom_change_needs_every_sheet(document);
	if (needs || context->stale) {
		*why = "sheets";
		return 0;
	}

	/* The base URL the sheets' url() values are resolved against. */
	error = style_context_base_moved(window, context, &moved);
	if (error != 0)
		return error;
	if (moved) {
		*why = "base";
		return 0;
	}

	/* An engine that keeps much it no longer uses, or a share of a nearly full table of kept calculations. */
	grown = style_context_grown(context);
	if (grown) {
		*why = "size";
		return 0;
	}
	crowded = css_engine_calc_crowded(context->engine);
	if (!crowded)
		crowded = css_engine_calc_short(context->engine);
	if (crowded) {
		*why = "calc";
		return 0;
	}

	/* A sheet of a link that came or failed. */
	came = style_context_sheets_came(window, context, sheets);
	if (came) {
		*why = "late";
		return 0;
	}

	/* The values no kept style holds go (not while a caller holds a style, which need not be a kept one), then the styles the changes reach. */
	if (window->style_holds == 0U)
		(void)css_engine_sweep_values(context->engine);

	/* The shadow trees whose sets of sheets changed: theirs alone are taken out of the engine and put in anew. */
	if (document->change_shadow_sheets != 0U) {
		style_context_sync(window, context, why);

		/* A change that cannot be taken in this way makes the cascade again. */
		if (*why != NULL)
			return 0;
	}

	/* A shadow tree that came after the engine was made: the document's sheets stay out of it from now on. */
	if (document->shadow_attached)
		css_engine_set_shadow_scopes(context->engine);
	css_engine_take_changes(context->engine, document);
	context->generation = document->generation;

	/*
	 * Any change may have moved which meta element gives the color scheme (only the first head of the root element counts, so
	 * one put before it changes the answer with no meta element changing): read again.
	 */
	context->scheme_bits = bind_document_color_scheme(document);

	/* Succeeded: the cache follows the Document. */
	return 0;
}

/*
 * Tells whether a sheet of a link that the cascade was made without came or
 * failed since it was made; other sheets that came are noted as seen.
 */
static int
style_context_sheets_came(
	struct bind_window *window,
	struct bind_style_context *context,
	uint32_t sheets)
{
	int came;

	/* Nothing came or failed since the last look. */
	if (context->sheets_generation == sheets)
		return 0;

	/* Without the numbers waited for, any one may have been one of them. */
	if (context->waits.lost || window->host.sheets_came == NULL)
		return 1;
	if (context->waits.numbers.count != 0) {
		came = window->host.sheets_came(window->host.context, &context->waits.numbers);
		if (came)
			return 1;
	}

	/* None of this cascade's: seen. */
	context->sheets_generation = sheets;
	return 0;
}

/* Tells whether the Document's base URL is another than the one the cascade was made with.  Returns 0 or ENOMEM. */
static int
style_context_base_moved(
	struct bind_window *window,
	const struct bind_style_context *context,
	int *moved)
{
	struct net_url base;
	struct wb_buffer now;
	struct wb_buffer made;
	int has_base;
	int error;

	/* The base URL of now, as the cascade's was taken. */
	*moved = 0;
	memset(&base, 0, sizeof(base));
	error = bind_reflection_base(window->document, &base);
	if (error == ENOMEM)
		return error;
	has_base = error == 0;

	/* One that came or went, or the same lack of one. */
	if (has_base != context->has_base || !has_base) {
		*moved = has_base != context->has_base;
		if (has_base)
			net_url_release(&base);
		return 0;
	}

	/* The two written out, without a fragment (no url() is resolved against one). */
	wb_buffer_init(&now);
	wb_buffer_init(&made);
	error = net_url_serialize(&base, 1, &now);
	if (error == 0)
		error = net_url_serialize(&context->base, 1, &made);
	if (error == 0)
		*moved = now.length != made.length || memcmp(wb_buffer_string(&now), wb_buffer_string(&made), now.length) != 0;
	wb_buffer_release(&made);
	wb_buffer_release(&now);
	net_url_release(&base);
	return error;
}

/*
 * Tells whether the cascade's engine has grown enough past one set of its
 * styles to be made again (STYLE_CONTEXT_GROWTH_*), and notes how far it has
 * grown.
 */
static int
style_context_grown(
	struct bind_style_context *context)
{
	uint64_t arena;
	uint64_t growth;
	uint64_t total;

	/* The first look at it takes its size as one set of styles. */
	arena = css_engine_arena_bytes(context->engine);
	if (context->arena_first == 0)
		context->arena_first = arena;

	/* How far it has grown since, and the frames' together. */
	growth = arena > context->arena_first ? arena - context->arena_first : 0U;
	total = portable_atomic_add_fetch(&style_context_growth_total, growth - context->growth, PORTABLE_RELAXED);
	context->growth = growth;

	/* Too far for one frame. */
	if (growth > context->arena_first + STYLE_CONTEXT_GROWTH_MAX)
		return 1;

	/* Too far together, and this one a large part of it. */
	if (total > STYLE_CONTEXT_GROWTH_TOTAL_MAX && growth > STYLE_CONTEXT_GROWTH_TOTAL_MIN && growth > context->arena_first / 2U)
		return 1;
	return 0;
}

/*
 * Answers what a change of an element of a child Document can restyle, from
 * the engine of its cascade (a document's change_scope hook; the context is
 * the Window).
 */
static unsigned
style_context_change_scope(
	void *argument,
	struct dom_element *element,
	int kind,
	const struct vm_string *attribute,
	struct dom_node *child,
	const struct vm_string *old_value)
{
	struct bind_window *window;
	struct bind_style_context *context;
	unsigned scope;

	/* Without an engine of the element's Document, everything below it and its siblings, and the layout. */
	window = argument;
	context = window->style_context;
	if (context == NULL || window->detached || element->node.document != window->document)
		return DOM_RESTYLE_SUBTREE | DOM_RESTYLE_SIBLINGS | DOM_RESTYLE_LAYOUT;
	scope = css_engine_change_scope(context->engine, element, kind, attribute, child, old_value);

	/* An attribute of an element whose box shows a resource may change what it shows: the box is laid out again. */
	if (kind != DOM_CHANGE_ATTRIBUTE || element->ns != DOM_NS_HTML)
		return scope;
	switch (element->tag) {
	case DOM_TAG_IMG:
	case DOM_TAG_SOURCE:
	case DOM_TAG_PICTURE:
	case DOM_TAG_INPUT:
	case DOM_TAG_VIDEO:
	case DOM_TAG_OBJECT:
	case DOM_TAG_EMBED:
	case DOM_TAG_IFRAME:
		scope |= DOM_RESTYLE_LAYOUT;
		break;
	default:
		break;
	}
	return scope;
}

/*
 * Drops the styles the engine kept for a subtree that went out of a child
 * Document: the engine's table is keyed by the elements' addresses, which
 * other elements may be made at (a document's change_removed hook).
 */
static void
style_context_change_removed(
	void *argument,
	struct dom_node *node)
{
	struct bind_window *window;
	struct bind_style_context *context;

	/* Only an engine that keeps styles, and only elements have them. */
	window = argument;
	context = window->style_context;
	if (context == NULL || node->type != DOM_ELEMENT)
		return;
	css_engine_invalidate(context->engine, (struct dom_element *)node, CSS_RESTYLE_SUBTREE | CSS_RESTYLE_DROP);
}

/* Tells a child's engine what the window it is in says: viewport, color scheme, scripting, screen and zoom. */
static void
style_context_tell(
	struct bind_window *window,
	struct bind_style_context *context)
{
	/*
	 * Viewport changes invalidate the engine's own computed-style cache.  The size is the one the document is laid out
	 * at (its real size in whole device pixels down, back in CSS pixels): another one here would be undone by each
	 * layout, and the styles forgotten twice for every reading.
	 */
	css_engine_set_viewport(context->engine, style_context_viewport(window->viewport_exact_width, window->device_scale),
	    style_context_viewport(window->viewport_exact_height, window->device_scale));
	css_engine_set_color_scheme(context->engine, window->dark);
	css_engine_set_page_color_scheme(context->engine, context->scheme_bits);
	css_engine_set_scripting(context->engine, (window->sandbox & BIND_SANDBOX_SCRIPTS) == 0);
	css_engine_set_screen(context->engine, (float)window->screen_width, (float)window->screen_height);
	css_engine_set_base_zoom(context->engine, (float)window->device_scale);
}

/*
 * Tells of a child's engine made again (base/watch.h): why, how long it took,
 * and what the one it takes the place of held (nothing for the first one).
 */
static void
style_context_told(
	const struct bind_style_context *old,
	const char *why,
	int64_t from_us)
{
	uint64_t arena;
	uint64_t first;
	uint64_t kept;

	/* Only while the lines are asked for. */
	if (!wb_watch_on())
		return;

	/* The engine that goes. */
	arena = 0;
	first = 0;
	kept = 0;
	if (old != NULL) {
		arena = css_engine_arena_bytes(old->engine);
		first = old->arena_first;
		kept = css_engine_kept_styles(old->engine);
	}
	wb_watch_line("engine at=%lld took=%lld why=%s arena=%llu first=%llu kept=%llu", (long long)from_us, (long long)(wb_stats_now_us() - from_us), why,
	    (unsigned long long)arena, (unsigned long long)first, (unsigned long long)kept);
}

/*
 * Tells the color schemes a Document's color-scheme meta asks for (CSS_COLOR_SCHEME_ bits, 0 for none): the first meta
 * among the children of the head of its <html> element with that name and a content that gives a scheme.
 */
unsigned
bind_document_color_scheme(
	const struct dom_document *document)
{
	static const char name[] = "color-scheme";
	const struct dom_node *walk;
	const struct dom_node *head;
	const struct dom_element *root;
	const struct dom_element *element;
	const struct vm_string *value;
	uint16_t units[256];
	size_t length;
	size_t index;
	unsigned bits;
	unsigned c;
	int same;

	/* Only the children of the head of the <html> element count. */
	root = bind_first_element_child(&document->node);
	head = NULL;
	if (root != NULL && dom_element_is(&root->node, DOM_NS_HTML, DOM_TAG_HTML)) {
		for (walk = root->node.first_child; walk != NULL && head == NULL; walk = walk->next) {
			if (dom_element_is(walk, DOM_NS_HTML, DOM_TAG_HEAD))
				head = walk;
		}
	}
	for (walk = head == NULL ? NULL : head->first_child; walk != NULL; walk = walk->next) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)walk;
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_META)
			continue;

		/* name is color-scheme, in any case. */
		value = dom_attribute_ascii(element, "name");
		if (value == NULL || value->length != sizeof(name) - 1U)
			continue;
		same = 1;
		for (index = 0; index < sizeof(name) - 1U && same; index++) {
			c = vm_string_at(value, index);
			if (c >= 'A' && c <= 'Z')
				c += 'a' - 'A';
			same = c == (unsigned)name[index];
		}
		if (!same)
			continue;

		/* The first one whose content gives a scheme decides; one that gives none is skipped. */
		value = dom_attribute_ascii(element, "content");
		if (value == NULL || value->length > sizeof(units) / sizeof(units[0]))
			continue;
		length = value->length;
		for (index = 0; index < length; index++)
			units[index] = vm_string_at(value, index);
		bits = css_color_scheme_bits(units, length);
		if (bits != 0U)
			return bits;
	}

	/* None asks for one. */
	return 0U;
}

/*
 * Obtains the current child Document's engine for the selectors of its
 * scripts (querySelector, matches, closest).
 *
 * Matching a selector reads the tree and the element states only, so the
 * engine holds no sheets and is not told the viewport: a query neither
 * lays the embedding page out nor gathers the child's sheets again after
 * each change of the tree, as a page's own engine for queries does not.
 */
int
bind_style_context_query_engine(
	struct bind_window *window,
	struct css_engine **engine)
{
	int error;

	/* Primary hosts and retired child Documents have no fallback engine. */
	*engine = NULL;
	if (!window->owned ||
	    window->context_depth == 0 ||
	    window->detached)
		return 0;

	/* The engine made before, or a new one. */
	if (window->query_css == NULL) {
		error = css_engine_create(&window->query_css, window->realm->heap);
		if (error != 0) {
			window->query_css = NULL;
			return error;
		}
		css_engine_set_control_check(window->query_css, bind_control_check, NULL);
	}

	/* What a selector may ask of the window, as the cascade is told it. */
	css_engine_set_color_scheme(window->query_css, window->dark);
	css_engine_set_screen(window->query_css, (float)window->screen_width, (float)window->screen_height);
	css_engine_set_base_zoom(window->query_css, (float)window->device_scale);
	*engine = window->query_css;

	/* Succeeded: the caller can match the child's selectors. */
	return 0;
}

/*
 * Computes a connected child's style with its actual ancestor inheritance.
 */
int
bind_style_context_compute(
	struct bind_window *window,
	struct dom_element *element,
	struct css_style *style)
{
	int error;

	/* The element itself. */
	error = style_context_compute_for(window, element, CSS_PSEUDO_ELEMENT_NONE, NULL, style);
	return error;
}

/*
 * Computes the style of a connected child's pseudo-element (name: a view
 * transition's, or NULL), inheriting from the element's computed style.
 */
int
bind_style_context_compute_pseudo(
	struct bind_window *window,
	struct dom_element *element,
	int pseudo,
	const struct vm_string *name,
	struct css_style *style)
{
	int error;

	/* The pseudo-element's. */
	error = style_context_compute_for(window, element, pseudo, name, style);
	return error;
}

/*
 * Computes the style of a connected child or of its pseudo-element (pseudo 0:
 * the element's).  One that asked for a query container is computed again once
 * the frame is laid out, which tells the engine the containers' sizes.
 */
static int
style_context_compute_for(
	struct bind_window *window,
	struct dom_element *element,
	int pseudo,
	const struct vm_string *name,
	struct css_style *style)
{
	struct dom_document *document;
	struct vm_heap *heap;
	struct vm_cell *roots[2];
	int contained;
	int error;

	/* The style as the engine knows the containers now. */
	error = style_context_compute_once(window, element, pseudo, name, style, &contained);
	if (error != 0)
		return error;
	if (!contained || window->host.child_containers_sync == NULL || window->frame == NULL)
		return 0;

	/* The element and its document stay alive across the layout. */
	heap = window->realm->heap;
	document = element->node.document;
	roots[0] = &document->node.cell;
	roots[1] = &element->node.cell;
	error = vm_heap_add_root(heap, &roots[0]);
	if (error != 0)
		return error;
	error = vm_heap_add_root(heap, &roots[1]);
	if (error != 0) {
		vm_heap_remove_root(heap, &roots[0]);
		return error;
	}

	/* The frame is laid out as it is now (a layout kept of it serves), and the style computed with the sizes it gives. */
	window->host.child_containers_sync(window->host.context, window);
	if (document->view != window)
		error = ENOENT;
	else
		error = style_context_compute_once(window, element, pseudo, name, style, &contained);
	vm_heap_remove_root(heap, &roots[1]);
	vm_heap_remove_root(heap, &roots[0]);
	if (error != 0)
		return error;

	/* Succeeded: the style as the frame's layout measures it. */
	return 0;
}

/* Computes a connected child's style, or its pseudo-element's, once; *contained says whether it asked for a query container. */
static int
style_context_compute_once(
	struct bind_window *window,
	struct dom_element *element,
	int pseudo,
	const struct vm_string *name,
	struct css_style *style,
	int *contained)
{
	struct style_context_args args;
	struct css_engine *engine;
	struct wb_vector ancestors;
	struct dom_node *walk;
	struct dom_element *ancestor;
	struct css_style *inherited;
	int error;

	/* A retired or differently owned element has no resolved declaration. */
	if (element->node.document != window->document || window->detached)
		return ENOENT;

	/* Records the ancestor elements without allocating styles on the C stack. */
	wb_vector_init(&ancestors, sizeof(struct dom_element *));
	walk = &element->node;
	while (walk != NULL && walk->type != DOM_DOCUMENT) {
		/* Includes only element ancestors in the cascade's inheritance chain. */
		if (walk->type == DOM_ELEMENT) {
			ancestor = (struct dom_element *)walk;
			error = wb_vector_push(&ancestors, &ancestor);
			if (error != 0) {
				wb_vector_release(&ancestors);
				return error;
			}
		}

		/* Continues toward the connected Document root through the flat tree. */
		walk = dom_flat_parent_assigned(walk);
	}

	/* Disconnected subtrees and nodes out of the flat tree have no CSSOM resolved values. */
	if (walk != &window->document->node) {
		wb_vector_release(&ancestors);
		return ENOENT;
	}

	/* Readies the child engine only after establishing connected ownership. */
	error = bind_style_context_engine(window, &engine);
	if (error != 0) {
		wb_vector_release(&ancestors);
		return error;
	}

	/* Empty-host primary windows still have no fallback engine. */
	if (engine == NULL) {
		wb_vector_release(&ancestors);
		return ENOENT;
	}

	/* Keeps the previous ancestor's computed inheritance in checked C storage. */
	inherited = malloc(sizeof(*inherited));
	if (inherited == NULL) {
		wb_vector_release(&ancestors);
		return ENOMEM;
	}

	/* Computes from the outermost ancestor down to the requested element, on the style thread. */
	args.engine = engine;
	args.ancestors = &ancestors;
	args.inherited = inherited;
	args.style = style;
	args.pseudo = pseudo;
	args.name = name;
	args.contained = 0;
	error = vm_heap_lend(window->realm->heap, style_context_compute_work, &args);
	*contained = args.contained;

	/* Releases scratch storage without releasing the engine-backed style pointers. */
	free(inherited);
	wb_vector_release(&ancestors);

	/* Propagates a failed ancestor computation after releasing its scratch storage. */
	if (error != 0)
		return error;

	/* Succeeded: style pointers remain backed by the Window's current engine. */
	return 0;
}

/* Computes the ancestors' styles from the outermost down to the element, then a pseudo-element's (a work lent by style_context_compute_once). */
static int
style_context_compute_work(
	void *argument)
{
	struct style_context_args *args;
	struct dom_element *ancestor;
	const struct css_style *parent;
	uint32_t lookups;
	uint32_t met;
	size_t index;
	int contained;
	int error;

	/* Each ancestor from the outermost, inheriting from the one before. */
	args = argument;
	parent = NULL;
	for (index = args->ancestors->count; index != 0; index--) {
		ancestor = *(struct dom_element **)wb_vector_at(args->ancestors, index - 1U);
		error = css_engine_compute(args->engine, ancestor, parent, args->style);
		if (error != 0)
			return error;
		contained = css_engine_computed_contained(args->engine);
		if (contained)
			args->contained = 1;

		/* Passes this ancestor's resolved inheritance to the next child. */
		*args->inherited = *args->style;
		parent = args->inherited;
	}

	/* The element itself is all that was asked for, or there is none to take a pseudo-element of. */
	if (args->pseudo == CSS_PSEUDO_ELEMENT_NONE || parent == NULL)
		return 0;

	/* The pseudo-element's style inherits from the element's, which the loop left in inherited. */
	ancestor = *(struct dom_element **)wb_vector_at(args->ancestors, 0U);
	lookups = css_engine_container_lookups(args->engine);
	if (args->pseudo >= CSS_PSEUDO_ELEMENT_VT_ROOT && args->pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW)
		error = css_engine_compute_vt_pseudo(args->engine, ancestor, args->pseudo, args->name, NULL, CSS_VT_FIRST | CSS_VT_LAST, -1.0f, parent, args->style);
	else
		error = css_engine_compute_pseudo(args->engine, ancestor, args->pseudo, parent, args->style);
	if (error != 0)
		return error;

	/* A pseudo-element's style is not kept: the count of the containers met tells whether it asked for one. */
	met = css_engine_container_lookups(args->engine);
	if (met != lookups)
		args->contained = 1;

	/* Succeeded: the pseudo-element's style. */
	return 0;
}

/*
 * Releases the child cascade without inspecting possibly finalized DOM cells.
 */
void
bind_style_context_release(
	struct bind_window *window)
{
	/* No permanent VM roots are registered by the C context. */
	style_context_destroy(window->style_context);
	window->style_context = NULL;
	style_context_retired_release(window);
	style_context_shared_release(window);
	css_engine_destroy(window->query_css);
	window->query_css = NULL;

	/* Succeeded: the Window no longer owns CSS engine storage. */
	return;
}

/*
 * Tells how a control of a child Document stands to the :valid and :invalid
 * of its sheets, for a change of it to be told only when that changes.  It
 * is not known (-1) when the cascade is not of the Document and its sheets
 * as they are now: a sheet that came may ask what this one is not asked.
 */
static int
style_context_control_validity(
	void *argument,
	struct dom_element *element)
{
	struct bind_window *window;
	struct bind_style_context *context;
	uint32_t sheets;

	/* Only the current cascade of the control's own Document. */
	window = argument;
	context = window->style_context;
	if (context == NULL || window->detached || element->node.document != window->document || context->generation != window->document->generation)
		return -1;
	sheets = window->host.sheets_generation != NULL ? window->host.sheets_generation(window->host.context) : 0U;
	if (context->sheets_generation != sheets)
		return -1;
	return css_engine_control_validity(context->engine, element);
}

/* Destroys the caches the window retired while their styles were held. */
static void
style_context_retired_release(
	struct bind_window *window)
{
	struct bind_style_context *context;

	while (window->style_retired != NULL) {
		context = window->style_retired;
		window->style_retired = context->next;
		style_context_destroy(context);
	}
}

/* Releases a cache: its engine lets go of the sheets it holds. */
static void
style_context_destroy(
	struct bind_style_context *context)
{
	/* Partial construction may not have allocated a context yet. */
	if (context == NULL)
		return;

	/* What it grew no longer counts for the frames' engines. */
	if (context->growth != 0)
		(void)portable_atomic_sub_fetch(&style_context_growth_total, context->growth, PORTABLE_RELAXED);

	/* Destroying the engine reads C storage, never DOM cells. */
	css_engine_destroy(context->engine);

	if (context->has_base)
		net_url_release(&context->base);

	/* Discards the shadow trees' table, the base's text, the waits and the cache itself. */
	free(context->trees.entries);
	wb_buffer_release(&context->base_text);
	wb_vector_release(&context->waits.numbers);
	free(context);

	/* Succeeded: all resources owned by this C cache have been released. */
	return;
}

/*
 * Brings the engine's sheets up to the shadow trees whose sets of them changed since they were collected: the sheets of the
 * changed and gone trees are taken out of the engine and the changed trees' are put in.  *why tells why the cascade is to be
 * made again instead (left NULL when it was brought up).
 */
static void
style_context_sync(
	struct bind_window *window,
	struct bind_style_context *context,
	const char **why)
{
	struct style_context_gathering gathering;
	struct style_context_trees now;
	struct style_context_pending *pending;
	size_t index;

	/* Collects the changed trees' sheets; the engine's list is not touched yet. */
	memset(&now, 0, sizeof(now));
	memset(&gathering, 0, sizeof(gathering));
	gathering.context = context;
	gathering.window = window;
	gathering.before = &context->trees;
	gathering.trees = &now;
	wb_vector_init(&gathering.pending, sizeof(struct style_context_pending));
	wb_vector_init(&gathering.order, sizeof(struct style_context_place));
	style_context_sync_trees(&gathering, why);
	wb_vector_release(&gathering.order);

	/* The sheets collected are let go (the engine holds those it took in). */
	pending = gathering.pending.items;
	for (index = 0; index < gathering.pending.count; index++)
		css_sheet_destroy(pending[index].sheet);

	/* The list of them goes. */
	wb_vector_release(&gathering.pending);

	/* The table it was brought up to takes the old one's place, and the sheets no cascade holds any more go. */
	if (*why == NULL) {
		free(context->trees.entries);
		context->trees = now;
		style_context_shared_trim(window);
	} else {
		free(now.entries);
	}
}

/*
 * The steps of style_context_sync: the walk, the decision whether the trees can be taken in and out alone, and the change of
 * the engine's sheets.  Any failure leaves *why set, so that the cascade is made again.
 */
static void
style_context_sync_trees(
	struct style_context_gathering *gathering,
	const char **why)
{
	const struct style_context_trees *before;
	const struct style_context_trees *now;
	const struct style_context_tree *other;
	const struct style_context_pending *pending;
	struct wb_vector gone;
	const struct dom_node *root;
	unsigned wide;
	size_t index;
	int error;

	/* The walk that collects. */
	error = style_context_gather(gathering);
	if (error != 0) {
		*why = "sheets";
		return;
	}

	/* The roots whose sheets leave the engine: the changed trees and the ones the walk did not meet. */
	before = gathering->before;
	now = gathering->trees;
	wide = 0U;
	wb_vector_init(&gone, sizeof(const struct dom_node *));
	for (index = 0; index < before->capacity; index++) {
		/* A place of the table with no tree. */
		root = before->entries[index].root;
		if (root == NULL)
			continue;

		/* A tree met with the same stamp keeps its sheets. */
		other = style_context_trees_find(now, root);
		if (other != NULL && other->stamp == before->entries[index].stamp)
			continue;

		/* The sheets it had go, with what they reached. */
		wide |= before->entries[index].wide;
		error = wb_vector_push(&gone, &root);
		if (error != 0) {
			wb_vector_release(&gone);
			*why = "sheets";
			return;
		}
	}

	/* What the changed trees bring. */
	for (index = 0; index < now->capacity; index++) {
		/* A place of the table with no tree. */
		if (now->entries[index].root == NULL)
			continue;

		/* A tree new or changed brings what its sheets reach. */
		other = style_context_trees_find(before, now->entries[index].root);
		if (other == NULL || other->stamp != now->entries[index].stamp)
			wide |= now->entries[index].wide;
	}

	/* Sheets that reach past their tree are not taken in or out alone. */
	if (wide != 0U) {
		wb_vector_release(&gone);
		*why = style_context_wide_why(wide);
		return;
	}

	/*
	 * The order of the sheets that reach past their trees counts across trees (the last registration or name wins): one that
	 * changed, by a tree moved, is not kept by taking sheets in and out.
	 */
	if (style_context_order(gathering) != gathering->context->order) {
		wb_vector_release(&gone);
		*why = "shadow:order";
		return;
	}

	/* Takes the old sheets out, then puts the new ones after the rest (else only the order inside one tree counts). */
	gathering->context->stale = 1;
	error = css_engine_remove_scopes(gathering->context->engine, gone.items, gone.count);
	wb_vector_release(&gone);
	pending = gathering->pending.items;
	for (index = 0; error == 0 && index < gathering->pending.count; index++)
		error = style_context_put(gathering->context, &pending[index]);

	/* A sheet not taken out or put in leaves the engine to be made again. */
	if (error != 0) {
		*why = "sheets";
		return;
	}

	/* Succeeded: the engine has the sheets of the trees as they are. */
	gathering->context->stale = 0;
}

/* Names the first of the things that reach past a shadow tree (CSS_SHEET_WIDE_*), for the reason a cascade is made again. */
static const char *
style_context_wide_why(
	unsigned wide)
{
	/* The order of the bits. */
	if ((wide & CSS_SHEET_WIDE_KEYFRAMES) != 0U)
		return "shadow:keyframes";

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_FONT_FACE) != 0U)
		return "shadow:font-face";

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_PROPERTY) != 0U)
		return "shadow:property";

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_LAYER) != 0U)
		return "shadow:layer";

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_POSITION_TRY) != 0U)
		return "shadow:position-try";

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_IMPORT) != 0U)
		return "shadow:import";

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_COUNTERS) != 0U)
		return "shadow:counters";

	/* Succeeded: what is left is a link. */
	return "shadow:link";
}

/*
 * Collects the author sheets (of style elements and links, and the adopted ones) in tree order, those of the shadow trees
 * too, without recursive C traversal, and notes each shadow tree met with its stamp.  Each sheet is kept to the tree it
 * belongs to.  A walk that brings a cascade up takes only the sheets of the trees whose stamps changed.
 */
static int
style_context_gather(
	struct style_context_gathering *gathering)
{
	struct bind_window *window;
	struct dom_node *top;
	struct dom_node *walk;
	struct dom_element *element;
	size_t index;
	int error;

	/* The walk goes on while nothing fails. */
	window = gathering->window;
	top = &window->document->node;
	error = style_context_enter(gathering, top);

	/* Walks only the active Document tree and the shadow trees in it, excluding detached and template trees. */
	walk = bind_following(top, top);
	while (error == 0) {
		/* The end of a tree: the sheets it adopted come last, and a shadow tree's walk goes on after its host. */
		if (walk == NULL) {
			/* The adopted sheets have a place in the order, whether or not the tree is collected. */
			if (dom_adopted_sheets(gathering->root) != NULL)
				error = style_context_place(gathering, NULL);

			/* They are collected when the tree's sheets are. */
			if (error == 0 && gathering->take)
				error = style_context_adopted(gathering);

			/* The document's tree has no host: the walk is done. */
			element = dom_shadow_host(gathering->root);
			if (error != 0 || element == NULL)
				break;

			/* Back in the host's tree, after the host. */
			error = style_context_enter(gathering, dom_tree_root(&element->node));
			walk = bind_following(&element->node, gathering->root);
			continue;
		}

		/* The elements with sheets, and the shadow trees. */
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;
			error = style_context_element(gathering, element);

			/* The element's shadow tree comes before its children. */
			if (error == 0 && element->shadow_root != NULL) {
				/* A new cascade keeps each tree's sheets to the tree. */
				if (gathering->before == NULL)
					css_engine_set_shadow_scopes(gathering->context->engine);

				/* The walk goes into the shadow tree. */
				error = style_context_enter(gathering, element->shadow_root);
				walk = element->shadow_root;
			}
		}

		/* A failure stops the walk. */
		if (error != 0)
			break;

		/* Advances to the next connected node in document order. */
		walk = bind_following(walk, gathering->root);
	}

	/* The custom properties the window's scripts registered come last: such a registration wins over an @property rule. */
	for (index = 0; error == 0 && gathering->before == NULL && index < window->registered_sheets.count; index++)
		error = css_engine_add_parsed(gathering->context->engine, *(struct css_sheet **)wb_vector_at(&window->registered_sheets, index), NULL, 0);

	/* Every author sheet is ready, or the error that stopped the walk. */
	return error;
}

/* Notes a place a sheet is added in, in the tree being walked (element NULL: the sheets its root adopted). */
static int
style_context_place(
	struct style_context_gathering *gathering,
	const struct dom_element *element)
{
	struct style_context_place place;
	int error;

	/* The walk's order. */
	place.root = gathering->root;
	place.element = element;
	error = wb_vector_push(&gathering->order, &place);
	return error;
}

/*
 * A value of the order of the sheets that reach past their trees among themselves and among the document's: a hash of the
 * places of the document's tree and of the shadow trees with a CSS_SHEET_WIDE_* bit, or 0 when no tree has one.
 */
static uint64_t
style_context_order(
	const struct style_context_gathering *gathering)
{
	const struct style_context_place *places;
	const struct style_context_tree *tree;
	const struct style_context_trees *trees;
	uint64_t order;
	size_t index;
	int wide;

	/* With no such tree, the order of the sheets counts inside each tree alone. */
	trees = gathering->trees;
	wide = 0;
	for (index = 0; index < trees->capacity; index++) {
		/* A tree whose sheets reach past it. */
		if (trees->entries[index].root != NULL && trees->entries[index].wide != 0U)
			wide = 1;
	}

	/* None does. */
	if (!wide)
		return 0ULL;

	/* FNV-1a over the places that count, each tree's found once its sheets have been read. */
	order = 14695981039346656037ULL;
	places = gathering->order.items;
	for (index = 0; index < gathering->order.count; index++) {
		/* A shadow tree with nothing that reaches past it leaves the order alone. */
		tree = style_context_trees_find(trees, places[index].root);
		if (tree != NULL && tree->wide == 0U)
			continue;

		/* The tree and the element of the place. */
		order = (order ^ (uint64_t)(uintptr_t)places[index].root) * 1099511628211ULL;
		order = (order ^ (uint64_t)(uintptr_t)places[index].element) * 1099511628211ULL;
	}

	/* Succeeded: a value never taken for no order. */
	return order | 1ULL;
}

/*
 * The walk goes into a tree, or back to it: whether its sheets are collected (a new cascade takes all; one brought up takes
 * those of the changed shadow trees, the document's having made it be made again).  A shadow tree is noted the first time.
 */
static int
style_context_enter(
	struct style_context_gathering *gathering,
	struct dom_node *root)
{
	const struct dom_shadow_root *shadow;
	const struct style_context_tree *old;
	uint64_t stamp;
	unsigned wide;
	int changed;
	int error;

	/* The document's own sheets are collected into a new cascade only. */
	gathering->root = root;
	shadow = dom_shadow_of(root);
	if (shadow == NULL) {
		gathering->take = gathering->before == NULL;
		return 0;
	}

	/* A shadow tree whose stamp is the one the cascade collected it with is left as it is. */
	stamp = shadow->sheets_stamp;
	old = NULL;
	if (gathering->before != NULL)
		old = style_context_trees_find(gathering->before, root);

	/* Changed unless it was collected with the same stamp. */
	changed = 1;
	wide = 0U;
	if (old != NULL && old->stamp == stamp) {
		changed = 0;
		wide = old->wide;
	}

	/* Its sheets are collected when it changed. */
	gathering->take = changed;

	/* Noted when first met; going back to it after an inner tree keeps what its sheets have shown since. */
	if (style_context_trees_find(gathering->trees, root) != NULL)
		return 0;

	/* Notes it in the table of the walk. */
	error = style_context_trees_put(gathering->trees, root, stamp, wide);
	return error;
}

/* Collects the sheet of a style element or a link of the tree being walked, if its sheets are collected. */
static int
style_context_element(
	struct style_context_gathering *gathering,
	struct dom_element *element)
{
	struct bind_window *window;
	int style;
	int link;
	int css;
	int error;

	/* HTML style elements and SVG style elements, and HTML links, are where sheets are. */
	style = (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_STYLE) ||
	    (element->ns == DOM_NS_SVG && vm_string_equal_ascii(element->local_name, "style"));
	link = element->ns == DOM_NS_HTML && element->tag == DOM_TAG_LINK;
	if (!style && !link)
		return 0;

	/* Its place in the order, whether or not its tree is collected. */
	error = style_context_place(gathering, element);
	if (error != 0)
		return error;

	/* A tree left as it is. */
	if (!gathering->take)
		return 0;

	/* A style element contributes an author sheet only when its type is CSS. */
	if (style) {
		/* Another type contributes nothing. */
		css = bind_style_type_css(element);
		if (!css)
			return 0;

		/* Collects the element's sheet. */
		error = style_context_add(gathering, element, NULL);
		return error;
	}

	/* A tree with a link is not taken in or out alone: the sheet may not be there yet, or never come. */
	style_context_note_wide(gathering, CSS_SHEET_WIDE_LINK);
	window = gathering->window;
	if (gathering->before != NULL || window->host.link_sheet == NULL || gathering->context->base_text.length == 0)
		return 0;

	/* The host puts the linked sheet in the new cascade. */
	error = window->host.link_sheet(window->host.context, gathering->context->engine, element, wb_buffer_string(&gathering->context->base_text), &gathering->context->waits);
	return error;
}

/* Collects the constructed sheets the tree being walked (the Document or a shadow root of it) adopted, in its tree. */
static int
style_context_adopted(
	struct style_context_gathering *gathering)
{
	const struct dom_adopted *adopted;
	struct dom_node *scope;
	size_t index;
	int error;

	/* Most trees adopted none. */
	adopted = dom_adopted_sheets(gathering->root);
	if (adopted == NULL)
		return 0;

	/* Each sheet's own element is in no tree: its sheet is put in the root's (NULL for the Document's). */
	scope = NULL;
	if (dom_shadow_of(gathering->root) != NULL)
		scope = gathering->root;
	for (index = 0; index < adopted->count; index++) {
		error = style_context_add(gathering, adopted->elements[index], scope);
		if (error != 0)
			return error;
	}

	/* Succeeded: the tree has the sheets it adopted. */
	return 0;
}

/* Takes one style element's sheet, parsed now or before: into the engine of a new cascade, or among those to be put in. */
static int
style_context_add(
	struct style_context_gathering *gathering,
	struct dom_element *element,
	struct dom_node *scope)
{
	struct bind_style_context *context;
	struct style_context_pending pending;
	struct wb_units units;
	struct css_sheet *sheet;
	const struct css_media *media;
	unsigned wide;
	int mine;
	int error;

	/* Primary and managed-child rendering share the actual native inline source association. */
	context = gathering->context;
	wb_units_init(&units);
	error = bind_style_sheet_source(element, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* The sheet of that text: none for a text that cannot be parsed, which contributes no author rules. */
	error = style_context_sheet(context, element, &units, &sheet, &mine);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Nothing to add. */
	if (sheet == NULL)
		return 0;

	/* Parses the style element's media attribute into engine-owned storage. */
	error = style_context_media(context, element, &media);

	/* The sheet as it goes into the cascade. */
	memset(&pending, 0, sizeof(pending));
	pending.sheet = sheet;
	pending.media = media;
	pending.owner = element;
	pending.scope = scope;
	wide = css_sheet_wide(sheet);
	style_context_note_wide(gathering, wide);

	/* A new cascade takes it now; one brought up takes it after the old ones are out, and holds it until then. */
	if (error == 0 && gathering->before == NULL) {
		error = style_context_put(context, &pending);
	} else if (error == 0) {
		/* Waits in the list, which holds it. */
		(void)css_sheet_hold(sheet);
		error = wb_vector_push(&gathering->pending, &pending);
		if (error != 0)
			css_sheet_destroy(sheet);
	}

	/* A sheet the table did not take is let go here, whether the engine holds it or not. */
	if (mine)
		css_sheet_destroy(sheet);
	if (error != 0)
		return error;

	/* Succeeded: this sheet participates under its media list. */
	return 0;
}

/* Adds a collected sheet after those of the engine, in the tree of its element or of the root that adopted it. */
static int
style_context_put(
	struct bind_style_context *context,
	const struct style_context_pending *pending)
{
	size_t first;
	int error;

	/* The engine holds it from here. */
	first = css_engine_sheet_count(context->engine);
	error = css_engine_add_parsed(context->engine, pending->sheet, &pending->media, 1U);
	if (error != 0)
		return error;

	/* Its selectors stay in the tree of the element, whose parent is the root of its implicit @scope, or of the root that adopted it. */
	css_engine_set_owner_from(context->engine, first, pending->owner);
	if (pending->scope != NULL)
		css_engine_set_scope(context->engine, pending->scope);

	/* Succeeded: the sheet is the engine's last. */
	return 0;
}

/* Notes what of the sheets of the shadow tree being walked reaches past it (nothing for the document's tree). */
static void
style_context_note_wide(
	struct style_context_gathering *gathering,
	unsigned wide)
{
	struct style_context_tree *tree;

	/* The document's sheets are never taken in or out alone. */
	tree = style_context_trees_find(gathering->trees, gathering->root);
	if (tree != NULL)
		tree->wide |= wide;
}

/* The entry of a root in a table of shadow trees, or NULL. */
static struct style_context_tree *
style_context_trees_find(
	const struct style_context_trees *trees,
	const struct dom_node *root)
{
	size_t place;

	/* An empty table has no places. */
	if (trees->capacity == 0)
		return NULL;

	/* The root's place, or the free place where it would be. */
	place = style_context_trees_place(trees, root);
	if (trees->entries[place].root == NULL)
		return NULL;

	/* Succeeded: the root's entry. */
	return &trees->entries[place];
}

/* The place of a root in a table with room, or the free place to put it in. */
static size_t
style_context_trees_place(
	const struct style_context_trees *trees,
	const struct dom_node *root)
{
	size_t place;

	/* Probes from the hash of the address (the high half of a product with the golden ratio spreads it). */
	place = (size_t)(((uint64_t)(uintptr_t)root * 11400714819323198485ULL) >> 32) & (trees->capacity - 1U);
	while (trees->entries[place].root != NULL && trees->entries[place].root != root)
		place = (place + 1U) & (trees->capacity - 1U);

	/* Succeeded: the root's place, or where it goes. */
	return place;
}

/* Puts a root that is not in the table into it, keeping it at most half full.  Returns 0 or ENOMEM. */
static int
style_context_trees_put(
	struct style_context_trees *trees,
	const struct dom_node *root,
	uint64_t stamp,
	unsigned wide)
{
	struct style_context_trees grown;
	size_t index;
	size_t place;

	/* A table twice as large (a power of two) when this one is half full. */
	if ((trees->count + 1U) * 2U > trees->capacity) {
		grown.count = trees->count;
		grown.capacity = trees->capacity == 0 ? 16U : trees->capacity * 2U;

		/* A size that does not fit in memory. */
		if (grown.capacity > SIZE_MAX / sizeof(*grown.entries))
			return ENOMEM;

		/* The new table, empty. */
		grown.entries = calloc(grown.capacity, sizeof(*grown.entries));
		if (grown.entries == NULL)
			return ENOMEM;

		/* Every entry goes to its place in the new one. */
		for (index = 0; index < trees->capacity; index++) {
			/* A place with no tree. */
			if (trees->entries[index].root == NULL)
				continue;

			/* The tree's entry moves. */
			place = style_context_trees_place(&grown, trees->entries[index].root);
			grown.entries[place] = trees->entries[index];
		}

		/* The new table takes the old one's place. */
		free(trees->entries);
		*trees = grown;
	}

	/* The new entry. */
	place = style_context_trees_place(trees, root);
	trees->entries[place].root = root;
	trees->entries[place].stamp = stamp;
	trees->entries[place].wide = wide;
	trees->count++;

	/* Succeeded: the root is found from now on. */
	return 0;
}

/*
 * The parsed sheet of a text for this cascade's base URL (*sheet, NULL for a text that cannot be parsed): the one the window's
 * table has, or a new one, parsed and resolved.  A new one goes into the table (which takes the text) and is the table's;
 * a verifying cascade keeps none, and then the holder is the caller's (*mine).
 */
static int
style_context_sheet(
	struct bind_style_context *context,
	struct dom_element *element,
	struct wb_units *units,
	struct css_sheet **sheet,
	int *mine)
{
	struct css_sheet *made;
	uint32_t hash;
	int error;

	/* A sheet parsed before from the same text against the same base. */
	*mine = 0;
	hash = wb_hash_units(units->data, units->length);
	*sheet = style_context_shared_find(context, hash, units);
	if (*sheet != NULL)
		return 0;

	/* A new one; a verification's parses are not counted. */
	if (!context->verification)
		wb_stats_add(WB_STAT_STYLE_FRAME_SHEETS_COUNT, 1);
	made = NULL;
	error = css_sheet_create(&made, element->node.document->heap, units->data, units->length);
	if (error != 0) {
		css_sheet_destroy(made);

		/* Allocation failure must prevent publication of an incomplete cascade. */
		if (error == ENOMEM)
			return error;

		/* A syntactically unusable sheet contributes no author rules. */
		return 0;
	}

	/* Its url() values name what the document's base URL says, not the page's. */
	if (context->has_base) {
		error = css_sheet_resolve_urls(made, style_context_resolve_url, context);
		if (error != 0) {
			css_sheet_destroy(made);
			return error;
		}
	}

	/* The table takes it, or a verification's stays the caller's. */
	if (context->verification) {
		*mine = 1;
	} else {
		error = style_context_shared_keep(context, hash, units, made);
		if (error != 0) {
			css_sheet_destroy(made);
			return error;
		}
	}

	/* Succeeded: the sheet is ready to add. */
	*sheet = made;
	return 0;
}

/* The sheet of the window's table parsed from the same text against the same base URL, or NULL. */
static struct css_sheet *
style_context_shared_find(
	const struct bind_style_context *context,
	uint32_t hash,
	const struct wb_units *units)
{
	const struct bind_shared_sheet *shared;
	const char *base;
	size_t index;
	int differs;

	/* Without a base URL the url() values stand as written. */
	base = context->has_base ? wb_buffer_string(&context->base_text) : NULL;
	shared = context->window->shared_sheets.items;
	for (index = 0; index < context->window->shared_sheets.count; index++) {
		if (shared[index].hash != hash || shared[index].length != units->length)
			continue;

		/* The URLs of the sheet were resolved against the same base. */
		if ((shared[index].base == NULL) != (base == NULL))
			continue;
		if (base != NULL && strcmp(shared[index].base, base) != 0)
			continue;

		/* The same hash and length: the texts themselves decide. */
		differs = 0;
		if (units->length != 0)
			differs = memcmp(shared[index].text, units->data, units->length * sizeof(uint16_t));
		if (differs != 0)
			continue;
		return shared[index].sheet;
	}

	/* Succeeded: none was parsed from this text. */
	return NULL;
}

/* Puts a sheet into the window's table, which takes its holder and the units of its text.  On an error both stay the caller's. */
static int
style_context_shared_keep(
	struct bind_style_context *context,
	uint32_t hash,
	struct wb_units *units,
	struct css_sheet *sheet)
{
	struct bind_shared_sheet shared;
	int error;

	/* The base URL the sheet was resolved against, if it has one. */
	memset(&shared, 0, sizeof(shared));
	if (context->has_base) {
		shared.base = strdup(wb_buffer_string(&context->base_text));
		if (shared.base == NULL)
			return ENOMEM;
	}

	/* The entry, which takes the text. */
	shared.hash = hash;
	shared.text = units->data;
	shared.length = units->length;
	shared.sheet = sheet;
	error = wb_vector_push(&context->window->shared_sheets, &shared);
	if (error != 0) {
		free(shared.base);
		return ENOMEM;
	}
	wb_units_init(units);

	/* Succeeded: the sheet is found by its text from now on. */
	return 0;
}

/* Lets one entry of the table of parsed sheets go. */
static void
style_context_shared_free(
	struct bind_shared_sheet *shared)
{
	/* The table's holder of the sheet, then what it is found by. */
	css_sheet_destroy(shared->sheet);
	free(shared->text);
	free(shared->base);
}

/* Lets go of the parsed sheets no cascade holds any more: those only the window's table holds. */
static void
style_context_shared_trim(
	struct bind_window *window)
{
	struct bind_shared_sheet *shared;
	size_t index;
	size_t kept;
	unsigned holds;

	/* The entries still in use move down over those that go. */
	shared = window->shared_sheets.items;
	kept = 0;
	for (index = 0; index < window->shared_sheets.count; index++) {
		holds = css_sheet_holds(shared[index].sheet);
		if (holds == 1U) {
			style_context_shared_free(&shared[index]);
			continue;
		}
		shared[kept] = shared[index];
		kept++;
	}

	/* The entries left are those still in use. */
	window->shared_sheets.count = kept;
}

/* Lets every parsed sheet of the window go (its cascades are destroyed first); the table stays empty and may be filled again. */
static void
style_context_shared_release(
	struct bind_window *window)
{
	struct bind_shared_sheet *shared;
	size_t index;

	/* Each entry, then the table itself. */
	shared = window->shared_sheets.items;
	for (index = 0; index < window->shared_sheets.count; index++)
		style_context_shared_free(&shared[index]);
	wb_vector_release(&window->shared_sheets);
}

/* Parses a style element's media text, with absence meaning all media. */
static int
style_context_media(
	struct bind_style_context *context,
	struct dom_element *element,
	const struct css_media **media)
{
	struct wb_units units;
	int present;
	int error;

	/* A missing media text imposes no condition on the sheet. */
	*media = NULL;

	/* Reads the media text the sheet has now (what the CSSOM set, or the attribute); absent selects the unconditional media list. */
	wb_units_init(&units);
	error = bind_style_sheet_media(element, &units, &present);
	if (error != 0 || !present) {
		wb_units_release(&units);
		return error;
	}

	/* The engine keeps the parsed list in its own arena. */
	error = css_engine_parse_media(context->engine, units.data, units.length, media);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* The arena-backed media list no longer needs the temporary text buffer. */
	wb_units_release(&units);

	/* Succeeded: the list is available until the context is released. */
	return 0;
}

/* Reports a frame's actual Document, or NULL for a retired window. */
struct dom_document *
bind_window_child_document(
	struct bind_window *window)
{
	if (window == NULL || window->detached)
		return NULL;
	return window->document;
}

/*
 * Makes a url() of the document's styling absolute against its base URL (an atom of the heap).  A value that is
 * empty, a fragment alone or cannot be resolved is left as it is (EINVAL and the like); only ENOMEM stops the caller.
 */
static int
style_context_resolve_url(
	void *argument,
	const struct vm_string *url,
	struct vm_string **resolved)
{
	struct bind_style_context *context;
	struct wb_buffer text;
	struct wb_buffer out;
	struct wb_units units;
	struct net_url parsed;
	size_t lead;
	int error;

	context = argument;
	*resolved = NULL;
	wb_buffer_init(&text);
	wb_buffer_init(&out);
	wb_units_init(&units);
	memset(&parsed, 0, sizeof(parsed));
	error = vm_string_to_utf8(url, &text);
	if (error == 0 && text.length == 0)
		error = EINVAL;

	/* A fragment alone always names an element of this document (whatever its base URL is), so it stays as written. */
	if (error == 0) {
		lead = 0;
		while (lead < text.length && (unsigned char)text.data[lead] <= 0x20U)
			lead++;
		if (lead < text.length && text.data[lead] == '#')
			error = EINVAL;
	}
	if (error == 0) {
		error = net_url_parse(wb_buffer_string(&text), text.length, &context->base, &parsed);
		if (error == 0) {
			error = net_url_serialize(&parsed, 0, &out);
			net_url_release(&parsed);
		}
	}
	if (error == 0)
		error = wb_utf8_to_units((const unsigned char *)out.data, out.length, &units);
	if (error == 0) {
		*resolved = vm_atom_from_units(context->heap, units.data, units.length);
		if (*resolved == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&text);
	wb_buffer_release(&out);
	wb_units_release(&units);
	return error;
}

/*
 * Gives a real length of a frame's viewport in CSS pixels as the frame's layout sees it: in whole device pixels down
 * at the scale, divided by the scale again.
 */
static float
style_context_viewport(
	double exact,
	double scale)
{
	return (float)floor(exact * scale + STYLE_CONTEXT_PIXEL_SLACK) / (float)scale;
}

/* Marks the box of an element whose style came out different from the one kept of it, or that had none, for a new layout. */
static void
style_context_changed(
	void *context,
	struct dom_element *element)
{
	UNUSED_PARAMETER(context);
	dom_changes_mark_layout(&element->node);
}
