/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Computing the styles ahead of the walks that need them.
 *
 * The building of the boxes (box_build_tree) and the restyle walk (layout_restyle) ask the engine for the style of
 * every element, one after another.  A pass can open a computing ahead of its own: the style of an element is computed
 * by the cascade on a lane of the engine, which writes nothing of the engine's but what it leaves in a record, and
 * the walk that keeps the styles takes the result (or, where the two are to be compared, computes the style itself).
 */

#ifndef KEILAND_BROWSER_LAYOUT_AHEAD_H
#define KEILAND_BROWSER_LAYOUT_AHEAD_H

#include <stddef.h>
#include <stdint.h>

struct css_engine;
struct css_style;
struct dom_document;
struct dom_element;

/* The pass whose styles are computed ahead: the building of the boxes (box_build_tree) or the restyle walk (layout_restyle). */
enum layout_ahead_pass {
	LAYOUT_AHEAD_BUILD,
	LAYOUT_AHEAD_RESTYLE
};

/*
 * How the styles are given (BROWSER_LAYOUT_STYLE_AHEAD).  The value is read when a pass opens; an unknown value is
 * the default.
 *  - off: the engine computes each style as the walk asks
 *  - inline: each style that is not kept is computed on a lane of its own as a check; the engine's own computation
 *    is the one used, and the two are compared, but for an element with motions or a transition, whose lane style
 *    is committed
 *  - serial: the styles below the root are computed ahead on one lane, in one walk, before the walk that keeps them
 *    (a build only when the engine keeps no style yet)
 *  - parallel: as serial, but the walk that computes ahead runs on the pool's lanes, and only when it can fork (threads
 *    are allowed, there is more than one lane, and the work is enough); otherwise the engine computes each style as the
 *    walk asks
 */
enum layout_ahead_mode {
	LAYOUT_AHEAD_OFF,
	LAYOUT_AHEAD_INLINE,
	LAYOUT_AHEAD_SERIAL,
	LAYOUT_AHEAD_PARALLEL
};

/* The mode used when BROWSER_LAYOUT_STYLE_AHEAD is not set. */
#define LAYOUT_AHEAD_DEFAULT	LAYOUT_AHEAD_OFF

/* The most bytes the styles computed ahead take in one pass (16 MiB on a 64-bit machine, 4 MiB on a 32-bit one): the walk computes no more past them. */
#define LAYOUT_AHEAD_BYTES_MAX	((size_t)(sizeof(void *) >= 8U ? 16U : 4U) * 1024U * 1024U)

struct layout_ahead;

/*
 * Opens a pass's computing ahead.
 *  - images: the pass looks images up (an <svg> or <object> may be shown as one)
 *  - unskip: the pass builds the content content-visibility hidden skips too
 *  - *ahead is NULL, with 0, when the mode is off, the log (BROWSER_LAYOUT_STYLE_LOG) is 0 and the profile
 *    (BROWSER_LAYOUT_PAR_PROFILE) is off or the pass is not BUILD: then nothing is done
 *  - when the log is on, the engine's log begins (css_engine_style_log_begin)
 *  - when the pass is BUILD and the profile is on, the engine's times go to the profile
 *  - a BUILD pass notes whether the engine keeps no style now (css_engine_kept_styles): only then does serial run
 * Returns 0 or ENOMEM (*ahead NULL).
 */
int layout_ahead_open(struct css_engine *css, struct dom_document *document, enum layout_ahead_pass pass, int images, int unskip, struct layout_ahead **ahead);

/*
 * Closes a pass's computing ahead.
 *  - when the log is on: writes the log's line and the counts' line on standard error
 *  - adds its counts to the process's counters (base/stats.h) and frees all
 * A NULL ahead is nothing.
 */
void layout_ahead_close(struct layout_ahead *ahead);

/* Tells how the styles are given in a pass (off for a NULL ahead). */
enum layout_ahead_mode layout_ahead_mode_of(const struct layout_ahead *ahead);

/*
 * Serial and parallel modes only (otherwise nothing): computes ahead the styles of the elements below root that the pass will ask
 * for, walking the flat tree as the pass does.  The walk first weighs the flat tree (it makes a slot for every
 * element and notes which have a current kept style), then computes the styles in a second walk.
 *  - children: the style root's children inherit from, as the pass gives it them; it stays as it is until close
 *  - depth: the children's depth as the pass counts it
 *  - a build computes ahead only when the engine kept no style when the pass opened
 *  - a restyle computes ahead only when styles were dropped or invalidated since the previous pass closed, and the
 *    walk leaves alone the subtrees whose styles are all kept and current and are predicted to stay so; in parallel
 *    mode only when the dropped styles are enough to pay for what makes the lanes ready
 *  - in parallel mode the walk forks groups of the children of an element on the pool's threads, with the engine shared
 *    among the lanes; the walk is over when this returns
 * Never fails the pass: what it cannot compute is left to the pass, and nothing is used when the lane was faulty.
 */
void layout_ahead_run(struct layout_ahead *ahead, struct dom_element *root, const struct css_style *children, int depth);

/*
 * Gives an element its style for the building of the boxes: what css_engine_compute would give, with the same counts,
 * marks and callbacks, in the same order.  It is the kept style, or the one computed ahead when the parent's style is
 * the one it was computed from, or one computed now (always for the root, whose parent is NULL).  ahead may be NULL.
 */
int layout_ahead_compute(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, struct css_style *style);

/* The same for the restyle walk: what css_engine_restyle gives (*style, 0 or ENOENT or an error).  current: whether the engine's style of the element is current (the walk asked already).  ahead may be NULL. */
int layout_ahead_restyle(struct layout_ahead *ahead, struct css_engine *css, struct dom_element *element, const struct css_style *parent, int current, struct css_style *scratch, const struct css_style **style);

#endif
