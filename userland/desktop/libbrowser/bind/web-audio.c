/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of the script group "web-audio" (bind/surface-js/web-audio.js),
 * which makes the interfaces of Web Audio over the engine's graph
 * (webaudio/).
 *
 * A script sees no handle: the group keeps each one in the record of the
 * object it belongs to.  A handle is a cell the collector finalizes, which
 * holds the context once and, for a node's handle, the node: a wrapper the
 * page lets go takes its node with it, as far as nothing else in the graph
 * keeps the node, and the graph goes with its last handle, whatever order
 * they are finalized in.  A buffer's handle holds its samples, which the
 * heap is told of as they are outside it, and a wave's its wave; neither is
 * of a context.  A channel's samples are lent to an ArrayBuffer of the page,
 * which holds the buffer as long as it lives.  The natives only check what a
 * handle is and give the graph's answer back; what an argument is to be is
 * the script's to say.  The lists a filter's response, a wave shaper's curve
 * and an analyser's readings pass are read and written at their bytes, so no
 * script of the page runs while they are used.
 *
 * A context a script asked to compute (webaudio/offline.h) and an
 * AudioContext, which plays in real time (webaudio/live.h), are on one list
 * of the process, each with a hold on it and the window whose scripts hear of
 * it: the first until its end was told, the second from its making until it is
 * closed, and either until the window goes.  A computing thread only leaves
 * news on the context and wakes the page; bind_web_audio_process, on the
 * page's thread, hands them to the group, which posts a task for them.
 *
 * A media element's sound goes into a graph through a tap (webaudio/tap.h),
 * which the window's host gives the element's sound to; the node that plays
 * it is made with the tap already in its hand.
 *
 * A script processor (webaudio/script.h) leaves its blocks of sound in the
 * graph; the script takes each one into buffers of its own and answers it,
 * which wakes an offline computing that waits.  A window that goes wakes it
 * too, after closing its context.
 *
 * The same list holds each decoding of decodeAudioData (webaudio/decode.h),
 * a job of the parse threads over a copy of the file's bytes: from its start
 * until the script takes what it came to, or the window goes.  The job's end
 * only marks it done and wakes the page.
 *
 * A context's audio worklet (webaudio/seat.h) is a worker whose handle holds
 * the context's seat.  When the collector finds it gone, the worker's number
 * is kept on its window's record, and the next workletOpen or
 * bind_web_audio_process ends the worker; nothing of a worker is called from
 * a finalizer.
 */

/* This file holds its script values in registered slots only. */
#define VM_SLOT_API 1

#include "base/audio.h"
#include "base/job.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "bind/internal.h"
#include "bind/surface.h"
#include "js/builtin.h"
#include "js/js.h"
#include "userland/desktop/portable.h"
#include "webaudio/context.h"
#include "webaudio/decode.h"
#include "webaudio/effect.h"
#include "webaudio/live.h"
#include "webaudio/node.h"
#include "webaudio/offline.h"
#include "webaudio/param.h"
#include "webaudio/script.h"
#include "webaudio/seat.h"
#include "webaudio/source.h"
#include "webaudio/tap.h"
#include "webaudio/worklet.h"

#include <errno.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The kinds of nodes nodeOpen makes, as the script numbers them. */
#define WEB_AUDIO_NODE_GAIN		0U
#define WEB_AUDIO_NODE_CONSTANT		1U
#define WEB_AUDIO_NODE_BUFFER_SOURCE	2U
#define WEB_AUDIO_NODE_OSCILLATOR	3U

/* The kinds of nodes nodeMake makes, as the script numbers them. */
#define WEB_AUDIO_NODE_DELAY		4U
#define WEB_AUDIO_NODE_SPLITTER		5U
#define WEB_AUDIO_NODE_MERGER		6U
#define WEB_AUDIO_NODE_STEREO_PANNER	7U
#define WEB_AUDIO_NODE_BIQUAD		8U
#define WEB_AUDIO_NODE_SHAPER		9U
#define WEB_AUDIO_NODE_ANALYSER		10U
#define WEB_AUDIO_NODE_CONVOLVER	11U
#define WEB_AUDIO_NODE_COMPRESSOR	12U
#define WEB_AUDIO_NODE_PANNER		14U

/* The answer of convolverBuffer for a buffer a convolver cannot take, which the script sorts its exception by. */
#define WEB_AUDIO_RESPONSE_REFUSED	1

/* The answer of shaperCurve for a curve of fewer than 2 points, which the script sorts its exception by. */
#define WEB_AUDIO_CURVE_SHORT		1

/* The answers of the calls of the graph the script sorts its exceptions by. */
#define WEB_AUDIO_DONE			0
#define WEB_AUDIO_OUT_OF_RANGE		1
#define WEB_AUDIO_OTHER_GRAPH		2
#define WEB_AUDIO_NOT_CONNECTED		3

/* The answers of the calls of a parameter's schedule, as the script sorts them. */
#define WEB_AUDIO_CURVE_IN_THE_WAY	1
#define WEB_AUDIO_BAD_RANGE		2
#define WEB_AUDIO_BAD_NUMBER		3

/* The answer of a start of a source already started, and of a stop of one not started, as the script sorts them. */
#define WEB_AUDIO_NOT_NOW		1

/* The answers of mediaMake for an element it cannot take, as the script sorts them. */
#define WEB_AUDIO_MEDIA_TAKEN		1
#define WEB_AUDIO_MEDIA_OTHER		2

/* The answers of offlineSuspend, as the script sorts them. */
#define WEB_AUDIO_PASSED		1
#define WEB_AUDIO_ASKED		2

/* What livePosition tells of an AudioContext, as the script numbers it. */
#define WEB_AUDIO_POSITION_HEARD	0U
#define WEB_AUDIO_POSITION_WAITING	1U
#define WEB_AUDIO_POSITION_PERFORMANCE	2U
#define WEB_AUDIO_POSITION_TURN		3U

/*
 * The most frames of a channel of a buffer: an ArrayBuffer holds 2^30 bytes
 * at most, and each channel is lent to the script as one of floats.
 */
#define WEB_AUDIO_BUFFER_FRAMES_MAX	(1U << 28)

/* The changes of a schedule paramEvent adds, as the script numbers them. */
#define WEB_AUDIO_EVENT_SET		0U
#define WEB_AUDIO_EVENT_LINEAR		1U
#define WEB_AUDIO_EVENT_EXPONENTIAL	2U
#define WEB_AUDIO_EVENT_TARGET		3U
#define WEB_AUDIO_EVENT_CANCEL		4U
#define WEB_AUDIO_EVENT_HOLD		5U

/* What paramInfo tells of a parameter, as the script numbers it. */
#define WEB_AUDIO_INFO_DEFAULT		0U
#define WEB_AUDIO_INFO_LEAST		1U
#define WEB_AUDIO_INFO_MOST		2U
#define WEB_AUDIO_INFO_EACH_FRAME	3U

/* The bytes a worklet's handle counts for: its worker's thread and heap, so that the handles let go are collected. */
#define WEB_AUDIO_SEAT_BYTES		((size_t)4U * 1024U * 1024U)

/* What bufferInfo tells of a buffer, as the script numbers it. */
#define WEB_AUDIO_BUFFER_RATE		0U
#define WEB_AUDIO_BUFFER_CHANNELS	1U
#define WEB_AUDIO_BUFFER_LENGTH		2U

/* What a handle is of. */
enum web_audio_handle_kind {
	WEB_AUDIO_HANDLE_CONTEXT,
	WEB_AUDIO_HANDLE_NODE,
	WEB_AUDIO_HANDLE_BUFFER,
	WEB_AUDIO_HANDLE_WAVE,
	WEB_AUDIO_HANDLE_SEAT
};

/*
 * The audio worklets of a window: the numbers of the workers whose handles
 * the collector let go, which are yet to be ended.  The window and each of
 * its worklet handles hold it; the last one frees it.  It is on the list from
 * its making until the window is released, all on the window's thread but
 * the list, which web_audio_lock guards.
 */
struct web_audio_worklets {
	struct web_audio_worklets *next;
	const void *host;			/* the window's page */
	struct bind_window *window;		/* NULL once it is released, when its workers have ended */
	struct wb_vector ends;			/* of uint64_t */
	uint32_t holds;
};

/*
 * What a handle holds of the engine, each once, and lets go of when it goes:
 * a context's handle its context (and, of an AudioContext, its playing), a
 * node's its context and its node, a buffer's its samples, a wave's its wave
 * and a worklet's its seat and its worker.  What a kind does not hold is NULL
 * (0).
 */
struct web_audio_holds {
	int kind;			/* enum web_audio_handle_kind */
	struct webaudio_context *context;
	struct webaudio_node *node;
	struct webaudio_buffer *buffer;
	struct webaudio_wave *wave;
	struct web_audio_rendering *playing;	/* an AudioContext's entry, which the handle frees */
	size_t bytes;			/* outside the heap, which the heap is told of: a buffer's samples */
	uint32_t script_size;		/* a script processor's block, in frames; 0 for another node */
	uint32_t script_inputs;		/* and its channels */
	uint32_t script_outputs;
	struct webaudio_seat *seat;		/* a worklet's */
	uint64_t worker;			/* its worker's number; 0 once ended */
	struct web_audio_worklets *worklets;	/* and its window's record */
};

/*
 * A handle: what one record of the group holds of the engine's graph, its
 * buffers and its waves.  It lets go of what it holds when the collector
 * finalizes it.
 */
struct web_audio_handle {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct web_audio_holds holds;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct web_audio_handle, cell) == offsetof(struct vm_native, cell),
	       "web_audio_handle cell matches vm_native");
_Static_assert(offsetof(struct web_audio_handle, native_object) == offsetof(struct vm_native, object),
	       "web_audio_handle native_object matches vm_native");
#endif

/*
 * The decoding of one decodeAudioData, a job of the parse threads.  The job
 * owns the copy of the file's bytes and what it came to.  Its entry on the
 * list drops it (after setting stop), and the job's thread frees one that
 * still runs.  wake and host are what wakes the page when it is done.
 */
struct web_audio_decoding {
	struct wb_job job;		/* first: the job's functions find the decoding */
	unsigned char *bytes;		/* freed once decoded */
	size_t length;
	double rate;
	struct webaudio_buffer *buffer;	/* what it came to, one hold; NULL for a file that cannot be decoded */
	uint32_t number;
	int queued;			/* in the threads' queue: dropped rather than freed */
	int stop;			/* atomic: ends the decoding */
	int done;			/* atomic: the work is over */
	void (*wake)(void *host);
	void *host;
};

/*
 * A context a script computes or plays.  An offline one is on the process's
 * list from offlineStart until bind_web_audio_process told its end, and the
 * list owns it.  An AudioContext's is on it from its making until it is
 * closed, and its handle owns it.  Either leaves the list when its window or
 * its page goes.  host is the window's page.
 */
struct web_audio_rendering {
	struct web_audio_rendering *next;
	struct webaudio_context *context;	/* one hold */
	struct bind_window *window;		/* whose scripts hear of it; NULL for an AudioContext closed */
	void *host;
	uint32_t told_round;			/* the last bind_web_audio_process that told of it */
	int online;				/* an AudioContext's */
	int running;				/* its live was last asked to play */
	struct webaudio_live *live;		/* NULL until it is first run, and once it is closed */
	struct web_audio_decoding *decoding;	/* of a decodeAudioData, which has no context; NULL for a context */
	int told;				/* a decoding's end was told the group */
};

/*
 * The renderings and the playing contexts of every page of the process, and
 * the count of the calls of bind_web_audio_process, both under this lock; it
 * is taken before the locks of the computing threads and of a context.
 */
static struct wb_static_mutex web_audio_lock = WB_STATIC_MUTEX_INIT;
static struct web_audio_rendering *web_audio_renderings;
static uint32_t web_audio_round;

/* The records of the windows that made audio worklets, under web_audio_lock. */
static struct web_audio_worklets *web_audio_worklet_list;

/* The number given to the last decoding made in the process, under web_audio_lock; 0 stands for none. */
static uint32_t web_audio_decodings;

/*
 * The number given to the last node made in the process, which the graph
 * keeps as the node's tag.
 *
 * It only grows, by atomic additions, so that the news of a node that ended
 * is never taken for one of another node; 0 stands for no node.
 */
static uint32_t web_audio_tags;

/*
 * Whether the environment allows an AudioContext to play before the page was
 * touched (BROWSER_AUTOPLAY=1, which the tests use).  Read once in the
 * process, under web_audio_autoplay_once, and never changed.
 */
static struct wb_once web_audio_autoplay_once = WB_ONCE_INIT;
static int web_audio_autoplay;

#if VM_HEAP_NEW
static void web_audio_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t web_audio_external(const struct vm_native *native);
#else
static void web_audio_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void web_audio_release(struct vm_heap *heap, struct web_audio_handle *handle);
static void web_audio_drop(const struct web_audio_holds *holds);
static int web_audio_wrap(struct vm_realm *realm, const struct web_audio_holds *holds, vm_value *result);
static int web_audio_floats(struct vm_realm *realm, vm_value *list, float **values, uint32_t *length);
static int web_audio_doubles(struct vm_realm *realm, vm_value *list, double **values, uint32_t *length);
static void web_audio_buffer_done(void *context);
static int web_audio_of(struct vm_realm *realm, vm_value value, int kind, struct web_audio_handle **handle);
static int web_audio_number(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, double *number);
static uint32_t web_audio_port(double number);
static int web_audio_answer(int error, vm_value *result);
static int web_audio_param_answer(int error, vm_value *result);
static int web_audio_worklet_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_worklet_live(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_worklet_end(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_worklet_make(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_worklet_node_start(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_worklet_gone(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_worklet_start(struct bind_window *window, struct webaudio_seat *seat, uint64_t *worker, uint64_t *stay);
static int web_audio_worklet_record(struct bind_window *window, struct web_audio_worklets **record);
static void web_audio_worklets_queue(struct web_audio_worklets *record, uint64_t worker);
static void web_audio_worklets_drain(struct web_audio_worklets *record);
static void web_audio_worklets_let_go(struct web_audio_worklets *record);
static void web_audio_worklets_process(const void *host);
static int web_audio_context_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_rate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_number(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_destination(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_listener(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_graph_owned(struct vm_realm *realm, vm_value context_value, struct webaudio_node *(*owned)(struct webaudio_graph *graph), vm_value *result);
static int web_audio_node_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_node_make(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_node_new(struct vm_realm *realm, struct web_audio_handle *handle, const struct webaudio_kind *kind, uint32_t inputs, uint32_t outputs, const void *setting, vm_value *result);
static int web_audio_node_give(struct vm_realm *realm, struct web_audio_handle *handle, struct webaudio_node *node, vm_value *result);
static int web_audio_script_make(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_script_start(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_script_waiting(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_script_take(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_script_answer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_script_planes(struct vm_realm *realm, vm_value value, uint32_t channels, uint32_t size, float **planes, uint32_t *given);
static int web_audio_media_make(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_biquad_type(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_biquad_response(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_responses(struct vm_realm *realm, const vm_value *args, unsigned count, struct web_audio_handle **handle, float **arrays, uint32_t *frequencies);
static int web_audio_convolver_buffer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_compressor_reduction(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_iir_make(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_iir_response(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_shaper_curve(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_curve_points(struct vm_realm *realm, vm_value *given, float **values, uint32_t *length);
static int web_audio_curve_copy(struct vm_realm *realm, const float *values, uint32_t length, vm_value *result);
static int web_audio_shaper_oversample(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_analyser_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_panner_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_analyser_read(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_node_tag(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_node_channels(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_connect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_disconnect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_connect_param(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_disconnect_param(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_of(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, struct webaudio_param **param);
static int web_audio_param_read_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_write_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_rate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_event(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_curve(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_single(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_event_target(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_attached(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_buffer_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_buffer_channel(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_buffer_copy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_floats_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_source_start(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_source_stop(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_source_buffer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_source_loop(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_wave_shape(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_wave_custom(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_source_wave(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_offline_start(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_offline_suspend(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_offline_resume(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_take_ended(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_completion_event(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_processing_event(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_event(struct vm_realm *realm, const char *name, const char *type, vm_value init, vm_value *result);
static struct web_audio_rendering *web_audio_playing_new(struct vm_realm *realm, struct webaudio_context *context);
static void web_audio_playing_free(struct web_audio_rendering *playing);
static void web_audio_stop(struct web_audio_rendering *playing);
static int web_audio_live_start(struct web_audio_rendering *playing);
static int web_audio_live_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_live_run(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_live_close(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_live_position(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_activated(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void web_audio_autoplay_read(void *argument);
static int web_audio_context_count(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_count_contexts(const void *host, uint32_t *count);
static struct web_audio_rendering *web_audio_due(void *host, uint32_t round);
static void web_audio_news(struct bind_window *window, uint32_t number, uint32_t news);
static void web_audio_unlist(const struct web_audio_rendering *rendering);
static void web_audio_end(const struct bind_window *window, const void *host);
static void web_audio_rendering_free(struct web_audio_rendering *rendering);
static int web_audio_decode_start(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_decode_take(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_buffer_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void web_audio_decode_work(struct wb_job *job);
static void web_audio_decode_ended(void *context);
static void web_audio_decode_free(struct wb_job *job);
static void web_audio_decode_drop(struct web_audio_decoding *decoding);
static void web_audio_decoded(struct bind_window *window, uint32_t number);

#if VM_HEAP_NEW
/* The body class of a handle: a leaf, which holds no cell. */
static const struct vm_native_class web_audio_class = {
	{ "web-audio-handle", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	web_audio_finalize_native,
	web_audio_external,
	0U
};
#else
/* The cell type of a handle: made old, a leaf, finalized when it goes. */
static const struct vm_cell_type web_audio_type = { "web-audio-handle", NULL, web_audio_finalize, VM_CELL_PRETENURE | VM_CELL_LEAF };
#endif

/* The natives of the group "web-audio". */
const struct bind_group_native bind_web_audio_natives[] = {
	{ "contextOpen", 3, web_audio_context_open },
	{ "contextRate", 1, web_audio_context_rate },
	{ "contextFrame", 1, web_audio_context_frame },
	{ "contextNumber", 1, web_audio_context_number },
	{ "contextDestination", 1, web_audio_context_destination },
	{ "contextListener", 1, web_audio_context_listener },
	{ "nodeOpen", 2, web_audio_node_open },
	{ "nodeMake", 5, web_audio_node_make },
	{ "biquadType", 2, web_audio_biquad_type },
	{ "biquadResponse", 4, web_audio_biquad_response },
	{ "convolverBuffer", 3, web_audio_convolver_buffer },
	{ "compressorReduction", 1, web_audio_compressor_reduction },
	{ "mediaMake", 2, web_audio_media_make },
	{ "scriptMake", 5, web_audio_script_make },
	{ "scriptStart", 1, web_audio_script_start },
	{ "scriptWaiting", 1, web_audio_script_waiting },
	{ "scriptTake", 3, web_audio_script_take },
	{ "scriptAnswer", 3, web_audio_script_answer },
	{ "iirMake", 3, web_audio_iir_make },
	{ "iirResponse", 4, web_audio_iir_response },
	{ "shaperCurve", 2, web_audio_shaper_curve },
	{ "shaperOversample", 2, web_audio_shaper_oversample },
	{ "analyserSet", 5, web_audio_analyser_set },
	{ "pannerSet", 8, web_audio_panner_set },
	{ "analyserRead", 4, web_audio_analyser_read },
	{ "nodeTag", 1, web_audio_node_tag },
	{ "nodeChannels", 4, web_audio_node_channels },
	{ "connect", 4, web_audio_connect },
	{ "disconnect", 4, web_audio_disconnect },
	{ "connectParam", 4, web_audio_connect_param },
	{ "disconnectParam", 4, web_audio_disconnect_param },
	{ "paramRead", 2, web_audio_param_read_value },
	{ "paramWrite", 3, web_audio_param_write_value },
	{ "paramRate", 3, web_audio_param_rate },
	{ "paramInfo", 3, web_audio_param_info },
	{ "paramEvent", 6, web_audio_param_event },
	{ "paramCurve", 5, web_audio_param_curve },
	{ "single", 1, web_audio_single },
	{ "eventTarget", 1, web_audio_event_target },
	{ "attached", 0, web_audio_attached },
	{ "bufferOpen", 3, web_audio_buffer_open },
	{ "bufferChannel", 2, web_audio_buffer_channel },
	{ "bufferCopy", 5, web_audio_buffer_copy },
	{ "floatsLength", 1, web_audio_floats_length },
	{ "sourceStart", 4, web_audio_source_start },
	{ "sourceStop", 2, web_audio_source_stop },
	{ "sourceBuffer", 2, web_audio_source_buffer },
	{ "sourceLoop", 4, web_audio_source_loop },
	{ "waveShape", 2, web_audio_wave_shape },
	{ "waveCustom", 4, web_audio_wave_custom },
	{ "sourceWave", 2, web_audio_source_wave },
	{ "offlineStart", 2, web_audio_offline_start },
	{ "offlineSuspend", 2, web_audio_offline_suspend },
	{ "offlineResume", 1, web_audio_offline_resume },
	{ "takeEnded", 1, web_audio_take_ended },
	{ "completionEvent", 1, web_audio_completion_event },
	{ "processingEvent", 1, web_audio_processing_event },
	{ "liveOpen", 1, web_audio_live_open },
	{ "liveRun", 2, web_audio_live_run },
	{ "liveClose", 1, web_audio_live_close },
	{ "workletOpen", 2, web_audio_worklet_open },
	{ "workletLive", 2, web_audio_worklet_live },
	{ "workletEnd", 1, web_audio_worklet_end },
	{ "workletMake", 5, web_audio_worklet_make },
	{ "workletStart", 1, web_audio_worklet_node_start },
	{ "workletGone", 2, web_audio_worklet_gone },
	{ "livePosition", 2, web_audio_live_position },
	{ "activated", 0, web_audio_activated },
	{ "decodeStart", 2, web_audio_decode_start },
	{ "decodeTake", 1, web_audio_decode_take },
	{ "bufferInfo", 2, web_audio_buffer_info },
	{ "contextCount", 0, web_audio_context_count },
	{ "support", 0, bind_scheduler_native_support },
	{ NULL, 0, NULL }
};

/*
 * Tells the scripts of a page what its audio contexts came to since the last
 * call.  A context whose end is told leaves the list.
 */
void
bind_web_audio_process(
	void *host)
{
	struct web_audio_rendering *rendering;
	struct bind_window *window;
	uint32_t round;
	uint32_t number;
	uint32_t news;
	int over;
	int error;

	/* The workers of the worklets the collector let go end. */
	web_audio_worklets_process(host);

	/* Each context is told of once a call; news that come meanwhile wait for the next. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return;
	web_audio_round++;
	round = web_audio_round;

	/* One context with news after another; the lock is let go while the group is called. */
	for (;;) {
		rendering = web_audio_due(host, round);
		if (rendering == NULL)
			break;
		rendering->told_round = round;
		window = rendering->window;

		/* A decoding that is done is told once; the script takes it from the list. */
		if (rendering->decoding != NULL) {
			rendering->told = 1;
			number = rendering->decoding->number;
			wb_static_mutex_unlock(&web_audio_lock);
			web_audio_decoded(window, number);
			(void)wb_static_mutex_lock(&web_audio_lock);
			continue;
		}

		news = webaudio_context_take(rendering->context);
		number = rendering->context->number;

		/* Its end takes it off the list before anything else can reach it. */
		over = 0;
		if ((news & WEBAUDIO_NEWS_COMPLETE) != 0) {
			over = 1;
			web_audio_unlist(rendering);
		}

		wb_static_mutex_unlock(&web_audio_lock);

		web_audio_news(window, number, news);
		if (over)
			web_audio_rendering_free(rendering);

		(void)wb_static_mutex_lock(&web_audio_lock);
	}

	wb_static_mutex_unlock(&web_audio_lock);
}

/*
 * Tells whether a context of a page computes something a script waits for: an
 * offline one that computes or has news, an AudioContext that plays, whose
 * time a script watches, or a decoding whose end is not told yet.
 */
int
bind_web_audio_busy(
	void *host)
{
	struct web_audio_rendering *rendering;
	int busy;
	int error;

	/* Looks at each of the page's. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return 0;
	busy = 0;
	for (rendering = web_audio_renderings; rendering != NULL && !busy; rendering = rendering->next) {
		if (rendering->host != host)
			continue;
		if (rendering->decoding != NULL) {
			if (!rendering->told)
				busy = 1;
			continue;
		}
		busy = webaudio_offline_busy(rendering->context);
		if (rendering->running)
			busy = 1;
	}
	wb_static_mutex_unlock(&web_audio_lock);

	/* Reports what the page waits for. */
	return busy;
}

/*
 * Tells whether a context of a page is heard: an AudioContext that runs and
 * has a source that sounds.
 */
int
bind_web_audio_sounding(
	void *host)
{
	struct web_audio_rendering *rendering;
	int sounding;
	int error;

	/* Looks at each of the page's that plays. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return 0;
	sounding = 0;
	for (rendering = web_audio_renderings; rendering != NULL && !sounding; rendering = rendering->next) {
		if (rendering->host != host || rendering->live == NULL)
			continue;
		sounding = webaudio_live_sounding(rendering->live);
	}
	wb_static_mutex_unlock(&web_audio_lock);

	/* Reports what is heard. */
	return sounding;
}

/*
 * Holds the AudioContexts of a page put away for the history (away nonzero),
 * or lets those that ran go on as the page is shown again.
 *
 * Only the lives are held: what the entries say was asked of them stays, so
 * the scripts see no change of state, and a context's time goes on from
 * where it stood.  An offline rendering is not heard and goes on.
 */
void
bind_web_audio_put_away(
	void *host,
	int away)
{
	struct web_audio_rendering *rendering;
	int error;

	/* Looks at each of the page's that was asked to play; one its scripts suspended stays held. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return;
	for (rendering = web_audio_renderings; rendering != NULL; rendering = rendering->next) {
		if (rendering->host != host || rendering->live == NULL)
			continue;
		if (rendering->running)
			webaudio_live_run(rendering->live, away == 0);
	}
	wb_static_mutex_unlock(&web_audio_lock);
}

/*
 * Ends every audio context of a page that goes, without a wait.
 */
void
bind_web_audio_leave(
	void *host)
{
	web_audio_end(NULL, host);
}

/*
 * Ends the audio contexts a window computes or plays, as it is detached.
 */
void
bind_web_audio_forget(
	struct bind_window *window)
{
	web_audio_end(window, NULL);
}

/*
 * Lets go of the record of a window's audio worklets as the window is
 * released; its handles may outlive it.
 */
void
bind_web_audio_window_release(
	struct bind_window *window)
{
	struct web_audio_worklets *record;
	struct web_audio_worklets **link;
	int error;

	/* A window that made none has no record. */
	record = window->worklet_ends;
	if (record == NULL)
		return;
	window->worklet_ends = NULL;

	/* Off the list; the window's workers were ended as it went. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error == 0) {
		link = &web_audio_worklet_list;
		while (*link != NULL && *link != record)
			link = &(*link)->next;
		if (*link == record)
			*link = record->next;
		wb_static_mutex_unlock(&web_audio_lock);
	}
	record->window = NULL;
	web_audio_worklets_let_go(record);
}

/* Finds a rendering of a page with news this call has not told yet; the lock is held. */
static struct web_audio_rendering *
web_audio_due(
	void *host,
	uint32_t round)
{
	struct web_audio_rendering *rendering;
	uint32_t news;
	int done;

	/* The first of the page's with news: a context's, or a decoding's end. */
	for (rendering = web_audio_renderings; rendering != NULL; rendering = rendering->next) {
		if (rendering->host != host || rendering->told_round == round)
			continue;
		if (rendering->decoding != NULL) {
			done = portable_atomic_load(&rendering->decoding->done, PORTABLE_ACQUIRE);
			if (done && !rendering->told)
				return rendering;
			continue;
		}
		news = webaudio_context_pending(rendering->context);
		if (news != 0)
			return rendering;
	}

	/* None. */
	return NULL;
}

/* Hands a context's news to the group of the window, which posts a task for them; no script of the page runs here. */
static void
web_audio_news(
	struct bind_window *window,
	uint32_t number,
	uint32_t news)
{
	struct vm_heap *heap;
	vm_value args[2];
	vm_value result;
	size_t mark;

	/* The numbers are no cells; what the call gives is kept in a slot, as the call may collect after it gave it. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &result);
	args[0] = vm_value_number((double)number);
	args[1] = vm_value_number((double)news);

	/* A failure (memory, a script asked to end) loses the news, and nothing else. */
	(void)bind_surface_group_call(window->realm, "BaseAudioContext", "__news", args, 2U, &result);
	vm_pin_leave(heap, mark);
}

/* Takes a rendering off the list; the lock is held. */
static void
web_audio_unlist(
	const struct web_audio_rendering *rendering)
{
	struct web_audio_rendering **link;

	/* Finds the link that names it and passes over it. */
	link = &web_audio_renderings;
	while (*link != NULL && *link != rendering)
		link = &(*link)->next;
	if (*link == rendering)
		*link = rendering->next;
}

/* Ends the contexts of a window, or of a page, that goes: the threads stop at their next quantum and tell nothing. */
static void
web_audio_end(
	const struct bind_window *window,
	const void *host)
{
	struct web_audio_rendering **link;
	struct web_audio_rendering *rendering;
	int matches;
	int error;

	/* Walks the list, taking off what is named. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return;
	link = &web_audio_renderings;
	while (*link != NULL) {
		rendering = *link;
		matches = 0;
		if (window != NULL && rendering->window == window)
			matches = 1;
		if (host != NULL && rendering->host == host)
			matches = 1;
		if (!matches) {
			link = &rendering->next;
			continue;
		}

		/* An AudioContext's entry stays its handle's: only its playing ends. */
		*link = rendering->next;
		if (rendering->online) {
			web_audio_stop(rendering);
			continue;
		}

		/* A decoding is dropped: what it comes to is thrown away, without a wait. */
		if (rendering->decoding != NULL) {
			web_audio_decode_drop(rendering->decoding);
			free(rendering);
			continue;
		}

		/* No wake runs after the watch ends, and the close stops the computing, woken if it waits for a script. */
		webaudio_context_watch(rendering->context, NULL, NULL);
		webaudio_context_close(rendering->context);
		webaudio_offline_answered(rendering->context);
		web_audio_rendering_free(rendering);
	}
	wb_static_mutex_unlock(&web_audio_lock);
}

/* Lets go of a rendering that is off the list: its wake, its hold and itself. */
static void
web_audio_rendering_free(
	struct web_audio_rendering *rendering)
{
	webaudio_context_watch(rendering->context, NULL, NULL);
	webaudio_context_release(rendering->context);
	free(rendering);
}

/* Gives the record of a window's audio worklets, making it at the first. */
static int
web_audio_worklet_record(
	struct bind_window *window,
	struct web_audio_worklets **record)
{
	struct web_audio_worklets *made;
	int error;

	/* The one it has. */
	*record = window->worklet_ends;
	if (*record != NULL)
		return 0;

	/* A new one, which the window holds. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->host = window->host.context;
	made->window = window;
	made->holds = 1U;
	wb_vector_init(&made->ends, sizeof(uint64_t));
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0) {
		free(made);
		return error;
	}
	made->next = web_audio_worklet_list;
	web_audio_worklet_list = made;
	wb_static_mutex_unlock(&web_audio_lock);

	/* Succeeded: the window's record. */
	window->worklet_ends = made;
	*record = made;
	return 0;
}

/* Keeps a worker to be ended (none for 0); without memory, it ends with its window. */
static void
web_audio_worklets_queue(
	struct web_audio_worklets *record,
	uint64_t worker)
{
	if (worker != 0U)
		(void)wb_vector_push(&record->ends, &worker);
}

/* Ends the workers a window's record keeps. */
static void
web_audio_worklets_drain(
	struct web_audio_worklets *record)
{
	struct bind_window *window;
	uint64_t worker;
	size_t index;

	/* Those of a window released have ended already. */
	window = record->window;
	for (index = 0; index < record->ends.count; index++) {
		worker = *(uint64_t *)wb_vector_at(&record->ends, index);
		if (window != NULL && window->host.worker != NULL && window->host.worker->terminate != NULL)
			window->host.worker->terminate(window->host.worker_context, worker);
	}
	record->ends.count = 0U;
}

/* Lets go of one hold of a record; the last frees it. */
static void
web_audio_worklets_let_go(
	struct web_audio_worklets *record)
{
	record->holds--;
	if (record->holds != 0U)
		return;
	wb_vector_release(&record->ends);
	free(record);
}

/* Ends the workers kept for the windows of a page. */
static void
web_audio_worklets_process(
	const void *host)
{
	struct web_audio_worklets *record;
	int error;

	/* One record with workers after another; the lock is let go while they end. */
	for (;;) {
		error = wb_static_mutex_lock(&web_audio_lock);
		if (error != 0)
			return;
		record = web_audio_worklet_list;
		while (record != NULL && (record->host != host || record->ends.count == 0U))
			record = record->next;
		wb_static_mutex_unlock(&web_audio_lock);
		if (record == NULL)
			return;
		web_audio_worklets_drain(record);
	}
}

#if VM_HEAP_NEW
/* Lets go of what a collected handle holds. */
static void
web_audio_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	/* The handle is the body. */
	web_audio_release(heap, (struct web_audio_handle *)(void *)native);
}

/* Reports the bytes outside the heap a handle holds. */
static size_t
web_audio_external(
	const struct vm_native *native)
{
	const struct web_audio_handle *handle;

	/* The handle is the body. */
	handle = (const struct web_audio_handle *)(const void *)native;
	return handle->holds.bytes;
}
#else
/* Lets go of what a collected handle holds. */
static void
web_audio_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	/* The handle is the cell. */
	web_audio_release(heap, (struct web_audio_handle *)cell);
}
#endif

/* Lets go of what a handle holds and takes its bytes off the heap's count. */
static void
web_audio_release(
	struct vm_heap *heap,
	struct web_audio_handle *handle)
{
	/* What it holds. */
	web_audio_drop(&handle->holds);

	/* The bytes the heap was told of when the handle was made. */
	if (handle->holds.bytes != 0U)
		vm_heap_external(heap, -(ptrdiff_t)handle->holds.bytes);
}

/* Lets go of the holds: the node, which only the context's hold keeps the graph of alive for, before the context. */
static void
web_audio_drop(
	const struct web_audio_holds *holds)
{
	/* The destination and the listener are the graph's own; the graph refuses their release.  Each takes NULL. */
	webaudio_node_release(holds->node);
	web_audio_playing_free(holds->playing);
	webaudio_context_release(holds->context);
	webaudio_buffer_release(holds->buffer);
	webaudio_wave_release(holds->wave);

	/* A worklet's: the seat is over, and its worker ends at the next chance. */
	if (holds->seat != NULL) {
		webaudio_seat_end(holds->seat);
		webaudio_seat_release(holds->seat);
		web_audio_worklets_queue(holds->worklets, holds->worker);
		web_audio_worklets_let_go(holds->worklets);
	}
}

/*
 * Makes the object that carries a new handle.  It takes over the holds, which
 * it lets go of itself when it fails.
 */
static int
web_audio_wrap(
	struct vm_realm *realm,
	const struct web_audio_holds *holds,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct vm_object *object;
	vm_value kept;
	size_t mark;
	int status;

	/* The object is read after the handle is made, so it is held in a slot. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &kept);

	/* The object, which has no prototype: the script alone holds it. */
	status = vm_object_new(realm->heap, NULL, &kept);
	if (status != 0) {
		web_audio_drop(holds);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The handle; nothing collects between its making and the object holding it. */
#if VM_HEAP_NEW
	handle = (struct web_audio_handle *)(void *)vm_native_new(realm->heap, &web_audio_class, sizeof(*handle));
#else
	handle = vm_heap_alloc(realm->heap, &web_audio_type, sizeof(*handle));
#endif
	if (handle == NULL) {
		web_audio_drop(holds);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	handle->holds = *holds;

	/* Bytes outside the heap count toward its collections from now on. */
	if (holds->bytes != 0U)
		vm_heap_external(realm->heap, (ptrdiff_t)holds->bytes);

	/* The object carries the handle. */
	object = vm_object_of(kept);
	object->kind = VM_KIND_PLATFORM;
#if VM_HEAP_NEW
	vm_write(realm->heap, object, &object->internal, vm_value_cell(handle));
#else
	object->internal = vm_value_cell(handle);
	vm_heap_barrier(realm->heap, &object->cell, handle);
#endif

	/* Succeeded: the handle's object. */
	*result = kept;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Finds the handle of a kind that an object carries, throwing otherwise. */
static int
web_audio_of(
	struct vm_realm *realm,
	vm_value value,
	int kind,
	struct web_audio_handle **handle)
{
	struct web_audio_handle *found;
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* An object. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One the binding made. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One that carries a cell. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The cell is a handle of the kind asked for. */
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &web_audio_class.cell) {
#else
	if (cell->type != &web_audio_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}
	found = (struct web_audio_handle *)cell;
	if (found->holds.kind != kind) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the handle. */
	*handle = found;
	return 0;
}

/* Reads an argument as a number; the script gives numbers, so nothing of the page runs. */
static int
web_audio_number(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	double *number)
{
	int status;

	/* The number. */
	status = vm_to_number(realm, js_argument(args, count, index), number);
	if (status != 0)
		return status;

	/* Succeeded: the number is read. */
	return 0;
}

/* Gives the graph's number of an input or an output: a negative one is every one, and one past them all stays past them. */
static uint32_t
web_audio_port(
	double number)
{
	/* Every output or input. */
	if (number < 0.0)
		return WEBAUDIO_ALL;

	/* A number that is as large as the mark for every one names nothing there is. */
	if (number >= (double)WEBAUDIO_ALL)
		return WEBAUDIO_ALL - 1U;

	/* Reports the number. */
	return (uint32_t)number;
}

/* Gives the script the answer of a call of the graph; a shortage of memory is the engine's to report. */
static int
web_audio_answer(
	int error,
	vm_value *result)
{
	/* Sorts the graph's errors into the numbers the script knows. */
	switch (error) {
	case 0:
		*result = vm_value_int32(WEB_AUDIO_DONE);
		break;
	case ERANGE:
		*result = vm_value_int32(WEB_AUDIO_OUT_OF_RANGE);
		break;
	case EINVAL:
		*result = vm_value_int32(WEB_AUDIO_OTHER_GRAPH);
		break;
	case ENOENT:
		*result = vm_value_int32(WEB_AUDIO_NOT_CONNECTED);
		break;
	default:
		return error;
	}

	/* Succeeded: the answer is given. */
	return 0;
}

/* Gives the script the answer of a call of a parameter's schedule; a shortage of memory is the engine's to report. */
static int
web_audio_param_answer(
	int error,
	vm_value *result)
{
	/* Sorts the schedule's errors into the numbers the script knows. */
	switch (error) {
	case 0:
		*result = vm_value_int32(WEB_AUDIO_DONE);
		break;
	case EBUSY:
		*result = vm_value_int32(WEB_AUDIO_CURVE_IN_THE_WAY);
		break;
	case ERANGE:
		*result = vm_value_int32(WEB_AUDIO_BAD_RANGE);
		break;
	case EINVAL:
		*result = vm_value_int32(WEB_AUDIO_BAD_NUMBER);
		break;
	default:
		return error;
	}

	/* Succeeded: the answer is given. */
	return 0;
}

/* contextOpen(rate, channels, online): a new context of a graph, and the handle of it; an AudioContext's is listed as one that may play. */
static int
web_audio_context_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_context *context;
	struct web_audio_holds holds;
	double rate;
	double channels;
	double online;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The rate, the channels and the kind, which the script checked. */
	status = web_audio_number(realm, args, count, 0, &rate);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &channels);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &online);
	if (status != 0)
		return status;

	/* The context, held once, by the handle. */
	context = NULL;
	status = webaudio_context_create(rate, web_audio_port(channels), &context);
	if (status != 0)
		return status;
	memset(&holds, 0, sizeof(holds));
	holds.kind = WEB_AUDIO_HANDLE_CONTEXT;
	holds.context = context;

	/* An AudioContext is listed from now, so that the page's are counted; its handle owns the entry. */
	if (online != 0.0) {
		holds.playing = web_audio_playing_new(realm, context);
		if (holds.playing == NULL) {
			web_audio_drop(&holds);
			return ENOMEM;
		}
	}
	status = web_audio_wrap(realm, &holds, result);
	if (status != 0)
		return status;

	/* Succeeded: the context's handle. */
	return 0;
}

/* contextRate(context): the rate of the context's graph. */
static int
web_audio_context_rate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: its rate. */
	*result = vm_value_number(handle->holds.context->rate);
	return 0;
}

/* contextFrame(context): the frames the context's graph has computed. */
static int
web_audio_context_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	uint64_t frame;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: the frames. */
	frame = webaudio_graph_frame(handle->holds.context->graph);
	*result = vm_value_number((double)frame);
	return 0;
}

/* contextNumber(context): the number the process gave the context. */
static int
web_audio_context_number(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: its number. */
	*result = vm_value_number((double)handle->holds.context->number);
	return 0;
}

/* contextDestination(context): a handle of the node every sound of the context ends at. */
static int
web_audio_context_destination(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The graph holds its destination. */
	status = web_audio_graph_owned(realm, js_argument(args, count, 0), webaudio_graph_destination, result);
	if (status != 0)
		return status;

	/* Succeeded: the destination's handle. */
	return 0;
}

/* contextListener(context): a handle of the listener the context's panners hear. */
static int
web_audio_context_listener(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The graph holds its listener. */
	status = web_audio_graph_owned(realm, js_argument(args, count, 0), webaudio_graph_listener, result);
	if (status != 0)
		return status;

	/* Succeeded: the listener's handle. */
	return 0;
}

/* Gives a handle of a node the graph of a context holds itself, which owned reports. */
static int
web_audio_graph_owned(
	struct vm_realm *realm,
	vm_value context_value,
	struct webaudio_node *(*owned)(struct webaudio_graph *graph),
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_context *context;
	struct webaudio_node *node;
	struct web_audio_holds holds;
	int status;

	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, context_value, WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* A handle of the node holds the context once more. */
	context = webaudio_context_keep(handle->holds.context);
	node = owned(context->graph);
	memset(&holds, 0, sizeof(holds));
	holds.kind = WEB_AUDIO_HANDLE_NODE;
	holds.context = context;
	holds.node = node;
	status = web_audio_wrap(realm, &holds, result);
	if (status != 0)
		return status;

	/* Succeeded: the node's handle. */
	return 0;
}

/* nodeOpen(context, kind): a new node of the context's graph, and its handle. */
static int
web_audio_node_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	const struct webaudio_kind *kind;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and the kind. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &number);
	if (status != 0)
		return status;
	if (number == (double)WEB_AUDIO_NODE_GAIN) {
		kind = &webaudio_kind_gain;
	} else if (number == (double)WEB_AUDIO_NODE_CONSTANT) {
		kind = &webaudio_kind_constant;
	} else if (number == (double)WEB_AUDIO_NODE_BUFFER_SOURCE) {
		kind = &webaudio_kind_buffer_source;
	} else if (number == (double)WEB_AUDIO_NODE_OSCILLATOR) {
		kind = &webaudio_kind_oscillator;
	} else {
		return EINVAL;
	}

	/* The node, of the kind's own inputs and outputs. */
	status = web_audio_node_new(realm, handle, kind, 0, 0, NULL, result);
	if (status != 0)
		return status;

	/* Succeeded: the node's handle. */
	return 0;
}

/*
 * nodeMake(context, kind, inputs, outputs, setting): a new node of a kind
 * that shapes sound, with that many inputs and outputs, and its handle.  The
 * setting is a delay's longest delay in seconds.
 */
static int
web_audio_node_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	const struct webaudio_kind *kind;
	const void *setting;
	double number;
	double inputs;
	double outputs;
	double longest;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and the numbers, which the script checked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &number);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &inputs);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &outputs);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &longest);
	if (status != 0)
		return status;

	/* Only a delay reads a setting. */
	setting = NULL;
	if (number == (double)WEB_AUDIO_NODE_DELAY) {
		kind = &webaudio_kind_delay;
		setting = &longest;
	} else if (number == (double)WEB_AUDIO_NODE_SPLITTER) {
		kind = &webaudio_kind_splitter;
	} else if (number == (double)WEB_AUDIO_NODE_MERGER) {
		kind = &webaudio_kind_merger;
	} else if (number == (double)WEB_AUDIO_NODE_STEREO_PANNER) {
		kind = &webaudio_kind_stereo_panner;
	} else if (number == (double)WEB_AUDIO_NODE_BIQUAD) {
		kind = &webaudio_kind_biquad;
	} else if (number == (double)WEB_AUDIO_NODE_SHAPER) {
		kind = &webaudio_kind_shaper;
	} else if (number == (double)WEB_AUDIO_NODE_ANALYSER) {
		kind = &webaudio_kind_analyser;
	} else if (number == (double)WEB_AUDIO_NODE_CONVOLVER) {
		kind = &webaudio_kind_convolver;
	} else if (number == (double)WEB_AUDIO_NODE_COMPRESSOR) {
		kind = &webaudio_kind_compressor;
	} else if (number == (double)WEB_AUDIO_NODE_PANNER) {
		kind = &webaudio_kind_panner;
	} else {
		return EINVAL;
	}

	/* The node. */
	status = web_audio_node_new(realm, handle, kind, web_audio_port(inputs), web_audio_port(outputs), setting, result);
	if (status != 0)
		return status;

	/* Succeeded: the node's handle. */
	return 0;
}

/*
 * Makes a node of a context's graph and its handle.
 */
static int
web_audio_node_new(
	struct vm_realm *realm,
	struct web_audio_handle *handle,
	const struct webaudio_kind *kind,
	uint32_t inputs,
	uint32_t outputs,
	const void *setting,
	vm_value *result)
{
	struct webaudio_node *node;
	int status;

	/* The node. */
	node = NULL;
	status = webaudio_node_make(handle->holds.context->graph, kind, inputs, outputs, setting, &node);
	if (status != 0)
		return status;
	status = web_audio_node_give(realm, handle, node, result);
	if (status != 0)
		return status;

	/* Succeeded: the node's handle. */
	return 0;
}

/*
 * Gives a new node of a context's graph its handle, numbered before anything
 * else can read its tag; a node numbered when it was made keeps its number,
 * which another thread may be reading.  The handle holds the node from here.
 */
static int
web_audio_node_give(
	struct vm_realm *realm,
	struct web_audio_handle *handle,
	struct webaudio_node *node,
	vm_value *result)
{
	struct webaudio_context *context;
	struct web_audio_holds holds;
	int status;

	/* Its number. */
	if (node->tag == 0)
		node->tag = portable_atomic_add_fetch(&web_audio_tags, 1, PORTABLE_RELAXED);

	/* The handle holds the context once more, and the node. */
	context = webaudio_context_keep(handle->holds.context);
	memset(&holds, 0, sizeof(holds));
	holds.kind = WEB_AUDIO_HANDLE_NODE;
	holds.context = context;
	holds.node = node;
	status = web_audio_wrap(realm, &holds, result);
	if (status != 0)
		return status;

	/* Succeeded: the node's handle. */
	return 0;
}

/*
 * scriptMake(context, size, inputs, outputs, waits): a new script processor
 * of the context's graph, and its handle.  The script checked the size and
 * the channels; an offline context's waits for its script.
 */
static int
web_audio_script_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct web_audio_handle *made;
	struct webaudio_script_setting setting;
	double size;
	double inputs;
	double outputs;
	double waits;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and the setting. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &size);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &inputs);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &outputs);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &waits);
	if (status != 0)
		return status;
	setting.size = web_audio_port(size);
	setting.inputs = web_audio_port(inputs);
	setting.outputs = web_audio_port(outputs);
	setting.waits = 0;
	if (waits != 0.0)
		setting.waits = 1;

	/* The node, of the kind's own input and output. */
	status = web_audio_node_new(realm, handle, &webaudio_kind_script, 0, 0, &setting, result);
	if (status != 0)
		return status;

	/* The handle keeps the setting, which the buffers of its blocks are checked against. */
	made = NULL;
	status = web_audio_of(realm, *result, WEB_AUDIO_HANDLE_NODE, &made);
	if (status != 0)
		return status;
	made->holds.script_size = setting.size;
	made->holds.script_inputs = setting.inputs;
	made->holds.script_outputs = setting.outputs;

	/* Succeeded: the node's handle. */
	return 0;
}

/*
 * workletMake(context, inputs, outputs, counts, params): a new node of an
 * audio worklet, and its handle.  counts is a list of the channels of each
 * output, or null for the default; params is a list of four numbers for each
 * parameter (its default, its bounds and whether it has a value for each
 * frame).  The script checked them all.
 */
static int
web_audio_worklet_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_worklet_setting setting;
	struct webaudio_param_info *infos;
	vm_value context;
	vm_value counts;
	vm_value params;
	uint32_t *channels;
	float *numbers;
	float *given;
	double inputs;
	double outputs;
	uint32_t number_count;
	uint32_t given_count;
	uint32_t param_count;
	uint32_t index;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The arguments that are read after calls that may collect. */
	context = js_argument(args, count, 0);
	counts = js_argument(args, count, 3);
	params = js_argument(args, count, 4);
	vm_pin_argument(realm->heap, &context);
	vm_pin_argument(realm->heap, &counts);
	vm_pin_argument(realm->heap, &params);

	/* How many inputs and outputs. */
	status = web_audio_number(realm, args, count, 1, &inputs);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &outputs);
	if (status != 0)
		return status;

	/* The parameters' numbers, and the channels of each output when given, in memory of our own. */
	numbers = NULL;
	number_count = 0;
	status = web_audio_floats(realm, &params, &numbers, &number_count);
	if (status != 0)
		return status;
	given = NULL;
	given_count = 0;
	if (counts != VM_VALUE_NULL) {
		status = web_audio_floats(realm, &counts, &given, &given_count);
		if (status != 0) {
			free(numbers);
			return status;
		}
	}

	/* The setting, which the graph copies. */
	param_count = number_count / 4U;
	infos = calloc((size_t)param_count + 1U, sizeof(*infos));
	channels = calloc((size_t)given_count + 1U, sizeof(*channels));
	if (infos == NULL || channels == NULL) {
		status = ENOMEM;
		goto done;
	}
	for (index = 0; index < param_count; index++) {
		infos[index].value = numbers[index * 4U];
		infos[index].least = numbers[index * 4U + 1U];
		infos[index].most = numbers[index * 4U + 2U];
		if (numbers[index * 4U + 3U] != 0.0f)
			infos[index].each_frame = 1;
	}
	for (index = 0; index < given_count; index++)
		channels[index] = web_audio_port(given[index]);
	memset(&setting, 0, sizeof(setting));
	if (counts != VM_VALUE_NULL) {
		setting.counts = channels;
		setting.outputs = given_count;
	}
	setting.params = infos;
	setting.param_count = param_count;
	setting.tag = portable_atomic_add_fetch(&web_audio_tags, 1, PORTABLE_RELAXED);

	/* The node, its handle. */
	handle = NULL;
	status = web_audio_of(realm, context, WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status == 0)
		status = web_audio_node_new(realm, handle, &webaudio_kind_worklet, web_audio_port(inputs), web_audio_port(outputs), &setting, result);

done:
	free(infos);
	free(channels);
	free(numbers);
	free(given);

	/* Succeeded or not: our own memory is let go, and the status tells which. */
	return status;
}

/* workletStart(node): begins the running of a worklet's node, once its processor has been asked for. */
static int
web_audio_worklet_node_start(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* Succeeded: the node runs. */
	webaudio_worklet_start(handle->holds.node);
	return 0;
}

/* workletGone(context, tag): no processor will come for a node, so an offline computing no longer waits for it. */
static int
web_audio_worklet_gone(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double tag;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and the node's number. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &tag);
	if (status != 0)
		return status;

	/* Succeeded: the computing goes on. */
	webaudio_worklet_made(handle->holds.context->graph, (uint32_t)tag);
	webaudio_offline_answered(handle->holds.context);
	return 0;
}

/*
 * scriptStart(node): runs a script processor that has a connection, from an
 * empty ring if it had stopped, and answers 1; 0 for one with no connection
 * or another kind of node.
 */
static int
web_audio_script_start(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_node *node;
	int connected;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	node = handle->holds.node;
	*result = vm_value_int32(0);
	if (node->kind != &webaudio_kind_script)
		return 0;

	/* Whether something goes into it or out of it. */
	connected = 0;
	webaudio_graph_lock(node->graph);
	if (node->incoming != 0 || node->outputs[0].first != NULL)
		connected = 1;
	webaudio_graph_unlock(node->graph);
	if (!connected)
		return 0;

	/* Succeeded: it runs. */
	webaudio_script_start(node);
	*result = vm_value_int32(1);
	return 0;
}

/* scriptWaiting(context): the tag of the script processor whose waiting block is due first, or 0 for none. */
static int
web_audio_script_waiting(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	uint32_t tag;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: the tag. */
	tag = webaudio_script_waiting(handle->holds.context->graph);
	*result = vm_value_number((double)tag);
	return 0;
}

/*
 * scriptTake(node, input buffer, output buffer): silences both buffers,
 * copies the oldest waiting block's input into the first, and gives
 * [number, time]; null when no block waits.
 */
static int
web_audio_script_take(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_script_block block;
	struct vm_object *made;
	float *input[WEBAUDIO_CHANNELS_MAX];
	float *output[WEBAUDIO_CHANNELS_MAX];
	vm_value array;
	vm_value item;
	uint32_t input_given;
	uint32_t output_given;
	uint32_t channel;
	uint32_t size;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The array and its items are read after calls that may collect. */
	array = VM_VALUE_UNDEFINED;
	item = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &item);

	/* The node's handle and the buffers, which the script made to its setting. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	size = handle->holds.script_size;
	status = web_audio_script_planes(realm, js_argument(args, count, 1), handle->holds.script_inputs, size, input, &input_given);
	if (status != 0)
		return status;
	status = web_audio_script_planes(realm, js_argument(args, count, 2), handle->holds.script_outputs, size, output, &output_given);
	if (status != 0)
		return status;

	/* The script writes into silence, and reads silence where the node takes no channel. */
	for (channel = 0; channel < input_given; channel++)
		memset(input[channel], 0, (size_t)size * sizeof(float));
	for (channel = 0; channel < output_given; channel++)
		memset(output[channel], 0, (size_t)size * sizeof(float));

	/* The block. */
	error = webaudio_script_take(handle->holds.node, &block, input);
	if (error == ENOENT) {
		*result = VM_VALUE_NULL;
		return 0;
	}
	if (error != 0)
		return error;

	/* Its number and the time its answer is played at. */
	status = bind_array_create(realm, &made);
	if (status != 0)
		return status;
	array = vm_value_cell(made);
	item = vm_value_number((double)block.number);
	status = vm_property_put_own(realm->heap, &array, vm_value_int32(0), &item, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;
	item = vm_value_number(block.time);
	status = vm_property_put_own(realm->heap, &array, vm_value_int32(1), &item, VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the script has the block. */
	*result = array;
	return 0;
}

/*
 * scriptAnswer(node, number, output buffer): gives a block's answer, and lets
 * an offline computing that waits for it go on.
 */
static int
web_audio_script_answer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	float *output[WEBAUDIO_CHANNELS_MAX];
	const float *answer[WEBAUDIO_CHANNELS_MAX];
	double number;
	uint32_t given;
	uint32_t channel;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle, the block's number and the buffer of the answer. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &number);
	if (status != 0)
		return status;
	status = web_audio_script_planes(realm, js_argument(args, count, 2), handle->holds.script_outputs,
					 handle->holds.script_size, output, &given);
	if (status != 0)
		return status;
	for (channel = 0; channel < given; channel++)
		answer[channel] = output[channel];

	/* The answer, and the computing that may wait for it. */
	webaudio_script_answer(handle->holds.node, (uint64_t)number, answer);
	webaudio_offline_answered(handle->holds.context);

	/* Succeeded: the block is answered. */
	return 0;
}

/*
 * Gives the channels of a buffer of a script processor's block, which must
 * have at least channels of them (one where the node has none) of size frames.
 */
static int
web_audio_script_planes(
	struct vm_realm *realm,
	vm_value value,
	uint32_t channels,
	uint32_t size,
	float **planes,
	uint32_t *given)
{
	struct web_audio_handle *handle;
	struct webaudio_buffer *buffer;
	uint32_t least;
	uint32_t channel;
	int status;

	/* The buffer's handle. */
	handle = NULL;
	status = web_audio_of(realm, value, WEB_AUDIO_HANDLE_BUFFER, &handle);
	if (status != 0)
		return status;
	buffer = handle->holds.buffer;

	/* One that holds the whole of a block. */
	least = channels;
	if (least == 0)
		least = 1;
	if (buffer->channels < least || buffer->channels > WEBAUDIO_CHANNELS_MAX || buffer->length < size)
		return EINVAL;
	for (channel = 0; channel < buffer->channels; channel++)
		planes[channel] = buffer->samples[channel];
	*given = buffer->channels;

	/* Succeeded: the channels are given. */
	return 0;
}

/*
 * mediaMake(context, element): a node that plays a media element's sound into
 * the context's graph, and its handle; 1 for an element whose sound is taken
 * already, 2 for what is no media element.  A window out of its document asks
 * its host nothing, and its node is silent.
 */
static int
web_audio_media_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_node *node;
	struct webaudio_tap *tap;
	struct bind_window *window;
	struct dom_node *found;
	struct dom_element *element;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* A <video> or an <audio>. */
	found = bind_node_of(js_argument(args, count, 1));
	if (found == NULL || found->type != DOM_ELEMENT) {
		*result = vm_value_int32(WEB_AUDIO_MEDIA_OTHER);
		return 0;
	}
	element = (struct dom_element *)found;
	if (element->ns != DOM_NS_HTML || (element->tag != DOM_TAG_VIDEO && element->tag != DOM_TAG_AUDIO)) {
		*result = vm_value_int32(WEB_AUDIO_MEDIA_OTHER);
		return 0;
	}

	/* The tap, and the node that plays it, which holds it from here. */
	tap = NULL;
	error = webaudio_tap_create(&tap);
	if (error != 0)
		return error;
	node = NULL;
	status = webaudio_node_make(handle->holds.context->graph, &webaudio_kind_media, 0, 0, tap, &node);
	if (status != 0) {
		webaudio_tap_release(tap);
		return status;
	}

	/* The element's sound goes to the tap from now on, which the element's media holds too. */
	window = bind_window_of(realm);
	error = 0;
	if (window != NULL && !window->detached && window->host.media_tap != NULL)
		error = window->host.media_tap(window->host.context, element, tap);
	webaudio_tap_release(tap);

	/* An element whose sound was taken keeps it where it is. */
	if (error == EBUSY) {
		webaudio_node_release(node);
		*result = vm_value_int32(WEB_AUDIO_MEDIA_TAKEN);
		return 0;
	}
	if (error != 0) {
		webaudio_node_release(node);
		return error;
	}

	/* Succeeded: the node's handle. */
	status = web_audio_node_give(realm, handle, node, result);
	if (status != 0)
		return status;
	return 0;
}

/* biquadType(node, type): the filter a biquad is, numbered as the specification lists them. */
static int
web_audio_biquad_type(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double type;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle and the type, which the script checked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &type);
	if (status != 0)
		return status;

	/* Succeeded: the biquad is of the type. */
	webaudio_biquad_set_type(handle->holds.node, (enum webaudio_filter)web_audio_port(type));
	return 0;
}

/* biquadResponse(node, frequency, magnitude, phase): a biquad's response at the frequencies, into the two Float32Arrays. */
static int
web_audio_biquad_response(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	float *arrays[3];
	uint32_t frequencies;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node and the arrays' floats. */
	handle = NULL;
	status = web_audio_responses(realm, args, count, &handle, arrays, &frequencies);
	if (status != 0)
		return status;

	/* Succeeded: the response of as many frequencies as all three hold. */
	webaudio_biquad_response(handle->holds.node, arrays[0], arrays[1], arrays[2], frequencies);
	return 0;
}

/* iirResponse(node, frequency, magnitude, phase): an IIR filter's response at the frequencies, into the two Float32Arrays. */
static int
web_audio_iir_response(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	float *arrays[3];
	uint32_t frequencies;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node and the arrays' floats. */
	handle = NULL;
	status = web_audio_responses(realm, args, count, &handle, arrays, &frequencies);
	if (status != 0)
		return status;

	/* Succeeded: the response of as many frequencies as all three hold. */
	webaudio_iir_response(handle->holds.node, arrays[0], arrays[1], arrays[2], frequencies);
	return 0;
}

/*
 * Reads the arguments of a response: the node's handle and the floats of the
 * three Float32Arrays, as many as the shortest holds.  The arrays' bytes are
 * taken as they are now; nothing collects while they are used.
 */
static int
web_audio_responses(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	struct web_audio_handle **handle,
	float **arrays,
	uint32_t *frequencies)
{
	unsigned char *bytes;
	size_t size;
	size_t length;
	unsigned index;
	int found;
	int status;

	/* The node's handle. */
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, handle);
	if (status != 0)
		return status;

	/* The three arrays, which the script checked. */
	length = SIZE_MAX;
	for (index = 0; index < 3U; index++) {
		bytes = NULL;
		size = 0;
		found = js_typed_bytes(js_argument(args, count, index + 1U), &bytes, &size);
		if (!found)
			return EINVAL;
		arrays[index] = (float *)(void *)bytes;
		if (size < length)
			length = size;
	}

	/* Succeeded: the arrays and their frequencies. */
	*frequencies = (uint32_t)(length / sizeof(float));
	return 0;
}

/*
 * convolverBuffer(node, buffer, normalize): gives a convolver a copy of a
 * buffer's sound as its response, evened in loudness when normalize is true,
 * or takes the response away for null.  Gives 0, or 1 for a buffer it cannot
 * take.
 */
static int
web_audio_convolver_buffer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct web_audio_handle *held;
	struct webaudio_buffer *buffer;
	vm_value given;
	double normalize;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* Whether to even the loudness. */
	status = web_audio_number(realm, args, count, 2, &normalize);
	if (status != 0)
		return status;

	/* The node's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* The buffer's, when one is given. */
	buffer = NULL;
	given = js_argument(args, count, 1);
	if (given != VM_VALUE_NULL) {
		held = NULL;
		status = web_audio_of(realm, given, WEB_AUDIO_HANDLE_BUFFER, &held);
		if (status != 0)
			return status;
		buffer = held->holds.buffer;
	}

	/* The response is made ready here, on the script's thread. */
	error = webaudio_convolver_set(handle->holds.node, buffer, normalize != 0.0);
	if (error == EINVAL) {
		*result = vm_value_int32(WEB_AUDIO_RESPONSE_REFUSED);
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: the node has the response. */
	*result = vm_value_int32(WEB_AUDIO_DONE);
	return 0;
}

/* compressorReduction(node): how much a compressor turned the sound down, in decibels. */
static int
web_audio_compressor_reduction(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	float reduction;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* Succeeded: the decibels. */
	reduction = webaudio_compressor_reduction(handle->holds.node);
	*result = vm_value_number((double)reduction);
	return 0;
}

/*
 * iirMake(context, feedforward, feedback): a new IIR filter with the
 * coefficients of the two lists, which the script checked and made of
 * doubles, and its handle.
 */
static int
web_audio_iir_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_coefficients coefficients;
	double *forward;
	double *back;
	vm_value list;
	size_t mark;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The two lists, each read from a pinned slot, as reading may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list);
	list = js_argument(args, count, 1);
	forward = NULL;
	status = web_audio_doubles(realm, &list, &forward, &coefficients.forward_count);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	list = js_argument(args, count, 2);
	back = NULL;
	status = web_audio_doubles(realm, &list, &back, &coefficients.back_count);
	if (status != 0) {
		free(forward);
		return vm_pin_return(realm->heap, mark, status);
	}
	coefficients.forward = forward;
	coefficients.back = back;

	/* The context's handle, found after the reading, and the node, which copies the coefficients. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status == 0)
		status = web_audio_node_new(realm, handle, &webaudio_kind_iir, 0, 0, &coefficients, result);
	free(forward);
	free(back);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the node's handle. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * shaperCurve(node, curve): gives a wave shaper a copy of a curve, a
 * Float32Array or a list of floats the script made, or takes it away for
 * null.  Gives a new Float32Array of the copy, null for none, or 1 for a
 * curve of fewer than 2 points.
 */
static int
web_audio_shaper_curve(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	float *values;
	vm_value given;
	uint32_t length;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The list is read after calls that may collect. */
	given = js_argument(args, count, 1);
	vm_pin_argument(realm->heap, &given);

	/* The node's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* Null takes the curve away. */
	if (given == VM_VALUE_NULL) {
		status = webaudio_shaper_set_curve(handle->holds.node, NULL, 0);
		if (status != 0)
			return status;
		*result = VM_VALUE_NULL;
		return 0;
	}

	/* The points, in memory of our own. */
	values = NULL;
	length = 0;
	status = web_audio_curve_points(realm, &given, &values, &length);
	if (status != 0)
		return status;

	/* A curve is at least a line. */
	error = webaudio_shaper_set_curve(handle->holds.node, values, length);
	if (error == ERANGE) {
		free(values);
		*result = vm_value_int32(WEB_AUDIO_CURVE_SHORT);
		return 0;
	}
	if (error != 0) {
		free(values);
		return error;
	}

	/* The copy the script gives back when it is asked for the curve. */
	status = web_audio_curve_copy(realm, values, length, result);
	free(values);
	if (status != 0)
		return status;

	/* Succeeded: the node has the curve. */
	return 0;
}

/*
 * Reads a curve, a Float32Array or a list the script made, into new memory the
 * caller frees.  The value is in a pinned slot of the caller's.
 */
static int
web_audio_curve_points(
	struct vm_realm *realm,
	vm_value *given,
	float **values,
	uint32_t *length)
{
	unsigned char *bytes;
	float *points;
	size_t size;
	size_t frames;
	int floats;
	int found;
	int status;

	/* A Float32Array is copied from its bytes. */
	frames = 0;
	floats = js_typed_float_values(*given, 32, NULL, 0U, &frames);
	if (!floats) {
		status = web_audio_floats(realm, given, values, length);
		if (status != 0)
			return status;

		/* Succeeded: the points of the list. */
		return 0;
	}
	bytes = NULL;
	size = 0;
	found = js_typed_bytes(*given, &bytes, &size);
	if (!found)
		return EINVAL;
	frames = size / sizeof(float);
	points = calloc(frames + 1U, sizeof(*points));
	if (points == NULL)
		return ENOMEM;
	if (frames != 0U)
		memcpy(points, bytes, frames * sizeof(float));

	/* Succeeded: the points of the array. */
	*values = points;
	*length = (uint32_t)frames;
	return 0;
}

/* Makes a new Float32Array of a curve's points. */
static int
web_audio_curve_copy(
	struct vm_realm *realm,
	const float *values,
	uint32_t length,
	vm_value *result)
{
	vm_value buffer;
	size_t mark;
	int status;

	/* The buffer is read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &buffer);

	/* The bytes in a buffer of the realm. */
	status = js_typed_buffer_from(realm, (const unsigned char *)(const void *)values, (size_t)length * sizeof(float), &buffer);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The view of the whole of it. */
	status = js_typed_floats_over(realm, buffer, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the array. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* shaperOversample(node, times): how many times the rate a wave shaper applies its curve at. */
static int
web_audio_shaper_oversample(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double times;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle and the times, which the script checked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &times);
	if (status != 0)
		return status;

	/* The filters' memory is made as it is first needed. */
	status = webaudio_shaper_set_oversample(handle->holds.node, web_audio_port(times));
	if (status != 0)
		return status;

	/* Succeeded: the node oversamples so. */
	return 0;
}

/* analyserSet(node, size, least, most, smoothing): how an analyser measures, which the script checked. */
static int
web_audio_analyser_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_analysis analysis;
	double size;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle and the settings. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	memset(&analysis, 0, sizeof(analysis));
	status = web_audio_number(realm, args, count, 1, &size);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &analysis.least);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &analysis.most);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &analysis.smoothing);
	if (status != 0)
		return status;
	analysis.size = web_audio_port(size);

	/* The graph takes them. */
	status = webaudio_analyser_set(handle->holds.node, &analysis);
	if (status != 0)
		return status;

	/* Succeeded: the next read uses them. */
	return 0;
}

/*
 * pannerSet(node, model, reference, most, rolloff, inner, outer, outerGain):
 * how a panner turns a sound down with its distance and direction, which the
 * script checked.  The model is the graph's number of the distance model.
 */
static int
web_audio_panner_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_space space;
	double model;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle and the settings. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	memset(&space, 0, sizeof(space));
	status = web_audio_number(realm, args, count, 1, &model);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &space.reference);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &space.most);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &space.rolloff);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 5, &space.inner);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 6, &space.outer);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 7, &space.outer_gain);
	if (status != 0)
		return status;
	space.model = (enum webaudio_distance)web_audio_port(model);

	/* The graph takes them. */
	status = webaudio_panner_set(handle->holds.node, &space);
	if (status != 0)
		return status;

	/* Succeeded: the next quantum uses them. */
	return 0;
}

/*
 * analyserRead(node, array, frequency, bytes): fills an array with the latest
 * sound or its spectrum, as floats or as bytes, up to as many values as it
 * holds.  The script checks a Float32Array; a byte read checks a Uint8Array
 * here, which the script cannot.
 */
static int
web_audio_analyser_read(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	unsigned char *bytes;
	size_t size;
	vm_value array;
	double frequency;
	double byte;
	uint32_t length;
	int found;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle and which reading it is. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &frequency);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &byte);
	if (status != 0)
		return status;
	array = js_argument(args, count, 1);
	if (byte != 0.0) {
		status = js_typed_uint8_check(realm, array);
		if (status != 0)
			return status;
		array = js_argument(args, count, 1);
	}

	/* The array's bytes as they are now, none once it is detached; nothing collects while they are filled. */
	bytes = NULL;
	size = 0;
	found = js_typed_bytes(array, &bytes, &size);
	if (!found)
		return EINVAL;

	/* The reading of the values the array holds. */
	status = 0;
	if (byte != 0.0) {
		length = (uint32_t)size;
		if (frequency != 0.0) {
			status = webaudio_analyser_spectrum_bytes(handle->holds.node, bytes, length);
		} else {
			webaudio_analyser_wave_bytes(handle->holds.node, bytes, length);
		}
	} else {
		length = (uint32_t)(size / sizeof(float));
		if (frequency != 0.0) {
			status = webaudio_analyser_spectrum(handle->holds.node, (float *)(void *)bytes, length);
		} else {
			webaudio_analyser_wave(handle->holds.node, (float *)(void *)bytes, length);
		}
	}
	if (status != 0)
		return status;

	/* Succeeded: the array is filled. */
	return 0;
}

/* nodeTag(node): the process's number of the node. */
static int
web_audio_node_tag(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* Succeeded: its tag. */
	*result = vm_value_number((double)handle->holds.node->tag);
	return 0;
}

/* nodeChannels(node, count, mode, interpretation): sets how the node's inputs take channels. */
static int
web_audio_node_channels(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double channels;
	double mode;
	double how;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle and the settings. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &channels);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &mode);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &how);
	if (status != 0)
		return status;

	/* The graph checks them. */
	status = webaudio_node_set_channels(handle->holds.node, web_audio_port(channels), (enum webaudio_count_mode)web_audio_port(mode),
	    (enum webaudio_interpretation)web_audio_port(how));
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* connect(from, output, to, input): feeds an input of a node from an output of another. */
static int
web_audio_connect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *from;
	struct web_audio_handle *to;
	double output;
	double input;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The two nodes. */
	from = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &from);
	if (status != 0)
		return status;
	to = NULL;
	status = web_audio_of(realm, js_argument(args, count, 2), WEB_AUDIO_HANDLE_NODE, &to);
	if (status != 0)
		return status;

	/* The output and the input. */
	status = web_audio_number(realm, args, count, 1, &output);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &input);
	if (status != 0)
		return status;

	/* The graph checks them and connects. */
	status = webaudio_connect(from->holds.node, web_audio_port(output), to->holds.node, web_audio_port(input));
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* disconnect(from, output, to, input): drops what matches; -1 is every output or input, and a null node every destination. */
static int
web_audio_disconnect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *from;
	struct web_audio_handle *to;
	struct webaudio_node *target;
	vm_value given;
	double output;
	double input;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node connected from. */
	from = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &from);
	if (status != 0)
		return status;

	/* The node connected to, when one is named. */
	target = NULL;
	given = js_argument(args, count, 2);
	if (given != VM_VALUE_NULL) {
		to = NULL;
		status = web_audio_of(realm, given, WEB_AUDIO_HANDLE_NODE, &to);
		if (status != 0)
			return status;
		target = to->holds.node;
	}

	/* The output and the input. */
	status = web_audio_number(realm, args, count, 1, &output);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &input);
	if (status != 0)
		return status;

	/* The graph drops what matches. */
	status = webaudio_disconnect(from->holds.node, web_audio_port(output), target, web_audio_port(input));
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* connectParam(from, output, node, index): feeds a parameter of a node from an output of another. */
static int
web_audio_connect_param(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *from;
	struct webaudio_param *param;
	double output;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node connected from, the parameter and the output. */
	from = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &from);
	if (status != 0)
		return status;
	param = NULL;
	status = web_audio_param_of(realm, args, count, 2, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &output);
	if (status != 0)
		return status;

	/* The graph checks them and connects. */
	status = webaudio_param_connect(from->holds.node, web_audio_port(output), param);
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* disconnectParam(from, output, node, index): drops the connections from an output, or every one, to a parameter. */
static int
web_audio_disconnect_param(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *from;
	struct webaudio_param *param;
	double output;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node connected from, the parameter and the output. */
	from = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &from);
	if (status != 0)
		return status;
	param = NULL;
	status = web_audio_param_of(realm, args, count, 2, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &output);
	if (status != 0)
		return status;

	/* The graph drops what matches. */
	status = webaudio_param_disconnect(from->holds.node, web_audio_port(output), param);
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* Finds the parameter the arguments from index on name: a node's handle and the parameter's place in its kind. */
static int
web_audio_param_of(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct webaudio_param **param)
{
	struct web_audio_handle *handle;
	struct webaudio_param *found;
	double place;
	int status;

	/* The node. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, index), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* The place of the parameter. */
	status = web_audio_number(realm, args, count, index + 1U, &place);
	if (status != 0)
		return status;
	found = webaudio_node_param(handle->holds.node, web_audio_port(place));
	if (found == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the parameter. */
	*param = found;
	return 0;
}

/* paramRead(node, index): the value a script reads of a parameter. */
static int
web_audio_param_read_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	float value;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;

	/* Succeeded: its value. */
	value = webaudio_param_read(param);
	*result = vm_value_number((double)value);
	return 0;
}

/* paramWrite(node, index, value): sets a parameter from the current time on. */
static int
web_audio_param_write_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	double value;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter and the value, which the script made a finite number. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &value);
	if (status != 0)
		return status;

	/* The value, from now on, unless a curve holds the parameter now. */
	status = webaudio_param_write(param, (float)value);
	status = web_audio_param_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* paramRate(node, index, eachFrame): a value for each frame, or one a quantum. */
static int
web_audio_param_rate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	double each_frame;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter and the rate asked for. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &each_frame);
	if (status != 0)
		return status;

	/* Succeeded: the parameter computes so from now on. */
	webaudio_param_set_rate(param, each_frame != 0.0);
	return 0;
}

/* paramInfo(node, index, what): a parameter's default, least or most value, or whether it has a value for each frame. */
static int
web_audio_param_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	double what;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter and what is asked of it. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &what);
	if (status != 0)
		return status;

	/* The fact asked for. */
	if (what == (double)WEB_AUDIO_INFO_DEFAULT) {
		*result = vm_value_number((double)param->info->value);
	} else if (what == (double)WEB_AUDIO_INFO_LEAST) {
		*result = vm_value_number((double)param->info->least);
	} else if (what == (double)WEB_AUDIO_INFO_MOST) {
		*result = vm_value_number((double)param->info->most);
	} else if (what == (double)WEB_AUDIO_INFO_EACH_FRAME) {
		*result = vm_value_boolean(param->info->each_frame);
	} else {
		return EINVAL;
	}

	/* Succeeded: the fact is given. */
	return 0;
}

/* paramEvent(node, index, kind, value, time, constant): adds a change to a parameter's schedule, or drops changes. */
static int
web_audio_param_event(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	double kind;
	double value;
	double time;
	double constant;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter and the change, whose numbers the script checked. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &kind);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &value);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &time);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 5, &constant);
	if (status != 0)
		return status;

	/* The change of its kind. */
	if (kind == (double)WEB_AUDIO_EVENT_SET) {
		status = webaudio_param_set(param, (float)value, time);
	} else if (kind == (double)WEB_AUDIO_EVENT_LINEAR) {
		status = webaudio_param_linear(param, (float)value, time);
	} else if (kind == (double)WEB_AUDIO_EVENT_EXPONENTIAL) {
		status = webaudio_param_exponential(param, (float)value, time);
	} else if (kind == (double)WEB_AUDIO_EVENT_TARGET) {
		status = webaudio_param_target(param, (float)value, time, constant);
	} else if (kind == (double)WEB_AUDIO_EVENT_CANCEL) {
		status = webaudio_param_cancel(param, time);
	} else if (kind == (double)WEB_AUDIO_EVENT_HOLD) {
		status = webaudio_param_hold(param, time);
	} else {
		return EINVAL;
	}
	status = web_audio_param_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* paramCurve(node, index, values, time, span): adds a curve of the script's list of floats to a parameter's schedule. */
static int
web_audio_param_curve(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	vm_value list;
	float *values;
	double time;
	double span;
	uint32_t length;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The list is read after calls that may collect. */
	list = js_argument(args, count, 2);
	vm_pin_argument(realm->heap, &list);

	/* The parameter, the time and the span. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &time);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &span);
	if (status != 0)
		return status;

	/* The points of the list, which the script made. */
	values = NULL;
	length = 0;
	status = web_audio_floats(realm, &list, &values, &length);
	if (status != 0)
		return status;

	/* The curve, of which the graph keeps a copy. */
	status = webaudio_param_curve(param, values, length, time, span);
	status = web_audio_param_answer(status, result);
	free(values);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/*
 * Reads a list of floats the script made into new memory, which the caller
 * frees.  The list is read from a pinned slot of the caller's.
 */
static int
web_audio_floats(
	struct vm_realm *realm,
	vm_value *list,
	float **values,
	uint32_t *length)
{
	double *numbers;
	float *points;
	uint32_t count;
	uint32_t index;
	int status;

	/* The numbers, each of them a float the script made. */
	numbers = NULL;
	status = web_audio_doubles(realm, list, &numbers, &count);
	if (status != 0)
		return status;
	points = calloc((size_t)count + 1U, sizeof(*points));
	if (points == NULL) {
		free(numbers);
		return ENOMEM;
	}
	for (index = 0; index < count; index++)
		points[index] = (float)numbers[index];
	free(numbers);

	/* Succeeded: the points. */
	*values = points;
	*length = count;
	return 0;
}

/*
 * Reads a list of numbers the script made into new memory, which the caller
 * frees.  The list is read from a pinned slot of the caller's; it has its
 * numbers as its own values, so nothing of the page runs.
 */
static int
web_audio_doubles(
	struct vm_realm *realm,
	vm_value *list,
	double **values,
	uint32_t *length)
{
	vm_value item;
	vm_key key;
	double *numbers;
	double number;
	uint32_t count;
	uint32_t index;
	size_t mark;
	int status;

	/* An element is read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &item);

	/* The number of points of the list. */
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_property_get(realm, list, key, &item);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_to_number(realm, item, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (number > (double)INT32_MAX)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	count = (uint32_t)number;

	/* The numbers, which the script made. */
	numbers = calloc((size_t)count + 1U, sizeof(*numbers));
	if (numbers == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	for (index = 0; index < count; index++) {
		status = vm_property_get(realm, list, vm_value_int32((int32_t)index), &item);
		if (status != 0) {
			free(numbers);
			return vm_pin_return(realm->heap, mark, status);
		}
		status = vm_to_number(realm, item, &numbers[index]);
		if (status != 0) {
			free(numbers);
			return vm_pin_return(realm->heap, mark, status);
		}
	}

	/* Succeeded: the numbers. */
	*values = numbers;
	*length = count;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Lets go of the hold an ArrayBuffer had on a buffer's samples; a collection may call it. */
static void
web_audio_buffer_done(
	void *context)
{
	webaudio_buffer_release(context);
}

/* bufferOpen(rate, channels, length): a buffer of silence, or null when there is no memory for it. */
static int
web_audio_buffer_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_buffer *buffer;
	struct web_audio_holds holds;
	double rate;
	double channels;
	double length;
	uint32_t channel_count;
	uint32_t frames;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The rate, the channels and the length, which the script checked. */
	status = web_audio_number(realm, args, count, 0, &rate);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &channels);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &length);
	if (status != 0)
		return status;
	channel_count = web_audio_port(channels);
	frames = web_audio_port(length);

	/* A channel too long to be lent, or bytes that do not fit a size, are memory there is not. */
	*result = VM_VALUE_NULL;
	if (channel_count == 0 || frames > WEB_AUDIO_BUFFER_FRAMES_MAX)
		return 0;
	if ((size_t)frames > SIZE_MAX / sizeof(float) / channel_count)
		return 0;

	/* The samples, held once, by the handle. */
	buffer = NULL;
	status = webaudio_buffer_create(rate, channel_count, frames, &buffer);
	if (status == ENOMEM)
		return 0;
	if (status != 0)
		return status;
	memset(&holds, 0, sizeof(holds));
	holds.kind = WEB_AUDIO_HANDLE_BUFFER;
	holds.buffer = buffer;
	holds.bytes = (size_t)channel_count * frames * sizeof(float);
	status = web_audio_wrap(realm, &holds, result);
	if (status != 0)
		return status;

	/* Succeeded: the buffer's handle. */
	return 0;
}

/* bufferChannel(buffer, channel): a new Float32Array over a channel's samples, which it holds. */
static int
web_audio_buffer_channel(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_buffer *buffer;
	float *samples;
	vm_value lent;
	double number;
	uint32_t channel;
	uint32_t length;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The ArrayBuffer is read after calls that may collect. */
	vm_pin_local(realm->heap, &lent);

	/* The buffer's handle and the channel, which the script checked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_BUFFER, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &number);
	if (status != 0)
		return status;
	buffer = handle->holds.buffer;
	channel = web_audio_port(number);
	if (channel >= buffer->channels)
		return EINVAL;
	samples = buffer->samples[channel];
	length = buffer->length;

	/* The ArrayBuffer holds the buffer until the collector takes it, after which the samples stay for others. */
	(void)webaudio_buffer_keep(buffer);
	status = js_typed_buffer_lend(realm, (unsigned char *)samples, (size_t)length * sizeof(float), web_audio_buffer_done, buffer, &lent);
	if (status != 0) {
		webaudio_buffer_release(buffer);
		return status;
	}

	/* The view of the whole of it. */
	status = js_typed_floats_over(realm, lent, result);
	if (status != 0)
		return status;

	/* Succeeded: the channel's samples. */
	return 0;
}

/*
 * bufferCopy(buffer, channel, array, start, toBuffer): copies where a
 * channel's samples from start and a Float32Array overlap, one way or the
 * other; the two may share bytes.
 */
static int
web_audio_buffer_copy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_buffer *buffer;
	unsigned char *bytes;
	size_t size;
	size_t frames;
	double number;
	double start;
	double to_buffer;
	uint32_t channel;
	uint32_t from;
	size_t copied;
	int found;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The buffer's handle and the numbers, which the script checked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_BUFFER, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &number);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &start);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &to_buffer);
	if (status != 0)
		return status;
	buffer = handle->holds.buffer;
	channel = web_audio_port(number);
	from = web_audio_port(start);
	if (channel >= buffer->channels)
		return EINVAL;

	/* The array's bytes as they are now, none when it was detached; nothing collects before the copy. */
	bytes = NULL;
	size = 0;
	found = js_typed_bytes(js_argument(args, count, 2), &bytes, &size);
	if (!found)
		return EINVAL;

	/* A start past the end of the channel copies nothing. */
	if (from >= buffer->length)
		return 0;

	/* As many frames as both have. */
	frames = size / sizeof(float);
	copied = (size_t)buffer->length - from;
	if (frames < copied)
		copied = frames;
	if (copied == 0U)
		return 0;

	/* Copies them one way or the other. */
	if (to_buffer != 0.0) {
		memmove(buffer->samples[channel] + from, bytes, copied * sizeof(float));
	} else {
		memmove(bytes, buffer->samples[channel] + from, copied * sizeof(float));
	}

	/* Succeeded: the frames are copied. */
	return 0;
}

/* floatsLength(value): the length of a Float32Array, 0 once it was detached, or -1 for another value. */
static int
web_audio_floats_length(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	size_t length;
	int is_floats;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* Reads no element. */
	length = 0;
	is_floats = js_typed_float_values(js_argument(args, count, 0), 32, NULL, 0U, &length);
	if (!is_floats) {
		*result = vm_value_int32(-1);
		return 0;
	}

	/* Succeeded: the length. */
	*result = vm_value_number((double)length);
	return 0;
}

/* sourceStart(node, when, offset, duration): starts a source; a duration below 0 is the whole of a buffer. */
static int
web_audio_source_start(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double when;
	double offset;
	double duration;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The source's handle and the times, which the script checked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &when);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &offset);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &duration);
	if (status != 0)
		return status;
	if (duration < 0.0)
		duration = INFINITY;

	/* The graph starts it once. */
	error = webaudio_source_start_at(handle->holds.node, when, offset, duration);
	if (error == EALREADY) {
		*result = vm_value_int32(WEB_AUDIO_NOT_NOW);
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: it starts. */
	*result = vm_value_int32(WEB_AUDIO_DONE);
	return 0;
}

/* sourceStop(node, when): sets when a started source stops. */
static int
web_audio_source_stop(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double when;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The source's handle and the time, which the script checked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &when);
	if (status != 0)
		return status;

	/* A source not started cannot be stopped. */
	error = webaudio_source_stop(handle->holds.node, when);
	if (error == EINVAL) {
		*result = vm_value_int32(WEB_AUDIO_NOT_NOW);
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: the stop is noted. */
	*result = vm_value_int32(WEB_AUDIO_DONE);
	return 0;
}

/* sourceBuffer(node, buffer): the buffer a buffer source plays, or null for none. */
static int
web_audio_source_buffer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct web_audio_handle *held;
	struct webaudio_buffer *buffer;
	vm_value given;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The source's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* The buffer's, when one is given. */
	buffer = NULL;
	given = js_argument(args, count, 1);
	if (given != VM_VALUE_NULL) {
		held = NULL;
		status = web_audio_of(realm, given, WEB_AUDIO_HANDLE_BUFFER, &held);
		if (status != 0)
			return status;
		buffer = held->holds.buffer;
	}

	/* The node keeps it for itself. */
	webaudio_source_set_buffer(handle->holds.node, buffer);

	/* Succeeded: the buffer is set. */
	return 0;
}

/* sourceLoop(node, loop, start, end): the loop of a buffer source. */
static int
web_audio_source_loop(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double loop;
	double start;
	double end;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The source's handle and the settings. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &loop);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &start);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &end);
	if (status != 0)
		return status;

	/* Succeeded: the loop is set. */
	webaudio_source_set_loop(handle->holds.node, loop != 0.0, start, end);
	return 0;
}

/* waveShape(rate, shape): the wave of one of the four shapes. */
static int
web_audio_wave_shape(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_wave *wave;
	struct web_audio_holds holds;
	double rate;
	double shape;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The rate and the shape, which the script numbers as the graph does. */
	status = web_audio_number(realm, args, count, 0, &rate);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &shape);
	if (status != 0)
		return status;

	/* The wave, held once, by the handle. */
	wave = NULL;
	status = webaudio_wave_shape(rate, (enum webaudio_shape)web_audio_port(shape), &wave);
	if (status != 0)
		return status;
	memset(&holds, 0, sizeof(holds));
	holds.kind = WEB_AUDIO_HANDLE_WAVE;
	holds.wave = wave;
	status = web_audio_wrap(realm, &holds, result);
	if (status != 0)
		return status;

	/* Succeeded: the wave's handle. */
	return 0;
}

/* waveCustom(rate, real, imag, normalize): the wave of two lists of coefficients of one length. */
static int
web_audio_wave_custom(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_wave *wave;
	struct web_audio_holds holds;
	vm_value real_list;
	vm_value imaginary_list;
	float *real;
	float *imaginary;
	uint32_t real_length;
	uint32_t imaginary_length;
	double rate;
	double normalize;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The lists are read after calls that may collect. */
	real_list = js_argument(args, count, 1);
	imaginary_list = js_argument(args, count, 2);
	vm_pin_argument(realm->heap, &real_list);
	vm_pin_argument(realm->heap, &imaginary_list);

	/* The rate and whether the wave is scaled. */
	status = web_audio_number(realm, args, count, 0, &rate);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &normalize);
	if (status != 0)
		return status;

	/* The coefficients. */
	real = NULL;
	real_length = 0;
	status = web_audio_floats(realm, &real_list, &real, &real_length);
	if (status != 0)
		return status;
	imaginary = NULL;
	imaginary_length = 0;
	status = web_audio_floats(realm, &imaginary_list, &imaginary, &imaginary_length);
	if (status != 0) {
		free(real);
		return status;
	}
	if (real_length != imaginary_length) {
		free(real);
		free(imaginary);
		return EINVAL;
	}

	/* The wave, of which the graph keeps a copy of the coefficients. */
	wave = NULL;
	status = webaudio_wave_custom(rate, real, imaginary, real_length, normalize != 0.0, &wave);
	free(real);
	free(imaginary);
	if (status != 0)
		return status;
	memset(&holds, 0, sizeof(holds));
	holds.kind = WEB_AUDIO_HANDLE_WAVE;
	holds.wave = wave;
	status = web_audio_wrap(realm, &holds, result);
	if (status != 0)
		return status;

	/* Succeeded: the wave's handle. */
	return 0;
}

/* sourceWave(node, wave): the wave an oscillator reads. */
static int
web_audio_source_wave(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct web_audio_handle *held;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The oscillator's handle and the wave's. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	held = NULL;
	status = web_audio_of(realm, js_argument(args, count, 1), WEB_AUDIO_HANDLE_WAVE, &held);
	if (status != 0)
		return status;

	/* Succeeded: the node keeps it for itself. */
	webaudio_source_set_wave(handle->holds.node, held->holds.wave);
	return 0;
}

/* offlineStart(context, buffer): computes a context's buffer on a thread of the engine's; the answer is 0 when it began. */
static int
web_audio_offline_start(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct web_audio_handle *held;
	struct web_audio_rendering *rendering;
	struct bind_window *window;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and the buffer's. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	held = NULL;
	status = web_audio_of(realm, js_argument(args, count, 1), WEB_AUDIO_HANDLE_BUFFER, &held);
	if (status != 0)
		return status;

	/* The window that hears of it; one taken out of its document hears nothing. */
	*result = vm_value_int32(WEB_AUDIO_NOT_NOW);
	window = bind_window_of(realm);
	if (window == NULL || window->detached)
		return 0;

	/* The record on the list, and the wake, before a thread can tell anything. */
	rendering = calloc(1, sizeof(*rendering));
	if (rendering == NULL)
		return 0;
	rendering->window = window;
	rendering->host = window->host.context;
	rendering->context = webaudio_context_keep(handle->holds.context);
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0) {
		web_audio_rendering_free(rendering);
		return 0;
	}
	rendering->next = web_audio_renderings;
	web_audio_renderings = rendering;
	wb_static_mutex_unlock(&web_audio_lock);
	webaudio_context_watch(rendering->context, window->host.thread_wake, rendering->host);

	/* The computing; a failure takes the record back. */
	error = webaudio_offline_start(rendering->context, held->holds.buffer);
	if (error != 0) {
		(void)wb_static_mutex_lock(&web_audio_lock);
		web_audio_unlist(rendering);
		wb_static_mutex_unlock(&web_audio_lock);
		web_audio_rendering_free(rendering);
		return 0;
	}

	/* Succeeded: it computes. */
	*result = vm_value_int32(WEB_AUDIO_DONE);
	return 0;
}

/* offlineSuspend(context, frame): asks for a stop before the quantum of a frame. */
static int
web_audio_offline_suspend(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double frame;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and the frame, which the script made a multiple of the quantum below the length. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &frame);
	if (status != 0)
		return status;

	/* The graph's frames it has taken on cannot be stopped at. */
	error = webaudio_offline_suspend(handle->holds.context, (uint64_t)frame);
	if (error == EINVAL) {
		*result = vm_value_int32(WEB_AUDIO_PASSED);
		return 0;
	}
	if (error == EEXIST) {
		*result = vm_value_int32(WEB_AUDIO_ASKED);
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: the stop is asked. */
	*result = vm_value_int32(WEB_AUDIO_DONE);
	return 0;
}

/* offlineResume(context): goes on from a stop; the answer is 0 when it does. */
static int
web_audio_offline_resume(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: whether it goes on. */
	error = webaudio_offline_resume(handle->holds.context);
	if (error != 0) {
		*result = vm_value_int32(WEB_AUDIO_NOT_NOW);
		return 0;
	}
	*result = vm_value_int32(WEB_AUDIO_DONE);
	return 0;
}

/* takeEnded(context): the tag of one source that ended and was not told of yet, or 0 for none. */
static int
web_audio_take_ended(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_node *node;
	uint32_t tag;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* The first of the graph's list, which its owner still holds. */
	node = webaudio_graph_ended(handle->holds.context->graph);
	tag = 0;
	if (node != NULL)
		tag = node->tag;

	/* Succeeded: its number. */
	*result = vm_value_number((double)tag);
	return 0;
}

/* completionEvent(init): this window's OfflineAudioCompletionEvent of the type complete. */
static int
web_audio_completion_event(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value init;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event of its interface and type, from the init the script gave. */
	init = js_argument(args, count, 0);
	status = web_audio_event(realm, "OfflineAudioCompletionEvent", "complete", init, result);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* processingEvent(init): this window's AudioProcessingEvent of the type audioprocess. */
static int
web_audio_processing_event(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value init;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The event of its interface and type, from the init the script gave. */
	init = js_argument(args, count, 0);
	status = web_audio_event(realm, "AudioProcessingEvent", "audioprocess", init, result);
	if (status != 0)
		return status;

	/* Succeeded: the event is made. */
	return 0;
}

/* Makes an event of the table's interface of this name and of this type, as new would make it from the init. */
static int
web_audio_event(
	struct vm_realm *realm,
	const char *name,
	const char *type,
	vm_value init,
	vm_value *result)
{
	vm_value arguments[2];
	vm_value new_target;
	uint32_t number;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = init;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &new_target);
	new_target = realm->new_target;

	/* The interface, and the event's type. */
	status = bind_surface_number(name, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = bind_string(realm, type, &arguments[0]);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The event is made for the interface's own prototype whatever called this. */
	realm->new_target = VM_VALUE_UNDEFINED;
	status = bind_surface_event_make(realm, number, arguments, 2U, result);
	realm->new_target = new_target;
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the event is made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* single(x): a number rounded to single precision, as a float of WebIDL is. */
static int
web_audio_single(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The number. */
	status = web_audio_number(realm, args, count, 0, &number);
	if (status != 0)
		return status;

	/* Succeeded: the number nearest to it that a float holds. */
	*result = vm_value_number((double)(float)number);
	return 0;
}

/* eventTarget(object): makes a new object of the group an event target. */
static int
web_audio_event_target(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value object;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* An object the script has just made. */
	object = js_argument(args, count, 0);
	is_object = vm_value_is_object(object);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Its empty set of listeners. */
	status = bind_event_target_init(realm, vm_object_of(object));
	if (status != 0)
		return status;

	/* Succeeded: it is an event target. */
	return 0;
}

/* attached(): whether the window of the group's host still has its document. */
static int
web_audio_attached(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int attached;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window taken out of its document is detached. */
	window = bind_window_of(realm);
	attached = 0;
	if (window != NULL && !window->detached)
		attached = 1;

	/* Succeeded: the answer. */
	*result = vm_value_boolean(attached);
	return 0;
}

/* Lists a new AudioContext of the realm's window, or a NULL for no memory; its handle owns what is returned. */
static struct web_audio_rendering *
web_audio_playing_new(
	struct vm_realm *realm,
	struct webaudio_context *context)
{
	struct web_audio_rendering *playing;
	struct bind_window *window;
	int error;

	/* The entry, with a hold of its own. */
	playing = calloc(1, sizeof(*playing));
	if (playing == NULL)
		return NULL;
	playing->online = 1;
	playing->context = webaudio_context_keep(context);

	/* One whose window has no document hears nothing and plays nothing. */
	window = bind_window_of(realm);
	if (window == NULL || window->detached)
		return playing;
	playing->window = window;
	playing->host = window->host.context;

	/* It joins the list, which counts it among the page's. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return playing;
	playing->next = web_audio_renderings;
	web_audio_renderings = playing;
	wb_static_mutex_unlock(&web_audio_lock);

	/* Succeeded: the entry is listed. */
	return playing;
}

/* Ends and frees an AudioContext's entry, as its handle goes; NULL does nothing. */
static void
web_audio_playing_free(
	struct web_audio_rendering *playing)
{
	int error;

	/* No entry: an offline context, or a node. */
	if (playing == NULL)
		return;

	/* Off the list and silent, if it was not already. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return;
	web_audio_unlist(playing);
	web_audio_stop(playing);
	wb_static_mutex_unlock(&web_audio_lock);

	/* The hold and the entry. */
	webaudio_context_release(playing->context);
	free(playing);
}

/* Ends an AudioContext's playing without a wait, and its wake; the lock is held and the entry is off the list. */
static void
web_audio_stop(
	struct web_audio_rendering *playing)
{
	/* The thread of the lives takes it apart at its next turn. */
	webaudio_live_close(playing->live);
	playing->live = NULL;
	playing->running = 0;

	/* No wake runs after the watch ends, and nothing of the window is read any more. */
	webaudio_context_watch(playing->context, NULL, NULL);
	playing->window = NULL;
}

/* Opens the live of an AudioContext that has none, held; 0, EINVAL (closed), or the error of the mixer or the live. */
static int
web_audio_live_start(
	struct web_audio_rendering *playing)
{
	struct wb_audio_mixer *mixer;
	struct webaudio_live *live;
	int error;

	/* A context closed, or whose window went, plays no more. */
	if (playing == NULL || playing->window == NULL)
		return EINVAL;
	if (playing->live != NULL)
		return 0;

	/* The mixer the media play into, and a live of the graph played into it. */
	mixer = NULL;
	error = wb_audio_mixer_process(&mixer);
	if (error != 0)
		return error;
	live = NULL;
	error = webaudio_live_open(playing->context, mixer, WEBAUDIO_LIVE_THREADED, &live);
	if (error != 0)
		return error;

	/* The wake, before the thread can tell anything. */
	webaudio_context_watch(playing->context, playing->window->host.thread_wake, playing->host);

	/* The list's readers see the live from here. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0) {
		webaudio_context_watch(playing->context, NULL, NULL);
		webaudio_live_close(live);
		return error;
	}
	playing->live = live;
	wb_static_mutex_unlock(&web_audio_lock);

	/* Succeeded: the context can be run. */
	return 0;
}

/* liveOpen(context): makes the playing of an AudioContext, held; 0, or the error's number. */
static int
web_audio_live_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: whether the playing is there. */
	status = web_audio_live_start(handle->holds.playing);
	*result = vm_value_int32(status);
	return 0;
}

/* liveRun(context, on): plays (1), looked at at once, or holds (0) an AudioContext whose playing was made. */
static int
web_audio_live_run(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct web_audio_rendering *playing;
	double on;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and the way. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &on);
	if (status != 0)
		return status;

	/* One with no playing has nothing to run. */
	playing = handle->holds.playing;
	if (playing == NULL || playing->live == NULL)
		return 0;

	/* The live, and what the list's readers take it for. */
	webaudio_live_run(playing->live, on != 0.0);
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return error;
	playing->running = on != 0.0;
	wb_static_mutex_unlock(&web_audio_lock);

	/* Succeeded: it plays or holds. */
	return 0;
}

/* liveClose(context): ends an AudioContext's playing for good. */
static int
web_audio_live_close(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	if (handle->holds.playing == NULL)
		return 0;

	/* Off the list, so that it counts no more, and silent; its handle frees the entry. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return error;
	web_audio_unlist(handle->holds.playing);
	web_audio_stop(handle->holds.playing);
	wb_static_mutex_unlock(&web_audio_lock);

	/* Succeeded: it is closed. */
	return 0;
}

/*
 * workletOpen(context, offline): makes the worklet of a context: [its handle,
 * the number of the page's end of the worker's pair], or null when none can
 * be made now.
 */
static int
web_audio_worklet_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct web_audio_holds holds;
	struct web_audio_worklets *record;
	struct webaudio_seat *seat;
	struct bind_window *window;
	vm_value values[2];
	uint64_t worker;
	uint64_t stay;
	size_t mark;
	int offline;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context's handle, and the window that may make a worker. */
	*result = VM_VALUE_NULL;
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	window = bind_window_of(realm);
	if (window->detached || window->host.worker == NULL || window->host.worker->open == NULL)
		return 0;

	/* The workers let go end first, which makes room. */
	status = web_audio_worklet_record(window, &record);
	if (status != 0)
		return status;
	web_audio_worklets_drain(record);

	/* The seat, which holds the context from here (the handle may move at a collection). */
	offline = js_argument(args, count, 1) == VM_VALUE_TRUE;
	seat = NULL;
	status = webaudio_seat_open(handle->holds.context, offline, &seat);
	if (status != 0)
		return 0;

	/* The worker; when none can be made, a collection ends those let go, and one more try. */
	worker = 0U;
	stay = 0U;
	status = web_audio_worklet_start(window, seat, &worker, &stay);
	if (status == EAGAIN || status == ENOMEM) {
		vm_heap_collect(realm->heap);
		web_audio_worklets_drain(record);
		status = web_audio_worklet_start(window, seat, &worker, &stay);
	}
	if (status != 0) {
		webaudio_seat_release(seat);
		if (status == EAGAIN || status == ENOMEM)
			return 0;
		return status;
	}

	/* The handle takes the seat over; the object is read after the array is made, so it is held in a slot. */
	memset(&holds, 0, sizeof(holds));
	holds.kind = WEB_AUDIO_HANDLE_SEAT;
	holds.seat = seat;
	holds.worker = worker;
	holds.worklets = record;
	holds.bytes = WEB_AUDIO_SEAT_BYTES;
	record->holds++;
	mark = vm_pin_enter(realm->heap);
	values[0] = VM_VALUE_UNDEFINED;
	values[1] = vm_value_number((double)stay);
	vm_pin_local_values(realm->heap, values, 2U);
	status = web_audio_wrap(realm, &holds, &values[0]);
	if (status == 0)
		status = js_builtin_array(realm, values, 2, result);
	return vm_pin_return(realm->heap, mark, status);
}

/* workletLive(worklet, context): hands the context's playing, when it has one, over to the worklet. */
static int
web_audio_worklet_live(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_live *live;
	struct webaudio_seat *seat;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The worklet's handle, and its context's. */
	*result = VM_VALUE_UNDEFINED;
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_SEAT, &handle);
	if (status != 0)
		return status;
	seat = handle->holds.seat;
	status = web_audio_of(realm, js_argument(args, count, 1), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	if (handle->holds.playing == NULL)
		return 0;

	/* The live, as the list's readers see it; the seat takes it once. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return error;
	live = handle->holds.playing->live;
	wb_static_mutex_unlock(&web_audio_lock);
	webaudio_seat_set_live(seat, live);
	return 0;
}

/* workletEnd(worklet): the page is done with the worklet, whose worker ends; any number of times. */
static int
web_audio_worklet_end(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct bind_window *window;
	uint64_t worker;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The worklet's handle. */
	*result = VM_VALUE_UNDEFINED;
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_SEAT, &handle);
	if (status != 0)
		return status;

	/* The seat's end, and the worker's once. */
	webaudio_seat_end(handle->holds.seat);
	worker = handle->holds.worker;
	handle->holds.worker = 0U;
	window = bind_window_of(realm);
	if (worker != 0U && window->host.worker != NULL && window->host.worker->terminate != NULL)
		window->host.worker->terminate(window->host.worker_context, worker);
	return 0;
}

/*
 * Makes a worker of the window for the worklet of a seat, giving its number
 * and the number of the page's end of its pair.  Returns 0, EAGAIN when the
 * view has too many or the worker was not taken, or ENOMEM.
 */
static int
web_audio_worklet_start(
	struct bind_window *window,
	struct webaudio_seat *seat,
	uint64_t *worker,
	uint64_t *stay)
{
	struct wb_buffer url;
	uint64_t move;
	int started;
	int status;

	/* The worker's number and ends. */
	status = window->host.worker->open(window->host.worker_context, window, worker, stay, &move);
	if (status != 0)
		return status;

	/* Its worklet, under the window's policies, reading URLs against the document's. */
	started = 0;
	wb_buffer_init(&url);
	status = bind_document_url(window->document, 0, &url);
	if (status == 0)
		status = bind_worker_start_worklet(window, *worker, seat, wb_buffer_string(&url), &started);
	wb_buffer_release(&url);
	if (status == 0 && !started)
		status = EAGAIN;
	if (status != 0 && window->host.worker->terminate != NULL)
		window->host.worker->terminate(window->host.worker_context, *worker);
	return status;
}

/*
 * livePosition(context, what): where the sound of an AudioContext is: 0 the
 * seconds heard, 1 the seconds computed and not heard, 2 the performance.now()
 * of its window at that moment, 3 the time of the window's turn (-1 for one
 * closed).  The others are 0 until it plays and once it is closed.
 */
static int
web_audio_live_position(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct web_audio_rendering *playing;
	struct webaudio_live_position position;
	double what;
	double now;
	double passed;
	uint64_t mono;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and what is asked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &what);
	if (status != 0)
		return status;

	/* The time of the turn: the same for every read within one task. */
	playing = handle->holds.playing;
	if (what == (double)WEB_AUDIO_POSITION_TURN) {
		*result = vm_value_number(-1.0);
		if (playing != NULL && playing->window != NULL)
			*result = vm_value_number(playing->window->now);
		return 0;
	}

	/* One that does not play has heard nothing. */
	*result = vm_value_number(0.0);
	if (playing == NULL || playing->window == NULL || playing->live == NULL)
		return 0;

	/* Where the live says it is. */
	webaudio_live_position(playing->live, &position);
	if (what == (double)WEB_AUDIO_POSITION_HEARD) {
		*result = vm_value_number(position.heard);
		return 0;
	}
	if (what == (double)WEB_AUDIO_POSITION_WAITING) {
		*result = vm_value_number(position.waiting);
		return 0;
	}

	/* The window's performance.now() at that moment: the time it reads, less what passed since. */
	now = bind_window_current_time(playing->window);
	mono = wb_os_monotonic_ns();
	passed = 0.0;
	if (mono > position.time_ns)
		passed = (double)(mono - position.time_ns) / 1.0e6;
	now -= passed;
	if (now < 0.0)
		now = 0.0;

	/* Succeeded: the time. */
	*result = vm_value_number(now);
	return 0;
}

/* activated(): whether the page may play: its window has had a user's activation, or the environment allows it anyway. */
static int
web_audio_activated(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int activated;
	int touched;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The environment allows it, or the window was touched. */
	wb_once_run(&web_audio_autoplay_once, web_audio_autoplay_read, NULL);
	window = bind_window_of(realm);
	activated = web_audio_autoplay;
	touched = bind_window_activated(window);
	if (touched)
		activated = 1;

	/* Succeeded: the answer. */
	*result = vm_value_boolean(activated);
	return 0;
}

/* Reads whether the environment allows an AudioContext to play without a user's activation. */
static void
web_audio_autoplay_read(
	void *argument)
{
	const char *value;
	int differs;

	UNUSED_PARAMETER(argument);

	/* Only BROWSER_AUTOPLAY=1 does. */
	value = getenv("BROWSER_AUTOPLAY");
	if (value == NULL)
		return;
	differs = strcmp(value, "1");
	if (differs == 0)
		web_audio_autoplay = 1;
}

/*
 * contextCount(limit): the AudioContexts of the page that are not closed.
 *
 * One the page forgot stays counted until it is collected, which the garbage
 * of small cells alone may never bring: from half of a limit that is given on,
 * a collection is asked for.
 */
static int
web_audio_context_count(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	double limit;
	uint32_t found;
	int error;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_int32(0);

	/* The window's page. */
	window = bind_window_of(realm);
	if (window == NULL || window->detached)
		return 0;

	/* How many the page may have, when the caller says. */
	limit = 0.0;
	if (count >= 1U) {
		error = vm_to_number(realm, args[0], &limit);
		if (error != 0)
			return error;
	}

	/* Those it has. */
	error = web_audio_count_contexts(window->host.context, &found);
	if (error != 0)
		return error;

	/*
	 * Near the limit the forgotten ones are to go: at the next place that
	 * may finalize them, or at once where a collection does that.
	 */
	if (count >= 1U && (double)found >= limit / 2.0) {
#if VM_HEAP_NEW
		vm_heap_want_collect(realm->heap);
#else
		vm_heap_collect(realm->heap);
		error = web_audio_count_contexts(window->host.context, &found);
		if (error != 0)
			return error;
#endif
	}

	/* Succeeded: the count. */
	*result = vm_value_number((double)found);
	return 0;
}

/* Counts the listed contexts of a host that play in real time. */
static int
web_audio_count_contexts(
	const void *host,
	uint32_t *count)
{
	struct web_audio_rendering *rendering;
	uint32_t found;
	int error;

	/* Each of the host's on the list; the lock is not held over a collection, whose finalizers take it. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return error;
	found = 0;
	for (rendering = web_audio_renderings; rendering != NULL; rendering = rendering->next) {
		if (rendering->online && rendering->host == host)
			found++;
	}
	wb_static_mutex_unlock(&web_audio_lock);

	/* Succeeded: how many. */
	*count = found;
	return 0;
}

/*
 * decodeStart(rate, arrayBuffer): takes an ArrayBuffer's bytes, which detaches
 * it, and decodes them on a parse thread into a buffer of the context's rate.
 * The answer is the number of the decoding, 0 for a buffer detached already,
 * or -1 for a value that is no ArrayBuffer.
 */
static int
web_audio_decode_start(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_decoding *decoding;
	struct web_audio_rendering *rendering;
	struct bind_window *window;
	struct vm_object *object;
	unsigned char *bytes;
	vm_value value;
	size_t length;
	size_t room;
	double rate;
	int is_object;
	int detached;
	int found;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The rate, which the script gives from its context. */
	status = web_audio_number(realm, args, count, 0, &rate);
	if (status != 0)
		return status;

	/* The window that hears of it; the script refuses a document that is not fully active before this. */
	window = bind_window_of(realm);
	if (window == NULL || window->detached) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* An ArrayBuffer, and one that still has its bytes. */
	value = js_argument(args, count, 1);
	*result = vm_value_int32(-1);
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_ARRAY_BUFFER)
		return 0;
	*result = vm_value_int32(0);
	detached = js_typed_detached(value);
	if (detached)
		return 0;

	/* Its bytes, which nothing collects before the copy. */
	bytes = NULL;
	length = 0;
	found = js_typed_bytes(value, &bytes, &length);
	if (!found)
		return 0;

	/* The job, with a copy of them. */
	decoding = calloc(1, sizeof(*decoding));
	if (decoding == NULL)
		return ENOMEM;
	room = length;
	if (room == 0U)
		room = 1U;
	decoding->bytes = malloc(room);
	if (decoding->bytes == NULL) {
		free(decoding);
		return ENOMEM;
	}
	if (length != 0U)
		memcpy(decoding->bytes, bytes, length);
	decoding->length = length;
	decoding->rate = rate;
	decoding->job.work = web_audio_decode_work;
	decoding->job.free = web_audio_decode_free;
	decoding->job.ended = web_audio_decode_ended;
	decoding->job.ended_context = decoding;

	/* The entry on the list, of the window that hears of it. */
	rendering = calloc(1, sizeof(*rendering));
	if (rendering == NULL) {
		web_audio_decode_free(&decoding->job);
		return ENOMEM;
	}
	rendering->decoding = decoding;
	rendering->window = window;
	rendering->host = window->host.context;
	decoding->wake = window->host.thread_wake;
	decoding->host = window->host.context;

	/* The bytes are the decoding's from here. */
	js_typed_detach(realm->heap, value);

	/* It joins the list; a lock that cannot be had leaves the script nothing to wait for. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0) {
		web_audio_decode_free(&decoding->job);
		free(rendering);
		return error;
	}
	web_audio_decodings++;
	if (web_audio_decodings == 0U || web_audio_decodings > (uint32_t)INT32_MAX)
		web_audio_decodings = 1U;
	decoding->number = web_audio_decodings;
	rendering->next = web_audio_renderings;
	web_audio_renderings = rendering;
	wb_static_mutex_unlock(&web_audio_lock);

	/* The threads take it; with none to take it, it is done here. */
	decoding->queued = 1;
	error = wb_job_queue(&decoding->job);
	if (error != 0) {
		decoding->queued = 0;
		web_audio_decode_work(&decoding->job);
		web_audio_decode_ended(decoding);
	}

	/* Succeeded: the decoding's number. */
	*result = vm_value_int32((int32_t)decoding->number);
	return 0;
}

/*
 * decodeTake(number): what a decoding of this window came to, which leaves the
 * list: its buffer's handle, or null for a file that cannot be decoded;
 * undefined while it goes on or for a number that is none.
 */
static int
web_audio_decode_take(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_rendering **link;
	struct web_audio_rendering *rendering;
	struct web_audio_decoding *decoding;
	struct web_audio_holds holds;
	struct webaudio_buffer *buffer;
	struct bind_window *window;
	double number;
	uint32_t wanted;
	int done;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The number, and the window's page. */
	status = web_audio_number(realm, args, count, 0, &number);
	if (status != 0)
		return status;
	wanted = web_audio_port(number);
	window = bind_window_of(realm);
	if (window == NULL)
		return 0;

	/* The done decoding of that number leaves the list. */
	error = wb_static_mutex_lock(&web_audio_lock);
	if (error != 0)
		return 0;
	decoding = NULL;
	link = &web_audio_renderings;
	while (*link != NULL) {
		rendering = *link;
		if (rendering->decoding != NULL && rendering->decoding->number == wanted && rendering->host == window->host.context) {
			done = portable_atomic_load(&rendering->decoding->done, PORTABLE_ACQUIRE);
			if (done) {
				*link = rendering->next;
				decoding = rendering->decoding;
				free(rendering);
			}
			break;
		}
		link = &rendering->next;
	}
	wb_static_mutex_unlock(&web_audio_lock);
	if (decoding == NULL)
		return 0;

	/* Its buffer is taken from the job, which goes. */
	buffer = decoding->buffer;
	decoding->buffer = NULL;
	web_audio_decode_drop(decoding);
	*result = VM_VALUE_NULL;
	if (buffer == NULL)
		return 0;

	/* A handle of it. */
	memset(&holds, 0, sizeof(holds));
	holds.kind = WEB_AUDIO_HANDLE_BUFFER;
	holds.buffer = buffer;
	holds.bytes = (size_t)buffer->length * buffer->channels * sizeof(float);
	status = web_audio_wrap(realm, &holds, result);
	if (status != 0)
		return status;

	/* Succeeded: the buffer's handle. */
	return 0;
}

/* bufferInfo(buffer, what): a buffer's rate, channels or length. */
static int
web_audio_buffer_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_buffer *buffer;
	double number;
	uint32_t what;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The buffer's handle and what is asked. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_BUFFER, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &number);
	if (status != 0)
		return status;
	buffer = handle->holds.buffer;
	what = web_audio_port(number);

	/* The answer. */
	if (what == WEB_AUDIO_BUFFER_RATE) {
		*result = vm_value_number(buffer->rate);
	} else if (what == WEB_AUDIO_BUFFER_CHANNELS) {
		*result = vm_value_number((double)buffer->channels);
	} else if (what == WEB_AUDIO_BUFFER_LENGTH) {
		*result = vm_value_number((double)buffer->length);
	}

	/* Succeeded: what was asked. */
	return 0;
}

/* Decodes a decoding's bytes, on a parse thread: a failure leaves no buffer. */
static void
web_audio_decode_work(
	struct wb_job *job)
{
	struct web_audio_decoding *decoding;

	/* The buffer stays NULL for a file that cannot be decoded, and for one asked to stop. */
	decoding = (struct web_audio_decoding *)(void *)job;
	(void)webaudio_decode(decoding->bytes, decoding->length, decoding->rate, &decoding->stop, &decoding->buffer);

	/* The copy of the file is not needed any more. */
	free(decoding->bytes);
	decoding->bytes = NULL;
}

/* Marks a decoding done and wakes its page; the threads' lock is held. */
static void
web_audio_decode_ended(
	void *context)
{
	struct web_audio_decoding *decoding;

	decoding = context;
	portable_atomic_store(&decoding->done, 1, PORTABLE_RELEASE);
	if (decoding->wake != NULL)
		decoding->wake(decoding->host);
}

/* Frees a decoding and what it holds. */
static void
web_audio_decode_free(
	struct wb_job *job)
{
	struct web_audio_decoding *decoding;

	decoding = (struct web_audio_decoding *)(void *)job;
	free(decoding->bytes);
	webaudio_buffer_release(decoding->buffer);
	free(decoding);
}

/* Lets a decoding go without a wait: one that runs stops and is freed by its thread. */
static void
web_audio_decode_drop(
	struct web_audio_decoding *decoding)
{
	portable_atomic_store(&decoding->stop, 1, PORTABLE_RELEASE);
	if (decoding->queued)
		wb_job_drop(&decoding->job);
	else
		web_audio_decode_free(&decoding->job);
}

/* Tells the group of a window that a decoding is done, which posts a task for it; no script of the page runs here. */
static void
web_audio_decoded(
	struct bind_window *window,
	uint32_t number)
{
	struct vm_heap *heap;
	vm_value argument;
	vm_value result;
	size_t mark;

	/* The number is no cell; what the call gives is kept in a slot, as the call may collect after it gave it. */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &result);
	argument = vm_value_number((double)number);

	/* A failure (memory, a script asked to end) loses the news, and nothing else. */
	(void)bind_surface_group_call(window->realm, "BaseAudioContext", "__decoded", &argument, 1U, &result);
	vm_pin_leave(heap, mark);
}
