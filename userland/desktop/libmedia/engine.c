/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The engine (media.h): one media file played by a thread of its own.  The
 * thread opens the file (through the caller's source when there is one),
 * opens a decoder for its first video track and, when the caller gave a
 * sink and asked for sound, for its first audio track it has a decoder
 * for.  Then it reads and decodes ahead: the pictures wait in a small ring
 * for the caller to take them at their time, and the sound is converted to
 * 16-bit stereo at the sink's rate and written to the sink.
 *
 * The clock follows the sound: a time is the sound heard so far, reckoned
 * from an anchor (a time and the frames heard at it) that is taken again
 * whenever the reckoning could otherwise count a frame twice or lose one
 * (a play, a pause, the start and the end of a wait, a seek).  A stream
 * without sound, an engine without a sink, or a sound that has ended
 * while pictures remain is timed by an inner sink of the engine's own,
 * which hears its frames at the monotonic clock's pace, so that the clock
 * is reckoned one way always.
 *
 * The sound must never wait for the pictures: the video packets are read
 * ahead into a bounded queue in the file's order, which the video decoder
 * takes as the ring of pictures makes room, and the pictures decoded wait
 * in the ring or, when it is full, in the one picture the thread holds
 * back.  A picture decoded after its time has passed is dropped unseen
 * and counted, but for one every ENGINE_LATE_SHOW_MS and the last one of
 * the track: a decoder that never keeps up with the sound still shows the
 * picture move, and ends on the last picture.  Pictures that keep
 * coming late make the decoder's deblocking filter cheaper (leaving
 * reference pictures exact), as Video Player's reader does.  While the
 * pictures come out of the decoder late, an H.264 packet whose picture no
 * other is predicted from is not decoded at all.
 *
 * A seek drops what is decoded and queued, empties the sink, and starts
 * the clock again at the sound's first frame after the time sought.
 *
 * Where the next packet comes from, and how a seek moves the reading, are
 * engine_next_packet and engine_seek_source for a file.  A feed (media.h)
 * hands over its frames by kind instead: the thread reads the sound while
 * the sink holds less than a quarter of a second of it and otherwise the
 * pictures while the ring has room, and a kind whose next frame is not
 * appended yet (EAGAIN) is waited for until a kick or the poll time.  When
 * the clock has run through what a feed holds the engine stands still and
 * says that it waits.  A frame of another generation than its kind's
 * decoder was opened for drains the decoder, which opens again at the
 * frame.
 */

#include "media.h"
#include "media-private.h"
#include "media-os.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * How many decoded pictures wait at most (engine_ring_limit): up to
 * ENGINE_PICTURES carry a decoder on the CPU over a second of pictures that
 * each take about their own length to decode.
 */
#define ENGINE_PICTURES		10U
#define ENGINE_PICTURES_FEWEST	4U

/* The longest a full ring of sound or pictures is waited on before looking at the requests again (ms). */
#define ENGINE_WAIT_MS		10

/* The largest picture an engine shows (pixels a side). */
#define ENGINE_SIDE_MAX		4096

/* The sound converted at once at most (frames). */
#define ENGINE_SOUND_FRAMES	8192U

/*
 * The video packets read ahead of their decoding at most, by count and by
 * bytes.  A file interleaves its tracks in chunks of about half a second,
 * so the queue holds about a second of video in an ordinary file; the
 * bounds keep an unusual file (tracks not interleaved) from taking the
 * memory, and then the reader waits for the pictures.
 */
#define ENGINE_PACKETS		128U
#define ENGINE_PACKET_BYTES	(64U * 1024U * 1024U)

/*
 * The decoder's deblocking filter follows how the decoding keeps up (a
 * decoder that decodes on the CPU; another has no choice): a picture
 * decoded after its time, or nearly so (came_late), is late.  The time
 * late is added up, a picture counting for ENGINE_LATE_STEP at most, and
 * half of the time in time is taken off it: a decoder late for more than a
 * third of the time comes to ENGINE_LATE_SECONDS even if it catches up now
 * and then, and a passing hold-up does not.  That takes the filter from
 * exact to fast (leaving reference pictures exact; off is never chosen
 * automatically); no late picture for the calm time takes it back.  The calm
 * time starts at ENGINE_CALM_SECONDS and doubles, up to
 * ENGINE_CALM_MAX_SECONDS, each time the pictures fall late again within
 * ENGINE_RELAPSE_SECONDS of a step back, so that a file the decoder only
 * just keeps up with does not swing.  The times are the engine's clock
 * (seconds).
 */
#define ENGINE_LATE_SECONDS	1.0
#define ENGINE_LATE_STEP	0.25
#define ENGINE_CALM_SECONDS	10.0
#define ENGINE_CALM_MAX_SECONDS	160.0
#define ENGINE_RELAPSE_SECONDS	30.0

/* What the pumping of pictures reports when the ring is full and a picture is held back. */
#define ENGINE_FULL		2

/*
 * The sound a feed's engine reads while the sink holds less than this
 * much of it not yet heard (ms); with nothing else to read it reads up to
 * MEDIA_SOUND_AHEAD_MS less a margin that keeps a frame's sound from
 * waiting for room.
 */
#define ENGINE_FEED_AHEAD_MS	250U

/* The most frames of a kind a feed's engine passes over (not decoded) in one round. */
#define ENGINE_FEED_DISCARD	64U

/* Why a playing engine stands still (engine->wait_reason). */
#define ENGINE_WAIT_NONE	0	/* it does not */
#define ENGINE_WAIT_SOUND	1	/* a feed has no sound to go on with */
#define ENGINE_WAIT_VIDEO	2	/* a feed has no picture to go on with */
#define ENGINE_WAIT_SEEK	3	/* a feed has not the time sought yet */

/* How far past its time a picture is taken to be counted late (ms; media_counters). */
#define ENGINE_LATE_COUNT_MS	100

/* How long no picture may have gone into the ring before one that came late is shown and not dropped (ms). */
#define ENGINE_LATE_SHOW_MS	100U

/*
 * How late a picture the CPU decoded may be and still be shown whenever no
 * other waits in the ring (seconds): dropping it would not make a decoder
 * slower than the pictures any faster.  Also the most ahead of the clock
 * engine_late_skip passes packets over.
 */
#define ENGINE_LATE_MAX		0.3

/* Extra margin added to the measured decoder reorder depth for engine_late_skip (seconds). */
#define ENGINE_SKIP_MARGIN	0.05

/* How many decoded pictures the largest measured skip_ahead is held over to smooth B-frame reorder swings. */
#define ENGINE_SKIP_HOLD	8U

/* How little before its time a picture comes when the decoding is falling behind (seconds; engine_late_skip). */
#define ENGINE_LATE_NEAR	0.02

/*
 * How long no picture may have gone into the ring before the decoder is
 * asked for the pixels of late pictures again (ms).  A picture comes out of
 * the decoder some pictures after it was decoded (the reordering, and those
 * in flight), so the asking goes ahead of ENGINE_LATE_SHOW_MS: a picture
 * with its pixels is then there when one is due.
 */
#define ENGINE_LATE_COPY_MS	50U

/* The rate of the inner sink (frames a second; the clock's reckoning does not depend on it). */
#define ENGINE_INNER_RATE	48000U

/* The length of a picture when its decoder does not tell it (microseconds): 25 pictures a second. */
#define ENGINE_PICTURE_US	40000

/* How early before its end a stream counts as played out (seconds). */
#define ENGINE_END_SLACK	0.05

/*
 * How long past the end of a file whose edit list ends the video its packets
 * are still decoded, as pictures before the end may need them (microseconds).
 */
#define ENGINE_EDIT_ROOM_US	1000000

/*
 * A video packet read ahead of its decoding: a copy of the container's
 * packet whose bytes the queue owns, or the end of the video track (which
 * drains the decoder).  sent says that the decoder has taken it; it stays
 * in the queue until the decoder's output after it is taken.  reopen marks
 * an end of the track that is followed by a key frame for a decoder of the
 * other kind of pictures (the GPU's or the CPU's): once it is done the
 * decoder is opened again, and what follows it in the queue is sent to the
 * new one.
 */
struct engine_queued {
	struct media_packet packet;
	unsigned char *bytes;
	int end;
	int sent;
	int reopen;
};

/*
 * An engine.
 *
 * Set at the open and then read only: the path or the source, the flags,
 * the caller's wake function and its context (NULL: no wake), and the
 * caller's sink (a copy of its table) with the inner sink's table.
 *
 * The thread's own: the file, the decoders and their tracks, the time
 * before which what decodes is passed over (after a seek), whether a seek
 * still looks for the picture the time sought is in (seek_keeping), and
 * the latest picture that ended by that time (kept, at kept_time), which
 * goes into the ring first once a picture after the time comes or the
 * video track ends (with kept_late, kept is instead the latest picture that
 * came too late to be shown: it goes into the ring only when the video
 * track ends with no picture after it, so that the last picture of a stream
 * is always seen), the video read
 * ahead (a ring of queued packets with their bytes, the picture held back
 * for want of room, the end of the video track queued), the sound
 * converted and its place (the first sound's time after a flush, whether
 * the decoder trimmed a seek, whether the sound decoder was drained), the
 * end of the last picture, the time no picture is shown from (video_end_us:
 * the length of a file whose edit list ends the video, else 0), and the
 * deblocking filter's following: deblock
 * is the filter chosen (MEDIA_DEBLOCK_*), late_time the time late added up
 * (seconds), judged_at the clock's time at the last picture judged,
 * calm_since when they began to come in time (negative while late),
 * calm_needed the calm time a step back takes now, stepped_back when the
 * last step back was (negative before any), and deblock_fixed 1 once the
 * decoder has said it has no choice.  placed_us is when a picture last went
 * into the ring (the monotonic clock's microseconds, 0 before the first).
 * came_late is 1 when the latest picture decoded came late or nearly so,
 * unseen_told 1 when the decoder saves work on pictures not looked at,
 * sent_time the largest packet time sent to the current video decoder
 * (seconds, negative before any), and skip_ahead how far ahead of the clock
 * engine_late_skip passes packets over (seconds, smoothed over the last
 * ENGINE_SKIP_HOLD pictures in skip_recent).
 *
 * A feed's engine also keeps, on the thread, the generation each kind's
 * decoder was opened for, whether the last read of a kind found its next
 * frame not appended yet (video_wait, sound_wait), whether the video's
 * decoder is being drained to open another at the first frame of the
 * generation that came (switching, with that frame in stash and its
 * generation), the size of the picture held back, whether the feed has a
 * kind of sound the engine reads (audio_kind), the end of the latest
 * picture frame read (video_read_end, seconds), and the sound's place in
 * the feed's times: the time the next sound frame is due at
 * (sound_next_us, when sound_pts_valid) and how long a frame is, and the
 * frames of silence put in or taken out since the sound's start (the
 * decoder counts the sound it is given, so a gap between frames is made up
 * before them, sound_inserted).  nal_length is the bytes of the length
 * before each NAL unit of the video decoder's H.264 packets (0 when they
 * are not looked into).
 *
 * The presenting thread's own (media.h): the picture shown, its scaler,
 * and the size it was last scaled to.  Only media_engine_picture,
 * media_engine_redraw, the test for the first picture in engine_pick and
 * media_engine_close touch them, without the lock; nothing the controlling
 * threads call (play, pause, seek, rate, status) does, nor the engine's
 * thread.
 *
 * Under the lock: the state and why it failed, what is known of the file,
 * the pictures waiting (a ring of references with their times), the end
 * of the file reached, the sink the clock follows (the caller's or the
 * inner one, started or not) with the frames written to it, whether the
 * sound has ended, whether a sound decoder is kept for writing
 * (sound_usable) and the rate its sound is made at (sound_rate: the
 * sink's over the rate of playing), whether a playing engine waits and
 * why (waiting, wait_reason), whether a feed was kicked since the thread
 * last looked, the clock's anchor (clock_time at the frames clock_frames
 * the sink had heard), the rate of playing, the inner sink's state, the
 * requests (a seek, the end of the thread), the numbers of pictures
 * decoded, dropped, skipped, placed in the ring, and taken, the size of
 * each picture waiting, and the deblocking filter mode and skip-ahead
 * window published for the MEDIA AV trace line.
 *
 * The pictures the GPU holds (media_engine_set_gpu): gpu_managed says that
 * the engine chooses the video decoder's number of pictures the caller
 * keeps (else the process-wide choice of media_decoder_gpu_pictures
 * stands), gpu_wanted what it was last asked for, gpu_active what the
 * decoder was opened for, and gpu_hold, gpu_readback and gpu_waits what
 * media_status tells.  The thread's own: room_wait, 1 while the next packet
 * is held back because the decoder has no slot to decode into (the thread
 * looks again after a short wait), and reopen_ready, 1 once the decoder was
 * drained for the other kind of pictures and waits to be opened again.
 * Under the lock: the caller's took, 1 once a picture was taken (the first
 * one is taken at once, whatever its time).
 */
struct media_engine {
	struct media_os_thread thread;
	int thread_started;
	struct media_threads threads;
	int threads_given;
	void *threads_handle;
	char *path;
	struct media_source source;
	unsigned flags;
	media_wake_function wake_function;
	void *wake_context;
	struct media_sound caller;
	int has_caller;
	struct media_sound inner;
	struct media_feed feed;
	int feed_mode;

	struct media_file *file;
	struct media_decoder *video;
	struct media_decoder *sound;
	unsigned video_track;
	unsigned sound_track;
	double skip_before;
	int seek_keeping;
	struct media_frame *kept;
	double kept_time;
	int kept_late;
	struct engine_queued queue[ENGINE_PACKETS];
	unsigned queue_first;
	unsigned queue_count;
	size_t queue_bytes;
	struct media_frame *held;
	double held_time;
	int video_ended;
	int16_t samples[ENGINE_SOUND_FRAMES * 2U];
	int sound_trimmed;
	int64_t sound_before_us;
	int sound_anchored;
	int64_t sound_anchor_us;
	int sound_drained;
	double last_picture_end;
	int64_t video_end_us;
	unsigned deblock;
	int came_late;
	int unseen_told;
	double sent_time;
	double skip_ahead;
	double skip_recent[ENGINE_SKIP_HOLD];
	unsigned skip_slot;
	unsigned skip_count;
	double late_time;
	double judged_at;
	double calm_since;
	double calm_needed;
	double stepped_back;
	int deblock_fixed;
	uint64_t placed_us;
	unsigned nal_length;
	uint64_t video_generation;
	uint64_t sound_generation;
	int video_wait;
	int sound_wait;
	int switching;
	struct engine_queued stash;
	uint64_t stash_generation;
	int held_width;
	int held_height;
	int audio_kind;
	double video_read_end;
	int sound_pts_valid;
	int64_t sound_next_us;
	int64_t sound_frame_us;
	int64_t sound_inserted;

	struct media_frame *shown;
	struct media_scaler *scaler;
	int scaled_width;
	int scaled_height;

	struct media_os_mutex lock;
	struct media_os_cond ready;
	unsigned state;
	int error;
	int problem;
	int width;
	int height;
	unsigned turn;
	double duration;
	int has_video;
	int has_audio;
	int took;
	int gpu_managed;
	int gpu_wanted;
	int gpu_active;
	unsigned gpu_hold;
	int gpu_readback;
	uint64_t gpu_waits;
	int room_wait;
	int reopen_ready;
	struct media_frame *pictures[ENGINE_PICTURES];
	double picture_times[ENGINE_PICTURES];
	int picture_widths[ENGINE_PICTURES];
	int picture_heights[ENGINE_PICTURES];
	unsigned picture_first;
	unsigned picture_count;
	int eof;
	struct media_sound sink;
	int sink_inner;
	int sink_started;
	int sink_writes;
	uint64_t written;
	int sound_ended;
	int sound_usable;
	uint32_t sound_rate;
	int waiting;
	int wait_reason;
	int kicked;
	double clock_time;
	uint64_t clock_frames;
	double rate;
	uint64_t inner_frames;
	uint64_t inner_start_us;
	int inner_started;
	int seek_wanted;
	double seek_to;
	uint64_t seek_asked;
	uint64_t seek_done;

	/* The first picture after the latest seek is awaited (1 from the seek's end to the picture taken, or to when none can come), and the seeks whose picture has been taken or needed none (seeked's count). */
	int seek_waits;
	uint64_t seek_shown;
	uint64_t seek_serial;
	int quit;
	uint64_t decoded;
	uint64_t dropped;
	uint64_t skipped;
	uint64_t placed;
	uint64_t taken;
	/* The time in the media of the latest picture taken (seconds). */
	double taken_time;

	/* When the wait now counted began (ns of the monotonic clock), 0 when none is. */
	uint64_t wait_began_ns;

	/*
	 * The diagnostic line of MEDIA_AV_TRACE: whether it is on, when it was last written (ns), what the
	 * pictures taken since then were late by (ms): how many, their sum, the least and the most, and the
	 * deblocking mode and skip-ahead length (ms) published by the engine thread under engine->lock.
	 */
	int av_trace;
	uint64_t av_last_ns;
	uint64_t av_count;
	double av_sum_ms;
	double av_min_ms;
	double av_max_ms;
	unsigned av_deblock;
	unsigned av_ahead_ms;
};

/* The library's log: the caller's function and its context (media_set_log). */
static void (*engine_log_function)(void *context, const char *line);
static void *engine_log_context;

/*
 * The counters of every engine of the process (media_counters).  They are
 * 32 bits wide so that their atomic additions are lock-free on every
 * platform, and are read without a lock.
 */
static uint32_t engine_count_late;
static uint32_t engine_count_wait_sound;
static uint32_t engine_count_wait_video;
static uint32_t engine_count_wait_ms;

/*
 * Silence, which fills a gap between two pieces of sound.  It is never
 * written to, so every thread reads it.
 */
static const int16_t engine_silence[ENGINE_SOUND_FRAMES * 2U] = { 0 };

static void engine_run(void *argument);
static int engine_step(struct media_engine *engine);
static int engine_sink_check(const struct media_sound *sink);
static int engine_create(const struct media_sound *sound, unsigned flags, media_wake_function wake, void *wake_context, struct media_engine **result);
static int engine_launch(struct media_engine *engine, const struct media_threads *threads);
static int engine_open_track(struct media_engine *engine, const struct media_track *track, struct media_decoder **decoder);
static int engine_open_file(struct media_engine *engine);
static int engine_feed_open(struct media_engine *engine);
static int engine_feed_idle(struct media_engine *engine, int watch_seek);
static int engine_feed_step(struct media_engine *engine);
static int engine_feed_sound_wanted(struct media_engine *engine, unsigned milliseconds);
static int engine_feed_video_wanted(struct media_engine *engine);
static int engine_feed_pull(struct media_engine *engine, int *progress);
static void engine_feed_release(struct media_engine *engine, void *hold);
static int engine_pull_sound(struct media_engine *engine, int *progress);
static int engine_pull_sound_end(struct media_engine *engine);
static int engine_sound_align(struct media_engine *engine, const struct media_packet *packet, int *drop);
static void engine_sound_frame_us(struct media_engine *engine, const struct media_track *track);
static int engine_pull_sound_switch(struct media_engine *engine, uint64_t generation);
static int engine_pull_video(struct media_engine *engine, int *progress);
static int engine_stash_put(struct media_engine *engine, const struct media_packet *packet, uint64_t generation);
static void engine_stash_free(struct media_engine *engine);
static int engine_feed_switch(struct media_engine *engine);
static int engine_reopen(struct media_engine *engine);
static int engine_gpu_due(struct media_engine *engine);
static int engine_enqueue_video(struct media_engine *engine, const struct media_packet *packet);
static int engine_pick(struct media_engine *engine, struct media_frame **frame, double *next, int mark);
static void engine_gpu_note(struct media_engine *engine, const struct media_frame *picture);
static int engine_fail_decoder(struct media_engine *engine, int problem);
static void engine_feed_settle(struct media_engine *engine);
static void engine_wait_note_begin(struct media_engine *engine, int reason);
static void engine_wait_note_end(struct media_engine *engine);
static int engine_wait_begin(struct media_engine *engine);
static void engine_wait_end(struct media_engine *engine);
static int engine_sound_handoff(struct media_engine *engine, int remaining, double *clock);
static void engine_sink_select(struct media_engine *engine);
static void engine_seek_ask(struct media_engine *engine, double seconds);
static void engine_seek_wait(struct media_engine *engine);
static int engine_decoder(struct media_engine *engine, unsigned kind, struct media_decoder **result, unsigned *track);
static int engine_next_packet(struct media_engine *engine, struct media_packet *packet);
static int engine_seek_source(struct media_engine *engine, double seconds, double *start);
static int engine_read_end(struct media_engine *engine);
static int engine_finish(struct media_engine *engine);
static int engine_feed(struct media_engine *engine, struct media_decoder *decoder, const struct media_packet *packet);
static int engine_drain(struct media_engine *engine, struct media_decoder *decoder);
static int engine_file_video(struct media_engine *engine, const struct media_packet *packet);
static int engine_picture(struct media_engine *engine, struct media_frame *picture, double time);
static int engine_place(struct media_engine *engine);
static int engine_picture_put(struct media_engine *engine, struct media_frame *picture, double time, int sought);
static int engine_kept_put(struct media_engine *engine);
static int engine_hold(struct media_engine *engine, struct media_frame *picture, double time);
static void engine_late_keep(struct media_engine *engine, struct media_frame *picture, double time);
static void engine_late_drop(struct media_engine *engine);
static int engine_end_near(const struct media_engine *engine);
static int engine_late_due(struct media_engine *engine, unsigned quiet_ms);
static void engine_unseen_tell(struct media_engine *engine);
static unsigned engine_nal_length(const struct media_track *track);
static void engine_skip_reset(struct media_engine *engine);
static int engine_late_skip(struct media_engine *engine, const struct media_packet *packet);
static int engine_disposable(const struct media_packet *packet, unsigned nal_length);
static int engine_video_pump(struct media_engine *engine);
static int engine_video_pump_run(struct media_engine *engine, int *blocked);
static int engine_gpu_is_active(struct media_engine *engine);
static int engine_enqueue(struct media_engine *engine, const struct media_packet *packet);
static void engine_dequeue(struct media_engine *engine);
static void engine_video_reset(struct media_engine *engine);
static int engine_queue_full(const struct media_engine *engine);
static void engine_wait_room(struct media_engine *engine);
static void engine_idle(struct media_engine *engine, unsigned milliseconds);
static void engine_idle_unopened(struct media_engine *engine);
static unsigned engine_ring_limit(const struct media_engine *engine);
static void engine_deblock_follow(struct media_engine *engine, double clock, int playing);
static void engine_deblock_choose(struct media_engine *engine, unsigned deblock, double clock);
static int64_t engine_frame_us(const struct media_engine *engine);
static int engine_sound(struct media_engine *engine, int64_t time_us);
static int engine_sound_put(struct media_engine *engine, const int16_t *frames, size_t count);
static int engine_seek(struct media_engine *engine);
static void engine_fail(struct media_engine *engine, int error);
static double engine_clock(struct media_engine *engine);
static void engine_anchor(struct media_engine *engine);
static void engine_waiting_check(struct media_engine *engine);
static void engine_sink_start(struct media_engine *engine);
static void engine_sink_stop(struct media_engine *engine);
static void engine_use_inner(struct media_engine *engine);
static size_t engine_inner_write(void *context, const int16_t *frames, size_t count);
static uint64_t engine_inner_heard(void *context);
static void engine_inner_flush(void *context);
static void engine_inner_start(void *context);
static void engine_inner_stop(void *context);
static void engine_drop_pictures(struct media_engine *engine);
static int engine_stopping(struct media_engine *engine);
static int engine_interrupted(struct media_engine *engine);
static void engine_wake(struct media_engine *engine);
static uint64_t engine_now_us(void);

/*
 * Sets where the library's log lines go (NULL: nowhere).
 */
void
media_set_log(
	void (*log)(void *context, const char *line),
	void *context)
{
	/* The function and its context. */
	engine_log_function = log;
	engine_log_context = context;
}

/*
 * Writes a log line of the library's (the engine's, the decoders' and the
 * readers') to the caller's function.
 */
void
media_log(
	const char *format,
	...)
{
	va_list arguments;
	char line[512];

	/* Nowhere to go. */
	if (engine_log_function == NULL)
		return;

	/* The line, to the caller. */
	va_start(arguments, format);
	(void)vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	engine_log_function(engine_log_context, line);
}

/*
 * Starts playing a file, paused at its start: from its path, or (path
 * NULL) from the caller's source, whose reader the engine's thread calls.
 * Returns 0 with the engine, which is opening (MEDIA_OPENING) until the
 * wake says otherwise, or an errno value (EINVAL for a sink that is not
 * kept to media.h's contract).  flags: MEDIA_SOUND.  sound is the sink of
 * the sound (NULL for the inner sink).  threads (NULL for the system's)
 * makes the engine's thread.  wake (which may be NULL) is called with
 * wake_context as media.h says.
 */
int
media_engine_open(
	const char *path,
	const struct media_source *source,
	const struct media_sound *sound,
	unsigned flags,
	const struct media_threads *threads,
	media_wake_function wake,
	void *wake_context,
	struct media_engine **engine)
{
	struct media_engine *made;
	int error;

	/* Nothing is made yet. */
	*engine = NULL;

	/* A path or a source that reads. */
	if (path == NULL && (source == NULL || source->read_at == NULL))
		return EINVAL;

	/* The engine, nothing open yet; a sink that does not keep media.h's contract is refused. */
	error = engine_create(sound, flags, wake, wake_context, &made);
	if (error != 0)
		return error;

	/* The path, or the source. */
	if (path != NULL) {
		made->path = strdup(path);
		if (made->path == NULL) {
			media_engine_close(made);
			return ENOMEM;
		}
	} else {
		made->source = *source;
	}

	/* The thread, which opens the file. */
	error = engine_launch(made, threads);
	if (error != 0) {
		media_engine_close(made);
		return error;
	}

	/* Succeeded: opening. */
	*engine = made;
	return 0;
}

/*
 * Opens an engine that plays the frames a feed hands over (media.h).  It
 * is opening (MEDIA_OPENING) until the feed has a track of some kind.
 */
int
media_engine_open_feed(
	const struct media_feed *feed,
	const struct media_sound *sound,
	unsigned flags,
	const struct media_threads *threads,
	media_wake_function wake,
	void *wake_context,
	struct media_engine **engine)
{
	struct media_engine *made;
	int error;

	/* Nothing is made yet. */
	*engine = NULL;

	/* A feed that has every call the engine makes. */
	if (feed == NULL)
		return EINVAL;
	if (feed->track == NULL)
		return EINVAL;
	if (feed->read == NULL)
		return EINVAL;
	if (feed->release == NULL)
		return EINVAL;
	if (feed->seek == NULL)
		return EINVAL;

	/* The engine, nothing open yet; a sink that does not keep media.h's contract is refused. */
	error = engine_create(sound, flags, wake, wake_context, &made);
	if (error != 0)
		return error;

	/* The feed's table is copied. */
	made->feed = *feed;
	made->feed_mode = 1;

	/* The thread, which waits for the feed's first track. */
	error = engine_launch(made, threads);
	if (error != 0) {
		media_engine_close(made);
		return error;
	}

	/* Succeeded: opening. */
	*engine = made;
	return 0;
}

/*
 * Tells an engine that frames were appended or the end was told (media.h):
 * the engine of a feed that waits for them looks again at once.
 */
void
media_engine_kick(
	struct media_engine *engine)
{
	/* A file has nothing to wait for. */
	if (!engine->feed_mode)
		return;

	/* The thread's wait ends, and its next look is told that a kick came. */
	media_os_mutex_lock(&engine->lock);
	engine->kicked = 1;
	media_os_cond_broadcast(&engine->ready);
	media_os_mutex_unlock(&engine->lock);
}

/*
 * Reports the time played, from any thread (media.h): the sound heard
 * since the anchor, standing still while paused or waiting.
 */
double
media_engine_clock(
	struct media_engine *engine)
{
	double clock;

	/* The clock, under the lock that guards its anchor. */
	media_os_mutex_lock(&engine->lock);
	clock = engine_clock(engine);
	media_os_mutex_unlock(&engine->lock);

	/* Reports the time played. */
	return clock;
}

/*
 * Sets the rate of playing (media.h).  The clock's anchor is taken at the
 * rate it had, and the playing goes on from that time by a seek to it: the
 * sound already written was made for the old rate, and the sink the clock
 * follows is chosen again for the new one (the thread does it, in the
 * seek).  An engine that is not open, has ended or has failed keeps the
 * rate for when it plays.
 */
int
media_engine_set_rate(
	struct media_engine *engine,
	double rate)
{
	/* A rate outside the range, or not a number, changes nothing. */
	if (!(rate >= MEDIA_RATE_MIN && rate <= MEDIA_RATE_MAX))
		return EINVAL;

	/* The time now is kept, at the old rate, and the new rate takes over from it. */
	media_os_mutex_lock(&engine->lock);
	engine_anchor(engine);
	engine->rate = rate;

	/* The playing goes on from there: the thread asks the source for the time and makes the sound again. */
	if (engine->state == MEDIA_PAUSED || engine->state == MEDIA_PLAYING)
		engine_seek_ask(engine, engine->clock_time);
	media_os_mutex_unlock(&engine->lock);

	/* Succeeded: the rate is set. */
	return 0;
}

/*
 * Reads the engine's state.
 */
void
media_engine_status(
	struct media_engine *engine,
	struct media_status *status)
{
	/* The state, under the lock. */
	memset(status, 0, sizeof(*status));
	media_os_mutex_lock(&engine->lock);

	/*
	 * The engine's thread may be inside a read that does not return for a
	 * while, so a sink that ran dry is noticed here as well.
	 */
	engine_waiting_check(engine);
	status->state = engine->state;
	status->error = engine->error;
	status->problem = engine->problem;
	status->width = engine->width;
	status->height = engine->height;
	status->has_video = engine->has_video;
	status->has_audio = engine->has_audio;
	status->duration = engine->duration;
	status->position = engine_clock(engine);
	status->picture = engine->taken;
	status->picture_time = engine->taken_time;
	status->waiting = engine->waiting;
	status->decoded = engine->decoded;
	status->dropped = engine->dropped;
	status->seeked = engine->seek_done;
	status->seek_shown = engine->seek_shown;
	status->gpu = engine->gpu_active;
	status->gpu_hold = engine->gpu_hold;
	status->gpu_readback = engine->gpu_readback;
	status->gpu_waits = engine->gpu_waits;
	status->turn = engine->turn;

	media_os_mutex_unlock(&engine->lock);
}

/*
 * Plays from where it is.  Only a paused engine plays: one at its end
 * stays there until a seek takes it out (media_engine_seek).
 */
void
media_engine_play(
	struct media_engine *engine)
{
	long long position;

	/* Only a paused engine, judged and changed under one lock: the clock goes on from where it stood (its anchor is taken at the sink's frames now) and the sink plays. */
	media_os_mutex_lock(&engine->lock);
	if (engine->state != MEDIA_PAUSED) {
		media_os_mutex_unlock(&engine->lock);
		return;
	}
	engine_anchor(engine);
	engine->state = MEDIA_PLAYING;
	engine_wait_note_end(engine);
	engine->waiting = 0;
	engine_sink_start(engine);
	position = (long long)(engine->clock_time * 1000.0);
	media_os_cond_broadcast(&engine->ready);
	media_os_mutex_unlock(&engine->lock);
	media_log("MEDIA play position_ms=%lld", position);
	engine_wake(engine);
}

/*
 * Pauses where it is.
 */
void
media_engine_pause(
	struct media_engine *engine)
{
	long long position;

	/* Only while playing. */
	media_os_mutex_lock(&engine->lock);
	if (engine->state != MEDIA_PLAYING) {
		media_os_mutex_unlock(&engine->lock);
		return;
	}

	/*
	 * The sink holds what it plays first, so that the frames it heard up
	 * to the stop are counted; then the clock stands where it is, with the
	 * anchor taken there.
	 */
	engine_sink_stop(engine);
	engine_anchor(engine);
	engine->state = MEDIA_PAUSED;
	engine_wait_note_end(engine);
	engine->waiting = 0;
	position = (long long)(engine->clock_time * 1000.0);
	media_os_mutex_unlock(&engine->lock);
	media_log("MEDIA pause position_ms=%lld", position);
	engine_wake(engine);
}

/*
 * Asks for a seek to a time (seconds, kept within the file).
 */
void
media_engine_seek(
	struct media_engine *engine,
	double seconds)
{
	/* Within the file. */
	if (seconds < 0.0)
		seconds = 0.0;

	/* The request, counted. */
	media_os_mutex_lock(&engine->lock);
	engine->seek_asked++;
	engine_seek_ask(engine, seconds);
	media_os_mutex_unlock(&engine->lock);
}

/*
 * Takes the latest picture whose time has come and scales it into the
 * caller's pixels (0xAARRGGBB, opaque; stride pixels from a row to the
 * next) of a size; the picture taken
 * before is scaled again when the size changed.  Returns 1 when the
 * pixels were drawn, 0 when they still hold the latest picture (or there
 * is none).  next is the time in seconds until the next picture is due,
 * or -1 when none waits.
 */
int
media_engine_picture(
	struct media_engine *engine,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height,
	double *next)
{
	struct media_frame *taken;
	int status;
	int drawn;

	/* The latest due: it replaces the ones before it. */
	taken = NULL;
	status = engine_pick(engine, &taken, next, 0);
	if (status < 0)
		return 0;

	/* A new picture is kept for drawing again. */
	if (taken != NULL) {
		media_frame_free(&engine->shown);
		engine->shown = taken;
	}

	/* Nothing new and the same size: the pixels hold it already. */
	if (engine->shown == NULL || width <= 0 || height <= 0)
		return 0;
	if (taken == NULL && width == engine->scaled_width && height == engine->scaled_height)
		return 0;

	/* Scaled into the pixels. */
	status = media_frame_scale(engine->shown, &engine->scaler, pixels, stride * sizeof(pixels[0]), width, height);
	drawn = 0;
	if (status == 0) {
		engine->scaled_width = width;
		engine->scaled_height = height;
		drawn = 1;
	}

	/* Whether the pixels were drawn. */
	return drawn;
}

/*
 * Takes the picture media_engine_picture would take, and gives it to the
 * caller as it is (media.h).
 */
int
media_engine_take(
	struct media_engine *engine,
	struct media_frame **frame,
	double *next)
{
	int status;

	/* A frame to put the picture in, and an engine to take it from. */
	if (engine == NULL || frame == NULL || next == NULL)
		return -EINVAL;
	*frame = NULL;
	*next = -1.0;

	/* The latest due, which the caller owns from now on; the first of all is due at once. */
	status = engine_pick(engine, frame, next, 1);
	if (status < 0)
		return status;

	/* Whether there is one. */
	if (*frame == NULL)
		return 0;
	return 1;
}

/*
 * Asks the video decoder for pictures the GPU holds, or in the CPU's
 * memory, from the next key frame on (media.h).
 */
int
media_engine_set_gpu(
	struct media_engine *engine,
	unsigned on)
{
	/* No engine. */
	if (engine == NULL)
		return EINVAL;

	/* The thread looks at it at the next key frame it reads, and a decoder that is not open yet is opened for it. */
	media_os_mutex_lock(&engine->lock);
	engine->gpu_managed = 1;
	engine->gpu_wanted = on != 0U;
	media_os_cond_broadcast(&engine->ready);
	media_os_mutex_unlock(&engine->lock);

	/* Succeeded: asked. */
	return 0;
}

/*
 * Scales the latest picture taken into the caller's pixels again (after
 * the caller drew over them).  Returns 1 when drawn, 0 when there is no
 * picture yet.
 */
int
media_engine_redraw(
	struct media_engine *engine,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	int status;

	/* No picture yet. */
	if (engine->shown == NULL || width <= 0 || height <= 0)
		return 0;

	/* Scaled into the pixels. */
	status = media_frame_scale(engine->shown, &engine->scaler, pixels, stride * sizeof(pixels[0]), width, height);
	if (status != 0)
		return 0;
	engine->scaled_width = width;
	engine->scaled_height = height;
	return 1;
}

/*
 * Ends the engine and frees it: the thread is told to end and waited for.
 */
void
media_engine_close(
	struct media_engine *engine)
{
	/* Nothing to close. */
	if (engine == NULL)
		return;

	/* The thread. */
	if (engine->thread_started) {
		media_os_mutex_lock(&engine->lock);
		engine->quit = 1;
		media_os_cond_broadcast(&engine->ready);
		media_os_mutex_unlock(&engine->lock);
		if (engine->threads_given)
			engine->threads.join(engine->threads.context, engine->threads_handle);
		else
			media_os_thread_join(&engine->thread);
	}

	/* A wait that goes on is counted up to now. */
	media_os_mutex_lock(&engine->lock);
	engine_wait_note_end(engine);
	media_os_mutex_unlock(&engine->lock);

	/* What the caller held, and the pictures waiting. */
	media_frame_free(&engine->shown);
	media_scaler_free(engine->scaler);
	engine_drop_pictures(engine);

	/* The lock, the path, the engine. */
	media_os_cond_destroy(&engine->ready);
	media_os_mutex_destroy(&engine->lock);
	free(engine->path);
	free(engine);
}

/*
 * Takes from the ring the latest picture whose time has come into *frame
 * (NULL when none is due), counting the pictures it passes over as
 * dropped, and notes in *next the time until the next one is due (-1 when
 * none waits).  The first picture is due at once when the caller has
 * none yet: nothing was shown (media_engine_picture) and none was taken
 * (media_engine_take, which sets mark so that only the first is at once);
 * the first after a seek is due at once too.
 * Returns 0, or a negative errno value.
 */
static int
engine_pick(
	struct media_engine *engine,
	struct media_frame **frame,
	double *next,
	int mark)
{
	struct media_frame *taken;
	struct media_gpu_picture described;
	int status;
	int image;
	double clock;
	unsigned slot;
	int taken_width;
	int taken_height;
	double taken_time;
	double late_ms;
	int write_line;
	uint64_t line_count;
	double line_mean_ms;
	double line_min_ms;
	double line_max_ms;
	double line_clock;
	uint64_t line_decoded;
	uint64_t line_dropped;
	uint64_t line_skipped;
	uint64_t line_shown;
	unsigned line_deblock;
	unsigned line_ahead_ms;
	uint64_t now_ns;

	/* The latest due: it replaces the ones before it. */
	taken = NULL;
	taken_width = 0;
	taken_height = 0;
	taken_time = 0.0;
	write_line = 0;
	line_count = 0U;
	line_mean_ms = 0.0;
	line_min_ms = 0.0;
	line_max_ms = 0.0;
	line_clock = 0.0;
	line_decoded = 0U;
	line_dropped = 0U;
	line_skipped = 0U;
	line_shown = 0U;
	line_deblock = 0U;
	line_ahead_ms = 0U;
	*next = -1.0;
	media_os_mutex_lock(&engine->lock);
	clock = engine_clock(engine);
	while (engine->picture_count > 0U) {
		/* Not due yet: when the next is. */
		slot = engine->picture_first;
		if (engine->picture_times[slot] > clock && !(engine->shown == NULL && !engine->took && taken == NULL) &&
		    !(engine->seek_waits && taken == NULL)) {
			*next = engine->picture_times[slot] - clock;
			break;
		}

		/* Due (or the first of all, shown at once); the one it replaces was never seen. */
		if (taken != NULL)
			engine->dropped++;
		media_frame_free(&taken);
		taken = engine->pictures[slot];
		taken_width = engine->picture_widths[slot];
		taken_height = engine->picture_heights[slot];
		taken_time = engine->picture_times[slot];
		engine->pictures[slot] = NULL;
		engine->picture_first = (slot + 1U) % ENGINE_PICTURES;
		engine->picture_count--;
	}

	/* A new one is counted, and its size is the picture's size from now on; the thread may decode on. */
	if (taken != NULL) {
		/* One taken more than ENGINE_LATE_COUNT_MS past its time is counted late. */
		if ((clock - taken_time) * 1000.0 > (double)ENGINE_LATE_COUNT_MS)
			(void)portable_atomic_fetch_add(&engine_count_late, 1U, PORTABLE_RELAXED);
		engine->taken++;
		engine->taken_time = taken_time;
		if (engine->seek_waits) {
			engine->seek_waits = 0;
			engine->seek_shown = engine->seek_done;
		}
		if (mark)
			engine->took = 1;
		if (taken_width > 0 && taken_height > 0) {
			engine->width = taken_width;
			engine->height = taken_height;
		}
	}

	/*
	 * The diagnostic line: how late the picture was taken, by the clock, is added to the second's tally; the tally
	 * is copied out once a second and cleared, to be written after the lock is let go.
	 */
	now_ns = 0U;
	if (engine->av_trace) {
		if (taken != NULL) {
			late_ms = (clock - taken_time) * 1000.0;
			if (engine->av_count == 0U) {
				engine->av_min_ms = late_ms;
				engine->av_max_ms = late_ms;
			}
			if (late_ms < engine->av_min_ms)
				engine->av_min_ms = late_ms;
			if (late_ms > engine->av_max_ms)
				engine->av_max_ms = late_ms;
			engine->av_sum_ms += late_ms;
			engine->av_count++;
		}
		now_ns = media_os_clock_ns();
		if (engine->av_count > 0U && now_ns - engine->av_last_ns >= 1000000000ULL) {
			write_line = 1;
			line_count = engine->av_count;
			line_mean_ms = engine->av_sum_ms / (double)engine->av_count;
			line_min_ms = engine->av_min_ms;
			line_max_ms = engine->av_max_ms;
			line_clock = clock;
			line_decoded = engine->decoded;
			line_dropped = engine->dropped;
			line_skipped = engine->skipped;
			line_shown = engine->placed;
			line_deblock = engine->av_deblock;
			line_ahead_ms = engine->av_ahead_ms;
			engine->av_last_ns = now_ns;
			engine->av_count = 0U;
			engine->av_sum_ms = 0.0;
			engine->av_min_ms = 0.0;
			engine->av_max_ms = 0.0;
		}
	}
	media_os_cond_broadcast(&engine->ready);
	media_os_mutex_unlock(&engine->lock);

	/* The picture taken: its time, and the decoder's image it is in (-1 for one in the CPU's memory). */
	if (engine->av_trace && taken != NULL) {
		image = -1;
		status = media_frame_gpu(taken, &described);
		if (status == 0)
			image = (int)described.slot;
		fprintf(stderr, "MEDIA PICTURE t_us=%llu engine=%p time=%.3f clock=%.3f slot=%d\n",
		    (unsigned long long)(now_ns / 1000ULL), (void *)engine, taken_time, clock, image);
	}

	/* Writes the diagnostic line, outside the lock, as one call. */
	if (write_line) {
		fprintf(stderr,
		    "MEDIA AV t_ms=%llu n=%llu late_min=%.1f late_mean=%.1f late_max=%.1f clock=%.3f decoded=%llu dropped=%llu skipped=%llu shown=%llu deblock=%u ahead_ms=%u\n",
		    (unsigned long long)(now_ns / 1000000ULL),
		    (unsigned long long)line_count,
		    line_min_ms,
		    line_mean_ms,
		    line_max_ms,
		    line_clock,
		    (unsigned long long)line_decoded,
		    (unsigned long long)line_dropped,
		    (unsigned long long)line_skipped,
		    (unsigned long long)line_shown,
		    line_deblock,
		    line_ahead_ms);
	}

	/* Succeeded: the picture due, or none. */
	*frame = taken;
	return 0;
}

/* The thread (the caller's or the system's): opens the file, then reads, decodes and queues until it is told to end. */
static void
engine_run(
	void *argument)
{
	struct media_engine *engine;
	int opened;
	int sought;
	int status;
	int stop;

	/* The file and its decoders, or the feed's tracks and their decoders. */
	engine = argument;
	if (engine->feed_mode)
		opened = engine_feed_open(engine);
	else
		opened = engine_open_file(engine);

	/* An open that the end of the thread cut short is not told to the caller (it is closing). */
	if (opened != ECANCELED) {
		media_os_mutex_lock(&engine->lock);
		engine->error = opened;
		engine->state = MEDIA_PAUSED;
		if (opened != 0)
			engine->state = MEDIA_FAILED;
		media_os_mutex_unlock(&engine->lock);
		engine_wake(engine);
	}

	/* Each round until told to end (a file that failed waits for that). */
	for (;;) {
		/* The end, or a seek. */
		stop = engine_stopping(engine);
		if (stop)
			break;
		if (opened != 0) {
			engine_idle_unopened(engine);
			continue;
		}

		/* A seek asked for. */
		sought = engine_seek(engine);
		if (sought)
			continue;

		/* A decode failure waits for a seek without treating an interrupted feed as failure. */
		media_os_mutex_lock(&engine->lock);
		stop = 0;
		if (engine->state == MEDIA_FAILED)
			stop = 1;
		media_os_mutex_unlock(&engine->lock);
		if (stop) {
			engine_idle(engine, ENGINE_WAIT_MS * 5);
			continue;
		}

		/* One round of reading, decoding and queueing; a failure is published and waits for a seek. */
		status = engine_step(engine);
		if (status < 0)
			engine_fail(engine, -status);
	}

	/* The sink holds still and is emptied: it is the caller's, so it is not closed. */
	media_os_mutex_lock(&engine->lock);
	engine_sink_stop(engine);
	media_os_mutex_unlock(&engine->lock);
	if (engine->sink_writes)
		engine->caller.flush(engine->caller.context);

	/* What the thread opened goes with it, the video read ahead first. */
	engine_video_reset(engine);
	media_decoder_close(engine->video);
	engine->video = NULL;
	media_decoder_close(engine->sound);
	engine->sound = NULL;
	if (engine->file != NULL)
		media_file_close(engine->file);
	engine->file = NULL;
}

/*
 * One round of the thread: the pictures the queue gives as far as the ring
 * has room, then the next packet (a video packet is queued, a sound packet
 * is decoded and written); at the end of the file, the end of the playing.
 * Returns 0, or a negative errno value for a failure.
 */
static int
engine_step(
	struct media_engine *engine)
{
	struct media_packet packet;
	int status;
	int full;

	/* A feed's frames are read by kind. */
	if (engine->feed_mode) {
		status = engine_feed_step(engine);
		return status;
	}

	/* A sink that ran dry is noticed. */
	media_os_mutex_lock(&engine->lock);
	engine_waiting_check(engine);
	media_os_mutex_unlock(&engine->lock);

	/* The pictures decoded from the video packets read ahead, as far as the ring has room. */
	status = engine_video_pump(engine);
	if (status < 0)
		return status;

	/* A seek or the end interrupted the pictures: the next round starts with it. */
	if (status != 0)
		return 0;

	/* A decoder drained for the other kind of pictures is opened again (1: the engine failed). */
	status = engine_reopen(engine);
	if (status < 0)
		return status;
	if (status != 0)
		return 0;

	/* The whole file is read: the last pictures are placed, and the playing ends. */
	if (engine->eof) {
		status = engine_finish(engine);
		return status;
	}

	/* With the ring and the queue of video packets both full, the reader waits for a picture to be taken. */
	full = engine_queue_full(engine);
	if (full) {
		engine_wait_room(engine);
		return 0;
	}

	/* The next packet. */
	status = engine_next_packet(engine, &packet);
	if (status == ENODATA) {
		status = engine_read_end(engine);
		return status;
	}

	/* A read error has no successful end-of-file or decoder-drain semantics. */
	if (status != 0)
		return -status;

	/*
	 * A video packet joins the queue (decoded at the next round, as the
	 * ring has room) and a sound packet is decoded and written now, so
	 * the sound goes on while the pictures wait.  Another track's packet
	 * is passed over.
	 */
	status = 0;
	if (engine->video != NULL && packet.track == engine->video_track)
		status = engine_file_video(engine, &packet);
	else if (engine->sound != NULL && engine->sink_writes && packet.track == engine->sound_track)
		status = engine_feed(engine, engine->sound, &packet);

	/* A failure is negative; an interruption (a seek or the end) is looked at by the loop. */
	if (status < 0)
		return status;

	/* Succeeded: the packet is dealt with. */
	return 0;
}

/*
 * Queues a video packet of a file, but for those that lie well after the
 * time no picture is shown from (video_end_us).  Returns what
 * engine_enqueue_video returns.
 */
static int
engine_file_video(
	struct media_engine *engine,
	const struct media_packet *packet)
{
	int64_t after_us;
	int status;

	/* Past the end in the order of decoding and in that of showing, by enough that no picture before the end needs it. */
	after_us = engine->video_end_us + ENGINE_EDIT_ROOM_US;
	if (engine->video_end_us > 0 &&
	    packet->dts_us >= after_us &&
	    packet->pts_us >= after_us)
		return 0;

	/* Any other joins the queue. */
	status = engine_enqueue_video(engine, packet);
	return status;
}

/*
 * Checks a sink against media.h's contract: its rate within 8000 to
 * 192000 and every call there.  Returns 0 or EINVAL.
 */
static int
engine_sink_check(
	const struct media_sound *sink)
{
	/* The rate. */
	if (sink->rate < 8000U || sink->rate > 192000U)
		return EINVAL;

	/* The calls, each of which the engine makes. */
	if (sink->write == NULL)
		return EINVAL;
	if (sink->heard == NULL)
		return EINVAL;
	if (sink->flush == NULL)
		return EINVAL;
	if (sink->start == NULL)
		return EINVAL;
	if (sink->stop == NULL)
		return EINVAL;

	/* Succeeded: the engine may use the sink. */
	return 0;
}

/*
 * Opens the file, the decoder of its first video track and the decoder of
 * its first audio track.  A file needs pictures or sound the add-in
 * decodes.  The sound is kept for writing when the caller gave a sink and
 * asked for sound, and else closed again after it was found to decode
 * (the clock then follows the inner sink).  Returns 0, or an errno value
 * (engine->problem says a decoding problem, MEDIA_PROBLEM_*).
 */
static int
engine_open_file(
	struct media_engine *engine)
{
	const struct media_track *track;
	const char *sound_name;
	int64_t length_us;
	uint32_t shown_width;
	uint32_t shown_height;
	int video_status;
	int sound_status;
	int status;

	/* The container. */
	if (engine->path != NULL)
		status = media_file_open(engine->path, &engine->file);
	else
		status = media_file_open_source(&engine->source, &engine->file);
	if (status != 0) {
		media_log("MEDIA open error=%d", status);
		return status;
	}

	/* The pictures, when there are some. */
	video_status = engine_decoder(engine, MEDIA_TRACK_VIDEO, &engine->video, &engine->video_track);

	/* The sound, when there is a track the add-in decodes. */
	sound_status = engine_decoder(engine, MEDIA_TRACK_AUDIO, &engine->sound, &engine->sound_track);
	sound_name = media_decoder_name(engine->sound);

	/* Neither: why. */
	if (engine->video == NULL && engine->sound == NULL) {
		engine->problem = video_status;
		if (video_status == ENOENT)
			engine->problem = sound_status;
		if (engine->problem == ENOENT || engine->problem == ENOMEM || engine->problem == ENODEV)
			engine->problem = 0;
		media_log("MEDIA open error=%d problem=%d", ENOTSUP, engine->problem);
		return ENOTSUP;
	}

	/* The sound of a file is checked to decode and else not used: nobody takes it. */
	if (engine->sound != NULL) {
		if (!engine->has_caller || (engine->flags & MEDIA_SOUND) == 0U) {
			media_decoder_close(engine->sound);
			engine->sound = NULL;
		}
	}

	/* A sound decoded from the start drops what is before the file's own start (its priming). */
	if (engine->sound != NULL) {
		status = media_decoder_trim(engine->sound, 0);
		if (status == 0)
			engine->sound_trimmed = 1;
	}

	/* What is known of the file. */
	media_os_mutex_lock(&engine->lock);
	if (engine->video != NULL) {
		track = media_file_track(engine->file, engine->video_track);
		media_track_shown_size(track, &shown_width, &shown_height);
		engine->width = (int)shown_width;
		engine->height = (int)shown_height;
		engine->turn = track->turn;
		if (engine->width > ENGINE_SIDE_MAX || engine->height > ENGINE_SIDE_MAX) {
			media_os_mutex_unlock(&engine->lock);
			return EFBIG;
		}
	}

	/* Its length, whether it has pictures and whether it sounds. */
	length_us = media_file_duration_us(engine->file);
	if (length_us > 0)
		engine->duration = (double)length_us / 1000000.0;
	engine->has_video = engine->video != NULL;

	/*
	 * An edit list may end the video before the samples do.  The pictures stop at the file's length and not at the end
	 * told of the first edit, which others may follow.
	 */
	if (length_us > 0 && engine->video != NULL) {
		track = media_file_track(engine->file, engine->video_track);
		if (track->end_us > 0)
			engine->video_end_us = length_us;
	}
	engine->has_audio = sound_status == 0;

	/*
	 * The sink the clock follows: the caller's when its sound is written
	 * (and the rate of playing lets it be), else the inner one.  The
	 * anchor starts at the start of the file with nothing heard.
	 */
	engine->sound_usable = engine->sound != NULL;
	engine_sink_select(engine);
	engine->clock_time = engine->seek_wanted ? engine->seek_to : 0.0;
	engine->clock_frames = engine->sink.heard(engine->sink.context);
	media_os_mutex_unlock(&engine->lock);

	/* Succeeded: the log line the tests read. */
	media_log("MEDIA open width=%d height=%d duration_ms=%lld video=%s audio=%s container=%s", engine->width, engine->height,
	    (long long)(length_us / 1000), media_decoder_name(engine->video), sound_name, media_file_format_name(engine->file));
	return 0;
}

/*
 * Opens the decoder of the file's first track of a kind that has one.
 * Returns 0, the last MEDIA_PROBLEM_* problem, or ENOENT when there is no track
 * of the kind.
 */
static int
engine_decoder(
	struct media_engine *engine,
	unsigned kind,
	struct media_decoder **result,
	unsigned *track)
{
	const struct media_track *found;
	unsigned count;
	unsigned index;
	int problem;
	int status;

	/* Each track of the kind, in the file's order. */
	problem = ENOENT;
	count = media_file_track_count(engine->file);
	for (index = 0; index < count; index++) {
		/* A track of the kind. */
		found = media_file_track(engine->file, index);
		if (found == NULL || found->kind != kind)
			continue;

		/* Its decoder, whose threads are made the way the engine's was. */
		status = engine_open_track(engine, found, result);
		if (status == 0) {
			*track = index;
			return 0;
		}

		/* The add-in missing ends the search; another codec may still have a decoder. */
		problem = status;
		if (status == MEDIA_PROBLEM_MISSING || status == MEDIA_PROBLEM_VERSION)
			break;
	}

	/* None. */
	return problem;
}

/*
 * Reads the next packet of the stream: 0 with the packet (valid until the
 * next call or seek), ENODATA at the end, or another errno value.  This
 * is where a feed's frames are taken from instead of the file's.
 */
static int
engine_next_packet(
	struct media_engine *engine,
	struct media_packet *packet)
{
	int status;

	/* The file's next packet. */
	status = media_file_read(engine->file, packet);
	return status;
}

/*
 * Moves the reading of the stream to a time (seconds); start is the time
 * what is read begins at, which is the time itself for a file (the decoders
 * and the pictures drop what comes before it).  Returns 0, or an errno
 * value.
 */
static int
engine_seek_source(
	struct media_engine *engine,
	double seconds,
	double *start)
{
	int64_t feed_start;
	int status;

	/*
	 * A feed puts both kinds at the random access point before the time
	 * (EAGAIN when the time is not appended yet).
	 */
	if (engine->feed_mode) {
		feed_start = 0;
		status = engine->feed.seek(engine->feed.context, (int64_t)(seconds * 1000000.0), &feed_start);
		if (status != 0)
			return status;
		*start = seconds;
		return 0;
	}

	/* The file at the key frame before it. */
	status = media_file_seek(engine->file, (int64_t)(seconds * 1000000.0));
	if (status != 0)
		return status;

	/* Succeeded: what decodes before the time itself is passed over. */
	*start = seconds;
	return 0;
}

/*
 * Makes an engine that is not open yet: the sink checked and copied, the
 * inner sink made (it keeps the clock until sound is written), the locks
 * and the state at its start.  Returns 0 with the engine, or an errno
 * value (EINVAL for a sink that is not kept to media.h's contract).
 */
static int
engine_create(
	const struct media_sound *sound,
	unsigned flags,
	media_wake_function wake,
	void *wake_context,
	struct media_engine **result)
{
	struct media_engine *made;
	int error;

	/* Nothing is made yet. */
	*result = NULL;

	/* A sink that does not keep media.h's contract is refused before anything is made. */
	if (sound != NULL) {
		error = engine_sink_check(sound);
		if (error != 0)
			return error;
	}

	/* The engine, nothing open yet. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->wake_function = wake;
	made->wake_context = wake_context;
	made->flags = flags;
	made->state = MEDIA_OPENING;
	if ((flags & MEDIA_GPU_PICTURES) != 0U) {
		made->gpu_managed = 1;
		made->gpu_wanted = 1;
	}
	made->rate = 1.0;
	made->calm_since = -1.0;
	made->calm_needed = ENGINE_CALM_SECONDS;
	made->stepped_back = -1.0;
	(void)media_os_mutex_init(&made->lock);
	engine_skip_reset(made);

	/* A developer's trace: MEDIA_AV_TRACE makes the taking of pictures write a line for each and one a second of how late they were. */
	if (getenv("MEDIA_AV_TRACE") != NULL)
		made->av_trace = 1;
	(void)media_os_cond_init(&made->ready);

	/* The caller's sink is copied; the inner sink is made, and keeps the clock until the sound is written. */
	if (sound != NULL) {
		made->caller = *sound;
		made->has_caller = 1;
	}
	made->inner.context = made;
	made->inner.rate = ENGINE_INNER_RATE;
	made->inner.write = engine_inner_write;
	made->inner.heard = engine_inner_heard;
	made->inner.flush = engine_inner_flush;
	made->inner.start = engine_inner_start;
	made->inner.stop = engine_inner_stop;
	made->sink = made->inner;
	made->sink_inner = 1;
	made->sound_rate = ENGINE_INNER_RATE;

	/* Succeeded: the caller opens it. */
	*result = made;
	return 0;
}

/*
 * Starts the thread of an engine made by engine_create: the caller's when
 * it makes its threads, else the system's.  Returns 0 or what the start
 * returned.
 */
static int
engine_launch(
	struct media_engine *engine,
	const struct media_threads *threads)
{
	int error;

	/* The thread, which opens the stream. */
	if (threads != NULL) {
		engine->threads = *threads;
		engine->threads_given = 1;
		error = engine->threads.start(engine->threads.context, engine->threads.name, engine_run, engine, &engine->threads_handle);
	} else {
		error = media_os_thread_start(&engine->thread, engine_run, engine);
	}

	/* A thread that did not start fails the open. */
	if (error != 0)
		return error;

	/* Succeeded: the thread runs. */
	engine->thread_started = 1;
	return 0;
}

/*
 * Opens the decoder of a track, by the threads the engine's own were made
 * with.  A video decoder of an engine that chooses its pictures the GPU
 * holds (MEDIA_GPU_PICTURES, media_engine_set_gpu) is opened for what the
 * engine is asked for now, and for the CPU's pictures when it cannot be
 * opened for the GPU's; the engine notes what it was opened for.  Returns
 * 0, or the last MEDIA_PROBLEM_* problem or an errno value.
 */
static int
engine_open_track(
	struct media_engine *engine,
	const struct media_track *track,
	struct media_decoder **decoder)
{
	struct media_decoder_options options;
	unsigned hold;
	int gpu;
	int video;
	int managed;
	int status;

	/* The decoder's threads are made the way the engine's was. */
	memset(&options, 0, sizeof(options));
	if (engine->threads_given)
		options.threads = &engine->threads;

	/* A video decoder of an engine that chooses its pictures is given its own number of pictures kept. */
	video = track->kind == MEDIA_TRACK_VIDEO;
	gpu = 0;
	media_os_mutex_lock(&engine->lock);
	managed = video && engine->gpu_managed;
	if (managed) {
		gpu = engine->gpu_wanted;
		options.flags = MEDIA_DECODER_GPU_HOLD;
		if (gpu)
			options.gpu_hold = MEDIA_GPU_HOLD + ENGINE_PICTURES - ENGINE_PICTURES_FEWEST;
	}
	media_os_mutex_unlock(&engine->lock);

	/* The decoder. */
	status = media_decoder_open_options(track, &options, decoder);
	if (status != 0 && gpu) {
		/* One that cannot hold pictures on the GPU is tried for pictures in the CPU's memory, and is not asked again. */
		media_log("MEDIA gpu pictures refused (%d); pictures are in the CPU's memory", status);
		gpu = 0;
		options.gpu_hold = 0U;
		media_os_mutex_lock(&engine->lock);
		engine->gpu_wanted = 0;
		media_os_mutex_unlock(&engine->lock);
		status = media_decoder_open_options(track, &options, decoder);
	}
	if (status != 0)
		return status;

	/* What the decoder was opened for (what a video decoder gives is noted with its pictures). */
	if (video) {
		hold = 0U;
		if (gpu)
			media_decoder_gpu_status(*decoder, &hold, &gpu);
		media_os_mutex_lock(&engine->lock);
		engine->gpu_active = options.gpu_hold != 0U;
		engine->gpu_hold = hold;
		engine->gpu_readback = 0;
		media_os_mutex_unlock(&engine->lock);
		engine->nal_length = engine_nal_length(track);
		engine_skip_reset(engine);
		if (managed)
			media_log("MEDIA gpu on=%u hold=%u", options.gpu_hold != 0U ? 1U : 0U, options.gpu_hold);
	}

	/* Succeeded: the decoder is open. */
	return 0;
}

/*
 * Waits for the next kick or the poll time, whichever comes first; with
 * watch_seek a seek asked for ends the wait at once too (a thread that
 * waits for the time of a seek to be appended does not).  A kick that came
 * before the wait is not lost.  Returns 1 when the thread is to end.
 */
static int
engine_feed_idle(
	struct media_engine *engine,
	int watch_seek)
{
	int wait;
	int quit;

	/* Looks again at the next kick, a request or after the poll time. */
	media_os_mutex_lock(&engine->lock);
	wait = 1;
	if (engine->kicked || engine->quit)
		wait = 0;
	if (watch_seek && engine->seek_wanted)
		wait = 0;
	if (wait)
		media_os_cond_wait_for(&engine->ready, &engine->lock, MEDIA_SOUND_POLL_MS);
	engine->kicked = 0;
	quit = engine->quit;
	media_os_mutex_unlock(&engine->lock);

	/* Whether the thread is to end. */
	return quit;
}

/*
 * Opens a feed's engine: waits until the feed has a track of some kind,
 * then opens the decoder of the latest generation's track of each kind it
 * has (a kind that comes later is not added) and notes what is known of
 * the stream.  A video track whose decoder cannot be opened fails the
 * engine even where the sound opens: the program is to see the failure and
 * not a video that only sounds.  Returns 0, an errno value (ENOTSUP with
 * engine->problem when no decoder opened or the video's did not), or
 * ECANCELED when the thread was told to end meanwhile.
 */
static int
engine_feed_open(
	struct media_engine *engine)
{
	struct media_track video_track;
	struct media_track sound_track;
	const char *sound_name;
	uint64_t actual;
	uint32_t shown_width;
	uint32_t shown_height;
	int video_status;
	int sound_status;
	int has_picture_track;
	int stopped;
	int status;

	/* Until the feed has a track of some kind (or the thread is told to end). */
	for (;;) {
		/* The video's track and the sound's, as of the latest generation. */
		video_status = engine->feed.track(engine->feed.context, MEDIA_TRACK_VIDEO, 0U, &actual, &video_track);
		if (video_status == 0)
			engine->video_generation = actual;
		if (video_status != 0 && video_status != ENOENT)
			return video_status;
		sound_status = engine->feed.track(engine->feed.context, MEDIA_TRACK_AUDIO, 0U, &actual, &sound_track);
		if (sound_status == 0)
			engine->sound_generation = actual;
		if (sound_status != 0 && sound_status != ENOENT)
			return sound_status;

		/* Some. */
		if (video_status == 0 || sound_status == 0)
			break;

		/* None yet: a kick or the poll time. */
		stopped = engine_feed_idle(engine, 0);
		if (stopped)
			return ECANCELED;
	}

	/* Whether the feed has pictures to open, before the open changes the answer. */
	has_picture_track = 0;
	if (video_status == 0)
		has_picture_track = 1;

	/* The decoders of the kinds the feed has. */
	if (video_status == 0)
		video_status = engine_open_track(engine, &video_track, &engine->video);
	if (sound_status == 0)
		sound_status = engine_open_track(engine, &sound_track, &engine->sound);
	sound_name = media_decoder_name(engine->sound);

	/* Neither, or pictures there are no decoder for: why.  A decoder of the sound that did open is closed with the engine. */
	if ((engine->video == NULL && engine->sound == NULL) || (engine->video == NULL && has_picture_track)) {
		engine->problem = video_status;
		if (video_status == ENOENT)
			engine->problem = sound_status;
		if (engine->problem == ENOENT || engine->problem == ENOMEM || engine->problem == ENODEV)
			engine->problem = 0;
		media_log("MEDIA open error=%d problem=%d", ENOTSUP, engine->problem);
		return ENOTSUP;
	}

	/* The sound is kept for writing when the caller gave a sink and asked for sound, and else closed. */
	if (engine->sound != NULL) {
		if (!engine->has_caller || (engine->flags & MEDIA_SOUND) == 0U) {
			media_decoder_close(engine->sound);
			engine->sound = NULL;
		}
	}

	/* A sound decoded from the start drops what is before its own start (its priming). */
	if (engine->sound != NULL) {
		status = media_decoder_trim(engine->sound, 0);
		if (status == 0)
			engine->sound_trimmed = 1;
		engine_sound_frame_us(engine, &sound_track);
	}

	/* A kind without a decoder has no generation. */
	if (engine->video == NULL)
		engine->video_generation = 0U;
	if (engine->sound == NULL)
		engine->sound_generation = 0U;

	/* What is known of the stream: the video track's size, whether it has pictures and whether it sounds. */
	media_os_mutex_lock(&engine->lock);
	if (engine->video != NULL) {
		media_track_shown_size(&video_track, &shown_width, &shown_height);
		engine->width = (int)shown_width;
		engine->height = (int)shown_height;
		engine->turn = video_track.turn;
		if (engine->width > ENGINE_SIDE_MAX || engine->height > ENGINE_SIDE_MAX) {
			media_os_mutex_unlock(&engine->lock);
			return EFBIG;
		}
	}
	engine->has_video = engine->video != NULL;
	engine->has_audio = sound_status == 0;
	engine->audio_kind = engine->sound != NULL;

	/* The sink the clock follows, as for a file; the anchor starts with nothing heard. */
	engine->sound_usable = engine->sound != NULL;
	engine_sink_select(engine);
	engine->clock_time = engine->seek_wanted ? engine->seek_to : 0.0;
	engine->clock_frames = engine->sink.heard(engine->sink.context);
	media_os_mutex_unlock(&engine->lock);

	/* Succeeded: the log line the tests read. */
	media_log("MEDIA open width=%d height=%d duration_ms=0 video=%s audio=%s container=feed", engine->width, engine->height,
	    media_decoder_name(engine->video), sound_name);
	return 0;
}

/*
 * One round of a feed's thread: the pictures the decoder has and the
 * frames waiting for it, the replacing of the video's decoder when another
 * generation came, then the frames of the feed (sound while the sink is
 * short of it, pictures while the ring has room), and the engine's own
 * state (the end, the waiting, the sound ending before the pictures).
 * Returns 0, or a negative errno value for a failure.
 */
static int
engine_feed_step(
	struct media_engine *engine)
{
	int progress;
	int status;

	/* The pictures decoded from the video frames waiting, as far as the ring has room. */
	status = engine_video_pump(engine);
	if (status < 0)
		return status;

	/* A seek or the end interrupted the pictures: the next round starts with it. */
	if (status != 0)
		return 0;

	/* A decoder drained for the other kind of pictures is opened again (1: the engine failed). */
	status = engine_reopen(engine);
	if (status < 0)
		return status;
	if (status != 0)
		return 0;

	/* A decoder drained for a frame of another generation is replaced (1: the engine failed). */
	status = engine_feed_switch(engine);
	if (status < 0)
		return status;
	if (status != 0)
		return 0;

	/* Every kind of the feed was read: the last pictures are placed, and the playing ends. */
	if (engine->eof) {
		status = engine_finish(engine);
		return status;
	}

	/* The frames the feed has. */
	progress = 0;
	status = engine_feed_pull(engine, &progress);
	if (status < 0)
		return status;

	/* A seek, the end or a failure interrupted: the next round starts with it. */
	if (status != 0)
		return 0;

	/* What the frames changed in the engine. */
	engine_feed_settle(engine);

	/* Nothing was read: a kick or the poll time brings the next look. */
	if (!progress)
		(void)engine_feed_idle(engine, 1);

	/* Succeeded: the round is done. */
	return 0;
}

/*
 * Tells whether the feed's sound is to be read now: the engine reads the
 * sound of a kind it has and has not read to the end, while the sink holds
 * less of it not yet heard than a limit (milliseconds), or at once when the
 * sound is only passed over (the inner sink keeps the clock).  Returns 1 or 0.
 */
static int
engine_feed_sound_wanted(
	struct media_engine *engine,
	unsigned milliseconds)
{
	uint64_t limit;
	uint64_t heard;
	uint64_t ahead;

	/* No sound of the feed to read. */
	if (!engine->audio_kind || engine->sound_drained)
		return 0;

	/* The sound not written is passed over as it comes. */
	if (!engine->sink_writes)
		return 1;

	/* How much sound the sink holds that was not heard. */
	limit = (uint64_t)engine->sink.rate * milliseconds / 1000U;
	heard = engine->sink.heard(engine->sink.context);
	ahead = 0U;
	if (engine->written > heard)
		ahead = engine->written - heard;

	/* Short of it. */
	if (ahead < limit)
		return 1;

	/* Enough. */
	return 0;
}

/*
 * Tells whether the feed's pictures are to be read now: the engine has a
 * video it has not read to the end, nothing waits to be decoded and the
 * ring (and the place for a picture held back) has room.  Returns 1 or 0.
 */
static int
engine_feed_video_wanted(
	struct media_engine *engine)
{
	unsigned count;
	unsigned limit;

	/* No video, or all of it read, or its decoder being replaced. */
	if (!engine->has_video || engine->video_ended || engine->switching)
		return 0;

	/* Something waits to be decoded, or a picture waits for room. */
	if (engine->queue_count > 0U || engine->held != NULL)
		return 0;

	/* The decoder has no slot for another picture: the frame is read when one is freed. */
	if (engine->video != NULL && !media_decoder_room(engine->video))
		return 0;

	/* The ring's room. */
	media_os_mutex_lock(&engine->lock);
	count = engine->picture_count;
	limit = engine_ring_limit(engine);
	media_os_mutex_unlock(&engine->lock);
	if (count >= limit)
		return 0;

	/* Room. */
	return 1;
}

/*
 * Reads one frame of the feed, the kind it is the turn of: the sound while
 * the sink is short of it, else the pictures while the ring has room, else
 * more sound (up to MEDIA_SOUND_AHEAD_MS less a margin).  *progress is set
 * when a frame was read.  Returns 0, 1 when a seek or the end interrupted,
 * or a negative errno value.
 */
static int
engine_feed_pull(
	struct media_engine *engine,
	int *progress)
{
	unsigned margin;
	int tried;
	int wanted;
	int status;

	/* The sound first while the sink holds less than a quarter second of it. */
	*progress = 0;
	tried = 0;
	wanted = engine_feed_sound_wanted(engine, ENGINE_FEED_AHEAD_MS);
	if (wanted) {
		tried = 1;
		status = engine_pull_sound(engine, progress);
		if (status != 0)
			return status;
	}

	/* Otherwise the pictures, while the ring has room. */
	if (*progress)
		return 0;
	wanted = engine_feed_video_wanted(engine);
	if (wanted) {
		status = engine_pull_video(engine, progress);
		if (status != 0)
			return status;
	}

	/* Otherwise more sound, so far that a frame of it still finds room in the sink. */
	if (*progress || tried)
		return 0;
	margin = MEDIA_SOUND_AHEAD_MS - MEDIA_SOUND_AHEAD_MS / 8U;
	wanted = engine_feed_sound_wanted(engine, margin);
	if (wanted) {
		status = engine_pull_sound(engine, progress);
		if (status != 0)
			return status;
	}

	/* Succeeded: what could be read was. */
	return 0;
}

/*
 * Lets a hold of the feed go.  Every hold read is released exactly once,
 * as soon as the engine has what it needs of the frame (the decoder takes
 * what it is sent, and the video's bytes are copied into the queue).
 */
static void
engine_feed_release(
	struct media_engine *engine,
	void *hold)
{
	/* The feed's own call. */
	engine->feed.release(engine->feed.context, hold);
}

/*
 * Reads the next sound frame of the feed and writes it to the sink (or
 * passes it over, a batch of them, when the sink does not take the sound).
 * Returns 0 (also when the next frame is not appended yet or the end was
 * reached), 1 when a seek, the end or a failure of the decoder interrupted,
 * or a negative errno value.
 */
static int
engine_pull_sound(
	struct media_engine *engine,
	int *progress)
{
	struct media_packet packet;
	uint64_t generation;
	void *hold;
	unsigned passed;
	int status;
	int result;
	int drop;

	/* Frames passed over come in a batch; a frame written ends the turn. */
	passed = 0U;
	do {
		/* The next frame of the sound. */
		hold = NULL;
		generation = 0U;
		memset(&packet, 0, sizeof(packet));
		status = engine->feed.read(engine->feed.context, MEDIA_TRACK_AUDIO, &packet, &generation, &hold);

		/* Not appended yet: the engine looks again at a kick or after the poll time. */
		if (status == EAGAIN) {
			engine->sound_wait = 1;
			return 0;
		}

		/* The stream's end: the decoder gives what it still holds, and the sound has ended. */
		if (status == ENODATA) {
			result = engine_pull_sound_end(engine);
			if (result == 0)
				*progress = 1;
			return result;
		}

		/* Any other answer fails the engine. */
		if (status != 0)
			return -status;

		/* A frame; another generation than the decoder's replaces the decoder first. */
		*progress = 1;
		engine->sound_wait = 0;
		result = 0;
		if (engine->sink_writes) {
			if (generation != engine->sound_generation || engine->sound == NULL)
				result = engine_pull_sound_switch(engine, generation);

			/* The frame is put at its time (a gap is filled with silence, a frame repeated is passed over). */
			drop = 0;
			if (result == 0 && engine->sound != NULL && !engine->sound_drained)
				result = engine_sound_align(engine, &packet, &drop);

			/* The decoder turns the frame into sound, which is written to the sink. */
			if (result == 0 && drop == 0 && engine->sound != NULL && !engine->sound_drained) {
				result = engine_feed(engine, engine->sound, &packet);
				engine->sound_next_us = packet.pts_us + engine->sound_frame_us;
				engine->sound_pts_valid = 1;
			}
		}
		engine_feed_release(engine, hold);

		/* A failure or an interruption ends the batch. */
		if (result != 0)
			return result;
		passed++;
	} while (!engine->sink_writes && passed < ENGINE_FEED_DISCARD);

	/* Succeeded: the frames are dealt with. */
	return 0;
}

/*
 * Puts a sound frame at its time: the decoder counts the sound it is given
 * and gives it times by that count, so the frame's own time is looked at
 * here.  A frame later than the one before it ended by more than a frame
 * of the sink leaves a gap, which is written as silence first; a frame
 * earlier than that repeats sound already given, and is passed over (*drop).
 * Nothing is judged for the first frame after a seek, or before the first
 * sound was written.  Returns 0, 1 when a seek or the end interrupted, or
 * a negative errno value.
 */
static int
engine_sound_align(
	struct media_engine *engine,
	const struct media_packet *packet,
	int *drop)
{
	int64_t difference;
	int64_t tolerance;
	int64_t frames;
	size_t gap;
	size_t chunk;
	int status;

	/* Nothing is expected of the first frame, or of a sound whose frames have no known length. */
	*drop = 0;
	if (!engine->sound_pts_valid || engine->sound_frame_us <= 0 || !engine->sound_anchored)
		return 0;

	/* How far the frame is from where the one before it ended, within what the sink's frames and the microseconds' rounding allow. */
	difference = packet->pts_us - engine->sound_next_us;
	tolerance = 1000000 / (int64_t)engine->sound_rate + 2;

	/* A gap: the frames the sound lacks are written as silence, and counted so that the decoder's sound still lands at its time. */
	if (difference > tolerance) {
		frames = (difference * (int64_t)engine->sound_rate + 500000) / 1000000;
		media_log("MEDIA sound gap frames=%lld", (long long)frames);
		gap = (size_t)frames;
		while (gap > 0U) {
			chunk = gap;
			if (chunk > ENGINE_SOUND_FRAMES)
				chunk = ENGINE_SOUND_FRAMES;
			status = engine_sound_put(engine, engine_silence, chunk);
			if (status != 0)
				return status;
			gap -= chunk;
		}
		engine->sound_inserted += frames;
		return 0;
	}

	/* A repeat: the frame is not given to the decoder. */
	if (difference < -tolerance) {
		frames = (-difference * (int64_t)engine->sound_rate + 500000) / 1000000;
		media_log("MEDIA sound gap frames=%lld", (long long)-frames);
		*drop = 1;
	}

	/* Succeeded: the frame is dealt with. */
	return 0;
}

/*
 * Notes how long a sound frame is: 1024 samples at the track's rate for AAC, or 0 (no gap is judged) for another
 * codec, whose frames have other lengths, or when the rate is not known.
 */
static void
engine_sound_frame_us(
	struct media_engine *engine,
	const struct media_track *track)
{
	/* The length of AAC's 1024 samples. */
	engine->sound_frame_us = 0;
	if (track->codec == MEDIA_CODEC_AAC && track->sample_rate != 0U)
		engine->sound_frame_us = (1024000000LL + (int64_t)track->sample_rate / 2) / (int64_t)track->sample_rate;

	/* No presentation time has been taken yet. */
	engine->sound_pts_valid = 0;
}

/*
 * The sound reached its end: the decoder is drained, and what it gave is
 * written; the sound has ended when all of it is heard.  Returns 0, 1 when
 * a seek or the end interrupted, or a negative errno value.
 */
static int
engine_pull_sound_end(
	struct media_engine *engine)
{
	int status;

	/* The decoder gives the sound it still holds. */
	if (engine->sink_writes && engine->sound != NULL) {
		status = engine_feed(engine, engine->sound, NULL);
		if (status != 0)
			return status;
	}

	/* The sound's end, which the clock leaves the sink by when pictures remain. */
	media_os_mutex_lock(&engine->lock);
	engine->sound_drained = 1;
	if (engine->sink_writes)
		engine->sound_ended = 1;
	media_os_mutex_unlock(&engine->lock);

	/* Succeeded: the sound ended. */
	return 0;
}

/*
 * A sound frame of another generation than the decoder was opened for (or
 * no decoder): the decoder gives what it holds, which is written, and is
 * replaced by one for the generation's track.  The sound of the new
 * generation is put at its time among what was written, so the clock goes
 * on without a break.  A generation without sound ends the sound.  Returns
 * 0, 1 when a seek, the end or a failure of the decoder interrupted
 * (nothing is replaced), or a negative errno value.
 */
static int
engine_pull_sound_switch(
	struct media_engine *engine,
	uint64_t generation)
{
	struct media_track track;
	uint64_t actual;
	int status;

	/* The old decoder gives all it holds before it goes. */
	if (engine->sound != NULL) {
		status = engine_feed(engine, engine->sound, NULL);
		if (status != 0)
			return status;
		media_decoder_close(engine->sound);
		engine->sound = NULL;
		engine->sound_generation = 0U;
	}

	/* The track of the generation. */
	status = engine->feed.track(engine->feed.context, MEDIA_TRACK_AUDIO, generation, &actual, &track);
	if (status == ENOENT) {
		/* The generation has no sound: the sound ends. */
		status = engine_pull_sound_end(engine);
		return status;
	}
	if (status != 0)
		return -status;
	if (actual != generation)
		return -EINVAL;

	/* A decoder for it, which drops what the old one was to drop (what is before a seek). */
	status = engine_open_track(engine, &track, &engine->sound);
	if (status != 0) {
		status = engine_fail_decoder(engine, status);
		return status;
	}
	engine->sound_generation = generation;
	engine_sound_frame_us(engine, &track);
	status = media_decoder_trim(engine->sound, engine->sound_before_us);
	engine->sound_trimmed = status == 0;
	media_log("MEDIA generation kind=%u generation=%llu width=0 height=0", MEDIA_TRACK_AUDIO, (unsigned long long)generation);

	/* Succeeded: the decoder is ready for the frame. */
	return 0;
}

/*
 * Reads the next picture frame of the feed into the queue to the video
 * decoder (the queue owns a copy of its bytes, so the hold is let go at
 * once).  A frame of another generation waits aside while the decoder is
 * drained.  Returns 0 (also when the next frame is not appended yet or the
 * end was reached) or a negative errno value.
 */
static int
engine_pull_video(
	struct media_engine *engine,
	int *progress)
{
	struct media_packet packet;
	uint64_t generation;
	void *hold;
	double length;
	int status;
	int result;

	/* The next frame of the video. */
	hold = NULL;
	generation = 0U;
	memset(&packet, 0, sizeof(packet));
	status = engine->feed.read(engine->feed.context, MEDIA_TRACK_VIDEO, &packet, &generation, &hold);

	/* Not appended yet: the engine looks again at a kick or after the poll time. */
	if (status == EAGAIN) {
		engine->video_wait = 1;
		return 0;
	}

	/* The stream's end: the end of the track follows the last frame in the queue and drains the decoder. */
	if (status == ENODATA) {
		result = 0;
		if (engine->video != NULL)
			result = engine_enqueue(engine, NULL);
		if (result < 0)
			return result;
		engine->video_ended = 1;
		*progress = 1;
		return 0;
	}

	/* Any other answer fails the engine. */
	if (status != 0)
		return -status;

	/* Where the frame ends, for a clock that runs through what the feed has. */
	*progress = 1;
	engine->video_wait = 0;
	length = (double)ENGINE_PICTURE_US / 1000000.0;
	if (engine->video != NULL)
		length = (double)engine_frame_us(engine) / 1000000.0;
	if ((double)packet.pts_us / 1000000.0 + length > engine->video_read_end)
		engine->video_read_end = (double)packet.pts_us / 1000000.0 + length;

	/* A frame of the decoder's generation goes to the decoder; another waits aside, behind the end of the track. */
	if (generation == engine->video_generation && engine->video != NULL) {
		result = engine_enqueue_video(engine, &packet);
	} else {
		result = engine_stash_put(engine, &packet, generation);
		if (result == 0 && engine->video != NULL)
			result = engine_enqueue(engine, NULL);
		if (result == 0)
			engine->switching = 1;
	}
	engine_feed_release(engine, hold);

	/* A failure (no memory). */
	if (result < 0)
		return result;

	/* Succeeded: the frame is queued. */
	return 0;
}

/*
 * Keeps a copy of a video frame whose generation is not the decoder's, for
 * the decoder that is opened for it.  Returns 0 or -ENOMEM.
 */
static int
engine_stash_put(
	struct media_engine *engine,
	const struct media_packet *packet,
	uint64_t generation)
{
	struct engine_queued *entry;

	/* An empty place. */
	entry = &engine->stash;
	memset(entry, 0, sizeof(*entry));

	/* The bytes, which the feed keeps only until the hold is let go. */
	entry->bytes = malloc(packet->size + 1U);
	if (entry->bytes == NULL)
		return -ENOMEM;
	if (packet->size > 0U)
		memcpy(entry->bytes, packet->data, packet->size);

	/* The packet points at the copy. */
	entry->packet = *packet;
	entry->packet.data = entry->bytes;
	engine->stash_generation = generation;

	/* Succeeded: the frame is kept. */
	return 0;
}

/* Frees the frame kept aside, if any. */
static void
engine_stash_free(
	struct media_engine *engine)
{
	/* The bytes and the place. */
	free(engine->stash.bytes);
	memset(&engine->stash, 0, sizeof(engine->stash));
}

/*
 * Replaces the video's decoder once it was drained for a frame of another
 * generation (the pictures it gave are in the ring or placed in turn): the
 * old one is closed, one is opened for the generation's track, and the
 * frame kept aside is queued for it.  A generation without pictures ends
 * the video.  Returns 0, 1 when the engine failed (published here), or a
 * negative errno value.
 */
static int
engine_feed_switch(
	struct media_engine *engine)
{
	struct media_track track;
	uint64_t actual;
	int status;

	/* Only a decoder that gave everything. */
	if (!engine->switching)
		return 0;
	if (engine->queue_count > 0U || engine->held != NULL)
		return 0;

	/* The old decoder goes. */
	media_decoder_close(engine->video);
	engine->video = NULL;
	engine->video_generation = 0U;

	/* The track of the generation that came. */
	status = engine->feed.track(engine->feed.context, MEDIA_TRACK_VIDEO, engine->stash_generation, &actual, &track);
	if (status == ENOENT) {
		/* The generation has no pictures: the video ends. */
		engine_stash_free(engine);
		engine->switching = 0;
		engine->video_ended = 1;
		return 0;
	}
	if (status != 0)
		return -status;
	if (actual != engine->stash_generation)
		return -EINVAL;
	if (track.width > ENGINE_SIDE_MAX || track.height > ENGINE_SIDE_MAX)
		return -EFBIG;

	/* A decoder for it. */
	status = engine_open_track(engine, &track, &engine->video);
	if (status != 0) {
		engine_stash_free(engine);
		engine->switching = 0;
		status = engine_fail_decoder(engine, status);
		return status;
	}

	/* The pictures come by the filter the old decoder's came by. */
	if (engine->deblock != MEDIA_DEBLOCK_EXACT && !engine->deblock_fixed) {
		status = media_decoder_deblock(engine->video, engine->deblock);
		if (status != 0)
			engine->deblock_fixed = 1;
	}
	engine->video_generation = actual;

	/* The new track's pictures may be turned otherwise. */
	media_os_mutex_lock(&engine->lock);
	engine->turn = track.turn;
	media_os_mutex_unlock(&engine->lock);
	media_log("MEDIA generation kind=%u generation=%llu width=%d height=%d", MEDIA_TRACK_VIDEO, (unsigned long long)actual,
	    (int)track.width, (int)track.height);

	/* The frame that came is the decoder's first. */
	status = engine_enqueue(engine, &engine->stash.packet);
	if (status < 0)
		return status;
	engine_stash_free(engine);
	engine->switching = 0;

	/* Succeeded: the new decoder has its first frame. */
	return 0;
}

/*
 * Publishes that a decoder could not be opened for a generation (the
 * engine fails, with the add-in's reason in problem) and leaves the engine
 * for a later seek.  Returns 1 (the round ends).
 */
static int
engine_fail_decoder(
	struct media_engine *engine,
	int problem)
{
	/* The failure and its reason. */
	media_os_mutex_lock(&engine->lock);
	engine->error = ENOTSUP;
	engine->problem = 0;
	if (problem >= MEDIA_PROBLEM_MISSING)
		engine->problem = problem;
	engine->state = MEDIA_FAILED;
	engine_wait_note_end(engine);
	engine->waiting = 0;
	engine->wait_reason = ENGINE_WAIT_NONE;

	/* The sound stops with the picture. */
	engine_sink_stop(engine);
	media_os_mutex_unlock(&engine->lock);
	engine_wake(engine);

	/* The failure is published: the round ends. */
	return 1;
}

/*
 * Takes the engine's own state after the frames were read: every kind read
 * to its end (the playing may end), the end of a wait (the pictures or the
 * sound the engine waited for came) or the start of one (a playing engine
 * whose clock reached the end of what the feed has), and the sound ending
 * before the pictures (the clock goes on by the inner sink).
 */
static void
engine_feed_settle(
	struct media_engine *engine)
{
	uint64_t heard;
	double clock;
	int video_done;
	int sound_done;
	int remaining;
	int ended;
	int changed;
	int moved;

	/* Whether every kind the engine reads was read to its end. */
	video_done = 1;
	if (engine->has_video && !engine->video_ended)
		video_done = 0;
	sound_done = 1;
	if (engine->audio_kind && !engine->sound_drained)
		sound_done = 0;

	/* The engine's own state, under the lock. */
	changed = 0;
	moved = 0;
	clock = 0.0;
	media_os_mutex_lock(&engine->lock);
	if (video_done && sound_done && !engine->seek_wanted)
		engine->eof = 1;

	/* A wait ends when what was waited for came (a seek's wait ends with the seek). */
	if (engine->waiting && engine->wait_reason != ENGINE_WAIT_SEEK) {
		heard = engine->sink.heard(engine->sink.context);
		ended = 0;
		if (engine->wait_reason == ENGINE_WAIT_VIDEO) {
			if (engine->picture_count > 0U || engine->video_ended)
				ended = 1;
		} else {
			if (engine->written > heard || engine->sound_drained)
				ended = 1;
		}
		if (ended) {
			engine_wait_end(engine);
			changed = 1;
		}
	}

	/* A playing engine waits when the clock reached the end of what the feed has. */
	if (!engine->waiting && !engine->eof && engine->state == MEDIA_PLAYING && !engine->seek_wanted) {
		if (engine_wait_begin(engine))
			changed = 1;
	}

	/* The sound ended while pictures remain: the clock goes on from where it is by the inner sink. */
	if (!engine->waiting && engine->state == MEDIA_PLAYING && !engine->seek_wanted) {
		remaining = 0;
		if (engine->has_video)
			remaining = 1;
		if (engine->video_ended && engine->queue_count == 0U && engine->held == NULL && engine->picture_count == 0U)
			remaining = 0;
		moved = engine_sound_handoff(engine, remaining, &clock);
	}
	media_os_mutex_unlock(&engine->lock);

	/* The sound's end is told once; the caller hears of a wait that began or ended. */
	if (moved)
		media_log("MEDIA sound ended clock_ms=%lld", (long long)(clock * 1000.0));
	if (changed)
		engine_wake(engine);
}

/*
 * Counts a wait that begins for sound or for picture, and notes when it
 * began (the wait of a seek is not counted).  Called with the lock held.
 */
static void
engine_wait_note_begin(
	struct media_engine *engine,
	int reason)
{
	/* A wait for a seek is the seek's. */
	if (reason == ENGINE_WAIT_VIDEO)
		(void)portable_atomic_fetch_add(&engine_count_wait_video, 1U, PORTABLE_RELAXED);
	else if (reason == ENGINE_WAIT_SOUND)
		(void)portable_atomic_fetch_add(&engine_count_wait_sound, 1U, PORTABLE_RELAXED);
	else
		return;
	engine->wait_began_ns = media_os_clock_ns();
}

/*
 * Adds the time of the wait that began (counted by engine_wait_note_begin)
 * to the total, in milliseconds.  Does nothing when no such wait runs.
 * Called with the lock held, before the wait is cleared.
 */
static void
engine_wait_note_end(
	struct media_engine *engine)
{
	uint64_t now;

	/* No counted wait runs. */
	if (engine->wait_began_ns == 0U)
		return;

	/* Its time, from its beginning to now. */
	now = media_os_clock_ns();
	if (now > engine->wait_began_ns)
		(void)portable_atomic_fetch_add(&engine_count_wait_ms, (uint32_t)((now - engine->wait_began_ns) / 1000000ULL), PORTABLE_RELAXED);
	engine->wait_began_ns = 0U;
}

/*
 * Reads the counters of every engine of the process (media.h).
 */
void
media_counters(
	struct media_counters *counters)
{
	/* Each counter at this moment. */
	counters->late = portable_atomic_load(&engine_count_late, PORTABLE_RELAXED);
	counters->wait_sound = portable_atomic_load(&engine_count_wait_sound, PORTABLE_RELAXED);
	counters->wait_video = portable_atomic_load(&engine_count_wait_video, PORTABLE_RELAXED);
	counters->wait_ms = portable_atomic_load(&engine_count_wait_ms, PORTABLE_RELAXED);
}

/*
 * Begins a wait if the playing engine has run through what the feed holds:
 * the picture the feed has no more of (nothing is left to decode or show
 * and the clock reached the end of the last picture), or the sound the feed
 * has no more of (all of what was written was heard).  The clock's anchor
 * is taken, the sink holds, and the clock stands until the wait ends.
 * Called with the lock held.  Returns 1 when a wait began.
 */
static int
engine_wait_begin(
	struct media_engine *engine)
{
	uint64_t heard;
	double clock;
	int reason;

	/* The picture. */
	reason = ENGINE_WAIT_NONE;
	if (engine->has_video && engine->video_wait && !engine->video_ended && !engine->switching) {
		if (engine->picture_count == 0U && engine->held == NULL && engine->queue_count == 0U) {
			clock = engine_clock(engine);
			if (clock >= engine->last_picture_end && clock >= engine->video_read_end)
				reason = ENGINE_WAIT_VIDEO;
		}
	}

	/* The sound. */
	if (reason == ENGINE_WAIT_NONE && engine->sink_writes && !engine->sink_inner) {
		if (engine->sound_wait && !engine->sound_drained) {
			heard = engine->sink.heard(engine->sink.context);
			if (heard >= engine->written)
				reason = ENGINE_WAIT_SOUND;
		}
	}

	/* Nothing runs out. */
	if (reason == ENGINE_WAIT_NONE)
		return 0;

	/* The clock stands where it is, with the anchor taken there, and the sink holds. */
	engine_anchor(engine);
	engine_sink_stop(engine);
	engine->waiting = 1;
	engine->wait_reason = reason;
	engine_wait_note_begin(engine, reason);

	/* Succeeded: the engine waits. */
	return 1;
}

/*
 * Ends a wait: the clock goes on from where it stood, with the anchor taken
 * at the frames the sink has heard now, and the sink plays again.  Called
 * with the lock held.
 */
static void
engine_wait_end(
	struct media_engine *engine)
{
	/* The frames heard now are the anchor's (the sink held, so none came meanwhile). */
	engine_wait_note_end(engine);
	engine->waiting = 0;
	engine->wait_reason = ENGINE_WAIT_NONE;
	engine->clock_frames = engine->sink.heard(engine->sink.context);

	/* The sink plays what it is written. */
	if (engine->state == MEDIA_PLAYING)
		engine_sink_start(engine);
}

/*
 * Moves the clock to the inner sink when the sound ended (every frame
 * written was heard) while pictures remain.  Called with the lock held.
 * Returns 1 with the clock then in *clock, or 0.
 */
static int
engine_sound_handoff(
	struct media_engine *engine,
	int remaining,
	double *clock)
{
	uint64_t heard;

	/* Only a sound written to the caller's sink that ended, with pictures to go. */
	if (!engine->sink_writes || engine->sink_inner)
		return 0;
	if (!engine->sound_ended || !remaining)
		return 0;

	/* Every frame written was heard. */
	heard = engine->sink.heard(engine->sink.context);
	if (heard < engine->written)
		return 0;

	/* The clock goes on from where it is. */
	*clock = engine_clock(engine);
	engine_use_inner(engine);

	/* Succeeded: the sink's end is passed. */
	return 1;
}

/*
 * Chooses the sink the clock follows and the sound is written to: the
 * caller's when the engine keeps a sound decoder for it and the rate of
 * playing is one the sound follows, else the inner sink (which hears at
 * the monotonic clock's pace).  The sound is made at the sink's rate over
 * the rate of playing, so that the sink's frames played in a second are a
 * rate's number of seconds of the sound.  The sink in use holds still
 * first.  Called with the lock held.
 */
static void
engine_sink_select(
	struct media_engine *engine)
{
	int caller;

	/* The caller's sink takes the sound when there is a decoder for it and the rate is one it follows. */
	caller = 0;
	if (engine->sound_usable) {
		if (engine->rate >= MEDIA_RATE_SOUND_MIN && engine->rate <= MEDIA_RATE_SOUND_MAX)
			caller = 1;
	}

	/* The sink in use holds still before the other one takes the clock. */
	engine_sink_stop(engine);

	/* The caller's sink, which the sound is made for. */
	if (caller) {
		engine->sink = engine->caller;
		engine->sink_inner = 0;
		engine->sink_writes = 1;
		engine->sound_rate = (uint32_t)((double)engine->sink.rate / engine->rate + 0.5);
		return;
	}

	/* The inner sink, which the sound is not made for. */
	engine->sink = engine->inner;
	engine->sink_inner = 1;
	engine->sink_writes = 0;
	engine->sound_rate = engine->sink.rate;
}

/*
 * Asks for a seek to a time (seconds, kept within the length when it is
 * known): the clock stands at the time until the thread carries it out.
 * Called with the lock held.
 */
static void
engine_seek_ask(
	struct media_engine *engine,
	double seconds)
{
	/* Within the stream. */
	if (engine->duration > 0.0 && seconds > engine->duration)
		seconds = engine->duration;

	/* The request; the clock stands at the time sought until the thread starts it again. */
	engine->seek_wanted = 1;
	engine->seek_to = seconds;
	engine->seek_serial++;
	engine->clock_time = seconds;
	engine_wait_note_end(engine);
	engine->waiting = 0;
	engine->wait_reason = ENGINE_WAIT_NONE;
	if (engine->state == MEDIA_ENDED)
		engine->state = MEDIA_PAUSED;
	engine_drop_pictures(engine);
	media_os_cond_broadcast(&engine->ready);
}

/*
 * A seek whose time the feed does not have yet: the engine stands still
 * and says it waits (the clock is at the time sought), with the sound held,
 * and looks again at the next kick or after the poll time.
 */
static void
engine_seek_wait(
	struct media_engine *engine)
{
	int entered;

	/* The wait begins once. */
	entered = 0;
	media_os_mutex_lock(&engine->lock);
	if (!engine->waiting) {
		engine_sink_stop(engine);
		engine->waiting = 1;
		engine->wait_reason = ENGINE_WAIT_SEEK;
		engine->clock_time = engine->seek_to;
		entered = 1;
	}
	media_os_mutex_unlock(&engine->lock);
	if (entered)
		engine_wake(engine);

	/* A kick, a new request or the poll time brings the next look. */
	(void)engine_feed_idle(engine, 0);
}

/*
 * The end of the file was reached: the video's end is queued behind its
 * last packet (it drains the decoder in turn), and the sound decoder gives
 * the sound it still holds, which is written at once, so that the sound
 * does not wait for the pictures still queued.  Returns 0 (also when a
 * seek or the end interrupted: the thread looks at it), or a negative
 * errno value.
 */
static int
engine_read_end(
	struct media_engine *engine)
{
	int status;

	/* The end of the video track follows its last packet; a seek reads the track, and its end, again. */
	if (engine->video != NULL && !engine->video_ended) {
		status = engine_enqueue(engine, NULL);
		if (status < 0)
			return status;
		engine->video_ended = 1;
	}

	/* The sound decoder gives the sound it still holds (a sound not written is passed over). */
	if (engine->sound != NULL && engine->sink_writes && !engine->sound_drained) {
		status = engine_feed(engine, engine->sound, NULL);
		if (status < 0)
			return status;

		/* An interrupted drain is retried after the pending seek or stop. */
		if (status != 0)
			return 0;
		engine->sound_drained = 1;
	}

	/* All of the file is read, and all of its sound is written. */
	media_os_mutex_lock(&engine->lock);
	engine->eof = 1;
	if (engine->sink_writes)
		engine->sound_ended = 1;
	media_os_mutex_unlock(&engine->lock);

	/* Succeeded: the rounds that follow place the pictures and end the playing. */
	return 0;
}

/*
 * After the last packet: says that the playing ended when its last
 * picture was taken and its sound heard (without sound, when the clock
 * reached the end of the last picture), and moves the clock to the inner
 * sink when the sound ended before the pictures did.  Returns 0.
 */
static int
engine_finish(
	struct media_engine *engine)
{
	double clock;
	double end;
	uint64_t heard;
	uint64_t dropped;
	unsigned remain;
	int remaining;
	int playing;
	int ended;
	int moved;
	int done;
	int settled;

	/* What the thread alone knows of the pictures that remain. */
	remain = engine->queue_count;
	if (engine->held != NULL)
		remain++;
	if (engine->kept != NULL)
		remain++;

	/* The playing is judged under the lock. */
	ended = 0;
	moved = 0;
	settled = 0;
	clock = 0.0;
	media_os_mutex_lock(&engine->lock);

	/* A seek whose picture will not come (the stream ended, nothing is left to decode) has shown all it can. */
	if (engine->seek_waits && !engine->seek_wanted && remain == 0U && engine->picture_count == 0U) {
		engine->seek_waits = 0;
		engine->seek_shown = engine->seek_done;
		settled = 1;
	}
	playing = 0;
	if (engine->state == MEDIA_PLAYING && !engine->seek_wanted)
		playing = 1;
	if (playing) {
		remaining = remain > 0U || engine->picture_count > 0U;

		/*
		 * The sound ended (every frame written was heard) while pictures
		 * remain: the clock goes on from where it is by the inner sink.
		 */
		moved = engine_sound_handoff(engine, remaining, &clock);

		/* No picture waits any more: has the sound been heard, or the clock reached the end? */
		if (!remaining) {
			done = 0;
			if (!engine->sink_inner) {
				heard = engine->sink.heard(engine->sink.context);
				if (heard >= engine->written)
					done = 1;
			} else {
				clock = engine_clock(engine);
				end = engine->duration;
				if (engine->has_video)
					end = engine->last_picture_end;

				/* The last picture may be longer than what is left of the file: the clock stops at the file's end. */
				if (engine->duration > 0.0 && end > engine->duration)
					end = engine->duration;
				if (engine->duration <= 0.0 && !engine->has_video)
					done = 1;
				else if (clock >= end - ENGINE_END_SLACK)
					done = 1;
			}
			if (done) {
				clock = engine_clock(engine);
				engine->clock_time = clock;
				engine->state = MEDIA_ENDED;
				engine_wait_note_end(engine);
				engine->waiting = 0;
				engine_sink_stop(engine);
				ended = 1;
			}
		}
	}
	media_os_mutex_unlock(&engine->lock);

	/* The sound's end told once. */
	if (moved)
		media_log("MEDIA sound ended clock_ms=%lld", (long long)(clock * 1000.0));
	if (settled)
		engine_wake(engine);

	/* The end told once. */
	if (ended) {
		dropped = 0U;
		if (engine->file != NULL)
			dropped = media_file_dropped(engine->file);
		media_log("MEDIA ended position_ms=%lld dropped=%llu", (long long)(clock * 1000.0), (unsigned long long)dropped);
		engine_wake(engine);
		return 0;
	}

	/* A little wait for a picture to be taken or the clock to move. */
	engine_idle(engine, ENGINE_WAIT_MS);

	/* Succeeded: nothing failed. */
	return 0;
}

/*
 * Gives a decoder a packet (NULL drains it) and handles everything that
 * comes out; nonzero when a seek or the end interrupted, negative for a
 * failure (a rejected packet included).
 */
static int
engine_feed(
	struct media_engine *engine,
	struct media_decoder *decoder,
	const struct media_packet *packet)
{
	int status;
	int tries;

	/* Sent; a full decoder gives its pictures or sound first, then takes the packet. */
	status = 0;
	for (tries = 0; tries < 2; tries++) {
		status = media_decoder_send(decoder, packet);
		if (status != EAGAIN)
			break;
		status = engine_drain(engine, decoder);
		if (status != 0)
			return status;
	}

	/* Preserve a failed send as a negative runtime error for the reading thread. */
	if (status != 0)
		return -status;

	/* What comes out of it. */
	status = engine_drain(engine, decoder);
	return status;
}

/*
 * Handles every picture or sound a decoder has ready.  Returns 0,
 * ENGINE_FULL when the ring of pictures is full (a picture held back), 1
 * when a seek or the end interrupted, or a negative errno value.
 */
static int
engine_drain(
	struct media_engine *engine,
	struct media_decoder *decoder)
{
	struct media_frame *picture;
	int64_t time_us;
	int received;
	int status;

	/* Each one. */
	for (;;) {
		received = media_decoder_receive(decoder, &time_us);
		if (received < 0)
			return received;
		if (received == 0)
			return 0;

		/* A picture is placed at its time; a sound is written. */
		if (decoder == engine->video) {
			picture = media_decoder_picture(decoder);
			if (picture == NULL)
				return -ENOMEM;
			status = engine_picture(engine, picture, (double)time_us / 1000000.0);
		} else {
			status = engine_sound(engine, time_us);
		}

		/* A full ring, a seek or the end stops the drain. */
		if (status != 0)
			return status;
	}
}

/*
 * Takes a picture the decoder gave: after a seek, a picture that ends by
 * the time sought is kept (the latest one only) and one the time sought is
 * in goes into the ring; the one kept goes in first when a picture after
 * the time comes, or when the track ends (a seek to the end, or into the
 * last picture).  The others are counted, the deblocking filter follows
 * whether they came in time, one that came late is dropped unseen (but for
 * one now and then, engine_late_due), and the rest are held and placed in
 * the ring.  Returns 0, ENGINE_FULL when the
 * picture is held back, or 1 when a seek or the end came.
 */
static int
engine_picture(
	struct media_engine *engine,
	struct media_frame *picture,
	double time)
{
	double length;
	int status;

	/* What the decoder gives of the pictures the GPU holds is noted for the caller's status. */
	engine_gpu_note(engine, picture);

	/* One that starts where the edit list ended the video, or later, is no part of what is shown. */
	if (engine->video_end_us > 0 && time >= (double)engine->video_end_us / 1000000.0) {
		media_frame_free(&picture);
		return 0;
	}

	/* After a seek: what ends by the time sought is kept, what holds it goes in, what follows it is the end of the search. */
	if (engine->seek_keeping) {
		length = (double)engine_frame_us(engine) / 1000000.0;
		if (time + length <= engine->skip_before) {
			media_frame_free(&engine->kept);
			engine->kept = picture;
			engine->kept_time = time;
			engine->kept_late = 0;
			return 0;
		}
		if (time <= engine->skip_before) {
			media_frame_free(&engine->kept);
			return engine_picture_put(engine, picture, time, 1);
		}
		engine->seek_keeping = 0;
		status = engine_kept_put(engine);
		if (status != 0) {
			if (status == ENGINE_FULL) {
				media_os_mutex_lock(&engine->lock);
				engine->dropped++;
				media_os_mutex_unlock(&engine->lock);
			}
			media_frame_free(&picture);
			return status;
		}
	}

	/* A picture before the time sought is passed over (the first picture of an opened file may come before zero). */
	if (time < engine->skip_before) {
		media_frame_free(&picture);
		return 0;
	}
	return engine_picture_put(engine, picture, time, 0);
}

/*
 * The picture kept goes into the ring: the one a seek kept (it is the one
 * the time sought is in), or at the end of the track the latest one that
 * came late.  Returns 0, ENGINE_FULL or 1 as engine_picture does.
 */
static int
engine_kept_put(
	struct media_engine *engine)
{
	struct media_frame *picture;

	/* None was kept. */
	if (engine->kept == NULL)
		return 0;

	/* It is taken out first, so that it is put in once. */
	picture = engine->kept;
	engine->kept = NULL;

	/* One that came late was counted and judged when it came. */
	if (engine->kept_late) {
		engine->kept_late = 0;
		return engine_hold(engine, picture, engine->kept_time);
	}

	/* One a seek kept. */
	return engine_picture_put(engine, picture, engine->kept_time, 1);
}

/*
 * Counts a picture and puts it into the ring: where it ends and how long
 * it lasts, whether it came in time (a picture of the time sought, or
 * before it, is not late by the clock, which stands at the time sought),
 * and the held picture with its size.  Returns what engine_picture returns.
 */
static int
engine_picture_put(
	struct media_engine *engine,
	struct media_frame *picture,
	double time,
	int sought)
{
	double length;
	double ahead;
	double peak;
	double clock;
	unsigned index;
	unsigned quiet_ms;
	int playing;
	int status;

	/* Where this picture ends, and how long it lasts. */
	length = (double)engine_frame_us(engine) / 1000000.0;
	if (time + length > engine->last_picture_end)
		engine->last_picture_end = time + length;

	/* Updates the skip-ahead window from the decoder's reorder depth (clamped, NaN falling to the upper bound). */
	if (engine->sent_time >= 0.0 && !sought) {
		ahead = engine->sent_time - time + ENGINE_SKIP_MARGIN;
		if (ahead < 0.0)
			ahead = 0.0;
		if (!(ahead <= ENGINE_LATE_MAX))
			ahead = ENGINE_LATE_MAX;

		/* Records this sample and holds the largest over the last ENGINE_SKIP_HOLD pictures. */
		engine->skip_recent[engine->skip_slot] = ahead;
		engine->skip_slot = (engine->skip_slot + 1U) % ENGINE_SKIP_HOLD;
		if (engine->skip_count < ENGINE_SKIP_HOLD)
			engine->skip_count++;

		/* Picks the largest reorder depth seen in the window. */
		peak = engine->skip_recent[0];
		for (index = 1U; index < engine->skip_count; index++) {
			if (engine->skip_recent[index] > peak)
				peak = engine->skip_recent[index];
		}
		engine->skip_ahead = peak;
	}

	/* The picture is counted, and the clock it is judged against is read. */
	media_os_mutex_lock(&engine->lock);
	engine->decoded++;
	engine->av_ahead_ms = (unsigned)(engine->skip_ahead * 1000.0 + 0.5);

	/* The file is longer than it says when a picture starts at its end or later: the clock goes on to where the picture ends. */
	if (engine->duration > 0.0 && time >= engine->duration)
		engine->duration = time + length;

	/* What the clock says. */
	playing = 0;
	if (engine->state == MEDIA_PLAYING && !engine->seek_wanted && !sought)
		playing = 1;
	clock = engine_clock(engine);
	media_os_mutex_unlock(&engine->lock);

	/* The filter follows whether the picture came in time. */
	engine->came_late = playing && time < clock + ENGINE_LATE_NEAR;
	engine_deblock_follow(engine, clock, playing);

	/* A late one the CPU decoded is shown whenever none waits, unless it is too late. */
	quiet_ms = ENGINE_LATE_SHOW_MS;
	if (!engine->unseen_told && time >= clock - ENGINE_LATE_MAX)
		quiet_ms = 0U;

	/* A picture whose time passed by more than its length is not shown, unless no other was to be seen for a while or it is the last. */
	if (playing && time < clock - length && !engine_late_due(engine, quiet_ms)) {
		engine_late_keep(engine, picture, time);
		return 0;
	}

	/* One to show: a late one before it is not the last. */
	engine_late_drop(engine);
	status = engine_hold(engine, picture, time);
	return status;
}

/*
 * Takes a picture to show: the thread holds it, with its size, until it is
 * in the ring.  Returns what engine_place returns.
 */
static int
engine_hold(
	struct media_engine *engine,
	struct media_frame *picture,
	double time)
{
	int status;

	/* The thread's until the ring has it. */
	engine->held = picture;
	engine->held_time = time;
	media_frame_size(picture, &engine->held_width, &engine->held_height);

	/* Into the ring, when it has room. */
	status = engine_place(engine);
	return status;
}

/*
 * Sets a picture that came too late aside, in place of the one before it:
 * the end of the track shows it when no picture comes after it.
 */
static void
engine_late_keep(
	struct media_engine *engine,
	struct media_frame *picture,
	double time)
{
	/* The one before it is not the last. */
	engine_late_drop(engine);

	/* Kept until another comes or the track ends. */
	engine->kept = picture;
	engine->kept_time = time;
	engine->kept_late = 1;
}

/* Drops the picture that came late and was set aside, if any, and counts it. */
static void
engine_late_drop(
	struct media_engine *engine)
{
	/* None, or one a seek kept. */
	if (engine->kept == NULL || !engine->kept_late)
		return;

	/* Unseen. */
	media_frame_free(&engine->kept);
	engine->kept_late = 0;
	media_os_mutex_lock(&engine->lock);
	engine->dropped++;
	media_os_mutex_unlock(&engine->lock);
}

/*
 * Tells whether the end of the track is the next thing in the queue, alone
 * or behind one packet: the last pictures are then to be seen however late
 * they come.  Returns 1 or 0.
 */
static int
engine_end_near(
	const struct media_engine *engine)
{
	unsigned last;

	/* Nothing, or more than one packet, before the end. */
	if (engine->queue_count == 0U || engine->queue_count > 2U)
		return 0;

	/* The last one queued. */
	last = (engine->queue_first + engine->queue_count - 1U) % ENGINE_PACKETS;
	return engine->queue[last].end;
}

/*
 * Tells whether a picture that came late is to be shown all the same: none
 * waits in the ring, and none went into it for quiet_ms
 * (ENGINE_LATE_SHOW_MS to show it, ENGINE_LATE_COPY_MS to have its pixels
 * ready).  A decoder slower than the sound would otherwise show nothing for
 * as long as it stays behind.  Returns 1 or 0.
 */
static int
engine_late_due(
	struct media_engine *engine,
	unsigned quiet_ms)
{
	unsigned waiting;

	/* A picture still waits to be taken: it is the one to be seen. */
	media_os_mutex_lock(&engine->lock);
	waiting = engine->picture_count;
	media_os_mutex_unlock(&engine->lock);
	if (waiting > 0U)
		return 0;

	/* The last one is recent enough. */
	if (engine_now_us() - engine->placed_us < (uint64_t)quiet_ms * 1000U)
		return 0;

	/* It is due. */
	return 1;
}

/*
 * Tells the video decoder the time before which its pictures are not
 * looked at: those engine_picture_put would drop as late (none while a
 * seek looks for its picture, the engine does not play, a late picture is
 * soon due to be shown, or the track is about to end).  The pictures it left uncopied since the last time
 * are counted as decoded and dropped.
 */
static void
engine_unseen_tell(
	struct media_engine *engine)
{
	double length;
	double clock;
	int64_t before_us;
	unsigned passed;
	int due;
	int ending;
	int status;

	/* The pictures that would be dropped as late, but for those that come out about when one is due. */
	before_us = INT64_MIN;
	due = engine_late_due(engine, ENGINE_LATE_COPY_MS);
	ending = engine_end_near(engine);
	if (!due && !ending && !engine->seek_keeping) {
		length = (double)engine_frame_us(engine) / 1000000.0;
		media_os_mutex_lock(&engine->lock);
		if (engine->state == MEDIA_PLAYING && !engine->seek_wanted) {
			clock = engine_clock(engine);
			before_us = (int64_t)((clock - length) * 1000000.0);
		}
		media_os_mutex_unlock(&engine->lock);
	}

	/* A decoder that does not tell them apart gives every picture. */
	status = media_decoder_unseen(engine->video, before_us, &passed);
	engine->unseen_told = status == 0;
	if (status != 0 || passed == 0U)
		return;

	/* Those it left uncopied. */
	media_os_mutex_lock(&engine->lock);
	engine->decoded += passed;
	engine->dropped += passed;
	media_os_mutex_unlock(&engine->lock);
}

/*
 * Puts the picture held back into the ring when it has room.  Returns 0
 * (put in, or none held), ENGINE_FULL when the ring is still full, or 1
 * when a seek or the end came (the held picture then goes with the seek or
 * the thread).
 */
static int
engine_place(
	struct media_engine *engine)
{
	unsigned slot;
	unsigned limit;

	/* Nothing held back. */
	if (engine->held == NULL)
		return 0;

	/* A seek or the end came: the seek or the thread frees the picture held back. */
	media_os_mutex_lock(&engine->lock);
	if (engine->quit || engine->seek_wanted) {
		media_os_mutex_unlock(&engine->lock);
		return 1;
	}

	/* The ring is still full: the picture stays held back. */
	limit = engine_ring_limit(engine);
	if (engine->picture_count >= limit) {
		media_os_mutex_unlock(&engine->lock);
		return ENGINE_FULL;
	}

	/* The next slot takes it. */
	slot = (engine->picture_first + engine->picture_count) % ENGINE_PICTURES;
	engine->pictures[slot] = engine->held;
	engine->picture_times[slot] = engine->held_time;
	engine->picture_widths[slot] = engine->held_width;
	engine->picture_heights[slot] = engine->held_height;
	engine->picture_count++;
	engine->placed++;
	media_os_mutex_unlock(&engine->lock);

	/* Succeeded: the ring owns the picture now, and the caller hears of it. */
	engine->held = NULL;
	engine->placed_us = engine_now_us();
	engine_wake(engine);
	return 0;
}

/*
 * Decodes the video packets read ahead, in the file's order, as far as the
 * ring of pictures has room: the picture held back first, then what the
 * decoder has ready, then the next packet.  Returns 0 when the queue is
 * empty or the ring is full (a picture held back), 1 when a seek or the
 * end came, or a negative errno value for a decoding failure.
 */
static int
engine_video_pump(
	struct media_engine *engine)
{
	int blocked;
	int status;

	/* The pumping, and whether it stopped for want of a slot to decode the next packet into. */
	blocked = 0;
	status = engine_video_pump_run(engine, &blocked);

	/* A wait is counted when it begins; the thread looks again after a short wait (engine_wait_room). */
	if (blocked && !engine->room_wait) {
		media_os_mutex_lock(&engine->lock);
		engine->gpu_waits++;
		media_os_mutex_unlock(&engine->lock);
	}
	engine->room_wait = blocked;
	return status;
}

/*
 * The pumping of engine_video_pump; *blocked is set when the next packet is
 * held back because the decoder has no slot to decode its picture into.
 */
static int
engine_video_pump_run(
	struct media_engine *engine,
	int *blocked)
{
	struct engine_queued *head;
	const struct media_packet *packet;
	double sent;
	int tries;
	int status;
	int room;
	int skip;

	/* Without pictures there is nothing to decode. */
	if (engine->video == NULL)
		return 0;

	/* Until the queue is empty or the ring is full. */
	tries = 0;
	for (;;) {
		/* The picture held back goes first, so the pictures keep their order. */
		status = engine_place(engine);
		if (status == ENGINE_FULL)
			return 0;
		if (status != 0)
			return status;

		/* The decoder is told which of its pictures are too old to be seen. */
		engine_unseen_tell(engine);

		/* What the decoder has ready, until the ring is full again. */
		status = engine_drain(engine, engine->video);
		if (status == ENGINE_FULL)
			return 0;
		if (status != 0)
			return status;

		/* The packet sent last is done with once the output it gave is taken. */
		head = &engine->queue[engine->queue_first];
		if (engine->queue_count > 0U && head->sent) {
			/* The end of the track: the picture kept goes into the ring (the time sought is in the last picture or at the end, or the last picture came late). */
			if (head->end) {
				status = engine_kept_put(engine);
				if (status == ENGINE_FULL)
					return 0;
				if (status != 0)
					return status;
			}
			if (head->reopen)
				engine->reopen_ready = 1;
			engine_dequeue(engine);
		}

		/* Nothing more is read ahead, or the decoder was drained to be opened again: what follows waits for it. */
		if (engine->queue_count == 0U || engine->reopen_ready)
			return 0;

		/* The next packet, or NULL at the end of the track, which drains the decoder. */
		head = &engine->queue[engine->queue_first];
		packet = &head->packet;
		if (head->end)
			packet = NULL;

		/*
		 * A packet is sent only when the decoder has a slot to decode its picture into; the pictures the caller
		 * frees make room, which the thread waits for (a short wait, or a picture taken, ends it).
		 */
		if (packet != NULL) {
			room = media_decoder_room(engine->video);
			if (!room) {
				*blocked = 1;
				return 0;
			}
		}

		/* A picture that is late already and that no other is made from is not decoded: the decoder catches up. */
		skip = 0;
		if (packet != NULL)
			skip = engine_late_skip(engine, packet);
		if (skip) {
			engine_dequeue(engine);
			tries = 0;
			continue;
		}

		/* The packet goes to the decoder. */
		status = media_decoder_send(engine->video, packet);

		/* A full decoder gives its pictures first, then takes the packet, once. */
		if (status == EAGAIN) {
			tries++;
			if (tries >= 2) {
				/* A decoder that holds pictures on the GPU may be full of them: it takes the packet when one is freed. */
				if (engine_gpu_is_active(engine)) {
					*blocked = 1;
					return 0;
				}
				return -EAGAIN;
			}
			continue;
		}

		/* A rejected packet must not disappear silently or be followed by uninitialized output. */
		if (status != 0)
			return -status;

		/* Tracks the latest packet time sent to this decoder to measure its reorder depth. */
		if (packet != NULL) {
			sent = (double)packet->pts_us / 1000000.0;
			if (sent >= 0.0 && sent > engine->sent_time)
				engine->sent_time = sent;
		}

		/* Taken: its output is drained at the next turn of the loop. */
		tries = 0;
		head->sent = 1;
	}
}

/*
 * Reports how many bytes the length before each NAL unit of an H.264
 * track's packets takes (the avcC record's), or 0 for another codec and
 * for a byte stream, whose packets are not looked into.
 */
static unsigned
engine_nal_length(
	const struct media_track *track)
{
	unsigned length;

	/* Only H.264 with an avcC record. */
	if (track->codec != MEDIA_CODEC_H264)
		return 0U;
	if (track->private_data == NULL || track->private_size < 7U)
		return 0U;

	/* An avcC record is version 1 and tells the length's bytes less one. */
	if (track->private_data[0] != 1U)
		return 0U;
	length = (track->private_data[4] & 3U) + 1U;

	/* Succeeded: the bytes of each length. */
	return length;
}

/* Resets the reorder-depth window used by engine_late_skip to its initial upper bound. */
static void
engine_skip_reset(
	struct media_engine *engine)
{
	/* Clears the sent-time watermark and recent reorder samples so skipping starts from ENGINE_LATE_MAX. */
	engine->sent_time = -1.0;
	engine->skip_ahead = ENGINE_LATE_MAX;
	engine->skip_slot = 0U;
	engine->skip_count = 0U;

	/* Publishes the reset skip-ahead window for the MEDIA AV diagnostic line. */
	media_os_mutex_lock(&engine->lock);
	engine->av_ahead_ms = (unsigned)(ENGINE_LATE_MAX * 1000.0 + 0.5);
	media_os_mutex_unlock(&engine->lock);
}

/*
 * Tells whether a packet is passed over and not decoded: its picture would
 * come late (the latest one decoded did: a picture comes out some pictures
 * after its packet is sent, so the packet's own time would tell too late),
 * no seek looks for its picture, and nothing is predicted from it.  It is
 * counted as a picture decoded late is.  Returns 1 or 0.
 */
static int
engine_late_skip(
	struct media_engine *engine,
	const struct media_packet *packet)
{
	double time;
	double length;
	double clock;
	int disposable;
	int ending;
	int late;

	/* Only pictures that can be told apart, while they come late, and none while a seek looks for its picture. */
	if (!engine->came_late ||
	    engine->nal_length == 0U ||
	    engine->seek_keeping)
		return 0;

	/* Not the last one of the track, whose picture may be the last seen. */
	ending = engine_end_near(engine);
	if (ending)
		return 0;

	/* Not one far ahead of the clock: with every picture passed over none would tell that the decoder caught up. */
	time = (double)packet->pts_us / 1000000.0;
	length = (double)engine_frame_us(engine) / 1000000.0;
	late = 0;
	media_os_mutex_lock(&engine->lock);
	if (engine->state == MEDIA_PLAYING && !engine->seek_wanted) {
		clock = engine_clock(engine);
		if (time < clock + engine->skip_ahead)
			late = 1;
	}
	media_os_mutex_unlock(&engine->lock);
	if (!late)
		return 0;

	/* One nothing is predicted from. */
	disposable = engine_disposable(packet, engine->nal_length);
	if (!disposable)
		return 0;

	/* Passed over: the stream's pictures end no earlier than after it. */
	if (time + length > engine->last_picture_end)
		engine->last_picture_end = time + length;

	/* It is counted as decoded, dropped, and skipped. */
	media_os_mutex_lock(&engine->lock);
	engine->decoded++;
	engine->dropped++;
	engine->skipped++;
	media_os_mutex_unlock(&engine->lock);

	/* Succeeded: the packet is not decoded. */
	return 1;
}

/*
 * Tells whether an H.264 packet, its NAL units each after a length of
 * nal_length bytes (1 to 4), is a picture that no other picture is
 * predicted from: every slice's nal_ref_idc is 0 (7.4.1), and beside them
 * only units that say nothing of other pictures (SEI, an access unit's
 * delimiter, filler).  Returns 1 or 0 (also for a packet that is broken).
 */
static int
engine_disposable(
	const struct media_packet *packet,
	unsigned nal_length)
{
	const unsigned char *data;
	size_t left;
	size_t size;
	unsigned index;
	unsigned kind;
	int slices;

	/* Each unit, after its length. */
	data = packet->data;
	left = packet->size;
	slices = 0;
	while (left > 0U) {
		/* The length, and a unit of at least its header. */
		if (left <= nal_length)
			return 0;
		size = 0U;
		for (index = 0U; index < nal_length; index++)
			size = (size << 8) | data[index];
		data += nal_length;
		left -= nal_length;
		if (size == 0U || size > left)
			return 0;

		/* A slice that others may be predicted from, or a unit of another kind, keeps the packet. */
		kind = data[0] & 0x1fU;
		if (kind == 1U) {
			if ((data[0] & 0x60U) != 0U)
				return 0;
			slices = 1;
		} else if (kind != 6U && kind != 9U && kind != 12U) {
			return 0;
		}

		/* The next unit's length follows. */
		data += size;
		left -= size;
	}

	/* A packet without a slice is not a picture to pass over. */
	return slices;
}

/* Tells whether the video decoder was opened for pictures the GPU holds. */
static int
engine_gpu_is_active(
	struct media_engine *engine)
{
	int active;

	/* The state is shared with the caller's status and set_gpu. */
	media_os_mutex_lock(&engine->lock);
	active = engine->gpu_active;
	media_os_mutex_unlock(&engine->lock);
	return active;
}

/*
 * Adds a copy of a video packet to the queue read ahead, or the end of the
 * track when packet is NULL.  The caller makes sure that there is a free
 * slot (engine_queue_full).  Returns 0 or -ENOMEM.
 */
static int
engine_enqueue(
	struct media_engine *engine,
	const struct media_packet *packet)
{
	struct engine_queued *entry;
	unsigned slot;

	/* The next free slot, emptied. */
	slot = (engine->queue_first + engine->queue_count) % ENGINE_PACKETS;
	entry = &engine->queue[slot];
	memset(entry, 0, sizeof(*entry));

	/* The end of the track has no bytes. */
	if (packet == NULL) {
		entry->end = 1;
		engine->queue_count++;
		return 0;
	}

	/* The bytes, which the container keeps only until its next read. */
	entry->bytes = malloc(packet->size + 1U);
	if (entry->bytes == NULL)
		return -ENOMEM;
	if (packet->size > 0U)
		memcpy(entry->bytes, packet->data, packet->size);

	/* The packet points at the queue's copy. */
	entry->packet = *packet;
	entry->packet.data = entry->bytes;
	engine->queue_bytes += packet->size;
	engine->queue_count++;

	/* Succeeded: the packet waits for the decoder. */
	return 0;
}

/*
 * Adds a video packet to the queue read ahead.  A key frame that comes
 * while the decoder is not of the kind of pictures the engine is asked for
 * (the GPU's or the CPU's, media_engine_set_gpu) is put behind the end of
 * the track, which drains the decoder and marks it to be opened again, so
 * the key frame is the first picture the new decoder is given.  Returns 0
 * or -ENOMEM.
 */
static int
engine_enqueue_video(
	struct media_engine *engine,
	const struct media_packet *packet)
{
	int due;
	int status;

	/* The decoder is changed at a key frame only. */
	due = 0;
	if (packet->keyframe && engine->video != NULL && !engine->switching)
		due = engine_gpu_due(engine);
	if (due) {
		/* The end of the track, marked, then the key frame. */
		status = engine_enqueue(engine, NULL);
		if (status < 0)
			return status;
		engine->queue[(engine->queue_first + engine->queue_count - 1U) % ENGINE_PACKETS].reopen = 1;
		media_log("MEDIA gpu change at a key frame");
	}

	/* The packet. */
	status = engine_enqueue(engine, packet);
	return status;
}

/* Tells whether the engine is asked for another kind of pictures than its video decoder was opened for. */
static int
engine_gpu_due(
	struct media_engine *engine)
{
	int due;

	/* What it was asked for last and what the decoder was opened for. */
	media_os_mutex_lock(&engine->lock);
	due = engine->gpu_managed && engine->gpu_wanted != engine->gpu_active;
	media_os_mutex_unlock(&engine->lock);
	return due;
}

/*
 * Opens the video decoder again once it was drained for the other kind of
 * pictures (the end of the track marked to reopen was done and its pictures
 * are placed): the decoder of the same track is opened for what the engine
 * is asked for now, and the packets queued behind the mark are its.
 * Returns 0, 1 when the engine failed (published here), or a negative
 * errno value.
 */
static int
engine_reopen(
	struct media_engine *engine)
{
	struct media_track track;
	const struct media_track *found;
	uint64_t actual;
	int status;

	/* Only a decoder that gave everything. */
	if (!engine->reopen_ready || engine->held != NULL)
		return 0;

	/* The track the decoder was opened for. */
	if (engine->feed_mode) {
		status = engine->feed.track(engine->feed.context, MEDIA_TRACK_VIDEO, engine->video_generation, &actual, &track);
		if (status != 0)
			return -status;
	} else {
		found = media_file_track(engine->file, engine->video_track);
		if (found == NULL)
			return -EINVAL;
		track = *found;
	}

	/* The old decoder goes; a new one is opened for what is asked for. */
	media_decoder_close(engine->video);
	engine->video = NULL;
	engine->reopen_ready = 0;
	status = engine_open_track(engine, &track, &engine->video);
	if (status != 0) {
		status = engine_fail_decoder(engine, status);
		return status;
	}

	/* The pictures come by the filter the old decoder's came by. */
	if (engine->deblock != MEDIA_DEBLOCK_EXACT && !engine->deblock_fixed) {
		status = media_decoder_deblock(engine->video, engine->deblock);
		if (status != 0)
			engine->deblock_fixed = 1;
	}

	/* Succeeded: the packets behind the mark are decoded by the new decoder. */
	return 0;
}

/*
 * Notes for the caller's status what the decoder gives of the pictures the
 * GPU holds, from a picture it gave: whether it is one the GPU holds (else,
 * for a decoder opened for them, they are read back) and how many the
 * decoder was made to have held.
 */
static void
engine_gpu_note(
	struct media_engine *engine,
	const struct media_frame *picture)
{
	struct media_gpu_picture described;
	unsigned hold;
	int active;
	int gpu;
	int readback;

	/* Only for a decoder opened for them. */
	active = engine_gpu_is_active(engine);
	if (!active || engine->video == NULL)
		return;

	/* A picture the GPU holds describes its image; one in the CPU's memory does not. */
	readback = media_frame_gpu(picture, &described) != 0;
	media_decoder_gpu_status(engine->video, &hold, &gpu);
	media_os_mutex_lock(&engine->lock);
	engine->gpu_hold = hold;
	engine->gpu_readback = readback;
	media_os_mutex_unlock(&engine->lock);
}

/* Removes the oldest packet read ahead and frees its bytes. */
static void
engine_dequeue(
	struct media_engine *engine)
{
	struct engine_queued *entry;

	/* The oldest. */
	entry = &engine->queue[engine->queue_first];
	engine->queue_bytes -= entry->packet.size;
	free(entry->bytes);
	memset(entry, 0, sizeof(*entry));

	/* The next one becomes the oldest. */
	engine->queue_first = (engine->queue_first + 1U) % ENGINE_PACKETS;
	engine->queue_count--;
}

/* Drops the video read ahead and the picture held back (after a seek, or when the thread goes). */
static void
engine_video_reset(
	struct media_engine *engine)
{
	/* Every packet read ahead. */
	while (engine->queue_count > 0U)
		engine_dequeue(engine);
	engine->queue_first = 0U;
	engine->queue_bytes = 0U;

	/* The picture held back, the frame kept aside for another decoder, and the end of the track, which is read again. */
	media_frame_free(&engine->held);
	engine_late_drop(engine);
	media_frame_free(&engine->kept);
	engine->seek_keeping = 0;
	engine_stash_free(engine);
	engine->switching = 0;
	engine->reopen_ready = 0;
	engine->room_wait = 0;
	engine->video_ended = 0;
}

/* Tells whether the queue of video packets read ahead has no room for another packet. */
static int
engine_queue_full(
	const struct media_engine *engine)
{
	/* By count (one place is kept for the end of the track a change of the pictures' kind puts before a key frame), then by bytes. */
	if (engine->queue_count + 1U >= ENGINE_PACKETS)
		return 1;
	if (engine->queue_bytes >= ENGINE_PACKET_BYTES)
		return 1;

	/* Room for one more. */
	return 0;
}

/* Waits a little for room in the ring of pictures, unless it has room or a seek or the end is asked for. */
static void
engine_wait_room(
	struct media_engine *engine)
{
	unsigned limit;

	/* Woken by a picture taken or a request, or after the wait; a decoder with no slot to decode into is looked at again after it. */
	media_os_mutex_lock(&engine->lock);
	limit = engine_ring_limit(engine);
	if ((engine->picture_count >= limit || engine->room_wait) && !engine->quit && !engine->seek_wanted)
		media_os_cond_wait_for(&engine->ready, &engine->lock, ENGINE_WAIT_MS);
	media_os_mutex_unlock(&engine->lock);
}

/*
 * Tells how many pictures the ring takes now (the lock held): the fewest,
 * and one more for each picture the decoder keeps on the GPU for the engine
 * beyond MEDIA_GPU_HOLD.  A decoder short of memory or of images keeps no
 * more than that, nor does one whose pictures are in the CPU's memory.
 */
static unsigned
engine_ring_limit(
	const struct media_engine *engine)
{
	/* No more kept than usual. */
	if (engine->gpu_hold <= MEDIA_GPU_HOLD)
		return ENGINE_PICTURES_FEWEST;

	/* As many more as the decoder keeps (it was asked for no more than the ring has). */
	return ENGINE_PICTURES_FEWEST + engine->gpu_hold - MEDIA_GPU_HOLD;
}

/* Waits a number of milliseconds at most, unless a seek or the end is asked for (a picture taken wakes it too). */
static void
engine_idle(
	struct media_engine *engine,
	unsigned milliseconds)
{
	/* Woken by a request, a picture taken, or after the wait. */
	media_os_mutex_lock(&engine->lock);
	if (!engine->quit && !engine->seek_wanted)
		media_os_cond_wait_for(&engine->ready, &engine->lock, milliseconds);
	media_os_mutex_unlock(&engine->lock);
}

/*
 * Waits for the end of the thread of a file that did not open, which wakes it
 * at once.  A seek asked of such an engine is never carried out, so it is not
 * looked at (looking would keep the thread running).
 */
static void
engine_idle_unopened(
	struct media_engine *engine)
{
	/* Woken by the end of the thread, or after the wait. */
	media_os_mutex_lock(&engine->lock);
	if (!engine->quit)
		media_os_cond_wait_for(&engine->ready, &engine->lock, ENGINE_WAIT_MS * 5);
	media_os_mutex_unlock(&engine->lock);
}

/*
 * Follows how the decoding keeps up, from a picture decoded while the
 * clock stood at clock (late or not: came_late), and makes the deblocking
 * filter cheaper or exact again by the rule above.  Nothing is judged
 * while the engine stands still.
 */
static void
engine_deblock_follow(
	struct media_engine *engine,
	double clock,
	int playing)
{
	double passed;

	/* A decoder without the choice is left alone. */
	if (engine->deblock_fixed)
		return;

	/* Standing still, no picture is late. */
	if (!playing)
		return;

	/* The time since the last picture judged, as much of it as one may count for. */
	passed = clock - engine->judged_at;
	if (passed < 0.0)
		passed = 0.0;
	if (passed > ENGINE_LATE_STEP)
		passed = ENGINE_LATE_STEP;
	engine->judged_at = clock;

	/* In time: half of it is taken off the time late, and the calm time runs. */
	if (!engine->came_late) {
		engine->late_time -= passed / 2.0;
		if (engine->late_time < 0.0)
			engine->late_time = 0.0;
		if (engine->calm_since < 0.0)
			engine->calm_since = clock;

		/* The exact filter has no step back. */
		if (engine->deblock == MEDIA_DEBLOCK_EXACT)
			return;

		/* Once the calm time has passed, one step back, and the calm time starts again. */
		if (clock - engine->calm_since >= engine->calm_needed) {
			engine_deblock_choose(engine, engine->deblock - 1U, clock);
			engine->stepped_back = clock;
			engine->calm_since = clock;
		}

		/* In time: nothing more to judge. */
		return;
	}

	/* Late: the time late grows. */
	engine->calm_since = -1.0;
	engine->late_time += passed;

	/* Not late for long enough yet. */
	if (engine->late_time < ENGINE_LATE_SECONDS)
		return;

	/* One step cheaper, up to fast (leaving reference pictures exact). */
	if (engine->deblock < MEDIA_DEBLOCK_FAST) {
		/* Falling late soon after a step back makes the next step back wait longer. */
		if (engine->stepped_back >= 0.0) {
			if (clock - engine->stepped_back < ENGINE_RELAPSE_SECONDS) {
				engine->calm_needed *= 2.0;
				if (engine->calm_needed > ENGINE_CALM_MAX_SECONDS)
					engine->calm_needed = ENGINE_CALM_MAX_SECONDS;
			}
		}

		/* Moves the filter one step cheaper and clears the earlier step back. */
		engine->stepped_back = -1.0;
		engine_deblock_choose(engine, engine->deblock + 1U, clock);
	}

	/* The late time starts again. */
	engine->late_time = 0.0;
}

/*
 * Gives the video decoder a deblocking filter (MEDIA_DEBLOCK_*); a decoder
 * that has no choice is left alone from then on.
 */
static void
engine_deblock_choose(
	struct media_engine *engine,
	unsigned deblock,
	double clock)
{
	int status;

	/* The decoder's answer. */
	status = media_decoder_deblock(engine->video, deblock);
	if (status != 0) {
		engine->deblock_fixed = 1;
		media_log("MEDIA deblock fixed error=%d", status);
		return;
	}

	/* Succeeded: the filter is the one chosen from the next picture on. */
	media_log("MEDIA deblock mode=%u time_ms=%lld", deblock, (long long)(clock * 1000.0));
	engine->deblock = deblock;

	/* Publishes the active filter mode for the MEDIA AV diagnostic line. */
	media_os_mutex_lock(&engine->lock);
	engine->av_deblock = deblock;
	media_os_mutex_unlock(&engine->lock);
}

/* Reports how long a picture lasts (microseconds): its decoder's frame, or 25 pictures a second. */
static int64_t
engine_frame_us(
	const struct media_engine *engine)
{
	int64_t length;

	/* The decoder's, when it says. */
	length = media_decoder_frame_us(engine->video);
	if (length <= 0)
		length = ENGINE_PICTURE_US;

	/* Reports the length. */
	return length;
}

/*
 * Converts the sound the decoder has ready (the piece that starts at
 * time_us) and writes it to the sink in step with its time: a gap of more
 * than a frame before it is filled with silence, an overlap of more than a
 * frame is dropped, and the first piece after a flush anchors the clock.
 * Returns 0, 1 when a seek or the end came, or a negative errno value.
 */
static int
engine_sound(
	struct media_engine *engine,
	int64_t time_us)
{
	const int16_t *frames;
	int64_t first_us;
	int64_t expected;
	int64_t difference;
	int64_t numerator;
	size_t converted;
	size_t skip;
	size_t gap;
	size_t chunk;
	int status;

	/* Sound before the time sought is passed over, when the decoder could not trim it exactly. */
	if ((double)time_us / 1000000.0 < engine->skip_before && !engine->sound_trimmed)
		return 0;

	/* Converted to the sink's rate. */
	converted = media_decoder_sound(engine->sound, engine->samples, ENGINE_SOUND_FRAMES, engine->sound_rate);
	if (converted == 0U)
		return 0;

	/*
	 * The piece's first frame is at its time, but not before the time the
	 * decoder trims to (a piece that straddles it gives only what is after
	 * it).
	 */
	first_us = time_us;
	if (first_us < engine->sound_before_us)
		first_us = engine->sound_before_us;
	frames = engine->samples;

	/* The first piece after a flush anchors the clock at its time, with nothing heard. */
	if (!engine->sound_anchored) {
		engine->sound_anchored = 1;
		engine->sound_anchor_us = first_us;
		media_os_mutex_lock(&engine->lock);
		if (!engine->seek_wanted) {
			engine->clock_time = (double)first_us / 1000000.0;
			engine->clock_frames = 0U;
		}
		media_os_mutex_unlock(&engine->lock);
	}

	/* Where the piece belongs in the frames written since then: its time, in frames of the sink. */
	numerator = (first_us - engine->sound_anchor_us) * (int64_t)engine->sound_rate;
	if (numerator >= 0)
		expected = (numerator + 500000) / 1000000;
	else
		expected = -((-numerator + 500000) / 1000000);
	difference = expected + engine->sound_inserted - (int64_t)engine->written;

	/* A gap: the frames the sound lacks are written as silence. */
	if (difference > 1) {
		media_log("MEDIA sound gap frames=%lld", (long long)difference);
		gap = (size_t)difference;
		while (gap > 0U) {
			chunk = gap;
			if (chunk > ENGINE_SOUND_FRAMES)
				chunk = ENGINE_SOUND_FRAMES;
			status = engine_sound_put(engine, engine_silence, chunk);
			if (status != 0)
				return status;
			gap -= chunk;
		}
	}

	/* An overlap: the frames the sound repeats are dropped from the piece's start. */
	if (difference < -1) {
		media_log("MEDIA sound gap frames=%lld", (long long)difference);
		skip = (size_t)(-difference);
		if (skip > converted)
			skip = converted;
		frames += skip * 2U;
		converted -= skip;
	}

	/* The piece, written as room opens. */
	status = engine_sound_put(engine, frames, converted);
	return status;
}

/*
 * Writes frames to the sink as room opens: the sink is given what it takes
 * while it holds less than MEDIA_SOUND_AHEAD_MS of sound not yet heard, and
 * otherwise the pictures go on being decoded and the thread looks again
 * after MEDIA_SOUND_POLL_MS.  Returns 0 with all of them written, 1 when a
 * seek or the end came meanwhile, or a negative errno value.
 */
static int
engine_sound_put(
	struct media_engine *engine,
	const int16_t *frames,
	size_t count)
{
	uint64_t limit;
	uint64_t heard;
	uint64_t ahead;
	size_t done;
	size_t taken;
	int interrupted;
	int status;

	/* As much sound as MEDIA_SOUND_AHEAD_MS, in frames. */
	limit = (uint64_t)engine->sink.rate * MEDIA_SOUND_AHEAD_MS / 1000U;

	/* Until every frame is written. */
	done = 0;
	while (done < count) {
		/* A seek or the end asked for meanwhile ends this write. */
		interrupted = engine_interrupted(engine);
		if (interrupted)
			return 1;

		/* How far ahead of what was heard the sound is written. */
		heard = engine->sink.heard(engine->sink.context);
		ahead = 0U;
		if (engine->written > heard)
			ahead = engine->written - heard;

		/* Room: a wait for sound ends with the anchor taken at the frames heard now, and the sink is given what it takes. */
		if (ahead < limit) {
			media_os_mutex_lock(&engine->lock);
			if (engine->waiting && !engine->feed_mode) {
				engine_wait_note_end(engine);
				engine->waiting = 0;
				engine->clock_frames = engine->sink.heard(engine->sink.context);
			}
			media_os_mutex_unlock(&engine->lock);
			taken = engine->sink.write(engine->sink.context, frames + done * 2U, count - done);
			if (taken > count - done)
				taken = count - done;
			media_os_mutex_lock(&engine->lock);
			engine->written += taken;
			media_os_mutex_unlock(&engine->lock);
			done += taken;
			if (taken > 0U)
				continue;
		}

		/* No room: the pictures go on, then a little wait. */
		status = engine_video_pump(engine);
		if (status != 0)
			return status;
		engine_idle(engine, MEDIA_SOUND_POLL_MS);
	}

	/* Succeeded: all of it is written. */
	return 0;
}

/*
 * Carries out a seek asked for: the file at the time sought, the decoders
 * and the sink emptied, the clock anchored there.  Returns 1 when one was
 * carried out.
 */
static int
engine_seek(
	struct media_engine *engine)
{
	uint64_t asked;
	uint64_t serial;
	double seconds;
	double start;
	int wanted;
	int error;
	int left;

	/* A seek asked for, and how many were asked by now (a request that comes meanwhile is not lost). */
	media_os_mutex_lock(&engine->lock);
	wanted = engine->seek_wanted;
	seconds = engine->seek_to;
	asked = engine->seek_asked;
	serial = engine->seek_serial;
	media_os_mutex_unlock(&engine->lock);
	if (!wanted)
		return 0;

	/* The source at the time, before anything decoded is touched. */
	error = engine_seek_source(engine, seconds, &start);

	/* A feed that has not the time yet: the engine waits for it, and the request stays. */
	if (error == EAGAIN && engine->feed_mode) {
		engine_seek_wait(engine);
		return 1;
	}
	if (error != 0) {
		media_os_mutex_lock(&engine->lock);
		engine->seek_done = asked;
		engine->seek_waits = 0;
		engine->seek_shown = asked;
		if (engine->seek_serial == serial)
			engine->seek_wanted = 0;
		media_os_mutex_unlock(&engine->lock);
		engine_fail(engine, error);
		return 1;
	}

	/* Flush decoders only after the source seek succeeded; the video read ahead and held back goes too. */
	engine_video_reset(engine);
	if (engine->video != NULL)
		media_decoder_flush(engine->video);
	engine->sound_trimmed = 0;
	engine->sound_before_us = 0;
	engine->sound_anchored = 0;
	engine->sound_drained = 0;
	engine->video_wait = 0;
	engine->sound_wait = 0;
	engine->video_read_end = 0.0;
	engine->sound_pts_valid = 0;
	engine->sound_inserted = 0;
	if (engine->sound != NULL) {
		media_decoder_flush(engine->sound);
		error = media_decoder_trim(engine->sound, (int64_t)(start * 1000000.0));
		if (error == 0) {
			engine->sound_trimmed = 1;
			engine->sound_before_us = (int64_t)(start * 1000000.0);
		}
	}

	/* What decodes before the time sought is passed over; the pictures' lateness is judged afresh, with the filter kept. */
	engine->skip_before = start;
	engine->seek_keeping = engine->has_video;
	engine->last_picture_end = 0.0;
	engine->late_time = 0.0;
	engine->judged_at = start;
	engine->calm_since = -1.0;
	engine->came_late = 0;
	engine_skip_reset(engine);

	/*
	 * The sink emptied and the clock anchored at the time sought, with
	 * nothing heard; the sound's first piece anchors it again at its own
	 * time.  A sink that took the clock over for the sound that had ended
	 * gives it back to the caller's.  The pictures are dropped again (some
	 * may have come meanwhile).
	 */
	media_os_mutex_lock(&engine->lock);
	engine_drop_pictures(engine);
	engine_sink_stop(engine);

	/* The sink the clock follows is chosen again (the rate of playing may have changed); one the clock leaves is emptied too. */
	left = engine->sink_writes;
	engine_sink_select(engine);
	if (left && engine->sink_inner)
		engine->caller.flush(engine->caller.context);
	engine->sink.flush(engine->sink.context);
	engine->written = 0U;
	engine->sound_ended = 0;
	engine_wait_note_end(engine);
	engine->waiting = 0;
	engine->wait_reason = ENGINE_WAIT_NONE;
	engine->clock_time = seconds;
	engine->clock_frames = 0U;
	engine->eof = 0;
	engine->error = 0;
	if (engine->state == MEDIA_FAILED)
		engine->state = MEDIA_PAUSED;
	if (engine->state == MEDIA_PLAYING)
		engine_sink_start(engine);
	engine->seek_done = asked;
	engine->seek_waits = engine->has_video;
	if (!engine->has_video)
		engine->seek_shown = asked;
	if (engine->seek_serial == serial)
		engine->seek_wanted = 0;
	media_os_mutex_unlock(&engine->lock);
	media_log("MEDIA seek to_ms=%lld", (long long)(seconds * 1000.0));
	engine_wake(engine);

	/* Carried out. */
	return 1;
}

/* Publishes a failed read or decode and leaves the reader available for a later seek. */
static void
engine_fail(
	struct media_engine *engine,
	int error)
{
	/* Runtime errors use errno; decoder admission separately records MEDIA_PROBLEM_* values. */
	media_os_mutex_lock(&engine->lock);
	engine->error = error;
	engine->problem = 0;
	engine->state = MEDIA_FAILED;
	engine->seek_waits = 0;
	engine->seek_shown = engine->seek_done;
	engine_wait_note_end(engine);
	engine->waiting = 0;
	engine->wait_reason = ENGINE_WAIT_NONE;

	/* The sound stops with the picture. */
	engine_sink_stop(engine);
	media_os_mutex_unlock(&engine->lock);
	engine_wake(engine);
}

/*
 * Reports the clock (seconds): the anchor's time plus the frames the sink
 * heard since the anchor, over the rate they are heard at, while playing;
 * standing still otherwise (also while a seek is asked for or the engine
 * waits for sound).  Called with the lock held.
 */
static double
engine_clock(
	struct media_engine *engine)
{
	uint64_t heard;
	double clock;

	/* Standing still. */
	if (engine->state != MEDIA_PLAYING || engine->seek_wanted || engine->waiting)
		return engine->clock_time;

	/* What the sink heard since the anchor; a flush that came after the anchor makes the count start over. */
	heard = engine->sink.heard(engine->sink.context);
	if (heard < engine->clock_frames)
		return engine->clock_time;
	clock = engine->clock_time + (double)(heard - engine->clock_frames) * engine->rate / (double)engine->sink.rate;

	/* Not past the end. */
	if (engine->duration > 0.0 && clock > engine->duration)
		clock = engine->duration;
	return clock;
}

/*
 * Takes the clock's anchor again: the time now, and the frames the sink
 * has heard now.  Called with the lock held, while the sink's state is
 * the one the anchor is to stand for.
 */
static void
engine_anchor(
	struct media_engine *engine)
{
	/* The time now is taken first, from the old anchor. */
	engine->clock_time = engine_clock(engine);

	/* The frames heard now. */
	engine->clock_frames = engine->sink.heard(engine->sink.context);
}

/*
 * Notices that a playing engine that writes sound has no sound left that
 * was not heard: the clock's anchor is taken at once, and the engine waits
 * (status.waiting) until the next sound is written.  The thread looks
 * between its rounds; a status read looks too, because the thread may be
 * inside a read that does not return for a while.  Called with the lock
 * held.
 */
static void
engine_waiting_check(
	struct media_engine *engine)
{
	uint64_t heard;

	/* A feed's engine waits by what its feed has (engine_wait_begin). */
	if (engine->feed_mode)
		return;

	/* Only a playing engine that writes sound, before its sound ended. */
	if (engine->state != MEDIA_PLAYING || engine->seek_wanted)
		return;
	if (!engine->sink_writes || engine->sink_inner)
		return;
	if (engine->eof || engine->sound_ended)
		return;

	/* Already waiting. */
	if (engine->waiting)
		return;

	/* Heard all that was written: the clock stands where it is. */
	heard = engine->sink.heard(engine->sink.context);
	if (heard < engine->written)
		return;
	engine_anchor(engine);
	engine->waiting = 1;
	engine_wait_note_begin(engine, ENGINE_WAIT_SOUND);
}

/* Has the sink the clock follows play what it is written (called with the lock held). */
static void
engine_sink_start(
	struct media_engine *engine)
{
	/* A sink already playing is not started again. */
	if (engine->sink_started)
		return;

	/* It plays from now on. */
	engine->sink.start(engine->sink.context);
	engine->sink_started = 1;
}

/* Has the sink the clock follows hold what it is written (called with the lock held). */
static void
engine_sink_stop(
	struct media_engine *engine)
{
	/* A sink already holding is not stopped again. */
	if (!engine->sink_started)
		return;

	/* It holds; what it heard stands still. */
	engine->sink.stop(engine->sink.context);
	engine->sink_started = 0;
}

/*
 * Moves the clock from the caller's sink to the inner one, from where it
 * is (the sound ended while pictures remain).  Called with the lock held.
 */
static void
engine_use_inner(
	struct media_engine *engine)
{
	double clock;

	/* The time now, taken from the caller's sink, which then holds still. */
	clock = engine_clock(engine);
	engine_sink_stop(engine);

	/* The inner sink, emptied, is the sink now, and its frames count from 0. */
	engine->sink = engine->inner;
	engine->sink_inner = 1;
	engine_wait_note_end(engine);
	engine->waiting = 0;
	engine->sink.flush(engine->sink.context);
	engine->clock_time = clock;
	engine->clock_frames = 0U;

	/* It plays when the engine does. */
	if (engine->state == MEDIA_PLAYING)
		engine_sink_start(engine);
}

/* The inner sink takes every frame written and plays none. */
static size_t
engine_inner_write(
	void *context,
	const int16_t *frames,
	size_t count)
{
	/* Nothing is kept. */
	(void)context;
	(void)frames;
	return count;
}

/*
 * The frames the inner sink has heard: those it stopped at, and while it
 * plays, those the monotonic clock has gone through since.  Called with
 * the engine's lock held.
 */
static uint64_t
engine_inner_heard(
	void *context)
{
	struct media_engine *engine;
	uint64_t frames;
	uint64_t now;

	/* What it stopped at. */
	engine = context;
	frames = engine->inner_frames;

	/* And what has gone by since it started. */
	if (engine->inner_started) {
		now = engine_now_us();
		frames += (now - engine->inner_start_us) * ENGINE_INNER_RATE / 1000000U;
	}

	/* Reports the frames heard. */
	return frames;
}

/* Empties the inner sink: its frames count from 0 again. */
static void
engine_inner_flush(
	void *context)
{
	struct media_engine *engine;

	/* Nothing heard; a sink that plays starts counting now. */
	engine = context;
	engine->inner_frames = 0U;
	engine->inner_start_us = engine_now_us();
}

/* Has the inner sink play: the monotonic clock counts its frames from now. */
static void
engine_inner_start(
	void *context)
{
	struct media_engine *engine;

	/* Counting from now. */
	engine = context;
	if (engine->inner_started)
		return;
	engine->inner_start_us = engine_now_us();
	engine->inner_started = 1;
}

/* Has the inner sink hold: what it heard until now stands still. */
static void
engine_inner_stop(
	void *context)
{
	struct media_engine *engine;
	uint64_t now;

	/* What it heard until now is kept. */
	engine = context;
	if (!engine->inner_started)
		return;
	now = engine_now_us();
	engine->inner_frames += (now - engine->inner_start_us) * ENGINE_INNER_RATE / 1000000U;
	engine->inner_started = 0;
}

/* Frees the pictures that wait (the lock held, or the thread gone). */
static void
engine_drop_pictures(
	struct media_engine *engine)
{
	unsigned index;

	/* Each. */
	for (index = 0; index < ENGINE_PICTURES; index++)
		media_frame_free(&engine->pictures[index]);
	engine->picture_first = 0;
	engine->picture_count = 0;
}

/* Tells whether the thread is to end. */
static int
engine_stopping(
	struct media_engine *engine)
{
	int quit;

	/* Read under the lock. */
	media_os_mutex_lock(&engine->lock);
	quit = engine->quit;
	media_os_mutex_unlock(&engine->lock);
	return quit;
}

/* Tells whether the thread is to end or a seek is asked for. */
static int
engine_interrupted(
	struct media_engine *engine)
{
	int interrupted;

	/* Read under the lock. */
	media_os_mutex_lock(&engine->lock);
	interrupted = engine->quit || engine->seek_wanted;
	media_os_mutex_unlock(&engine->lock);
	return interrupted;
}

/* Tells the caller that the state changed or a picture came (its wake function, when it gave one). */
static void
engine_wake(
	struct media_engine *engine)
{
	/* The caller's function. */
	if (engine->wake_function != NULL)
		engine->wake_function(engine->wake_context);
}

/* The monotonic clock in microseconds. */
static uint64_t
engine_now_us(void)
{
	uint64_t now;

	/* The clock, in microseconds. */
	now = media_os_clock_ns();
	return now / 1000U;
}
