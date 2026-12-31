/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A media element's sound played into a graph (tap.c).  The tap stands
 * between the element and the node that plays it: the page's side tells it
 * which source of the engine's mixer (base/audio.h) holds the element's
 * sound now, diverted to it, and whether a script may hear it; the node
 * takes the frames from that source.  A tap is counted: the page's record
 * of the element and each node of it hold it, so that either may go first.
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_TAP_H
#define KEILAND_BROWSER_WEBAUDIO_TAP_H

#include "base/audio.h"
#include "webaudio/graph.h"

struct webaudio_tap;	/* between a media element's sound and the node that plays it; counted */

/* Makes a tap with no source, whose sound no script hears, held once.  Returns 0, EINVAL or ENOMEM. */
int webaudio_tap_create(struct webaudio_tap **tap);

/* Takes one more hold on a tap, and lets one go; the last one frees it.  NULL does nothing. */
struct webaudio_tap *webaudio_tap_keep(struct webaudio_tap *tap);
void webaudio_tap_release(struct webaudio_tap *tap);

/* The page's side: the source read now, or NULL (before it is closed), and whether its sound may be heard by a script. */
void webaudio_tap_source(struct webaudio_tap *tap, struct wb_audio_source *source);
void webaudio_tap_clean(struct webaudio_tap *tap, int clean);

/* The node of a media element's sound: no inputs, one output.  setting: struct webaudio_tap *, kept by the node. */
extern const struct webaudio_kind webaudio_kind_media;

#endif
