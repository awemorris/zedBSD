/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libmedia: the playing of media the desktop's programs share -- the
 * browser's <video> and <audio>, Video Player and Music.  It holds the
 * container reader (mediafile.h), the decoders (media-decoder.h: a table
 * of back ends, which are Vulkan Video for H.264 and H.265, the software
 * H.264 decoder, and AAC-LC), and an engine that plays one stream: a
 * thread reads and decodes ahead and keeps a few pictures; the caller
 * takes the picture whose time has come and scales it into its own
 * pixels.
 *
 * An engine reads one of two kinds of stream: a file (media_engine_open:
 * its bytes come from a path or from the caller's source, read on the
 * engine's thread), or a feed (media_engine_open_feed: the caller hands
 * over coded frames by kind, as Media Source Extensions append them, and
 * kicks the engine when more came).  The decoding, the sound and the
 * clock are the same for both; only where the next frame comes from and
 * how a seek moves differ.
 *
 * The sound goes to the caller's sink (struct media_sound, below), which
 * plays it: the library itself reaches no sound device (it is linked into
 * programs that may not reach Keiland's sound streams).  The clock
 * follows the sound: a time is the sound heard so far.  A stream without
 * sound, an engine without a sink, or a rate the sound cannot follow
 * plays by an inner sink of the engine's own that hears its frames at
 * the monotonic clock's pace, so that the clock is reckoned one way
 * always.
 *
 * The engine calls the caller's wake function (media_engine_open) when its
 * state changed or a picture came, from the engine's thread (or from the
 * caller's own, within media_engine_play and media_engine_pause); the
 * caller then reads the state
 * (media_engine_status).  The wake function returns soon and calls no
 * engine function; it may be called again and again before the caller
 * next reads the state.  Everything but the reading of the bytes, the
 * feed's calls and the sink's write runs on the caller's thread or the
 * engine's own; media_engine_clock and media_engine_kick may be called
 * from any thread.
 *
 * The caller's threads.  An engine is used from its own thread and from
 * the caller's, which have two roles (they may be one thread or two):
 * - Controlling: media_engine_play, _pause, _seek, _set_rate, _set_gpu,
 *   _status, _clock and _kick.  Any thread may call them, at once from
 *   several; they touch only what the engine's lock guards.
 * - Presenting: media_engine_take, _picture and _redraw.  One thread
 *   calls them at a time (the caller hands the role from a thread to
 *   another only when no call of them is going on); they are not called
 *   at once with each other.  The picture shown (media_engine_picture),
 *   its scaler and the size it was last scaled to belong to this role
 *   alone and are kept without a lock: no call of the controlling role
 *   (a seek, a play, a pause) reads or writes them, and the engine's
 *   thread never does.
 * - media_engine_close is called at no moment when another call on the
 *   engine is going on, media_engine_kick and the presenting role's
 *   calls included.  A caller whose presenting thread is not the one that
 *   closes first takes the engine away from it and waits for the call it
 *   is in, then closes.
 *
 * The library's internal API, for the desktop's programs; not a part of
 * any SDK.
 */

#ifndef LIBMEDIA_MEDIA_H
#define LIBMEDIA_MEDIA_H

#include "userland/desktop/libmedia/media-decoder.h"
#include "userland/desktop/mediafile/mediafile.h"

#include <stddef.h>
#include <stdint.h>

/* An engine's states. */
#define MEDIA_OPENING		0U	/* the file is being opened on the engine's thread */
#define MEDIA_PAUSED		1U	/* open, standing still */
#define MEDIA_PLAYING		2U
#define MEDIA_ENDED		3U	/* played to its end */
#define MEDIA_FAILED		4U	/* could not be opened or played (status.error, status.problem) */

/* What an engine is asked to play (media_engine_open). */
#define MEDIA_SOUND		1U	/* its sound is decoded and written to the sink (without: the inner sink, silent) */
#define MEDIA_GPU_PICTURES	2U	/* its video decoder is asked for pictures the GPU holds (media_engine_set_gpu changes it later) */

/*
 * The sound a sink takes: 16-bit signed samples, two channels interleaved
 * (left, right), at the sink's rate.  An engine writes at most
 * MEDIA_SOUND_AHEAD_MS of sound ahead of what was heard, and looks again
 * every MEDIA_SOUND_POLL_MS while it has nothing else to do.
 */
#define MEDIA_SOUND_CHANNELS	2U
#define MEDIA_SOUND_AHEAD_MS	500U
#define MEDIA_SOUND_POLL_MS	10U

/*
 * The rates of playing an engine takes (media_engine_set_rate), and the
 * ones its sound follows: outside MEDIA_RATE_SOUND_MIN to
 * MEDIA_RATE_SOUND_MAX the sound is not written and the inner sink keeps
 * the clock.  The sound at another rate than 1 is resampled, so its pitch
 * changes with the rate.
 */
#define MEDIA_RATE_MIN		0.0625
#define MEDIA_RATE_MAX		16.0
#define MEDIA_RATE_SOUND_MIN	0.25
#define MEDIA_RATE_SOUND_MAX	4.0

/*
 * An engine's state as the caller reads it: the state (MEDIA_*), why it
 * failed (an errno value) and whether the decoding add-in was the reason
 * (MEDIA_PROBLEM_*, 0 for none), the picture's size (that of the latest
 * picture media_engine_picture took; before the first, the video track's;
 * 0 without pictures; both the size the picture is shown at, its sides
 * exchanged when the track turns it by a quarter turn or three), whether there are pictures and sound, the length
 * (0 when unknown, as for a feed; it grows when a picture of a file turns out
 * to start at it or later, as long as no edit list ends the video there) and
 * the position (seconds), the number of the latest picture taken (it grows by one
 * each time media_engine_picture takes a newer one) and that picture's
 * time in the media (seconds, 0 before the first), whether a playing
 * engine stands still for want of data (a feed with no frame appended at
 * the time, or a sink that ran out of sound: 1, else 0), and how many
 * pictures were decoded and how many of them were dropped unseen because
 * their time had passed (both from the open; a seek does not reset them),
 * and how many of the calls of media_engine_seek since the open the engine
 * has done (seeked), and how many of them have had their first picture
 * taken (seek_shown: it reaches seeked when the first picture after the
 * seek was taken, or when the seek can bring none, as for a media without
 * video, a failed one, or one whose stream has ended).
 *
 * The pictures the GPU holds: gpu is 1 while the video decoder was opened
 * to give them (MEDIA_GPU_PICTURES, media_engine_set_gpu), gpu_hold the
 * number of pictures the caller keeps at once it was made for (the
 * decoder lowers the number it was asked for to fit its slots; 0 while
 * it has not told or reads its pictures back), gpu_readback 1 when it was
 * asked for them and gives pictures in the CPU's memory instead, and
 * gpu_waits how many times the decoding had to wait for the caller to
 * free a picture because every slot of the decoder was in use.
 *
 * turn is how many quarter turns clockwise the video track's stored
 * pictures are turned to be shown (0 to 3; 0 without pictures).
 */
struct media_status {
	unsigned state;
	int error;
	int problem;
	int width;
	int height;
	int has_video;
	int has_audio;
	double duration;
	double position;
	uint64_t picture;
	double picture_time;
	int waiting;
	uint64_t decoded;
	uint64_t dropped;
	uint64_t seeked;
	uint64_t seek_shown;
	int gpu;
	unsigned gpu_hold;
	int gpu_readback;
	uint64_t gpu_waits;
	unsigned turn;
};

struct media_engine;

/* The caller's wake: the engine's state changed or a picture came (see above). */
typedef void (*media_wake_function)(void *context);

/*
 * How a caller has the engine's thread made (media_engine_open), when it
 * makes its threads itself: the thread's name, and start and join over the
 * caller's context (start returns 0 with the caller's handle in *thread,
 * or an errno value; join waits for the thread's end).  Without one the
 * engine makes its thread with the system's threads.
 */
struct media_threads {
	const char *name;
	void *context;
	int (*start)(void *context, const char *name, void (*run)(void *argument), void *argument, void **thread);
	void (*join)(void *context, void *thread);
};

/*
 * The caller's sink of an engine's sound: it plays the frames the engine
 * writes and tells how many were heard.  One sink serves one engine.  The
 * table is copied at the open; its context must outlive the engine.
 *
 * - rate: the frames a second the sink plays, 8000 to 192000.
 * - write: takes up to count frames (count * MEDIA_SOUND_CHANNELS
 *   samples) and returns how many it took, 0 to count; it never waits.
 *   Called only from the engine's thread.
 * - heard: how many of the frames written since the sink was opened or
 *   last flushed have been heard.  It never goes back but to 0 at a
 *   flush, never passes what was written since then, and stands still
 *   while the sink is stopped.  Called from any thread, at once from
 *   several.
 * - flush: drops what was written and not heard; written and heard both
 *   count from 0 again.  Called only from the engine's thread.
 * - start, stop: the sink plays what it is written (start) or holds it
 *   (stop; heard stands still).  A sink starts stopped.  Called from the
 *   engine's thread or the caller's, never at once (the engine calls them
 *   under its lock).
 */
struct media_sound {
	void *context;
	unsigned rate;
	size_t (*write)(void *context, const int16_t *frames, size_t count);
	uint64_t (*heard)(void *context);
	void (*flush)(void *context);
	void (*start)(void *context);
	void (*stop)(void *context);
};

/*
 * The caller's feed of coded frames, for an engine that plays frames
 * appended as they come (media_engine_open_feed).  kind is
 * MEDIA_TRACK_VIDEO or MEDIA_TRACK_AUDIO.  A generation names one
 * initialization of a kind's frames (a new one comes with another picture
 * size, profile or codec configuration, as a quality is switched); each
 * kind has generations of its own, from 1; one differs from the one
 * before at a change, and one that comes again names the same track as
 * before.  The table is copied at the open; its context must outlive the
 * engine.  Every call comes from the engine's thread, at the same time as
 * the caller's own work on the feed on its thread (the feed locks what
 * the two share).
 * The engine never calls the feed while it holds a lock of its own, so
 * the feed may call media_engine_kick under its lock.
 *
 * - track: writes the track of a kind as of a generation (0: the latest
 *   one) and, in *actual, the generation it is (the one asked, or the
 *   latest for 0), and returns 0, or ENOENT when there is no track of the
 *   kind in it (nothing is written).  The track's private_data stays
 *   valid until the engine is closed.
 * - read: the next coded frame of a kind after the last one read (before
 *   the first read or seek, the kind's first frame appended, in decode
 *   order; after a seek, from where seek put the kind): writes its times, whether a decoder
 *   can start at it and its bytes into *packet (packet->track is not
 *   read), its generation into *generation and a hold on its bytes into
 *   *hold, and returns 0; or EAGAIN when the next frame is not appended
 *   yet, ENODATA when there will be no more (the stream ended), or
 *   another errno value (the engine fails with it).  The bytes stay valid
 *   until the hold is released.
 * - release: lets a hold go.  Every hold read is released exactly once,
 *   also when the engine closes.
 * - seek: moves the reading of each kind to time_us (the video to the
 *   random access point at or before it, the sound to the frame that holds
 *   it) and writes in *start_us the time the video's reading starts at (the
 *   sound's when there are no pictures).
 *   Returns 0, EAGAIN when the time is not appended yet (the engine asks
 *   again after a kick), or another errno value.
 */
struct media_feed {
	void *context;
	int (*track)(void *context, unsigned kind, uint64_t generation, uint64_t *actual, struct media_track *track);
	int (*read)(void *context, unsigned kind, struct media_packet *packet, uint64_t *generation, void **hold);
	void (*release)(void *context, void *hold);
	int (*seek)(void *context, int64_t time_us, int64_t *start_us);
};

/*
 * Diagnostic counters of every engine of the process, since it began (they
 * are read without a lock, from any thread, and may be a moment apart):
 * late, the pictures taken more than 100 ms after their time; wait_sound
 * and wait_video, the waits that began for want of sound and of picture
 * (a seek's wait is not counted); wait_ms, the time of those waits from
 * their beginning to their end (a wait that goes on is added when it ends).
 * The counters are 32 bits wide and wrap.
 */
struct media_counters {
	uint64_t late;
	uint64_t wait_sound;
	uint64_t wait_video;
	uint64_t wait_ms;
};

void media_counters(struct media_counters *counters);

/* The log: a line of the library's (without its end) goes to the caller's function, or nowhere. */
void media_set_log(void (*log)(void *context, const char *line), void *context);

/*
 * The engine (engine.c).
 *
 * media_engine_open: plays a file from its path or from the caller's
 * source, with its sound in the sink (NULL: the inner sink).
 *
 * media_engine_open_feed: plays the frames a feed hands over, with its
 * sound in the sink (NULL: the inner sink).  The engine opens a decoder
 * for the latest generation's track of each kind the feed has when it
 * first finds one (opening, MEDIA_OPENING, until then; a kind that comes
 * later is not added) and, when a frame of another generation comes,
 * drains the kind's decoder (its pictures still play), closes it and
 * opens one for that generation's track at the frame (a key frame: a
 * feed hands out a new generation from one).  The caller seeks the
 * engine to the element's position before its first play (the frames
 * appended need not start at 0).  With the next frame of a kind not
 * appended yet (EAGAIN) the engine waits for a kick, looking again every
 * MEDIA_SOUND_POLL_MS, and a playing engine whose clock reaches the
 * frames it has stands still and says it waits (status.waiting).  Both
 * kinds at their end (ENODATA) and the pictures shown end the stream
 * (MEDIA_ENDED).  Returns 0 with the engine, EINVAL (no feed, or a feed
 * or sink missing a call), ENOMEM, or what the thread's start returned.
 *
 * media_engine_seek: asks the engine to play from seconds.  The engine has
 * done a seek when it has moved its reading to the time asked and flushed
 * its decoders; for a feed, not while the feed's seek answers EAGAIN.
 * Seeks asked before the one being done are done with it, so
 * status.seeked may grow by more than one at a time.  The seeks a change
 * of rate makes inside the engine are not counted.  The first picture
 * after a seek is due at once, whatever the time asked, so that a paused
 * video shows the place; status.seek_shown tells it was taken.  Any thread.
 *
 * media_engine_kick: tells the engine that frames were appended or the
 * end was told: an engine waiting for the feed looks again at once.  Any
 * thread, before media_engine_close and not at the same time as it; does
 * nothing for an engine of a file.
 *
 * media_engine_clock: the time played (seconds) as the sound heard says:
 * at the anchor, plus the frames heard since then over the rate the sound
 * is written at; standing still while paused or waiting.  The anchor is
 * taken again at a play, a pause, a change of rate, the start and the end
 * of a wait (the time then, and the frames heard then), and after a seek
 * or a flush at the first sound written (the time of that sound's first
 * frame, and 0 frames).  The sound written is kept in step with its
 * times: a gap of more than a frame between two pieces of sound is
 * filled with silence, an overlap of more than a frame is dropped.  When
 * the sound has ended (its last frame written and heard) while pictures
 * remain, the clock goes on by the inner sink from where the sound
 * ended.  Any thread.
 *
 * media_engine_set_rate: plays at rate times the normal speed, from now
 * (the clock's anchor is taken again).  Returns 0, or EINVAL for a rate
 * outside MEDIA_RATE_MIN to MEDIA_RATE_MAX (nothing changes).
 *
 * media_engine_take: takes the picture media_engine_picture would take
 * (the latest one whose time has come, and the first of all, and the first
 * after a seek, at once),
 * and gives it to the caller as it is (struct media_frame, media-decoder.h):
 * the caller frees it with media_frame_free, after the work that reads it
 * is done, and the decoder does not decode into a slot of the picture
 * before then.  Returns 1 with *frame, or 0 with *frame NULL and in *next
 * the time in seconds until the next picture is due (-1 when none waits),
 * or a negative errno value (-EINVAL for no engine).  A caller uses either
 * this or media_engine_picture and media_engine_redraw on one engine, as
 * what media_engine_picture shows is what it kept of its own takes.
 *
 * media_engine_set_gpu: asks the video decoder for pictures the GPU holds
 * (on) or in the CPU's memory (zero), from the next key frame on: the
 * decoder is drained (its pictures still play), closed and opened again
 * for the other kind of pictures, and the key frame is its first.  Any
 * thread; it does nothing before the open that did not ask, and returns 0.
 * An engine opened with MEDIA_GPU_PICTURES starts asking for them.
 *
 * media_engine_play: plays from where the engine stands; only a paused
 * engine plays (an opening, ended or failed one is left as it is: an
 * engine at its end stays there until a seek, which takes it out of the
 * end at once, so a seek and a play play again from the time sought).
 * media_engine_pause: holds a playing engine where it is.
 */
int media_engine_open(const char *path, const struct media_source *source, const struct media_sound *sound, unsigned flags, const struct media_threads *threads, media_wake_function wake, void *wake_context, struct media_engine **engine);
int media_engine_open_feed(const struct media_feed *feed, const struct media_sound *sound, unsigned flags, const struct media_threads *threads, media_wake_function wake, void *wake_context, struct media_engine **engine);
void media_engine_kick(struct media_engine *engine);
double media_engine_clock(struct media_engine *engine);
int media_engine_set_rate(struct media_engine *engine, double rate);
void media_engine_status(struct media_engine *engine, struct media_status *status);
void media_engine_play(struct media_engine *engine);
void media_engine_pause(struct media_engine *engine);
void media_engine_seek(struct media_engine *engine, double seconds);
int media_engine_picture(struct media_engine *engine, uint32_t *pixels, size_t stride, int width, int height, double *next);
int media_engine_redraw(struct media_engine *engine, uint32_t *pixels, size_t stride, int width, int height);
int media_engine_take(struct media_engine *engine, struct media_frame **frame, double *next);
int media_engine_set_gpu(struct media_engine *engine, unsigned on);
void media_engine_close(struct media_engine *engine);

#endif
