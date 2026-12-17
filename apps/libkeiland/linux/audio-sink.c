/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the sound of a process goes, on libkeiland's layer for a plain
 * Wayland compositor on Linux: the environment variable KEILAND_AUDIO,
 * read once, names a sink (audio-local.h), and each stream is a backend
 * stream on it.  pulse and alsa are alsa-lib's PCMs "pulse" and "default"
 * (apps/keiland-linux/backend/audio/alsa.h); null and wav are the clock's
 * devices (audio-clock.c).  auto tries pulse, then alsa, then takes null,
 * once in the process, and keeps what it found.
 */

#include "apps/libkeiland/linux/audio-local.h"
#include "apps/keiland-linux/backend/audio/alsa.h"
#include "userland/desktop/libkeiland/audio/audio-transport.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* How often a candidate of auto is looked at for its first report (ms). */
#define SINK_LOOK_MS		5

/* The sinks: what KEILAND_AUDIO asks for, and what auto found. */
enum sink_kind {
	SINK_AUTO,
	SINK_PULSE,
	SINK_ALSA,
	SINK_NULL,
	SINK_WAV
};

/*
 * KEILAND_AUDIO, read once (sink_read under sink_once): the sink asked
 * for, and for wav its directory.  Written once by sink_read, read only
 * after it.
 */
static pthread_once_t sink_once = PTHREAD_ONCE_INIT;
static enum sink_kind sink_asked = SINK_AUTO;
static char sink_directory[PATH_MAX];

/*
 * What auto found: SINK_AUTO until the first open of the process chose,
 * then pulse, alsa or null for good.  Guarded by sink_lock, which the
 * first open holds through its whole choosing, so that a second open
 * waits for the choice instead of choosing again.
 */
static pthread_mutex_t sink_lock = PTHREAD_MUTEX_INITIALIZER;
static enum sink_kind sink_found = SINK_AUTO;

/*
 * Opens a backend stream where the process's sound goes (audio-local.h).
 */
int
keiui_audio_sink_open(
	const struct kl_backend_audio_stream_format *format,
	struct kl_backend_audio_stream **backend,
	struct kl_backend_audio_stream_report *first)
{
	/* Not written yet. */
	(void)format;
	(void)sink_once;
	(void)sink_asked;
	(void)sink_directory;
	(void)sink_lock;
	(void)sink_found;
	*backend = NULL;
	memset(first, 0, sizeof(*first));
	first->fd = -1;
	return ENOSYS;
}
