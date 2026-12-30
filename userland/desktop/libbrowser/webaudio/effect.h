/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The nodes of Web Audio that shape what goes through them: the delay, which
 * sounds on after its input stops (delay.c), and the nodes that move
 * channels, the channel splitter, the channel merger and the stereo panner
 * (channel.c).
 */

#ifndef KEILAND_BROWSER_WEBAUDIO_EFFECT_H
#define KEILAND_BROWSER_WEBAUDIO_EFFECT_H

#include "webaudio/graph.h"

extern const struct webaudio_kind webaudio_kind_delay;		/* setting: const double *, the longest delay in seconds; parameter: delayTime */
extern const struct webaudio_kind webaudio_kind_splitter;	/* outputs: 1 to 32 */
extern const struct webaudio_kind webaudio_kind_merger;		/* inputs: 1 to 32 */
extern const struct webaudio_kind webaudio_kind_stereo_panner;	/* parameter: pan */

#endif
