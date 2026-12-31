/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Computes styles in initial child Documents without a page host. */

#include "bind/internal.h"
#include "bind/style-trees.h"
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
	const struct bind_style_trees *before;
	/* The shadow trees met by the walk, which the cascade keeps. */
	struct bind_style_trees *trees;
	/* The sheets of the changed trees (struct style_context_pending), when before is set. */
	struct wb_vector pending;
	/* Every place a sheet is added in, in order (struct bind_style_place). */
	struct wb_vector order;
	/* The tree being walked (the document's node, or a shadow root), and whether its sheets are collected. */
	struct dom_node *root;
	int take;
};

/*
 * One cascade of a child Document; the engine holds the sheets it was made
 * with.  The Window it was made for has one hold of it (the caller of one
 * made to verify has it), and each layout made with its engine one more: the
 * boxes' styles point into the engine, which stays while any hold does.
 */
struct bind_style_context {
	struct css_engine *engine;
	/* The window whose table of parsed sheets the cascade takes them from. */
	struct bind_window *window;
	/* Set for a cascade made to verify: it takes sheets from the window's table and puts none there. */
	int verification;
	uint32_t generation;
	uint32_t sheets_generation;
	uint32_t meta_generation;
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
	struct bind_style_trees trees;
	/* Set while the engine's sheets are changed, and left set when a change failed: the cascade is then made again. */
	int stale;
	/* The next of the window's retired ones (style_retired). */
	struct bind_style_context *next;
	/*
	 * The holds of this cascade; the one that brings it to zero destroys it.
	 * Changed atomically: a layout may be let go on the style thread.
	 */
	unsigned holds;
	/* Set for one counted among the frames' engines made, which is then counted when it is released. */
	int counted;
	/* The cascade whose styles this one's changed from, held until a layout is made of this one's (NULL: none). */
	struct bind_style_context *previous;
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
static int style_context_resolve_base_url(void *argument, const struct vm_string *base, const struct vm_string *url, struct vm_string **resolved);
static int style_context_resolve_against(void *argument, const struct vm_string *url, struct vm_string **resolved);
static int style_context_resolve_sheet(struct bind_style_context *context, struct css_sheet *sheet);
static float style_context_viewport(double exact, double scale);

/*
 * The cascade of an element's ancestors down to it, lent to the style thread
 * (style_context_compute_once): the engine, the ancestors (the element
 * first), the scratch inheritance, the style it writes, the pseudo-element
 * asked for and whether a query container was asked for.
 */
struct style_context_args {
	struct bind_window *window;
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
static void style_context_leave(struct bind_style_context *context);
static void style_context_retired_release(struct bind_window *window);
static int style_context_control_validity(void *argument, struct dom_element *element);
static int style_context_compute_for(struct bind_window *window, struct dom_element *element, int pseudo, const struct vm_string *name, struct css_style *style);
static int style_context_compute_once(struct bind_window *window, struct dom_element *element, int pseudo, const struct vm_string *name, struct css_style *style, int *contained);
static int style_context_compute_work(void *argument);
static int style_context_highlight(struct style_context_args *args);
static void style_context_sync(struct bind_window *window, struct bind_style_context *context, const char **why);
static void style_context_sync_trees(struct style_context_gathering *gathering, const char **why);
static int style_context_gather(struct style_context_gathering *gathering);
static int style_context_enter(struct style_context_gathering *gathering, struct dom_node *root);
static int style_context_element(struct style_context_gathering *gathering, struct dom_element *element);
static int style_context_adopted(struct style_context_gathering *gathering);
static int style_context_place(struct style_context_gathering *gathering, const struct dom_element *element);
static int style_context_add(struct style_context_gathering *gathering, struct dom_element *element, struct dom_node *scope);
static int style_context_put(struct bind_style_context *context, const struct style_context_pending *pending);
static void style_context_note_wide(struct style_context_gathering *gathering, unsigned wide);
static int style_context_media(struct bind_style_context *context, struct dom_element *element, const struct css_media **media);
static int style_context_sheet(struct bind_style_context *context, struct dom_element *element, struct wb_units *units, struct css_sheet **sheet, int *mine);
static struct css_sheet *style_context_shared_find(const struct bind_style_context *context, uint32_t hash, const struct wb_units *units, int quirks);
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

	/* The window's transitions and animations are brought to the clock's time first, unless a caller reads styles of it. */
	if (window->style_holds == 0U && window->host.child_motions != NULL)
		window->host.child_motions(window->host.context, window, NULL, 0);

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
		context->counted = 1;

		/* Retires the prior C cache after the complete replacement is published. */
		old = window->style_context;
		window->style_context = context;
		style_context_told(old, why, started);

		/* The retired engine, which a layout may still hold, computes without the window's transitions from now on. */
		if (old != NULL) {
			css_engine_set_restyling(old->engine, NULL, NULL);
			css_engine_set_marks(old->engine, 0);
			css_engine_set_motions(old->engine, NULL);
		}

		/*
		 * A Document other than the retired one's starts with no transitions or animations.  Otherwise what runs goes on,
		 * and the new engine's styles change from those the last layout was made of (the retired cascade's, or the one it
		 * still holds itself), which stay until a layout is made of the new ones.
		 */
		if (old != NULL && old->document != window->document) {
			bind_window_motions_release(window);
		} else if (old != NULL) {
			if (old->previous != NULL) {
				context->previous = old->previous;
				old->previous = NULL;
			} else {
				bind_window_child_styles_keep(old);
				context->previous = old;
			}
			css_engine_set_previous(context->engine, context->previous->engine);
		}
		if (window->host.child_motions != NULL)
			window->host.child_motions(window->host.context, window, context->engine, 0);
		if (old != NULL) {
			old->next = window->style_retired;
			window->style_retired = old;
		}

		/* It goes now, unless a caller still reads the styles it computed from it. */
		if (window->style_holds == 0U)
			style_context_retired_release(window);

		/* The parsed sheets no cascade holds any more go with it (those of a retired one stay until it does). */
		style_context_shared_trim(window);

		/* What leaves the tree is forgotten by the window's transitions and animations, kept engine or not. */
		if (window->host.child_node_removed != NULL) {
			window->document->change_removed = style_context_change_removed;
			window->document->change_scope_context = window;
		}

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
	if (window->host.child_motions != NULL)
		window->host.child_motions(window->host.context, window, context->engine, 1);

	/* Succeeded: the engine is the holder's until it is discarded. */
	*engine = context->engine;
	*holder = context;
	return 0;
}

/*
 * Lets go of a hold of a cascade (NULL: nothing): the one of
 * bind_window_child_styles_fresh, or one of bind_window_child_styles_hold or
 * bind_window_child_styles_keep.
 */
void
bind_window_child_styles_discard(
	struct bind_style_context *holder)
{
	/* The last hold destroys it. */
	style_context_destroy(holder);
}

/*
 * Holds the cascade a window has now for a layout made with its engine, which
 * then stays while the layout does.  The holder goes with
 * bind_window_child_styles_discard.  NULL when the engine given is not the one
 * of the window's cascade now.
 */
struct bind_style_context *
bind_window_child_styles_hold(
	struct bind_window *window,
	const struct css_engine *engine)
{
	struct bind_style_context *context;

	/* A window without a cascade has none to hold. */
	if (window == NULL || window->style_context == NULL)
		return NULL;

	/* Only the cascade that engine belongs to serves. */
	context = window->style_context;
	if (context->engine != engine)
		return NULL;

	/* Succeeded: the caller has one more hold of the cascade. */
	bind_window_child_styles_keep(context);
	return context;
}

/* Adds a hold of a cascade already held, for one more layout made with its engine. */
void
bind_window_child_styles_keep(
	struct bind_style_context *holder)
{
	/* The hold keeps the engine until it is discarded. */
	(void)portable_atomic_add_fetch(&holder->holds, 1U, PORTABLE_RELAXED);
}

/*
 * Lets go of what a child's engine changed its styles from, once a layout is
 * made of them (engine: the one of that layout; nothing is done for another).
 */
void
bind_window_child_styles_settle(
	struct bind_window *window,
	const struct css_engine *engine)
{
	struct bind_style_context *context;

	/* Only the window's cascade of that engine. */
	context = window->style_context;
	if (context == NULL || context->engine != engine)
		return;

	/* What the styles changed from goes, and the cascade it came from. */
	css_engine_settle(context->engine);
	style_context_destroy(context->previous);
	context->previous = NULL;
}

/* Lets the window's transitions and animations go, and takes them from its engines. */
void
bind_window_motions_release(
	struct bind_window *window)
{
	struct bind_style_context *context;
	struct bind_motions *state;

	/* A window that has none. */
	state = window->motions_state;
	if (state == NULL)
		return;
	window->motions_state = NULL;

	/* No engine of the window's points at them any more. */
	context = window->style_context;
	if (context != NULL) {
		css_engine_set_motions(context->engine, NULL);
		css_engine_set_restyling(context->engine, NULL, NULL);
	}

	/* A use under way frees them when it ends. */
	state->released = 1;
	if (state->holds != 0U)
		return;
	css_motions_destroy(state->motions);
	free(state);
}

/* Keeps a window's transitions and animations (NULL: it has none) until bind_window_motions_let_go. */
struct bind_motions *
bind_window_motions_hold(
	struct bind_window *window)
{
	struct bind_motions *state;

	state = window->motions_state;
	if (state != NULL)
		state->holds++;
	return state;
}

/* Ends a bind_window_motions_hold: a record the window let go meanwhile is freed with the last one. */
void
bind_window_motions_let_go(
	struct bind_motions *state)
{
	/* Another use keeps it, or the window does. */
	state->holds--;
	if (state->holds != 0U || !state->released)
		return;

	/* The window let it go. */
	css_motions_destroy(state->motions);
	free(state);
}

/*
 * Whether a window's transitions and animations have something to tell: a
 * change was noted, one runs, is due to change, only turns or was cancelled.
 */
int
bind_window_motions_due(
	const struct bind_motions *state)
{
	if (state->wake || css_motions_running(state->motions) || css_motions_change_due(state->motions))
		return 1;
	if (css_motions_turn_rest(state->motions, NULL, NULL) != 0)
		return 1;
	return css_motions_cancels(state->motions) != state->cancels;
}

/* Asks for a rendering update of the window when its transitions or animations have something to tell. */
void
bind_window_motions_wake(
	struct bind_window *window)
{
	struct bind_motions *state;

	/* A use under way (the telling of the events) asks for what follows itself. */
	state = window->motions_state;
	if (state == NULL || state->holds != 0U || window->detached || !bind_window_motions_due(state))
		return;
	(void)bind_rendering_request(window);
}

/*
 * Brings the animations of a window to the time of the frame (bind_host
 * animation_tick, or for a frame its own): gives how many still run, and *rest
 * the milliseconds until the next step of those that only turn.
 */
int
bind_window_animation_tick(
	struct bind_window *window,
	int *rest)
{
	/* A frame's window runs its own. */
	*rest = 0;
	if (window->context_depth != 0 && window->host.child_animation_tick != NULL)
		return window->host.child_animation_tick(window->host.context, window, rest);
	if (window->host.animation_tick == NULL)
		return 0;
	return window->host.animation_tick(window->host.context, rest);
}

/* Brings the animations of a window to its time between frames (for a frame, its own). */
void
bind_window_animation_catch_up(
	struct bind_window *window)
{
	/* A frame's window runs its own. */
	if (window->context_depth != 0 && window->host.child_animation_catch_up != NULL) {
		window->host.child_animation_catch_up(window->host.context, window);
		return;
	}
	if (window->host.animation_catch_up != NULL)
		window->host.animation_catch_up(window->host.context);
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

	/* The caller's hold, which a failure below lets go. */
	context->holds = 1U;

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
		css_engine_set_base_url_resolver(context->engine, style_context_resolve_base_url, context);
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
	wb_vector_init(&gathering.order, sizeof(struct bind_style_place));
	error = style_context_gather(&gathering);
	if (error == 0)
		bind_style_trees_note_order(&context->trees, &gathering.order);

	/* The walk's lists go; a cascade the walk failed for goes too. */
	wb_vector_release(&gathering.pending);
	wb_vector_release(&gathering.order);
	if (error != 0) {
		style_context_destroy(context);
		return error;
	}

	/* The color scheme its meta asks for (read again when meta_generation changes). */
	context->scheme_bits = bind_document_color_scheme(window->document);
	context->meta_generation = window->document->meta_generation;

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
	if (window->motions_state != NULL && css_motions_calc_crowded(window->motions_state->motions)) {
		css_motions_rehold(window->motions_state->motions);
		crowded = 1;
	}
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

	/* Re-read the color-scheme meta only when a meta subtree or attribute changed. */
	if (context->meta_generation != document->meta_generation) {
		context->scheme_bits = bind_document_color_scheme(document);
		context->meta_generation = document->meta_generation;
	}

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

	/* The window's transitions, animations, and style policy flags forget the subtree. */
	window = argument;
	if (window->host.child_node_removed != NULL)
		window->host.child_node_removed(window->host.context, window, node);

	/* Only an engine that keeps styles, and only elements have them. */
	context = window->style_context;
	if (context == NULL || !window->host.keep_styles || node->type != DOM_ELEMENT)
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
	css_engine_set_window_fullscreen(context->engine, window->window_fullscreen);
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
 * in tree order in the document with that name and a content that gives a scheme.
 */
unsigned
bind_document_color_scheme(
	const struct dom_document *document)
{
	static const char name[] = "color-scheme";
	const struct dom_node *walk;
	const struct dom_element *element;
	const struct vm_string *value;
	uint16_t units[256];
	size_t length;
	size_t index;
	unsigned bits;
	unsigned c;
	int same;

	/* Walks the document in tree order so color-scheme metas in body also apply. */
	for (walk = document->node.first_child; walk != NULL; ) {
		if (walk->type == DOM_ELEMENT) {
			element = (const struct dom_element *)walk;
			if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_META) {
				/* name is color-scheme, in any case. */
				value = dom_attribute_ascii(element, "name");
				if (value != NULL && value->length == sizeof(name) - 1U) {
					same = 1;
					for (index = 0; index < sizeof(name) - 1U && same; index++) {
						c = vm_string_at(value, index);
						if (c >= 'A' && c <= 'Z')
							c += 'a' - 'A';
						same = c == (unsigned)name[index];
					}
					if (same) {
						/* The first one whose content gives a scheme decides; one that gives none is skipped. */
						value = dom_attribute_ascii(element, "content");
						if (value != NULL && value->length <= sizeof(units) / sizeof(units[0])) {
							length = value->length;
							for (index = 0; index < length; index++)
								units[index] = vm_string_at(value, index);
							bits = css_color_scheme_bits(units, length);
							if (bits != 0U)
								return bits;
						}
					}
				}
			}
		}

		/* Advances in tree order within the document. */
		if (walk->first_child != NULL) {
			walk = walk->first_child;
		} else {
			while (walk != &document->node && walk->next == NULL)
				walk = walk->parent;
			if (walk == &document->node)
				break;
			walk = walk->next;
		}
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
	css_engine_set_window_fullscreen(window->query_css, window->window_fullscreen);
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
	uint32_t doc_generation;
	const uint16_t *rules;
	size_t rules_length;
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

	/* Advances transition generation once per distinct document generation for standalone child cascades. */
	if (window->motions_state != NULL && window->motions_state->motions != NULL) {
		doc_generation = window->document->generation - window->document->quiet_generation;
		if (window->motions_state->doc_generation != doc_generation) {
			window->motions_state->doc_generation = doc_generation;
			css_motions_generation_advance(window->motions_state->motions);
		}
	}

	/* A view transition's pseudo-element is matched by the user agent's rules of the names the document's transition shows. */
	if (pseudo >= CSS_PSEUDO_ELEMENT_VT_ROOT && pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW && window->host.view_transition_rules != NULL) {
		window->host.view_transition_rules(window->host.context, window->document, &rules, &rules_length);
		error = css_engine_set_transition_rules(engine, rules, rules_length);
		if (error != 0) {
			wb_vector_release(&ancestors);
			return error;
		}
	}

	/* Keeps the previous ancestor's computed inheritance in checked C storage. */
	inherited = malloc(sizeof(*inherited));
	if (inherited == NULL) {
		wb_vector_release(&ancestors);
		return ENOMEM;
	}

	/* Computes from the outermost ancestor down to the requested element, on the style thread. */
	args.window = window;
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

	/* A change the computation found has its events told by the next rendering update. */
	bind_window_motions_wake(window);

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

	/* The measure of the digit 0 (the style thread asks the text), and the styles a changed width makes stale. */
	args = argument;
	if (args->window->host.zero_refresh != NULL)
		(void)args->window->host.zero_refresh(args->window->host.context, args->engine, args->window->document);

	/* Each ancestor from the outermost, inheriting from the one before. */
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

	/* A highlight, or the selection, inherits from the same one of the elements above. */
	if (args->pseudo == CSS_PSEUDO_ELEMENT_HIGHLIGHT || args->pseudo == CSS_PSEUDO_ELEMENT_SELECTION)
		return style_context_highlight(args);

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

/* Computes the style of a ::highlight() or the ::selection of the last ancestor (the element), inheriting from the same one of those above. */
static int
style_context_highlight(
	struct style_context_args *args)
{
	struct css_style *chain;
	struct dom_element *ancestor;
	const struct css_style *parent;
	size_t index;
	int error;

	/* The element's style of each level, and the highlight above it. */
	chain = malloc(3U * sizeof(*chain));
	if (chain == NULL)
		return ENOMEM;
	parent = NULL;
	error = 0;
	for (index = args->ancestors->count; error == 0 && index != 0; index--) {
		ancestor = *(struct dom_element **)wb_vector_at(args->ancestors, index - 1U);
		error = css_engine_compute(args->engine, ancestor, parent, &chain[0]);
		if (error != 0)
			break;
		chain[1] = chain[0];
		parent = &chain[1];
		error = css_engine_compute_highlight(args->engine, ancestor, args->name, &chain[0], index == args->ancestors->count ? NULL : &chain[2], args->style);
		if (error == 0)
			chain[2] = *args->style;
	}
	free(chain);
	return error;
}

/*
 * Releases the child cascade without inspecting possibly finalized DOM cells.
 */
void
bind_style_context_release(
	struct bind_window *window)
{
	/* The transitions and animations first: the engines are taken from them. */
	bind_window_motions_release(window);

	/* No permanent VM roots are registered by the C context; a layout made with its engine may still hold it. */
	style_context_leave(window->style_context);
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

/* Lets go of the caches the window retired while their styles were held. */
static void
style_context_retired_release(
	struct bind_window *window)
{
	struct bind_style_context *context;

	while (window->style_retired != NULL) {
		context = window->style_retired;
		window->style_retired = context->next;
		style_context_leave(context);
	}
}

/*
 * The window lets go of its hold of a cache: what the engine grew no longer
 * counts for the frames' engines, so that one kept only by a layout asks no
 * other to be made again.
 */
static void
style_context_leave(
	struct bind_style_context *context)
{
	/* A window may have no cascade. */
	if (context == NULL)
		return;

	/* Its growth leaves the frames' total. */
	if (context->growth != 0) {
		(void)portable_atomic_sub_fetch(&style_context_growth_total, context->growth, PORTABLE_RELAXED);
		context->growth = 0;
	}

	/* Its hold goes. */
	style_context_destroy(context);
}

/*
 * Lets go of one hold of a cache; the last releases it, and its engine lets go
 * of the sheets it holds.
 */
static void
style_context_destroy(
	struct bind_style_context *context)
{
	unsigned left;

	/* Partial construction may not have allocated a context yet. */
	if (context == NULL)
		return;

	/* The window or a layout still holds it. */
	left = portable_atomic_sub_fetch(&context->holds, 1U, PORTABLE_ACQ_REL);
	if (left != 0U)
		return;

	/* The cascade its styles changed from, which it held. */
	style_context_destroy(context->previous);
	context->previous = NULL;

	/* A frame's engine counted when it was made. */
	if (context->counted)
		wb_stats_add(WB_STAT_STYLE_FRAME_ENGINES_RELEASED_COUNT, 1);

	/* Destroying the engine reads C storage, never DOM cells or the Window. */
	css_engine_destroy(context->engine);

	if (context->has_base)
		net_url_release(&context->base);

	/* Discards the shadow trees' table, the base's text, the waits and the cache itself. */
	bind_style_trees_release(&context->trees);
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
	struct bind_style_trees now;
	struct style_context_pending *pending;
	size_t index;

	/* The walk collects the changed trees' sheets and leaves the engine as it is. */
	memset(&now, 0, sizeof(now));
	memset(&gathering, 0, sizeof(gathering));
	gathering.context = context;
	gathering.window = window;
	gathering.before = &context->trees;
	gathering.trees = &now;
	wb_vector_init(&gathering.pending, sizeof(struct style_context_pending));
	wb_vector_init(&gathering.order, sizeof(struct bind_style_place));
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
		bind_style_trees_release(&context->trees);
		context->trees = now;
		wb_stats_add(WB_STAT_STYLE_SHADOW_SWAPS_COUNT, 1);
		style_context_shared_trim(window);
	} else {
		bind_style_trees_release(&now);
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
	const struct style_context_pending *pending;
	struct wb_vector gone;
	size_t index;
	int error;

	/* The walk that collects. */
	error = style_context_gather(gathering);
	if (error != 0) {
		*why = "sheets";
		return;
	}

	/* Whether the changed trees can be taken in and out alone, and which of them go. */
	bind_style_trees_note_order(gathering->trees, &gathering->order);
	wb_vector_init(&gone, sizeof(const struct dom_node *));
	error = bind_style_trees_compare(gathering->before, gathering->trees, &gone, why);
	if (error != 0)
		*why = "sheets";

	/* The cascade is made again instead. */
	if (*why != NULL) {
		wb_vector_release(&gone);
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
	struct bind_style_place place;
	int error;

	/* The walk's order. */
	place.root = gathering->root;
	place.element = element;
	error = wb_vector_push(&gathering->order, &place);
	return error;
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
	const struct bind_style_tree *old;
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
		old = bind_style_trees_find(gathering->before, root);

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
	if (bind_style_trees_find(gathering->trees, root) != NULL)
		return 0;

	/* Notes it in the table of the walk. */
	error = bind_style_trees_put(gathering->trees, root, stamp, wide);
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

	/* A style element contributes an author sheet only when its type is CSS and policy admitted it. */
	if (style) {
		/* A refused or unjudged parser-created style element contributes no sheet and triggers no @import fetches. */
		if ((element->node.flags & (DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING)) != 0U)
			return 0;

		/* Another type contributes nothing. */
		css = bind_style_type_css(element);
		if (!css)
			return 0;
	} else {
		/* A tree with a link is not taken in or out alone: the sheet may not be there yet, or never come. */
		style_context_note_wide(gathering, CSS_SHEET_WIDE_LINK);
	}

	/* The host puts in a new cascade the linked sheet, or the style element's when that imports others (ENOENT: it does not). */
	window = gathering->window;
	error = style ? ENOENT : 0;
	if (gathering->before == NULL && window->host.link_sheet != NULL && gathering->context->base_text.length != 0)
		error = window->host.link_sheet(window->host.context, gathering->context->engine, element, wb_buffer_string(&gathering->context->base_text), &gathering->context->waits);

	/* Any other style element's sheet is collected here; a tree with imports is not taken in or out alone, as one with a link. */
	if (style && error == ENOENT)
		error = style_context_add(gathering, element, NULL);
	else if (style && error == 0)
		style_context_note_wide(gathering, CSS_SHEET_WIDE_IMPORT);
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
	struct bind_style_tree *tree;

	/* The document's sheets are never taken in or out alone. */
	tree = bind_style_trees_find(gathering->trees, gathering->root);
	if (tree != NULL)
		tree->wide |= wide;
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
	int quirks;
	int error;

	/* A sheet parsed before from the same text against the same base. */
	*mine = 0;
	hash = wb_hash_units(units->data, units->length);
	quirks = 0;
	if (element->node.document->quirks == DOM_QUIRKS)
		quirks = 1;
	*sheet = style_context_shared_find(context, hash, units, quirks);
	if (*sheet != NULL)
		return 0;

	/* A new one; a verification's parses are not counted. */
	if (!context->verification)
		wb_stats_add(WB_STAT_STYLE_FRAME_SHEETS_COUNT, 1);
	made = NULL;
	error = css_sheet_create_quirks(&made, element->node.document->heap, units->data, units->length, quirks);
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
		error = style_context_resolve_sheet(context, made);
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
	const struct wb_units *units,
	int quirks)
{
	const struct bind_shared_sheet *shared;
	const char *base;
	size_t index;
	int differs;
	int mode;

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
		mode = css_sheet_is_quirks(shared[index].sheet);
		if (mode != quirks)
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

/*
 * Lets every parsed sheet of the window go (its cascades left first; one a
 * layout holds keeps its own hold of its sheets); the table stays empty and
 * may be filled again.
 */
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
 * Resolves a CSS URL string against base into a heap atom.  An empty value, a
 * fragment-only URL, or one that cannot be parsed returns EINVAL (leaving the
 * caller to keep it as written); only ENOMEM signals an allocation failure.
 */
int
bind_resolve_css_url(
	struct vm_heap *heap,
	const struct net_url *base,
	const struct vm_string *url,
	struct vm_string **resolved)
{
	struct wb_buffer text;
	struct wb_buffer out;
	struct wb_units units;
	struct net_url parsed;
	size_t lead;
	int error;

	*resolved = NULL;
	wb_buffer_init(&text);
	wb_buffer_init(&out);
	wb_units_init(&units);
	memset(&parsed, 0, sizeof(parsed));
	error = vm_string_to_utf8(url, &text);
	if (error == 0 && text.length == 0U)
		error = EINVAL;

	/* A fragment alone always names an element of this document (whatever its base URL is), so it stays as written. */
	if (error == 0) {
		lead = 0U;
		while (lead < text.length && (unsigned char)text.data[lead] <= 0x20U)
			lead++;
		if (lead < text.length && text.data[lead] == '#')
			error = EINVAL;
	}
	if (error == 0) {
		error = net_url_parse(wb_buffer_string(&text), text.length, base, &parsed);
		if (error == 0) {
			error = net_url_serialize(&parsed, 0, &out);
			net_url_release(&parsed);
		}
	}
	if (error == 0)
		error = wb_utf8_to_units((const unsigned char *)out.data, out.length, &units);
	if (error == 0) {
		*resolved = vm_atom_from_units(heap, units.data, units.length);
		if (*resolved == NULL)
			error = ENOMEM;
	}
	wb_buffer_release(&text);
	wb_buffer_release(&out);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: reports the resolved URL atom. */
	return 0;
}

/*
 * Resolves the value of a -webkit-cross-fade(): a NUL, the fraction, and the
 * two URLs each after a NUL, as values.c makes it.
 */
int
bind_resolve_cross_fade(
	struct vm_heap *heap,
	const struct vm_string *url,
	css_url_resolver resolve,
	void *context,
	struct vm_string **resolved)
{
	struct wb_units text;
	struct wb_units made;
	struct vm_string *part;
	struct vm_string *absolute;
	size_t start;
	size_t end;
	int error;

	/* Each part with the NUL before it: the fraction, the first, is copied, and a URL resolved. */
	*resolved = NULL;
	wb_units_init(&text);
	wb_units_init(&made);
	error = vm_string_append_units(url, &text);
	for (start = 0; error == 0 && start < text.length; start = end) {
		end = start + 1U;
		while (end < text.length && text.data[end] != 0)
			end++;
		absolute = NULL;
		if (start != 0) {
			part = vm_atom_from_units(heap, text.data + start + 1U, end - start - 1U);
			error = part == NULL ? ENOMEM : resolve(context, part, &absolute);
			if (error == ENOMEM)
				break;
			if (error != 0)
				absolute = NULL;
		}
		error = wb_units_append(&made, text.data + start, absolute != NULL ? 1U : end - start);
		if (error == 0 && absolute != NULL)
			error = vm_string_append_units(absolute, &made);
	}

	/* The whole, as an atom again. */
	if (error == 0) {
		*resolved = vm_atom_from_units(heap, made.data, made.length);
		if (*resolved == NULL)
			error = ENOMEM;
	}
	wb_units_release(&text);
	wb_units_release(&made);
	return error;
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
	int error;

	/* A -webkit-cross-fade() names two URLs, each resolved here in its turn. */
	context = argument;
	if (url->length > 0 && vm_string_at(url, 0) == 0)
		return bind_resolve_cross_fade(context->heap, url, style_context_resolve_url, argument, resolved);
	error = bind_resolve_css_url(context->heap, &context->base, url, resolved);
	if (error != 0)
		return error;

	/* Succeeded: the URL was resolved against the style context's base. */
	return 0;
}

/* The base a var() value's URL is resolved against, parsed, and the heap its atom is made in. */
struct style_context_against {
	struct vm_heap *heap;
	struct net_url url;
};

/* Resolves a URL against a parsed base (one of a var() value), as an atom. */
static int
style_context_resolve_against(
	void *argument,
	const struct vm_string *url,
	struct vm_string **resolved)
{
	struct style_context_against *against;

	/* A -webkit-cross-fade() names two URLs, each resolved here in its turn. */
	against = argument;
	if (url->length > 0 && vm_string_at(url, 0) == 0)
		return bind_resolve_cross_fade(against->heap, url, style_context_resolve_against, argument, resolved);
	return bind_resolve_css_url(against->heap, &against->url, url, resolved);
}

/* Resolves a URL a var() value ends with against the base of the declaration that used var() (EINVAL: as written). */
static int
style_context_resolve_base_url(
	void *argument,
	const struct vm_string *base,
	const struct vm_string *url,
	struct vm_string **resolved)
{
	struct bind_style_context *context;
	struct style_context_against against;
	struct wb_buffer text;
	int error;

	/* The base atom parsed. */
	context = argument;
	against.heap = context->heap;
	memset(&against.url, 0, sizeof(against.url));
	wb_buffer_init(&text);
	error = vm_string_to_utf8(base, &text);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&text), text.length, NULL, &against.url);
	if (error == 0)
		error = style_context_resolve_against(&against, url, resolved);
	net_url_release(&against.url);
	wb_buffer_release(&text);
	return error;
}

/* Resolves a sheet's URLs against the document's base URL, which its var() and custom declarations keep for theirs. */
static int
style_context_resolve_sheet(
	struct bind_style_context *context,
	struct css_sheet *sheet)
{
	struct wb_units units;
	struct vm_string *base;
	int error;

	/* The base's text as an atom. */
	base = NULL;
	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)context->base_text.data, context->base_text.length, &units);
	if (error == 0) {
		base = vm_atom_from_units(context->heap, units.data, units.length);
		if (base == NULL)
			error = ENOMEM;
	}
	wb_units_release(&units);
	if (error == ENOMEM)
		return error;

	/* The sheet's own URLs. */
	return css_sheet_resolve_urls(sheet, base, style_context_resolve_url, context);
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
