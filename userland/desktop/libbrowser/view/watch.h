/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The view's side of the lines of the times of a page's loading
 * (base/watch.h): how much of what the viewport shows each committed frame
 * changed, when the frames were presented, what became of the pictures in
 * the viewport, and how the videos go.  The lines:
 *
 *   nav at= nav= rules=                the first frame of a navigation; rules is the version of these lines
 *   input at= run=                     a button was pressed (when it was made, and when the page was given it)
 *   commit at= serial= shown= nav= items= text= images= waiting= thumbs= video= frames= content= layout= cost= spent=
 *                                      a frame that changed something: how many items the viewport shows, its
 *                                      texts, its pictures with pixels, those waiting for theirs, the pictures as
 *                                      large as a thumbnail, whether it shows a video (1 its picture, 2 a hole for a
 *                                      layer), the frames of other agents, how many pixels' worth of items differ
 *                                      from the frame before (content) or came, went or moved (layout), and the
 *                                      microseconds this look took, and all of them so far
 *   present at= serial=                a frame was presented
 *   page at= images= missing= blank= failed= out=
 *                                      the <img> elements in the viewport changed, or are first told of a page: how
 *                                      many, how many still wait for a picture, have no source, or failed; and how
 *                                      many of the elements left out are in the viewport.  Nothing is told while
 *                                      the page is to be laid out again: what the line before says may not hold
 *   media at= n= layer= time= ready= paused= width= height= player= ad=
 *                                      a video goes on, from its place in the page's table, with the layer its
 *                                      pictures go to
 *   frame at= layer= way=             a picture of a video was handed on: to its layer (way=layer) or to the window's
 *                                      drawing (way=window), of every video that plays (view/presenter.c)
 *   idle from= to=                     the script thread waited, with nothing to do
 *   work at= took= kind= in= boxes= js= by= native=
 *                                      a layout, or another work of a millisecond or more, ran for the page, and which
 *                                      script asked for it when one did (page/page.c)
 *   work ... kind=frame ... why= styles= build=
 *                                      the line of a layout of a frame's document also tells why the one kept of it was
 *                                      not read (none, doc, engine, size, scroll, images, fonts), the styles computed and
 *                                      the microseconds the boxes took to build (before by=)
 *   changed at= children= text= attr= state= scroll= other= unseen= names=
 *                                      what changed in a frame's document since its last layout, told before the layout:
 *                                      the changes of each kind, the ones that marked nothing, and the first names of the
 *                                      attributes and style properties changed (element.attribute, element.style:property)
 *   engine at= took= why= arena= first= kept=
 *                                      the style engine of a frame's document was made again: why, how long it took, and
 *                                      the bytes, the bytes of one round and the styles the one that went held
 *                                      (bind/style-context.c)
 *   look at= looks= cost=              how many looks at the page's elements there were and how long all took, every now and then
 *
 * The inside of the elements the environment leaves out (BROWSER_WATCH_OUT)
 * and every video and canvas are not counted in content and layout.  An item
 * another one covers counts as shown.
 */

#ifndef KEILAND_BROWSER_VIEW_WATCH_H
#define KEILAND_BROWSER_VIEW_WATCH_H

#include "view/front.h"
#include "page/page.h"

/* The room for the console line that tells the place of the link to click, with its NUL. */
#define VIEW_WATCH_RECT_MAX	128U

/* The longest the script thread waits while the lines are asked for, in milliseconds (the looks go on in a quiet page). */
#define VIEW_WATCH_TICK_MS	200

/* The version of the lines, for their reader (it changes when what a line means does). */
#define VIEW_WATCH_RULES	2

struct view_watch;

struct view_watch *view_watch_create(void);
void view_watch_destroy(struct view_watch *watch);
void view_watch_input(struct view_watch *watch, int64_t made_us);
void view_watch_pressed(struct view_watch *watch);
void view_watch_left(struct view_watch *watch);
void view_watch_navigate(struct view_watch *watch);
void view_watch_idle(int64_t from_us, int64_t to_us);
void view_watch_commit(struct view_watch *watch, const struct view_commit *commit, int shown);
int view_watch_round(struct view_watch *watch, struct page *page, uint32_t serial, int loading, char *rect);
void view_watch_presented(struct view_watch *watch, uint64_t serial, int64_t at_us);
void view_watch_times(const struct view_watch *watch, int64_t *still_ms, int64_t *play_ms);

#endif
