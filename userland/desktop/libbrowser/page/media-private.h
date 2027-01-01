/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the page's media files share (page/media.c: the engines, the
 * fetching and the pictures; page/media-element.c: the state machine of a
 * media element, HTML's media element algorithms).  Only these files
 * include this header.  Every function runs on the page's (script's)
 * thread; the pictures of a video the view's presenter thread takes from
 * (media->presenting) are the presenter's, not the page's.
 */

#ifndef KEILAND_BROWSER_PAGE_MEDIA_PRIVATE_H
#define KEILAND_BROWSER_PAGE_MEDIA_PRIVATE_H

#include "page/page.h"
#include "page/media-range.h"
#include "page/mse.h"
#include "base/audio.h"
#include "base/ranges.h"
#include "webaudio/tap.h"

#include "userland/desktop/libmedia/media.h"

#include <stddef.h>
#include <stdint.h>

/* The requests of one media's ranges that are out at once (a read that waits, and the read-ahead). */
#define MEDIA_RANGE_REQUESTS	2

/* How a media fetched over HTTP is being read: not known yet, by ranges, whole, or no longer readable. */
#define MEDIA_RANGE_UNKNOWN	0
#define MEDIA_RANGE_RANGES	1
#define MEDIA_RANGE_WHOLE	2
#define MEDIA_RANGE_DEAD	3

/* What the fetching tells the element's network state (media_element_network). */
#define MEDIA_NET_SENT		0	/* a request went out */
#define MEDIA_NET_BYTES		1	/* bytes came */
#define MEDIA_NET_DONE		2	/* nothing more is being fetched */

/*
 * One request of a media's ranges while it is out: the media, the request,
 * and the bytes it asked for.  The loader gives the media_range_arrived
 * callback this record.
 */
struct media_fetch {
	struct page_media *media;
	struct net_request *request;
	uint64_t first;
	uint64_t last;
	int busy;
};

/*
 * One SourceBuffer of a MediaSource the host knows: the number the script
 * has it by, its store, whether it had an initialization segment, the
 * kinds its type names (MEDIA_TYPE_VIDEO, MEDIA_TYPE_AUDIO), and whether
 * its latest append was refused for want of room (told in the log once).
 */
struct media_mse_buffer {
	uint32_t id;
	struct mse_buffer *buffer;
	int has_init;
	unsigned kinds;
	int full;
};

/*
 * The MediaSource attached to a media element: the number the script has
 * it by, its store, its SourceBuffers (in the order added), the duration
 * the MediaSource has (NaN until the first initialization segment or a
 * script sets one), whether its stream was ended, and the engine over its
 * stores: whether it is open, how many SourceBuffers it was opened over,
 * and whether the warning of a SourceBuffer added after that was given.
 * The video's size is that of the first initialization segment with one.
 * The numbers of the SourceBuffers come from next_buffer (from 1, never
 * used twice).  The live range is what setLiveSeekableRange gave, when
 * live_set; it widens the seekable range of a stream of no end.  The
 * element's script thread alone reads and changes it.
 */
struct media_mse {
	uint32_t id;				/* the MediaSource's, from attach */
	struct mse_source *source;
	struct media_mse_buffer buffers[MSE_BUFFERS_MAX];
	unsigned count;
	uint32_t next_buffer;
	double duration;			/* the MediaSource's: NaN until the first init */
	int ended;
	int engine_open;			/* the engine was opened over the buffers then present */
	unsigned engine_buffers;		/* how many buffers the engine reads */
	int warned_late;			/* the console warning of a buffer added after the engine opened */
	int width;				/* the video's size, 0 for none yet */
	int height;
	int live_set;				/* setLiveSeekableRange was called and not cleared */
	double live_start;			/* its range, seconds */
	double live_end;
};

/*
 * How a video's pictures reach the page (page_media's route).  BITMAP: the
 * engine scales each into the element's bitmap (media_engine_picture).  The
 * others take the engine's pictures as they are (media_engine_take): ASK_GPU,
 * the engine was asked for pictures the GPU holds and the ones in the CPU's
 * memory that came before are scaled into the bitmap; LAYER, a picture the
 * GPU holds goes to the view's board and the bitmap is the stand-in the
 * list paints a hole for; ASK_CPU, the engine was asked for pictures in the
 * CPU's memory again and the layer ends at the first; TAKE_CPU, pictures in
 * the CPU's memory, taken and scaled.
 */
enum page_media_route {
	PAGE_MEDIA_BITMAP,
	PAGE_MEDIA_ASK_GPU,
	PAGE_MEDIA_LAYER,
	PAGE_MEDIA_ASK_CPU,
	PAGE_MEDIA_TAKE_CPU
};

/* The pixels a video's bitmap keeps besides its own to draw its pictures into (struct page_media). */
#define MEDIA_SPARES		2

struct page_media;

/*
 * The cell of the page's heap that holds a media element, one for each
 * record (struct page_media), kept alive by media->keep (a root).  It holds
 * the element strongly while the media is busy and weakly otherwise, so an
 * element nothing but the table knows is collected.  It names no record
 * before the record is in the table, nor after the record let its element go.
 */
struct media_keep {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct page_media *media;
};

/*
 * One media element of the page: the element (held by the record's cell, as
 * busy as the media is, and NULL once the record let it go: the record is
 * lost then, and waits for its engine to be given up and to be freed), its
 * location, the request while it is fetched,
 * the bytes it was fetched into (the engine's source reads them), the
 * engine, the state last read from it, the element's picture, whether it
 * is a local file, the controls the list draws over it, and the page.  An http(s) media fetched
 * by ranges also has its block cache, the validator its later requests
 * carry, how its preload attribute asks it to be fetched, whether the
 * first request went, how it is being read (MEDIA_RANGE_*), the answers
 * that came short in a row, and the requests out.  The rest is the
 * element's own state (HTML 4.8.11), changed by the script's thread only.
 */
struct page_media {
	struct dom_element *element;
	/* Whether the element was in its document at the round before (page_media_process pauses one that left it). */
	int connected;
	/* Whether it left its document and is not back, and the page's layout_serial when that was seen: the layout of that time may still hold the element. */
	int left;
	uint32_t left_layout;
	char *location;
	struct net_request *request;
	unsigned char *bytes;
	size_t length;
	struct media_engine *engine;
	struct media_status status;
	struct img_bitmap bitmap;
	/*
	 * The pixels of the pictures before, kept to draw the next one into while committed frames hold the bitmap's (and
	 * the drawn frame the ones before): pixels NULL for none.
	 */
	struct img_bitmap spare[MEDIA_SPARES];
	int local;
	int answered;
	int foreign;
	/* PAGE_CORS_*: how the crossorigin attribute asks for the resource now loading (read once when its fetching starts). */
	int cors;
	/* The redirect of this fetching was told to the policies already (a ranged fetching is redirected at every block). */
	int policy_told;
	/* The controls the page's list was last made again for (media_overlay_moved): shown, usable, paused, muted, size, played, quarter-second tick, and displayed time seconds. */
	int overlay_shown;
	int overlay_usable;
	int overlay_paused;
	int overlay_muted;
	int overlay_width;
	int overlay_height;
	int overlay_played;
	int overlay_quarter;
	long overlay_time_sec;
	long overlay_dur_sec;
	struct media_range *range;
	char *validator;
	unsigned preload;
	int range_started;
	int range_mode;
	unsigned short_answers;
	struct media_fetch fetches[MEDIA_RANGE_REQUESTS];
	struct page *page;

	/* The <track> children the element had when its script side was last told of them. */
	unsigned tracks;

	/* The cues the video's captions show (NULL for none), one allocation with their words after them, and their count. */
	struct layout_caption *captions;
	size_t caption_count;

	/* The cell that keeps the element (a root of the page's heap), NULL once the record let the element go. */
	struct media_keep *keep;
	/* The bytes outside the heap that the heap was told of for the record (media_told_follow). */
	size_t told;
	/* The work under way on the record (a round, an answer of the loader): the element is kept while it is not 0. */
	unsigned held;
	/* &bitmap was given to the layout (stored by its threads, read atomically): a lost record waits until nothing draws it. */
	int shown;
	/* The engine, the fetching and the layer of a lost record were given up. */
	int released;

	/* The element's state. */
	int network_state;		/* BIND_MEDIA_NETWORK_* */
	int ready_state;		/* BIND_MEDIA_HAVE_* */
	int paused;
	int seeking;
	int autoplaying;
	int poster_done;		/* it played or was sought since the load: the poster is shown no more once there is a picture */
	int loaded_data;		/* loadeddata fired since the load */
	int ended_seen;			/* the engine ended and no seek or load came since (the ended attribute) */
	double current_time;		/* the official playback position */
	double seek_next;		/* the time a drag of the controls' track asked for while a seek was under way, sought when it ends; NaN for none */
	int track_resumes;		/* it played when its controls' track was taken, and plays again when the track is let go */
	double cue_at;			/* the next time a text track cue starts or ends, NaN for none */
	double default_start;		/* the default playback start position */
	double duration;		/* NaN unknown, +inf unbounded */
	double playback_rate;
	double default_rate;
	double volume;
	int muted;
	int preserves_pitch;
	int error;			/* BIND_MEDIA_ERR_*, 0 none */
	char *error_message;		/* malloc'd, NULL none */
	int object;			/* srcObject is not null */
	int select_pending;		/* the resource selection waits for the stable state */
	int select_mode;		/* how the choice under way chose (media-element.c's ELEMENT_SELECT_*) */
	int select_next;		/* a <source> child failed: the next is looked for at the stable state */
	int select_waiting;		/* every <source> child failed: one inserted after the pointer is waited for */
	struct dom_node *select_pointer;	/* the child the choice last passed (a root of the heap), NULL before the first */
	unsigned load_serial;
	uint64_t seek_carried_us;	/* when the seek under way was first looked at with the engine done, 0 before */
	uint64_t seeks_asked;		/* engine seeks asked since the engine opened (0 again at each open: the engine's seeked counts from its open) */
	struct wb_ranges played;
	double play_from;		/* start of the range being played, NaN when not playing */
	double told_time;		/* the position of the last timeupdate */
	double start_position;		/* the position the engine stood at before it played */
	int advanced;			/* the position moved since the engine began to play */
	int told_width;
	int told_height;
	double progress_at;		/* the time (seconds, monotonic) of the last progress event */
	double engine_rate;		/* the rate the engine was last given */
	char *current_src;		/* malloc'd, NULL for "" */
	struct wb_audio_source *sound;
	struct media_sound sink;
	struct webaudio_tap *tap;		/* held; the sound goes to it, not the mixer, from then on (NULL for none) */
	struct media_mse *mse;		/* the MediaSource attached, NULL for none */
	int readying;			/* the ready state is being moved (set_ready is under way) */
	uint64_t quality_decoded;	/* the pictures decoded by the engines closed since the load */
	uint64_t quality_dropped;	/* the pictures those engines dropped unseen */

	/*
	 * requestVideoFrameCallback: whether a script waits for new pictures, the number (since the load) of the latest one
	 * told or passed over, its time in the media, when the page saw it (ms, the window's clock), and the pictures the
	 * engines closed since the load took.
	 */
	int frames_wanted;
	uint64_t frame_told;
	double frame_time;
	double frame_seen;
	uint64_t frames_before;

	/* While the page is not seen: when to look again for the next picture let go, in milliseconds; 0 when not known. */
	int let_go_wait;

	/* The video layer: its number in the view's board (0 for none), and how the pictures reach the page (page_media_route). */
	uint32_t layer_id;
	int route;
	/* Whether the page's last list painted the video where a layer could show it, since when it did (and when it stopped), in microseconds. */
	int layer_eligible;
	int64_t eligible_since_us;
	int64_t ineligible_since_us;
	/* The layer was refused (a picture the compositor cannot show), or the decoder gives no pictures the GPU holds: not asked for again until the next engine. */
	int layer_refused;
	int gpu_denied;
	/* The log was told that the video is larger than the largest layer; once until the next engine. */
	int layer_too_large;
	/* The scaler of the pictures in the CPU's memory taken. */
	struct media_scaler *scaler;
	/*
	 * The picture a canvas draws of a presenter's video (page_media_picture): the frame at the video's own size, where it
	 * came from (MEDIA_STILL_*) and the serial of the frame it shows, and its scaler.  pictures counts the pictures the
	 * page took itself (0: none yet).
	 */
	struct img_bitmap still;
	int still_from;
	uint64_t still_serial;
	struct media_scaler *still_scaler;
	uint64_t pictures;
	/*
	 * The video is registered with the view's presenter (its pictures are taken from the engine by that thread and shown
	 * from the board, never by the page), the presenter's route it was last given, and whether the board ever held its
	 * pictures (its layer is then ended with the engine on the layer's side alone, and with the element for good).
	 */
	int presenting;
	/* The count of pictures the layer's slot had posted when the engine was registered (the board's pictures up to it are an earlier engine's). */
	uint64_t board_base;
	int source_route;
	int board;
};

/* The element's state (media-element.c). */
void media_element_init(struct page_media *media);
void media_element_release(struct page_media *media);
int media_element_load(struct page_media *media, int object);
void media_element_resume(struct page_media *media);
int media_element_select_wanted(const struct page_media *media);
void media_element_select_run(struct page_media *media);
void media_element_set_ready(struct page_media *media, int ready);
int media_element_play(struct page_media *media);
void media_element_pause(struct page_media *media);
void media_element_pause_steps(struct page_media *media);
void media_element_seek(struct page_media *media, double seconds, int internal);
void media_element_queue(struct page_media *media, const char *type);
void media_element_settle(struct page_media *media, const char *exception);
void media_element_fail(struct page_media *media, int code, const char *message);
void media_element_duration(struct page_media *media, double duration);
void media_element_follow(struct page_media *media, unsigned before);
void media_element_network(struct page_media *media, int what);
void media_element_volume(struct page_media *media, double volume);
void media_element_mute(struct page_media *media, int muted);
int media_element_rate(struct page_media *media, double rate, int is_default);
void media_element_engine_sync(struct page_media *media);
int media_element_ended(const struct page_media *media);
int media_element_ranges(const struct page_media *media, int which, struct wb_vector *ranges);

/* The MediaSource attached to an element (media-mse.c). */
void media_mse_release(struct page_media *media);
void media_mse_detach(struct page_media *media);
int media_mse_ready_target(const struct page_media *media);
void media_mse_note(struct page_media *media, const struct media_status *status);
void media_mse_failed(struct page_media *media, const struct media_status *status);
int media_mse_ranges(const struct page_media *media, int which, struct wb_vector *ranges);

/* What media.c gives media-element.c and media-mse.c. */
int media_attribute(struct page *page, const struct dom_element *element, const char *name, struct wb_buffer *value);
struct bind_window *media_window(const struct page_media *media);
int media_resolve(struct page_media *media, const char *href, struct wb_buffer *location);
int media_fetch_start(struct page_media *media, const char *location);
void media_blob_start(struct page_media *media, const char *location);
/* Whether the media-src of the element's window refuses a source (reached: where a redirect came to, or NULL); tells of it. */
int media_policy_refused(struct page_media *media, const char *location, const char *reached);
void media_engine_stop(struct page_media *media);
void media_picture_clear(struct page_media *media);
void media_fetch_clear(struct page_media *media);
int media_sound_open(struct page_media *media);
void media_sound_gain(struct page_media *media);
void media_engine_rate(struct page_media *media);
struct page_media *media_find(const struct page *page, const struct dom_element *element);
int media_open_feed(struct page_media *media, const struct media_feed *feed);
void media_status_read(struct page_media *media);
int media_seek_pictured(struct page_media *media);
void media_poster_end(struct page_media *media);

#endif
