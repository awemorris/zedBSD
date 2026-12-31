/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The engine's sound: a mixer that sums the sound of every media element
 * of the process (a source each) into one stream of 16-bit stereo at
 * 48 kHz, written to the program's sound output (struct browser_audio of
 * <browser/browser.h>, given with browser_audio_set), and tells each
 * source how much of its sound was heard, which is the clock its element
 * plays by.
 *
 * A source is written by one thread (its media engine's) into a ring of
 * its own with three positions: written (the writer's), mixed (the
 * mixer's) and heard.  The mixer, on its thread (browser-audio, one in
 * the process, started with the first source and kept until the process
 * ends), wakes every WB_AUDIO_TICK_MS, keeps WB_AUDIO_LEAD_FRAMES mixed
 * ahead of what the output consumed, and records for each source where
 * its frames went in the output (an anchor: the output's frame number,
 * the source's, and how many), so that the output's heard position tells
 * each source's.
 *
 * When there is no output (none given, its open failed, or no source is
 * audible) the mixer runs a virtual output that hears its frames at the
 * monotonic clock's pace, so the sources' clocks go on the same way.  The
 * output's stream is opened when a source becomes audible, stopped
 * WB_AUDIO_STOP_MS after none is (once what was written to it was
 * consumed), and closed WB_AUDIO_CLOSE_MS after none is.  A failed open
 * is tried again only when a source becomes audible after none was, and
 * not within WB_AUDIO_RETRY_MS of the failure.
 *
 * The output's calls are made only on the mixer's thread (or by the
 * caller of wb_audio_mixer_pump), never with a lock of the mixer's or a
 * source's held, so a call that waits (open, start and stop may wait
 * seconds) holds up nobody else.  While it waits, the heard of a source
 * whose sound has yet to begin (at its start, or after a hold or a flush)
 * stands still for up to WB_AUDIO_HOLD_MS, so that the output plays it
 * from its first frame and its clock starts with the sound.  After that,
 * and for a source whose clock already runs (one that was muted) at once,
 * heard goes on at the monotonic clock's pace, as the virtual output's
 * would, up to what was written; the frames so heard are passed over,
 * unheard, when the mixer reads again.
 *
 * Volume and muting are a source's gain (0 to 1), applied in the sum; the
 * sum is clipped to the samples' range.  The rate is not converted: a
 * source is written at WB_AUDIO_RATE.
 *
 * A source may be diverted: its owner's reader takes its frames
 * (wb_audio_source_take) in place of the mixer, which then neither reads
 * it nor opens the output for it.  Its heard position is reckoned from
 * what the reader took and when those frames are heard.  While nobody
 * takes from it for WB_AUDIO_UNPULLED_MS it goes on by the clock, its
 * frames thrown away, so that its media does not stand still.
 *
 * A mixer made without WB_AUDIO_THREADED has no thread: its owner calls
 * wb_audio_mixer_pump with its own clock (the unit tests).  The
 * process's mixer (wb_audio_mixer_process) is threaded.
 */

#ifndef KEILAND_BROWSER_AUDIO_H
#define KEILAND_BROWSER_AUDIO_H

#include <browser/browser.h>

#include <stddef.h>
#include <stdint.h>

/* The output's format: 48 kHz, two channels of 16-bit signed samples, interleaved. */
#define WB_AUDIO_RATE		48000U
#define WB_AUDIO_CHANNELS	2U

/* A source's ring: half a second of frames, from its heard position to its written one. */
#define WB_AUDIO_RING_FRAMES	(WB_AUDIO_RATE / 2U)

/* How far the mixer keeps the output ahead of what it consumed: 60 ms. */
#define WB_AUDIO_LEAD_FRAMES	(WB_AUDIO_RATE * 60U / 1000U)

/* The mixer thread's period, and the waits before the output's stream is stopped and closed (ms). */
#define WB_AUDIO_TICK_MS	10U
#define WB_AUDIO_STOP_MS	1000U
#define WB_AUDIO_CLOSE_MS	10000U

/* The least wait before a failed open of the output is tried again (ms). */
#define WB_AUDIO_RETRY_MS	30000U

/*
 * The longest a sound that has yet to begin waits for one call into the
 * output (ms).  An output that takes longer costs the sound its first
 * frames instead of keeping the media standing still.
 */
#define WB_AUDIO_HOLD_MS	500U

/*
 * The anchors a source keeps.  A tick that reads a source on from where
 * its last anchor ends (in the output and in the source) extends that
 * anchor, so a source played without a break keeps one or two; an anchor
 * goes once the output heard all of it.  When all are kept and none was
 * heard, the two oldest are joined into one (the heard position inside
 * it is then reckoned from its start, off by at most the gap between
 * them).
 */
#define WB_AUDIO_ANCHORS	64U

/* How long a diverted source waits for its reader before it goes on by the clock (ms). */
#define WB_AUDIO_UNPULLED_MS	200U

/* How a mixer is made (wb_audio_mixer_create). */
#define WB_AUDIO_THREADED	1U	/* pumped by the browser-audio thread, started with the first source */

struct wb_audio_mixer;
struct wb_audio_source;

/*
 * Makes a mixer over an output table (NULL: the virtual output only; the
 * table is copied, its context must outlive the mixer).  Its virtual
 * output starts at frame 0 at the first pump.
 *
 * Returns 0 with *mixer, EINVAL (mixer NULL, flags other than 0 and
 * WB_AUDIO_THREADED, or a table of a version the engine does not know or
 * missing a call), or ENOMEM.
 */
int wb_audio_mixer_create(const struct browser_audio *output, unsigned flags, struct wb_audio_mixer **mixer);

/*
 * Frees a mixer.  A threaded mixer's thread is told to end, closes the
 * output's stream when it is open, and is joined here (so this is never
 * called from the mixer's thread); a mixer without a thread closes the
 * stream on the calling thread (the one that pumps it).
 *
 * Preconditions: every source of the mixer was closed.  NULL does nothing.
 * The process's mixer is never freed.
 */
void wb_audio_mixer_destroy(struct wb_audio_mixer *mixer);

/*
 * Does one tick of a mixer's work at the monotonic time now_ns: opens,
 * starts, stops or closes the output's stream as the sources' audibility
 * and the waits say; reads the output's heard and consumed positions (or
 * the virtual output's: the frames of WB_AUDIO_RATE since its start
 * while it plays); mixes the playing sources' frames until the output is
 * WB_AUDIO_LEAD_FRAMES ahead of what it consumed (a source with too few
 * frames adds what it has, the rest is silence for it); writes them;
 * records the anchors; and updates each source's heard position.
 *
 * Called by the mixer's thread every WB_AUDIO_TICK_MS, or by the owner of
 * a mixer without one (now_ns never going back).  Returns 0, or the
 * errno value of the output's open when it failed in this tick (the
 * mixer then uses the virtual output).
 */
int wb_audio_mixer_pump(struct wb_audio_mixer *mixer, uint64_t now_ns);

/*
 * Gets the process's mixer, made at the first call over the table given
 * with browser_audio_set (none: the virtual output), threaded.  From then
 * on browser_audio_set returns EBUSY.  The mixer lives as long as the
 * process.
 *
 * Returns 0 with *mixer, or ENOMEM (a later call tries again).
 */
int wb_audio_mixer_process(struct wb_audio_mixer **mixer);

/*
 * Opens a source on a mixer: an empty ring, held (not playing), gain 1,
 * heard 0.  A threaded mixer starts its thread with its first source
 * ever; the thread then stays, sleeping while there is no source and no
 * stream open.
 *
 * Returns 0 with *source, EINVAL, ENOMEM, or what the thread's start
 * returned (wb_thread_start: ENOTSUP without the program's threads,
 * EAGAIN).
 */
int wb_audio_source_open(struct wb_audio_mixer *mixer, struct wb_audio_source **source);

/*
 * Closes a source: the mixer stops reading it and it is freed.  Returns
 * at once (it waits for no output call).  NULL does nothing.
 *
 * Preconditions: its writer no longer writes it.
 */
void wb_audio_source_close(struct wb_audio_source *source);

/*
 * Writes up to count frames (count * WB_AUDIO_CHANNELS samples) into a
 * source's ring and returns how many it took (0 to count: as many as the
 * ring has room for beyond the frames not yet heard).  Never waits.
 * Called by the source's one writer.
 */
size_t wb_audio_source_write(struct wb_audio_source *source, const int16_t *frames, size_t count);

/*
 * Reports how many of the frames written to a source the mixer has not
 * taken yet (the source's hold puts the taken and unheard ones back).
 * Called by the source's writer.
 */
size_t wb_audio_source_waiting(struct wb_audio_source *source);

/*
 * Reports how many of the frames written to a source since it was opened
 * or last flushed have been heard.  The value never goes back but to 0 at
 * a flush, never passes what was written, and stands still while the
 * source is held.  A threaded mixer's sources reckon it from the output's
 * heard position at the last tick (at the time the output said it was
 * reckoned, else the tick's) and the monotonic clock since; a mixer
 * without a thread gives the value as of its last pump.  Any thread.
 */
uint64_t wb_audio_source_heard(struct wb_audio_source *source);

/*
 * Drops what a source holds and was not heard: its ring is emptied, its
 * anchors forgotten, and its written and heard counts start from 0.
 * Frames already mixed into the output's lead are heard anyway (at most
 * WB_AUDIO_LEAD_FRAMES), but not counted.  Takes only the source's own
 * lock, so it returns at once.  Called by the source's writer.
 */
void wb_audio_source_flush(struct wb_audio_source *source);

/*
 * Makes a source play (1: the mixer reads it) or hold (0: not read, its
 * heard stands still).  A hold takes the source's mixed position back to
 * its heard one, so the frames mixed and not heard are mixed again when
 * it plays (of them, those already in the output's lead, at most
 * WB_AUDIO_LEAD_FRAMES, may sound twice).  A source opens held.  Any
 * thread.
 */
void wb_audio_source_play(struct wb_audio_source *source, int playing);

/*
 * Has a source read by its owner's reader (1) instead of the mixer (0).
 * Its heard position goes on from where it is; only what was not heard
 * moves to the new reader.  Frames already in the output's lead (at most
 * WB_AUDIO_LEAD_FRAMES) may sound twice.  Any thread.
 */
void wb_audio_source_divert(struct wb_audio_source *source, int diverted);

/*
 * Takes up to count frames of a diverted, playing source, its gain applied,
 * as floats of -1 to 1, side by side; returns how many (0 for a source
 * that is not diverted or is held, and when it has none).  They are counted
 * as heard lead_ns after now.  A source nobody takes from goes on by the
 * clock.  Any thread.
 */
size_t wb_audio_source_take(struct wb_audio_source *source, float *frames, size_t count, uint64_t lead_ns);

/*
 * Sets a source's gain, from 0 (muted) to 1 (as written); a value outside
 * is clamped, a NaN taken as 0.  Any thread; the next mix uses it.
 */
void wb_audio_source_set_gain(struct wb_audio_source *source, float gain);

/*
 * Tells whether a source is audible: playing, its gain above 0, and its
 * ring holding frames not mixed or read in the last tick (1), or not
 * (0; a diverted source is not: the mixer does not play it).  Any thread.
 */
int wb_audio_source_audible(struct wb_audio_source *source);

#endif
