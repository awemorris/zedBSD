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
 * (apps/keiland/linux/backend/audio/alsa.h); null and wav are the clock's
 * devices (audio-clock.c).  auto tries pulse, then alsa, then takes null,
 * once in the process, and keeps what it found.
 */

#include "apps/libkeiland/linux/audio-local.h"
#include "apps/keiland/linux/backend/audio/alsa.h"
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
 * Whether the line naming the sink was written, for a sink asked for by
 * name (an invalid value has its own line, which counts).  Guarded by
 * sink_lock; written by sink_read for an invalid value and by the first
 * open for the others.
 */
static unsigned sink_announced;

static void sink_read(void);
static void sink_announce(enum sink_kind kind);
static int sink_open_kind(enum sink_kind kind, const struct kl_backend_audio_stream_format *format, struct kl_backend_audio_stream **backend);
static int sink_choose(const struct kl_backend_audio_stream_format *format, struct kl_backend_audio_stream **backend, struct kl_backend_audio_stream_report *first);
static int sink_first(struct kl_backend_audio_stream *candidate, int64_t deadline, struct kl_backend_audio_stream_report *report);
static int64_t sink_now_ns(void);

/*
 * Opens a backend stream where the process's sound goes (audio-local.h).
 */
int
keiui_audio_sink_open(
	const struct kl_backend_audio_stream_format *format,
	struct kl_backend_audio_stream **backend,
	struct kl_backend_audio_stream_report *first)
{
	enum sink_kind found;
	int error;

	/* Nothing yet: no stream, and no first report. */
	*backend = NULL;
	memset(first, 0, sizeof(*first));
	first->fd = -1;

	/* KEILAND_AUDIO, read once. */
	pthread_once(&sink_once, sink_read);

	/* A sink named: it is the one, with no other tried; its failure is reported by the stream. */
	if (sink_asked != SINK_AUTO) {
		sink_announce(sink_asked);
		error = sink_open_kind(sink_asked, format, backend);
		if (error != 0)
			return error;

		/* Succeeded: the stream on the sink named. */
		return 0;
	}

	/* Auto: the first open chooses while the others wait, and the choice is kept. */
	pthread_mutex_lock(&sink_lock);

	error = 0;
	found = sink_found;
	if (found == SINK_AUTO)
		error = sink_choose(format, backend, first);

	pthread_mutex_unlock(&sink_lock);

	/* Chosen before: the sink that was found, opened without the lock. */
	if (found != SINK_AUTO)
		error = sink_open_kind(found, format, backend);

	/* A stream that could not be started. */
	if (error != 0)
		return error;

	/* Succeeded: the stream was started. */
	return 0;
}

/* Reads KEILAND_AUDIO into sink_asked and sink_directory; a value that is not valid plays to null, with one line. */
static void
sink_read(
	void)
{
	struct stat status;
	const char *value;
	const char *directory;
	size_t length;
	int automatic;
	int difference;
	int error;
	int found;

	/* Whether the value leaves the choice to auto: not set, empty or "auto". */
	value = getenv("KEILAND_AUDIO");
	automatic = 0;
	if (value == NULL || value[0] == '\0') {
		automatic = 1;
	} else {
		difference = strcmp(value, "auto");
		if (difference == 0)
			automatic = 1;
	}

	/* Not set, empty or auto. */
	if (automatic) {
		sink_asked = SINK_AUTO;
		return;
	}

	/* The sink named pulse. */
	difference = strcmp(value, "pulse");
	if (difference == 0) {
		sink_asked = SINK_PULSE;
		return;
	}

	/* The sink named alsa. */
	difference = strcmp(value, "alsa");
	if (difference == 0) {
		sink_asked = SINK_ALSA;
		return;
	}

	/* The sink named null. */
	difference = strcmp(value, "null");
	if (difference == 0) {
		sink_asked = SINK_NULL;
		return;
	}

	/* A directory for wav: an absolute path of a directory that is there. */
	difference = strncmp(value, "wav:", 4);
	if (difference == 0) {
		directory = value + 4;
		length = strlen(directory);
		found = 0;
		if (directory[0] == '/' && length < sizeof(sink_directory)) {
			error = stat(directory, &status);
			if (error == 0 && (status.st_mode & S_IFMT) == S_IFDIR)
				found = 1;
		}

		/* A directory that is there is kept, and wav is the sink. */
		if (found) {
			memcpy(sink_directory, directory, length + 1U);
			sink_asked = SINK_WAV;
			return;
		}
	}

	/* Not a value that means anything: null, said once (the line of the sink is not said after it). */
	sink_asked = SINK_NULL;
	sink_announced = 1U;
	fprintf(stderr, "keiland: sound: KEILAND_AUDIO=%s is not valid: playing to null\n", value);
}

/* Says once which sink was named, when the first stream is opened on it. */
static void
sink_announce(
	enum sink_kind kind)
{
	/* Only the first stream says it. */
	pthread_mutex_lock(&sink_lock);

	if (!sink_announced) {
		/* Marked first, so that no other stream says the line again. */
		sink_announced = 1U;

		/* The line names the sink. */
		if (kind == SINK_PULSE) {
			fprintf(stderr, "keiland: sound: pulse\n");
		} else if (kind == SINK_ALSA) {
			fprintf(stderr, "keiland: sound: alsa\n");
		} else if (kind == SINK_NULL) {
			fprintf(stderr, "keiland: sound: null\n");
		} else if (kind == SINK_WAV) {
			fprintf(stderr, "keiland: sound: wav %s\n", sink_directory);
		}
	}

	pthread_mutex_unlock(&sink_lock);
}

/* Starts a backend stream on a sink; gives 0, or the errno of the open that failed. */
static int
sink_open_kind(
	enum sink_kind kind,
	const struct kl_backend_audio_stream_format *format,
	struct kl_backend_audio_stream **backend)
{
	/* The sink's stream. */
	errno = 0;
	if (kind == SINK_PULSE)
		*backend = kl_backend_audio_stream_open_pcm(format, KL_BACKEND_ALSA_PCM_PULSE);
	else if (kind == SINK_ALSA)
		*backend = kl_backend_audio_stream_open_pcm(format, KL_BACKEND_ALSA_PCM_DEFAULT);
	else if (kind == SINK_WAV)
		*backend = keiui_audio_clock_open(format, sink_directory);
	else
		*backend = keiui_audio_clock_open(format, NULL);

	/* No stream: why. */
	if (*backend == NULL) {
		/* A pump that failed without saying why lacked memory. */
		if (errno == 0)
			return ENOMEM;

		/* The errno of the open that failed. */
		return errno;
	}

	/* Succeeded: the stream was made. */
	return 0;
}

/*
 * Chooses the sink of auto, with sink_lock held: the first of pulse and
 * alsa that reports READY within KEIUI_AUDIO_WAIT_MS of the choice in all,
 * or null.  Each candidate that is not used is said, with why.
 */
static int
sink_choose(
	const struct kl_backend_audio_stream_format *format,
	struct kl_backend_audio_stream **backend,
	struct kl_backend_audio_stream_report *first)
{
	static const struct {
		enum sink_kind kind;
		const char *pcm;
		const char *name;
	} candidates[] = {
		{ SINK_PULSE, KL_BACKEND_ALSA_PCM_PULSE, "pulse" },
		{ SINK_ALSA, KL_BACKEND_ALSA_PCM_DEFAULT, "alsa" }
	};
	struct kl_backend_audio_stream_report report;
	struct kl_backend_audio_stream *candidate;
	int64_t deadline;
	int64_t now;
	unsigned index;
	int answered;
	int error;

	/* One deadline for both candidates. */
	deadline = sink_now_ns() + (int64_t)KEIUI_AUDIO_WAIT_MS * 1000000;

	/* Each candidate in turn. */
	for (index = 0U; index < sizeof(candidates) / sizeof(candidates[0]); index++) {
		/* The time now. */
		now = sink_now_ns();

		/* No time left: a PCM's open waits for alsa-lib's lock, which a candidate that does not answer may hold. */
		if (now >= deadline) {
			fprintf(stderr, "keiland: sound: %s is not used: no time left\n", candidates[index].name);
			continue;
		}

		/* The candidate's stream. */
		errno = 0;
		candidate = kl_backend_audio_stream_open_pcm(format, candidates[index].pcm);
		if (candidate == NULL) {
			if (errno == ENOTSUP)
				fprintf(stderr, "keiland: sound: %s is not used: no alsa-lib\n", candidates[index].name);
			else
				fprintf(stderr, "keiland: sound: %s is not used: errno %d\n", candidates[index].name, errno);

			/* The next candidate is tried. */
			continue;
		}

		/* Its first report. */
		answered = sink_first(candidate, deadline, &report);

		/* No answer in time: the candidate is let go (its pump ends when the device answers). */
		if (!answered) {
			kl_backend_audio_stream_close(candidate);
			kl_backend_audio_stream_reap();
			fprintf(stderr, "keiland: sound: %s is not used: no answer in %d ms\n", candidates[index].name, KEIUI_AUDIO_WAIT_MS);
			continue;
		}

		/* A candidate that is not there for this stream: dropped. */
		if (report.what == KL_BACKEND_AUDIO_FAILED &&
		    (report.error == KL_BACKEND_AUDIO_ERROR_NO_DEVICE ||
		     report.error == KL_BACKEND_AUDIO_ERROR_UNAVAILABLE ||
		     report.error == KL_BACKEND_AUDIO_ERROR_UNSUPPORTED ||
		     report.error == KL_BACKEND_AUDIO_ERROR_INVALID)) {
			kl_backend_audio_stream_close(candidate);
			kl_backend_audio_stream_reap();
			fprintf(stderr, "keiland: sound: %s is not used: error %u\n", candidates[index].name, report.error);
			continue;
		}

		/* Ready: this is the sink, for good. */
		if (report.what == KL_BACKEND_AUDIO_READY) {
			sink_found = candidates[index].kind;
			fprintf(stderr, "keiland: sound: %s\n", candidates[index].name);
		}

		/* Ready, or failed in a way the stream tells (not the sink's to judge): the stream and its first report. */
		*backend = candidate;
		*first = report;
		return 0;
	}

	/* None: null, which starts at once. */
	error = sink_open_kind(SINK_NULL, format, backend);
	if (error != 0)
		return error;

	/* null is the sink, for good, and it is said. */
	sink_found = SINK_NULL;
	fprintf(stderr, "keiland: sound: null\n");

	/* Succeeded: the stream was started on null. */
	return 0;
}

/* Waits for a candidate's first report until the deadline; gives 1 with it, or 0 when none came. */
static int
sink_first(
	struct kl_backend_audio_stream *candidate,
	int64_t deadline,
	struct kl_backend_audio_stream_report *report)
{
	struct timespec step;
	int64_t now;
	int found;

	/* Looked at every few milliseconds (a stream's reports come without an event). */
	step.tv_sec = 0;
	step.tv_nsec = (long)SINK_LOOK_MS * 1000000L;
	for (;;) {
		/* The first report is the one that tells whether the stream was made. */
		found = kl_backend_audio_stream_next(candidate, report);
		if (found &&
		    (report->what == KL_BACKEND_AUDIO_READY ||
		     report->what == KL_BACKEND_AUDIO_FAILED))
			return 1;

		/* The time now. */
		now = sink_now_ns();

		/* Out of time. */
		if (now >= deadline)
			return 0;

		/* A short sleep before the next look. */
		(void)nanosleep(&step, NULL);
	}
}

/* Gives the time of CLOCK_MONOTONIC in nanoseconds. */
static int64_t
sink_now_ns(
	void)
{
	struct timespec now;

	/* The clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: seconds and nanoseconds in one number. */
	return (int64_t)now.tv_sec * 1000000000 + (int64_t)now.tv_nsec;
}
