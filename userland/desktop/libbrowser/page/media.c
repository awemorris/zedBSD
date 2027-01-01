/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page's media: each <video> and <audio> is a media element (the state
 * machine of page/media-element.c) whose media is played by an engine of
 * libmedia (userland/desktop/libmedia/media.h), which reads and decodes on
 * a thread of its own.  This file fetches and plays what the element chose:
 * a local file is read by its path; an http or https source with the page's
 * loader is fetched by ranges (page/media-range.c: blocks asked with Range
 * requests as the engine reads, the engine reading through the block
 * cache), and a server that ignores ranges is fetched whole; a data: URL is
 * decoded (and an http source without a loader fetched) at once, and the
 * engine reads those bytes from memory.  With a crossorigin attribute the
 * requests are CORS ones, and only answers the document may read are played.
 * What the hardware decodes is asked once for the process, on a thread of
 * its own: the types take VP9 only where it does, and decodingInfo calls
 * what it does power efficient (BROWSER_VP9 chooses).
 * Each engine's sound is a source of the process's mixer, its volume the
 * source's gain.  Each engine's wake wakes the page's thread (page_wake: the loader's own client, or the
 * frame's own thread), which then follows the engines (page_media_process,
 * from the view or the frame's round): the element's state is moved on,
 * when an engine opened the video's size lays the page out again, and when
 * a picture came it is scaled into the element's bitmap (the video's own
 * size, which the layout and the painting take as an <img>'s) and the page
 * is painted again.  The engines go with the page.
 *
 * The page also has the media of the documents of its frames of the same
 * agent.  An element that left its document and was not put back is paused
 * at the next round, after the task that took it out.  An element's media
 * live as long as the element: while the media is busy (loading, seeking,
 * playing) its record keeps the element, and otherwise holds it weakly
 * (struct media_keep), so an element nothing else refers to is collected.
 * The record of a collected element, and of a frame's document whose window
 * went, is lost: its engine and fetching are given up at the next rounds,
 * and it is freed once nothing draws its bitmap (media_lost_settle).
 */

#include "page/media-private.h"
#include "bind/internal.h"
#include "base/media-type.h"
#include "base/os-file.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "net/net.h"
#include "view/video.h"

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/media-decoder.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Whether the hardware is asked where BROWSER_VP9 says nothing; 0 asks nothing and keeps every page at H.264. */
#ifdef __ZEDBSD__
#define MEDIA_VP9_DEFAULT	1
#else
#define MEDIA_VP9_DEFAULT	0
#endif

/* The VP9 size answered for BROWSER_VP9=1 on a device that refuses VP9. */
#define MEDIA_VP9_FORCED_SIZE	4096U

/* The deepest element nesting the walk descends (the parser caps nesting too). */
#define MEDIA_DEPTH		512

/* The size of a <video> without a picture yet (HTML's default object size). */
#define MEDIA_DEFAULT_WIDTH	300
#define MEDIA_DEFAULT_HEIGHT	150

/* The controls' bar (ws121-p006): its height's share of the video and its limits, in the video's pixels. */
#define MEDIA_BAR_SHARE		8
#define MEDIA_BAR_MIN		20
#define MEDIA_BAR_MAX		48

/* The bar's colours (0xAARRGGBB): its ground, its marks, the time played. */
#define MEDIA_BAR_GROUND	0x96000000U
#define MEDIA_BAR_MARK		0xffffffffU
#define MEDIA_BAR_PLAYED	0xff3d8bfdU
#define MEDIA_BAR_TRACK		0xff8a8f98U

/* The <audio controls> pill geometry (CSS pixels) and light/dark colours (0xAARRGGBB). */
#define MEDIA_AUDIO_BAR_HEIGHT		54
#define MEDIA_AUDIO_PLAY_END		47
#define MEDIA_AUDIO_PLAY_X		22
#define MEDIA_AUDIO_PLAY_WIDTH		10
#define MEDIA_AUDIO_PLAY_HALF		6
#define MEDIA_AUDIO_TIME_X		47
#define MEDIA_AUDIO_TRACK_X_FULL	129
#define MEDIA_AUDIO_TRACK_X_SHORT	90
#define MEDIA_AUDIO_TRACK_RIGHT		90
#define MEDIA_AUDIO_TRACK_RADIUS	2
#define MEDIA_AUDIO_VOL_OFFSET		66
#define MEDIA_AUDIO_VOL_HIT_LEFT	78
#define MEDIA_AUDIO_VOL_HIT_RIGHT	38
#define MEDIA_AUDIO_KEY_SEEK_S		5.0
#define MEDIA_AUDIO_MARK		0xff000000U
#define MEDIA_AUDIO_MARK_OFF		0xffa8a9aaU
#define MEDIA_AUDIO_TRACK		0xff585959U
#define MEDIA_AUDIO_TRACK_OFF		0xffc0c2c3U
#define MEDIA_AUDIO_PLAYED		0xff000000U
#define MEDIA_AUDIO_TEXT		0xde000000U
#define MEDIA_AUDIO_TEXT_OFF		0xff757575U
#define MEDIA_AUDIO_MARK_DARK		0xffffffffU
#define MEDIA_AUDIO_MARK_DARK_OFF	0xff80868bU
#define MEDIA_AUDIO_TRACK_DARK		0xff9aa0a6U
#define MEDIA_AUDIO_TRACK_DARK_OFF	0xff5f6368U
#define MEDIA_AUDIO_PLAYED_DARK		0xffffffffU
#define MEDIA_AUDIO_TEXT_DARK		0xdeffffffU
#define MEDIA_AUDIO_TEXT_DARK_OFF	0xff9aa0a6U

/* Computed regions of an <audio controls> bar in unzoomed CSS pixels. */
struct media_audio_layout {
	int bar_top;
	int bar_height;
	int mid_y;
	int play_end;
	int time_mode;
	int time_x;
	int track_x;
	int track_width;
	int volume_shown;
	int volume_x;
	int volume_hit_left;
	int volume_hit_right;
};

/*
 * Where a point of the page is on an <audio>'s controls, in unzoomed CSS
 * pixels from the top left of its content box, and the size of that box.
 */
struct media_audio_point {
	double x;
	double y;
	double width;
	double height;
};

/*
 * Where a point of the page is on a <video>'s picture, for its controls.
 *
 * All is in the picture's own pixels, the ones the controls are laid out in
 * (page_media_overlay); x and y may be outside the picture, which need not
 * fill the video's box.
 */
struct media_video_point {
	double x;
	double y;
	int width;
	int height;
};

/* The largest media fetched whole (a file a server does not give by ranges, and a data: URL). */
#define MEDIA_BODY_MAX		((size_t)64 * 1024U * 1024U)

/* How many answers in a row may come short of what was asked before the block's fetch is given up. */
#define MEDIA_RANGE_SHORT_MAX	16U

/* The longest validator kept (a longer one is not sent). */
#define MEDIA_VALIDATOR_MAX	200U

/* The longest Origin line a request of a media with the crossorigin attribute adds, with its NUL. */
#define MEDIA_CORS_LINE_MAX	(BIND_ORIGIN_TEXT_MAX + 16U)

/* How long a video stays where a layer could show it (or where one could not) before the page asks for a layer (or gives it up), in microseconds. */
#define MEDIA_LAYER_HOLD_US	1000000

/* How long a seek of a video waits for its first picture to come to the screen before it ends without it (microseconds), and how often it looks while the engine has done the seek (milliseconds). */
#define MEDIA_SEEK_PICTURE_US	2000000U
#define MEDIA_SEEK_POLL_MS	10

/* Where a video's still came from (page_media.still_from): none, or the presenter's board. */
#define MEDIA_STILL_NONE	0
#define MEDIA_STILL_BOARD	2

/* How long after a page's media was last heard its timers are still kept on time, in microseconds (a player between two tracks, or one that stopped a moment). */
#define MEDIA_SOUNDED_HOLD_US	30000000

/*
 * How often a playing media that draws no picture is looked after (milliseconds).  A video of a page that is not seen
 * is looked at again sooner, at its next picture's time, but no sooner than the least.
 */
#define MEDIA_IDLE_POLL_MS	250
#define MEDIA_LET_GO_LEAST_MS	10

/* How long one round spends giving up the engines of lost records before the others wait for the next (microseconds). */
#define MEDIA_LOST_BUDGET_US	4000

/*
 * The pictures an engine of a video keeps decoded ahead and for reference, by
 * which its memory is estimated (its library does not tell it): each a byte and
 * a half a pixel.
 */
#define MEDIA_ENGINE_PICTURES	10U

/*
 * How many media outside the document with nothing to do are left to the heap's
 * own time to collect.  Their engines have threads, decoders and connections, of
 * which a machine has few, and which no count of bytes tells of.
 */
#define MEDIA_IDLE_LEAST	16U

/* What an element's preload attribute asks: nothing until played, the start (and the end where the index lies), or ahead too. */
#define MEDIA_PRELOAD_NONE	0U
#define MEDIA_PRELOAD_METADATA	1U
#define MEDIA_PRELOAD_AUTO	2U

#if VM_HEAP_NEW
/* A media keep cell begins with the header and tied-object slot of a native body. */
_Static_assert(offsetof(struct media_keep, cell) == offsetof(struct vm_native, cell), "media_keep begins with its cell header");
_Static_assert(offsetof(struct media_keep, native_object) == offsetof(struct vm_native, object), "media_keep native_object matches struct vm_native.object");
#endif

static int media_thread_start(void *context, const char *name, void (*run)(void *argument), void *argument, void **thread);
static void media_thread_join(void *context, void *thread);
static void media_keep_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if !VM_HEAP_NEW
static void media_keep_visit(struct vm_heap *heap, struct vm_cell *cell);
static void media_keep_clear(struct vm_heap *heap, struct vm_cell *cell);
static void media_keep_update(struct vm_heap *heap, struct vm_cell *cell);
#endif

/*
 * How the engines' threads are made: through the program's threads
 * (base/thread.h), each named browser-media.  The table is constant and
 * lives as long as the program.
 */
static const struct media_threads media_threads = {
	"browser-media",
	NULL,
	media_thread_start,
	media_thread_join
};

#if VM_HEAP_NEW
/*
 * The shared native body class of a record's hold on its element: a fixed cell
 * kept alive by media->keep (a root).  The table is constant and lives as long
 * as the program.
 */
static const struct vm_native_class media_keep_class = {
	{ "media-keep", media_keep_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	NULL,
	NULL,
	0U
};
#else
/*
 * The cell type of a record's hold on its element: made old and never moved,
 * as media->keep is a root the record removes by its address.  The table is
 * constant and lives as long as the program.
 */
static const struct vm_cell_type media_keep_type = { "media-keep", media_keep_trace, NULL, VM_CELL_PRETENURE };

/*
 * The weak part of a record's cell: the heap's calls that keep the <source>
 * the choice passed with its element and drop the element nothing reaches.
 * The table is constant and lives as long as the program.
 */
static const struct vm_weak_type media_keep_weak = {
	media_keep_visit, media_keep_clear, media_keep_update
};
#endif

/*
 * libmedia's log is the process's, read by every engine's thread: it is set
 * once, by the first page made, and the once orders that for the rest.
 */
static struct wb_once media_log_once = WB_ONCE_INIT;

/* 1 when BROWSER_VP9=1 asks for VP9 to be taken whatever the device says; set before the thread that asks starts. */
static int media_vp9_forced;

/* 1 when the thread that asks the hardware asks about VP9 too (BROWSER_VP9=0 does not); set before it starts. */
static int media_vp9_asked;

#if VM_HEAP_NEW
static void media_element_lost(void *record);
#endif
static int media_busy(const struct page_media *media);
static void media_lose(struct page *page, struct page_media *media);
static void media_heavy_release(struct page *page, struct page_media *media);
static void media_free(struct page *page, struct page_media *media);
static void media_drop(struct page *page, size_t index);
static void media_lost_settle(struct page *page);
static size_t media_bitmap_bytes(const struct img_bitmap *bitmap);
static size_t media_bytes(const struct page_media *media);
static void media_told_follow(struct page *page, struct page_media *media);
#if VM_HEAP_NEW
static void media_idle_settle(struct page *page);
#endif
static int media_lost_drawn(const struct page_media *media);
static int media_lost_held(const struct page *page, const struct page_media *media);
static void media_round(struct page *page, struct page_media *media);
static void media_arrived_answer(struct page_media *media, struct net_request *request);
static void media_range_answer(struct page_media *media, struct media_fetch *fetch, struct net_request *request);
static int media_walk(struct page *page, struct dom_node *node, int depth);
static int media_walk_frame(struct page *page, struct dom_element *element, int depth);
static int media_walk_frames(struct page *page);
static void media_resume_known(struct page *page);
static int media_add(struct page *page, struct dom_element *element, struct page_media **added);
static void media_tracks_note(struct page_media *media);
static void media_start(struct page_media *media, const unsigned char *bytes, size_t length);
static void media_start_bytes(struct page_media *media);
static int media_given_wanted(const struct page_media *media);
static void media_given(struct page_media *media);
static int media_open_engine(struct page_media *media, const char *path, const struct media_source *source);
static int media_wants_play(struct page_media *media);
static void media_sound_close(struct page_media *media);
static void media_tap_attach(struct page_media *media);
static void media_tap_follow(const struct page_media *media);
static size_t media_sink_write(void *context, const int16_t *frames, size_t count);
static uint64_t media_sink_heard(void *context);
static void media_sink_flush(void *context);
static void media_sink_start(void *context);
static void media_sink_stop(void *context);
static media_wake_function media_waker(const struct page_media *media);
static void media_wake(void *context);
static void media_arrived(void *context, struct net_request *request);
static int media_range_prepare(struct page_media *media);
static char *media_validator_copy(const char *text, size_t length);
static int media_range_free_slot(const struct page_media *media);
static int media_range_idle(const struct page_media *media);
static void media_range_begin(struct page_media *media);
static void media_range_pump(struct page_media *media);
static int media_range_send(struct page_media *media, uint64_t first, uint64_t last);
static void media_range_arrived(void *context, struct net_request *request);
static void media_range_first_answer(struct page_media *media, const struct net_response *response, int error);
static void media_range_later_answer(struct page_media *media, struct media_fetch *fetch, const struct net_response *response, int error);
static void media_range_store(struct page_media *media, uint64_t first, uint64_t last, const struct net_response *response);
static void media_range_open(struct page_media *media, uint64_t total);
static void media_range_give_up(struct page_media *media);
static int media_range_content_range(const struct net_response *response, uint64_t *first, uint64_t *last, uint64_t *total);
static void media_range_pick_validator(struct page_media *media, const struct net_response *response);
static int media_response_header(const struct net_response *response, const char *name, const char **value, size_t *length);
static int media_equal_nocase(const char *text, size_t length, const char *lower);
static int media_digits(const char *text, size_t count, int64_t *value);
static int media_read_at(void *context, uint64_t offset, void *data, size_t size);
static int media_follow(struct page_media *media, unsigned before);
static uint64_t media_frame_count(const struct page_media *media, double *time);
static void media_frames_want(struct page_media *media, int wanted);
static void media_frame_note(struct page_media *media);
static void media_source_add(struct page_media *media);
static void media_source_remove(struct page_media *media);
static void media_source_sync(struct page_media *media);
static int media_present_events(struct page_media *media, unsigned events);
static int media_present(struct page_media *media);
static int media_follow_take(struct page_media *media);
static void media_picture_let_go(struct page_media *media);
static int media_sounds(const struct page_media *media);
static int media_cue_wait(const struct page_media *media);
static int media_take_gpu(struct page_media *media, struct media_frame *frame);
static int media_take_cpu(struct page_media *media, struct media_frame *frame);
static int media_picture_done(struct page_media *media);
static void media_poster_changed(struct page_media *media);
static uint32_t *media_target(struct page_media *media);
static void media_spares_release(struct page_media *media);
static void media_target_done(struct page_media *media, const uint32_t *pixels);
static int media_size_follow(struct page_media *media);
static int media_sound_box(struct page_media *media);
static void media_route_update(struct page_media *media);
static void media_layer_demote(struct page_media *media, int route);
static void media_layer_end(struct page_media *media);
static void media_sized_layout(struct page_media *media);
static void media_layer_refuse(struct page_media *media);
static void media_log_line(void *context, const char *line);
static int media_overlay_moved(struct page_media *media);
static int media_captions_same(const struct layout_caption *first, const struct layout_caption *second, size_t count);
static int media_overlay_played(const struct page_media *media, int width, int bar);
static int media_is_audio(const struct dom_element *element);
static int media_audio_usable(const struct page_media *media);
static void media_audio_geometry(int width, int height, struct media_audio_layout *layout);
static int media_audio_played(const struct page_media *media, int track_width);
static long media_audio_seconds(double value);
static void media_audio_format_time(long seconds, char *buffer, size_t capacity);
static size_t media_audio_volume_icon(struct layout_overlay_rect *rects, size_t count, size_t capacity, int x, int mid_y, int muted, uint32_t color);
static size_t media_audio_overlay(const struct page_media *media, int width, int height, int dark, struct layout_overlay_rect *rects, size_t capacity, struct layout_overlay_text *text);
static int media_audio_click(struct page *page, struct page_media *media, struct dom_element *element, int x, int y);
static int media_audio_point_at(struct page *page, const struct dom_element *element, int x, int y, struct media_audio_point *point);
static int media_track_at(struct page *page, const struct page_media *media, int x, int y, int inside, double *fraction);
static void media_track_take(struct page_media *media, double fraction);
static void media_track_move(struct page_media *media, double fraction);
static void media_track_leave(struct page_media *media);
static double media_shown_time(const struct page_media *media);
static int media_audio_box_size(struct page_media *media, int *width, int *height);
static size_t media_overlay_add_rounded(struct layout_overlay_rect *rects, size_t count, size_t capacity, int x, int y, int width, int height, uint32_t color, int radius);
static int media_origin_clean(const struct page_media *media);
static const struct bind_origin *media_document_origin(const struct page_media *media);
static const struct img_bitmap *media_still_frame(struct page_media *media, const struct media_frame *frame, int from, uint64_t serial);
static const struct img_bitmap *media_still_board(struct page_media *media);
static int media_cors_send(const struct page_media *media, struct net_send *send, char *lines, size_t size);
static int media_cors_refused(const struct page_media *media, const struct net_response *response, int error);
static void media_note_origin(struct page_media *media, const struct net_response *response);
static int media_policy_hops(const struct page_media *media, struct net_send *send, struct wb_buffer *rules);
static int media_policy_answered(struct page_media *media, const struct net_request *request, int error);
static void media_note_origin_url(struct page_media *media, const char *url, int origin_changes);
static int media_bar_height(int height);
static int media_bar_button(const struct dom_element *element, int width, int bar);
static int media_track_width(const struct dom_element *element, int width, int bar);
static size_t media_fullscreen_sign(struct layout_overlay_rect *rects, size_t count, size_t capacity, int x, int y, int bar, int inward);
static int media_video_point_at(struct page *page, const struct dom_element *element, int x, int y, struct media_video_point *point);
static size_t media_overlay_add(struct layout_overlay_rect *rects, size_t count, size_t capacity, int x, int y, int width, int height, uint32_t color);
static void media_state_fill(const struct page_media *media, struct bind_media *state);
static void media_log_start(void *argument);
static void media_hardware_start(void);
static void media_hardware_ask(void *argument);
static void media_hardware_log(const char *codec, const struct media_codec_support *support, uint64_t taken_ns);

/*
 * Starts a page's table of media empty, and sends libmedia's log lines to
 * standard error as "BROWSER MEDIA" lines (for the tests).
 */
void
page_media_init(
	struct page *page)
{
	/* No media yet. */
	wb_vector_init(&page->media, sizeof(struct page_media *));

	/* No element that shows a document was met. */
	wb_vector_init(&page->media_frames, sizeof(struct dom_element *));

	/* libmedia's log, once for the process (pages are made on several threads at once). */
	wb_once_run(&media_log_once, media_log_start, NULL);
}

/*
 * Reads an HTTP date of the preferred form ("Sun, 06 Nov 1994 08:49:37
 * GMT", RFC 9110 5.6.7) into seconds since 1970; 0 for another form
 * (the obsolete forms are not read, which only means a validator is not
 * made of them and a document has no Last-Modified time).
 *
 * Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
 * Date Algorithms" (2021-09-01), days_from_civil,
 * https://howardhinnant.github.io/date_algorithms.html, donated to the
 * public domain by its author.
 * Unlike the source, the era is a plain division: a year before 1970 is
 * refused first.
 */
int
page_http_date(
	const char *text,
	size_t length,
	int64_t *seconds)
{
	static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
	int64_t day;
	int64_t year;
	int64_t hour;
	int64_t minute;
	int64_t second;
	int64_t month;
	int64_t days;
	int64_t era;
	int64_t year_of_era;
	int64_t day_of_year;
	int matches;
	int index;

	/* The fixed layout: 29 characters. */
	if (length != 29U)
		return 0;
	if (text[3] != ',' || text[4] != ' ')
		return 0;
	if (text[7] != ' ' || text[11] != ' ' || text[16] != ' ')
		return 0;
	if (text[19] != ':' || text[22] != ':' || text[25] != ' ')
		return 0;
	matches = media_equal_nocase(text + 26, 3U, "gmt");
	if (!matches)
		return 0;

	/* The numbers. */
	matches = media_digits(text + 5, 2U, &day);
	if (!matches)
		return 0;
	matches = media_digits(text + 12, 4U, &year);
	if (!matches)
		return 0;
	matches = media_digits(text + 17, 2U, &hour);
	if (!matches)
		return 0;
	matches = media_digits(text + 20, 2U, &minute);
	if (!matches)
		return 0;
	matches = media_digits(text + 23, 2U, &second);
	if (!matches)
		return 0;
	if (day < 1 || day > 31 || year < 1970)
		return 0;
	if (hour > 23 || minute > 59 || second > 60)
		return 0;

	/* The month's name. */
	month = 0;
	for (index = 0; index < 12; index++) {
		if (memcmp(text + 8, months + index * 3, 3U) == 0)
			month = index + 1;
	}
	if (month == 0)
		return 0;

	/* The days since 1970 (the proleptic Gregorian calendar, the year starting in March). */
	if (month <= 2)
		year--;
	era = year / 400;
	year_of_era = year - era * 400;
	if (month > 2)
		day_of_year = (153 * (month - 3) + 2) / 5 + day - 1;
	else
		day_of_year = (153 * (month + 9) + 2) / 5 + day - 1;
	days = era * 146097 + year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year - 719468;

	/* Succeeded: the seconds since 1970. */
	*seconds = days * 86400 + hour * 3600 + minute * 60 + second;
	return 1;
}

/*
 * Sends libmedia's log lines to media_log_line, then asks the hardware what
 * it decodes (wb_once_run of page_media_init's).
 */
static void
media_log_start(
	void *argument)
{
	/* No argument. */
	(void)argument;

	/* The library's log. */
	media_set_log(media_log_line, NULL);

	/* What the hardware decodes, logged like the rest. */
	media_hardware_start();
}

/*
 * Asks the hardware what it decodes of H.264 and VP9, on a thread of its
 * own, once for the process.  Until it answers, the types say VP9 is not
 * taken and nothing is power efficient, and no question waits for it.
 * BROWSER_VP9=0 asks about H.264 only; BROWSER_VP9=1 asks about both and
 * takes VP9 even where the device refuses it, so that the failing path can
 * be run; with BROWSER_VP9 unset a build that does not ask about VP9 asks
 * nothing.
 */
static void
media_hardware_start(void)
{
	static struct wb_thread thread;
	const char *setting;
	int ask;
	int same;

	/* What the build asks, or what the environment says instead. */
	ask = MEDIA_VP9_DEFAULT;
	media_vp9_asked = MEDIA_VP9_DEFAULT;
	setting = getenv("BROWSER_VP9");
	if (setting != NULL) {
		same = strcmp(setting, "0");
		if (same == 0) {
			ask = 1;
			media_vp9_asked = 0;
		}
		same = strcmp(setting, "1");
		if (same == 0) {
			ask = 1;
			media_vp9_asked = 1;
			media_vp9_forced = 1;
		}
	}
	if (ask == 0)
		return;

	/* The thread lives as long as the process and nothing waits for it; where it cannot start, VP9 stays refused. */
	(void)wb_thread_start("media-hardware", 0U, media_hardware_ask, NULL, &thread);
}

/* The thread: the hardware's answers become the types' and decodingInfo's, and are logged. */
static void
media_hardware_ask(
	void *argument)
{
	struct media_codec_support codecs[2];
	size_t count;
	uint32_t width;
	uint32_t height;
	uint64_t started;
	uint64_t taken_ns;
	int error;

	/* No argument. */
	(void)argument;

	/* H.264, and VP9 where it is asked about, in one question. */
	memset(codecs, 0, sizeof(codecs));
	codecs[0].codec = MEDIA_CODEC_H264;
	codecs[1].codec = MEDIA_CODEC_VP9;
	count = 1U;
	if (media_vp9_asked != 0)
		count = 2U;
	started = wb_os_monotonic_ns();
	error = media_codec_ask(codecs, count);
	taken_ns = wb_os_monotonic_ns() - started;
	if (error != 0)
		return;

	/* The largest H.264 picture of the hardware (0 by 0 without it). */
	wb_media_type_h264_hardware_set(codecs[0].width, codecs[0].height);
	media_hardware_log("H264", &codecs[0], taken_ns);
	if (media_vp9_asked == 0)
		return;

	/* The largest VP9 picture, or the forced one where the device refuses VP9. */
	width = codecs[1].width;
	height = codecs[1].height;
	if (codecs[1].problem != 0 && media_vp9_forced != 0) {
		width = MEDIA_VP9_FORCED_SIZE;
		height = MEDIA_VP9_FORCED_SIZE;
	}

	/* The types' answers from now on. */
	wb_media_type_vp9_set(width, height);
	codecs[1].width = width;
	codecs[1].height = height;
	media_hardware_log("VP9", &codecs[1], taken_ns);
}

/* Logs one codec's answer; the time is that of the whole question. */
static void
media_hardware_log(
	const char *codec,
	const struct media_codec_support *support,
	uint64_t taken_ns)
{
	int hardware;

	/* Whether the hardware decodes the codec. */
	hardware = 0;
	if (support->problem == 0)
		hardware = 1;

	/* One line a codec, which the tests and the tools read. */
	fprintf(stderr, "BROWSER MEDIA %s hardware=%d width=%u height=%u time_ms=%llu\n",
		codec, hardware, (unsigned)support->width, (unsigned)support->height, (unsigned long long)(taken_ns / 1000000U));
}

/*
 * Ends every engine of the page and frees the table.
 */
void
page_media_release(
	struct page *page)
{
	struct page_media *media;
	size_t index;

	/* Each media. */
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		media_free(page, media);
	}

	/* The table itself. */
	wb_vector_release(&page->media);

	/* The list of the elements that show a document. */
	wb_vector_release(&page->media_frames);
}

/*
 * Marks a record's element while its media is busy, and otherwise leaves it
 * to the weak round.
 */
static void
media_keep_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	const struct page_media *media;
	int busy;

	/* A cell that names no record, or a record that let its element go, holds nothing. */
	media = ((const struct media_keep *)cell)->media;
	if (media == NULL || media->element == NULL)
		return;

	/* A busy media keeps its element and the <source> the choice passed. */
	busy = media_busy(media);
	if (busy) {
		vm_visit_fixed(visitor, &media->element->node.cell);
		if (media->select_pointer != NULL)
			vm_visit_fixed(visitor, &media->select_pointer->cell);
		return;
	}

#if !VM_HEAP_NEW
	/* An idle one holds them only while something else reaches the element. */
	vm_heap_add_weak(visitor->heap, cell, &media_keep_weak);
#else
	/* An idle media leaves reachability to the element, which traces media_source and notifies media_element_lost on finalization. */
	return;
#endif
}

#if !VM_HEAP_NEW
/* Keeps the <source> the choice passed as long as the element is reached, and names the element. */
static void
media_keep_visit(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	const struct page_media *media;
	const struct dom_node *kept;

	/* Nothing to keep without a record and an element. */
	media = ((const struct media_keep *)cell)->media;
	if (media == NULL || media->element == NULL)
		return;

	/*
	 * The child waits on the element's mark.  Without a child the element
	 * waits on its own, which keeps nothing: the element is given as the key
	 * all the same, so that the check of the edges sees the cell refer to it
	 * while the media is idle as it does while the media is busy.
	 */
	kept = &media->element->node;
	if (media->select_pointer != NULL)
		kept = media->select_pointer;
	vm_heap_mark_ephemeron(heap, &media->element->node.cell, vm_value_cell(kept));
}

/*
 * Drops an element the collection is about to free.  The record is only
 * marked lost by its NULL element: its engine and fetching are given up on
 * the page's thread (media_lost_settle), never in a collection.
 */
static void
media_keep_clear(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct page_media *media;
	int marked;

	/* Nothing to drop without a record and an element. */
	media = ((const struct media_keep *)cell)->media;
	if (media == NULL || media->element == NULL)
		return;

	/* An element that something reaches stays. */
	marked = vm_heap_is_marked(heap, &media->element->node.cell);
	if (marked)
		return;
	media->element = NULL;
	media->select_pointer = NULL;
}

/* Writes nothing: every cell a record names (a DOM node) is never moved. */
static void
media_keep_update(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	UNUSED_PARAMETER(heap);
	UNUSED_PARAMETER(cell);
}
#else
/*
 * Drops a record's element when the collector finalizes the element.  The
 * record is only marked lost by its NULL element: its engine and fetching are
 * given up on the page's thread (media_lost_settle), never in a collection.
 */
static void
media_element_lost(
	void *record)
{
	struct page_media *media;

	/* Marks the record lost without freeing, joining threads, or touching heap state. */
	media = (struct page_media *)record;
	if (media == NULL)
		return;
	media->element = NULL;
	media->select_pointer = NULL;
}
#endif

/*
 * Tells whether a media keeps its element alive on its own: work is under
 * way on it, or something will still be told or heard of it (a load, a seek,
 * playback).  A paused, ended or failed media, and one with nothing to load,
 * is the element's alone: collecting it is not noticed.  Reads the record's
 * values only, as the collector calls it.
 */
static int
media_busy(
	const struct page_media *media)
{
	int slot;

	/* Work under way on the record (a round, an answer of the loader). */
	if (media->held != 0U)
		return 1;

	/* A choice of a resource waits for the stable state. */
	if (media->select_pending || media->select_next)
		return 1;

	/* A request of the resource is out. */
	if (media->request != NULL)
		return 1;
	for (slot = 0; slot < MEDIA_RANGE_REQUESTS; slot++) {
		if (media->fetches[slot].busy)
			return 1;
	}

	/* A failed media tells nothing more. */
	if (media->error != 0)
		return 0;

	/* A fetched resource is still loading (a MediaSource stays loading while it is paused, so it does not count). */
	if (media->mse == NULL && media->network_state == BIND_MEDIA_NETWORK_LOADING)
		return 1;

	/* The engine has not told loadeddata, canplay and the start of an autoplay yet. */
	if (media->mse == NULL && media->engine != NULL && !media->loaded_data)
		return 1;

	/* An engine still opening tells what it comes to. */
	if (media->engine != NULL && media->status.state == MEDIA_OPENING)
		return 1;

	/*
	 * A seek tells seeked when the engine did it (without one, as after the last buffer of a MediaSource went, it never does).
	 * One that waits for data a MediaSource does not have ends only when a script gives more: a script that can holds the
	 * SourceBuffer, which keeps the MediaSource and its element, so the record need not.
	 */
	if (media->seeking && media->engine != NULL &&
	    (media->mse == NULL || !media->status.waiting))
		return 1;

	/* A media that plays is heard, and tells ended. */
	if (!media->paused && !media->ended_seen &&
	    media->network_state != BIND_MEDIA_NETWORK_EMPTY && media->network_state != BIND_MEDIA_NETWORK_NO_SOURCE)
		return 1;

	/* Nothing more comes of it. */
	return 0;
}

/*
 * Takes a record off its element (the collector found it gone, or its
 * frame's window went): the record is lost and waits for its engine to be
 * given up and to be freed (media_lost_settle).  A second call changes
 * nothing.
 */
static void
media_lose(
	struct page *page,
	struct page_media *media)
{
	/* The cell no longer speaks for the record, and is garbage once it is no root. */
	if (media->keep != NULL) {
		media->keep->media = NULL;
		vm_heap_remove_root(page->heap, (struct vm_cell **)&media->keep);
		media->keep = NULL;
	}
#if VM_HEAP_NEW
	/* Detaches the element's finalizer hook before dropping the record's reference to it. */
	if (media->element != NULL) {
		media->element->media_record = NULL;
		media->element->media_lost = NULL;
		media->element->media_source = NULL;
	}

#endif
	/* Clears the record's pointers to its element and chosen <source>. */
	media->element = NULL;
	media->select_pointer = NULL;

	/* What still draws the record's picture has not been looked at. */
	page->media_lost_new = 1;
}

/*
 * Gives up what a lost record holds besides its bitmap: its fetching and
 * engine (the block cache is stopped first so that the engine's thread does
 * not wait for the network; the engine's thread wakes the page, so it stops
 * before the page and its loader go), its layer, and what the element kept.
 */
static void
media_heavy_release(
	struct page *page,
	struct page_media *media)
{
	/* The stores of a MediaSource and the engine that reads them, then the engine of a file or a fetch. */
	media_mse_release(media);
	media_engine_stop(media);

	/* The board's pictures of the layer go after the engine (media_engine_stop ends the layer by its number). */
	if (media->board && page->video != NULL)
		view_video_retire(page->video, media->layer_id);
	media->board = 0;
	media->layer_id = 0U;

	/* What the fetching and the element's state kept. */
	media_fetch_clear(media);
	media_spares_release(media);
	media_element_release(media);
	media->released = 1;

	/* The heap's count of what is outside it has its picture alone. */
	media_told_follow(page, media);
}

/* Ends a record's media and frees it: its element is let go, what it holds is given up, then its bitmap. */
static void
media_free(
	struct page *page,
	struct page_media *media)
{
	/* The element, then everything a record that was not lost still holds. */
	media_lose(page, media);
	if (!media->released)
		media_heavy_release(page, media);

	/* The heap counts nothing of it any more. */
	bind_external_tell(page->heap, &media->told, 0);

	/* The hold on the tap, whose node may live on without a source. */
	webaudio_tap_release(media->tap);

	/* The captions, the picture and the record. */
	free(media->captions);
	img_bitmap_release(&media->bitmap);
	wb_stats_add(WB_STAT_MEDIA_ELEMENTS, -1);
	free(media);
}

/* Takes a record out of the table (the last one moves into its place) and frees it. */
static void
media_drop(
	struct page *page,
	size_t index)
{
	struct page_media *media;

	/* The table's last record takes the place. */
	media = *(struct page_media **)wb_vector_at(&page->media, index);
	*(struct page_media **)wb_vector_at(&page->media, index) = *(struct page_media **)wb_vector_at(&page->media, page->media.count - 1U);
	wb_vector_pop(&page->media);
	media_free(page, media);
}

/* Tells whether a lost record was released and may still have its bitmap drawn. */
static int
media_lost_drawn(
	const struct page_media *media)
{
	int shown;

	/* Only a released record whose element is gone. */
	if (media->element != NULL || !media->released)
		return 0;

	/* The layout's threads store the mark. */
	shown = portable_atomic_load(&media->shown, PORTABLE_RELAXED);
	return shown;
}

/*
 * Tells whether a lost record keeps its engine and layer for now: while a
 * view transition of the page is on, a picture of the old state may show the
 * layer by its number alone, and a retired layer would be drawn black.
 */
static int
media_lost_held(
	const struct page *page,
	const struct page_media *media)
{
	/* Only a layer the page's lists were given, and only until the transition ends. */
	if (page->transition_on && media->bitmap.layer != 0U)
		return 1;
	return 0;
}

/*
 * Moves the lost records on: their engines and fetching are given up (an
 * engine's end waits for its thread, so the time one round spends on engines
 * is bounded; one a view transition may still show only stops playing until
 * the transition ends), the ones the layout never saw are freed at once, and
 * the others once nothing draws their bitmaps.  Those are looked for again only
 * when a layout or a painting came since (or a record was lost), in one walk
 * of the page's trees.
 */
static void
media_lost_settle(
	struct page *page)
{
	const struct img_bitmap **bitmaps;
	struct page_media *media;
	int *shown;
	int64_t started;
	int64_t now;
	size_t index;
	size_t count;
	size_t at;
	int with_engine;
	int late;
	int freed;
	int drawn;
	int held;
	int error;

	/* The engines, fetching and layers first; past the time given, the other engines wait for the next round. */
	started = wb_stats_now_us();
	late = 0;
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->element != NULL || media->released)
			continue;

		/* One a view transition may still show stands still, and is not heard, until the transition ends. */
		held = media_lost_held(page, media);
		if (held) {
			if (media->engine != NULL)
				media_engine_pause(media->engine);
			continue;
		}
		with_engine = 0;
		if (media->engine != NULL)
			with_engine = 1;
		if (with_engine && late)
			continue;
		media_lose(page, media);
		media_heavy_release(page, media);
		if (with_engine) {
			now = wb_stats_now_us();
			if (now - started >= MEDIA_LOST_BUDGET_US)
				late = 1;
		}
	}

	/* A record the layout never saw goes at once; the others are counted. */
	count = 0;
	index = 0;
	while (index < page->media.count) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->element != NULL || !media->released) {
			index++;
			continue;
		}
		drawn = media_lost_drawn(media);
		if (drawn) {
			count++;
			index++;
			continue;
		}
		media_drop(page, index);
	}

	/* Nothing waits, or nothing changed what draws since the last look, or the page's trees are lent or being walked. */
	if (count == 0)
		return;
	if (!page->media_lost_new && page->layout_serial == page->media_lost_layout && page->paint_generation == page->media_lost_paint)
		return;
	if (page->lending != 0 || page->painting != 0 || page->gate_verifying || page->animations_syncing)
		return;

	/* The bitmaps in the order of the table, and whether each is drawn; without the memory to tell, the next change asks again. */
	bitmaps = calloc(count, sizeof(*bitmaps));
	shown = calloc(count, sizeof(*shown));
	error = ENOMEM;
	if (bitmaps != NULL && shown != NULL) {
		at = 0;
		for (index = 0; index < page->media.count; index++) {
			media = *(struct page_media **)wb_vector_at(&page->media, index);
			drawn = media_lost_drawn(media);
			if (drawn) {
				bitmaps[at] = &media->bitmap;
				at++;
			}
		}
		error = page_bitmaps_shown(page, bitmaps, shown, count);
	}

	/* The ones nothing draws are freed, from the last so that a record moved into a freed place was looked at already. */
	freed = 0;
	if (error == 0) {
		at = count;
		index = page->media.count;
		while (index > 0) {
			index--;
			media = *(struct page_media **)wb_vector_at(&page->media, index);
			drawn = media_lost_drawn(media);
			if (!drawn)
				continue;
			at--;
			if (shown[at])
				continue;
			media_drop(page, index);
			freed = 1;
		}
	}
	free(bitmaps);
	free(shown);

	/* A scene made before may refer to a freed bitmap, so it is not used again. */
	if (freed)
		page->media_generation++;
	page->media_lost_layout = page->layout_serial;
	page->media_lost_paint = page->paint_generation;
	page->media_lost_new = 0;
}

/*
 * Finds the <video> and <audio> elements of the document that are not in
 * the table yet and starts their media.
 */
int
page_load_media(
	struct page *page)
{
	uint32_t loaders;
	int error;

	/*
	 * No element that loads a resource went in or out of the document since the last walk: none of its own is new, and the
	 * empty ones are the table's.
	 */
	loaders = page->document->loader_generation;
	if (page->media_walked && page->media_walked_loaders == loaders) {
		media_resume_known(page);

		/* The documents its iframes, objects and embeds show may have new ones. */
		error = media_walk_frames(page);
		if (error != 0)
			return error;

		/* Succeeded: every media is started. */
		return 0;
	}

	/* Every element of the document, and the elements that show a document from the start. */
	page->media_walked = 0;
	wb_vector_clear(&page->media_frames);
	error = media_walk(page, &page->document->node, 0);
	if (error != 0)
		return error;

	/* The walk holds for the next layout too, unless starting the media changed which elements load a resource. */
	if (loaders == page->document->loader_generation) {
		page->media_walked_loaders = loaders;
		page->media_walked = 1;
	}

	/* Succeeded: every media is started. */
	return 0;
}

/*
 * Starts the media of a <video> or an <audio> that a script put a <source>
 * into, or put under another node, also outside the document's tree, which
 * no layout looks at.  One that has a resource or is choosing one is left as
 * it is.  Returns 0 or ENOMEM.
 */
int
page_media_inserted(
	struct page *page,
	struct dom_node *node)
{
	struct page_media *media;
	struct dom_element *element;
	int error;

	/* The media element a <source> went into, or the one inserted. */
	element = NULL;
	if (node->parent != NULL && dom_element_is(node, DOM_NS_HTML, DOM_TAG_SOURCE))
		element = (struct dom_element *)node->parent;
	else if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_VIDEO) || dom_element_is(node, DOM_NS_HTML, DOM_TAG_AUDIO))
		element = (struct dom_element *)node;
	if (element == NULL)
		return 0;
	if (!dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_VIDEO) && !dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_AUDIO))
		return 0;

	/* Its entry, made when the page has not met it. */
	media = media_find(page, element);
	if (media == NULL) {
		error = media_add(page, element, &media);
		if (error != 0)
			return error;
	}

	/* A resource is chosen at the stable state when there is one to choose. */
	media_element_resume(media);
	return 0;
}

/*
 * Looks again at the media of the table that are empty and have no choice made, as the walk does: the ones whose element is in
 * the document's tree (not a shadow tree's or a frame's) within the depth the walk goes to.
 */
static void
media_resume_known(
	struct page *page)
{
	const struct dom_node *node;
	struct page_media *media;
	size_t index;
	int depth;

	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->element == NULL || media->select_pending)
			continue;
		if (media->network_state != BIND_MEDIA_NETWORK_EMPTY && !media->select_waiting)
			continue;
		depth = 0;
		for (node = &media->element->node; node->parent != NULL; node = node->parent)
			depth++;
		if (node == &page->document->node && depth <= MEDIA_DEPTH)
			media_element_resume(media);
	}
}

/*
 * Finds the picture a <video> shows for the layout and the painting: its
 * bitmap once a picture came, NULL before (the layout then gives it its
 * default size).
 */
const struct img_bitmap *
page_media_bitmap(
	const struct page *page,
	const struct dom_element *element)
{
	struct page_media *media;

	/* The element's media with a picture. */
	media = media_find(page, element);
	if (media == NULL || (media->bitmap.pixels == NULL && media->bitmap.layer == 0))
		return NULL;

	/* The layout keeps the bitmap's address: a record lost later waits until nothing draws it (the layout's threads call this). */
	portable_atomic_store(&media->shown, 1, PORTABLE_RELAXED);
	return &media->bitmap;
}

/* Tells the poster a <video> shows now: its attribute's, until the video plays or is sought and has a picture to show. */
const struct vm_string *
page_media_poster(
	const struct page *page,
	const struct dom_element *element)
{
	const struct page_media *media;
	const struct vm_string *value;
	int pictured;

	/* One that names something. */
	value = dom_attribute_ascii(element, "poster");
	if (value == NULL || value->length == 0)
		return NULL;

	/* An element with nothing loaded yet shows it. */
	media = media_find(page, element);
	if (media == NULL)
		return value;

	/*
	 * A picture is there once one was drawn into the bitmap, or once the display's layer holds them (the bitmap is then
	 * a stand-in without pixels; a video the view can show in a layer has its number from the start).
	 */
	pictured = 0;
	if (media->bitmap.pixels != NULL && !media->bitmap.blank) {
		pictured = 1;
	} else if (media->bitmap.pixels == NULL && media->bitmap.layer != 0U) {
		pictured = 1;
	}

	/* One that began to play shows its pictures from the first one on. */
	if (media->poster_done && pictured)
		return NULL;

	/* Succeeded: the poster is shown. */
	return value;
}

/*
 * Tells whether a video's frames may be read back out of a canvas: one of a srcObject, a local file, a MediaSource (its
 * bytes came through the script), or one whose every answer was of the page's origin (after the redirects).
 */
static int
media_origin_clean(
	const struct page_media *media)
{
	return media->object || media->local || media->mse != NULL || (media->answered && !media->foreign);
}

/*
 * Gives a canvas the frame a <video> shows now: a copy at the video's own size without the controls.  NULL before the
 * readyState reaches HAVE_CURRENT_DATA, before the first picture, and for a picture only the GPU holds (a layer's).
 * *flags says when the video may not be read back out of a canvas (BIND_PICTURE_TAINTED): its bytes did not come from
 * the page's origin (the final URL, after the redirects), or an answer has not come.  The bitmap is the caller's only
 * until the next call.
 */
const struct img_bitmap *
page_media_picture(
	struct page *page,
	const struct dom_element *element,
	unsigned *flags)
{
	struct page_media *media;

	*flags = 0;
	media = media_find(page, element);
	if (media == NULL || media->engine == NULL)
		return NULL;
	if (media->ready_state < BIND_MEDIA_HAVE_CURRENT_DATA)
		return NULL;

	/* The origin. */
	if (!media_origin_clean(media))
		*flags |= BIND_PICTURE_TAINTED;

	/* The pictures the GPU holds have no pixels here. */
	if (media->route == PAGE_MEDIA_LAYER || media->route == PAGE_MEDIA_ASK_CPU)
		return NULL;

	/* The presenter's video: the newest picture of its board. */
	if (media->presenting)
		return media_still_board(media);

	/* The page's own: none before the first picture. */
	if (media->pictures == 0U)
		return NULL;

	/* The bitmap is the frame (the controls are drawn over it by the list, not into it). */
	return media->bitmap.pixels != NULL ? &media->bitmap : NULL;
}

/*
 * Makes the still a bitmap of a size whose pixels may be drawn into (kept when it is that already and nobody else
 * holds them): 1 when it is there, 0 when there is no memory (the still then shows nothing).
 */
static int
media_still_size(
	struct page_media *media,
	int width,
	int height)
{
	if (media->still.pixels != NULL && media->still.width == width && media->still.height == height &&
	    !img_bitmap_shared(&media->still))
		return 1;
	img_bitmap_release(&media->still);
	media->still_from = MEDIA_STILL_NONE;
	return img_bitmap_create(&media->still, width, height) == 0;
}

/*
 * Copies a frame (at the video's own size) into the still, once for each frame: NULL when it has no pixels here (the
 * GPU's), has no size, or there is no memory.
 */
static const struct img_bitmap *
media_still_frame(
	struct page_media *media,
	const struct media_frame *frame,
	int from,
	uint64_t serial)
{
	int width;
	int height;

	/* The frame's size. */
	media_frame_size(frame, &width, &height);
	if (width <= 0 || height <= 0)
		return NULL;

	/* The same frame as the still shows. */
	if (media->still_from == from && media->still_serial == serial && media->still.pixels != NULL &&
	    media->still.width == width && media->still.height == height)
		return &media->still;

	/* Another: copied. */
	if (!media_still_size(media, width, height))
		return NULL;
	if (media_frame_scale(frame, &media->still_scaler, media->still.pixels, (size_t)width * sizeof(uint32_t), width, height) != 0) {
		media->still_from = MEDIA_STILL_NONE;
		return NULL;
	}
	img_bitmap_renew(&media->still);
	media->still_from = from;
	media->still_serial = serial;
	return &media->still;
}

/*
 * Copies the newest picture the presenter's board has of the video into the still: the picture is borrowed from the
 * board for the copy only.  NULL when the board has none yet.
 */
static const struct img_bitmap *
media_still_board(
	struct page_media *media)
{
	const struct img_bitmap *still;
	struct media_frame *frame;
	uint64_t serial;

	if (!view_video_cpu_hold(media->page->video, media->layer_id, &frame, &serial))
		return NULL;

	/* A picture posted for an earlier engine of the video is not this one's. */
	if (serial <= media->board_base) {
		media_frame_free(&frame);
		return NULL;
	}
	still = media_still_frame(media, frame, MEDIA_STILL_BOARD, serial);
	media_frame_free(&frame);
	return still;
}

/*
 * Gives the page the board of the view's video layers (NULL: none, every
 * video is drawn into the frame by the page): the page's media made after
 * it have a layer's number, and the view's presenter takes their pictures.
 * layers says whether a layer below the window may show them; a frame's
 * page has the board without layers until its parent says its frame may
 * hold them (page_set_video_layers).
 */
void
page_set_video(
	struct page *page,
	struct view_video *video,
	int layers)
{
	/* The board of the view the page is shown in. */
	page->video = video;
	page->video_layers = video != NULL && layers;
}

/*
 * Tells the page whether a layer below the window may show its videos (a
 * frame's page, as its parent's drawing allows holes where the frame is).
 * Taking that away makes the videos it had eligible ineligible now, so
 * that the layers they were given up after the hold time.
 */
void
page_set_video_layers(
	struct page *page,
	int layers)
{
	struct page_media *media;
	int64_t now;
	size_t index;

	layers = page->video != NULL && layers;
	if (page->video_layers == layers)
		return;
	page->video_layers = layers;

	/* Given back, the page is drawn again so that its videos are found eligible again. */
	if (layers) {
		page->media_generation++;
		return;
	}
	now = wb_stats_now_us();
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->layer_eligible) {
			media->layer_eligible = 0;
			media->ineligible_since_us = now;
		}
	}
}

/*
 * Reads the display list the page painted for what a layer could show: each
 * video the list has an item for (an image drawn from its bitmap, or the
 * hole of its layer) says whether a layer could show it where it is, and a
 * video the list does not have cannot be.  The time the answer changed is
 * kept, for the decision to ask for a layer or to give it up.
 */
void
page_media_note_list(
	struct page *page)
{
	struct page_media *media;
	const struct paint_item *item;
	int64_t now;
	size_t index;
	size_t other;
	int listed;
	int ok;

	/* Only a page with a board whose layers may show its videos, and videos in it. */
	if (page->video == NULL || !page->video_layers || !page->painted || page->paint_taken)
		return;
	now = wb_stats_now_us();

	/* Each video that has a layer's number. */
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->layer_id == 0U)
			continue;

		/* Its items: any that could be a layer's. */
		listed = 0;
		ok = 0;
		for (other = 0; other < page->paint.items.count; other++) {
			item = wb_vector_at(&page->paint.items, other);
			if (item->layer != media->layer_id)
				continue;
			if (item->kind != PAINT_IMAGE && item->kind != PAINT_VIDEO)
				continue;
			listed = 1;
			if (item->layer_ok)
				ok = 1;
		}

		/* The answer, with the time it changed. */
		if (listed && ok) {
			if (!media->layer_eligible) {
				media->layer_eligible = 1;
				media->eligible_since_us = now;
			}
		} else if (media->layer_eligible) {
			media->layer_eligible = 0;
			media->ineligible_since_us = now;
		}
	}
}

/*
 * Reports how long the caller may wait before the next picture of a
 * playing video is due (ms), or -1 for none; an element that waits for its
 * resource to be chosen is due at once.
 */
int
page_media_timeout(
	const struct page *page)
{
	struct page_media *media;
	size_t index;
	int timeout;
	int drawn;
	int held;
	int cue;

	/* A choice of a resource is made on the next round; a playing video's next picture comes at a frame's time; other playing media, their time's updates. */
	timeout = -1;
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);

		/*
		 * A lost record is moved on at the next round (one held for a view transition, at the round after the
		 * transition), or when a layout or a painting may have stopped drawing its bitmap.
		 */
		if (media->element == NULL) {
			held = media_lost_held(page, media);
			if (held)
				continue;
			if (!media->released)
				return 0;
			drawn = media_lost_drawn(media);
			if (drawn && (page->media_lost_new || page->layout_serial != page->media_lost_layout || page->paint_generation != page->media_lost_paint))
				return 0;
			continue;
		}
		if (media->select_pending || media->select_next)
			return 0;
		if (media->engine != NULL && media->seeking && media->status.seeked >= media->seeks_asked)
			timeout = (timeout < 0 || timeout > MEDIA_SEEK_POLL_MS) ? MEDIA_SEEK_POLL_MS : timeout;
		if (media->engine == NULL || media->status.state != MEDIA_PLAYING)
			continue;
		/* The presenter takes its pictures without the page: a script that waits for them has it look at a frame's time too. */
		if (media->status.has_video && (!media->presenting || media->frames_wanted) && !page->background) {
			timeout = 10;
		} else if (page->background && media->status.has_video && media->let_go_wait > 0) {
			if (timeout < 0 || timeout > media->let_go_wait)
				timeout = media->let_go_wait;
		} else if (timeout < 0) {
			timeout = MEDIA_IDLE_POLL_MS;
		}

		/* A text track cue starts or ends at a time: the round comes no later than that. */
		cue = media_cue_wait(media);
		if (cue > 0 && (timeout < 0 || timeout > cue))
			timeout = cue;
	}

	/* The wait. */
	return timeout;
}

/* How long until a playing media reaches its script's next cue time (ms, at least 1), or 0 for no time to wake at. */
static int
media_cue_wait(
	const struct page_media *media)
{
	double wait;

	/* No time asked for, or a playback that does not go toward it. */
	if (isnan(media->cue_at) || !(media->playback_rate > 0.0))
		return 0;

	/* The media time left, as time of the clock; a time far off is left to the other waits. */
	wait = ceil((media->cue_at - media->current_time) / media->playback_rate * 1000.0);
	if (wait >= (double)MEDIA_IDLE_POLL_MS)
		return MEDIA_IDLE_POLL_MS;
	if (wait < 1.0)
		return 1;

	/* Succeeded: the milliseconds. */
	return (int)wait;
}

/*
 * Tells whether a media of the page or a Web Audio context of it plays a sound
 * that is heard now, or one did within MEDIA_SOUNDED_HOLD_US (a page that was never heard has no such
 * time).  A page that is not seen keeps its timers on time then.
 */
int
page_media_sounding(
	void *context)
{
	const struct page_media *media;
	struct page *page;
	int64_t now;
	size_t index;
	int sounds;

	/* Each media, until one that is heard. */
	page = context;
	now = wb_stats_now_us();
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media *const *)wb_vector_at(&page->media, index);
		sounds = media_sounds(media);
		if (sounds) {
			page->media_sounded_us = now;
			return 1;
		}
	}

	/* A Web Audio context that sounds is heard too. */
	sounds = bind_web_audio_sounding(context);
	if (sounds) {
		page->media_sounded_us = now;
		return 1;
	}

	/* None now: one a short while ago counts still. */
	if (page->media_sounded_us != 0 && now - page->media_sounded_us < MEDIA_SOUNDED_HOLD_US)
		return 1;
	return 0;
}

/*
 * Tells whether a media plays a sound that is heard: it plays, has a sound
 * track with a sound source, and is neither muted nor at volume 0.
 */
static int
media_sounds(
	const struct page_media *media)
{
	if (media->element == NULL || media->engine == NULL || media->sound == NULL)
		return 0;
	if (media->status.state != MEDIA_PLAYING || !media->status.has_audio)
		return 0;
	if (media->muted || !(media->volume > 0.0))
		return 0;
	return 1;
}

/*
 * Tells whether an engine of the page's media is still opening its file
 * on its own thread (not a MediaSource's, which opens when the script
 * appends): a headless settle waits for it, so that what the open comes
 * to is told before the clock leaps.
 */
int
page_media_opening(
	const struct page *page)
{
	const struct page_media *media;
	size_t index;

	/* The first engine still opening. */
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media *const *)wb_vector_at(&page->media, index);
		if (media->element != NULL && media->engine != NULL && media->mse == NULL && media->status.state == MEDIA_OPENING)
			return 1;
	}

	/* None. */
	return 0;
}

/* Tells whether a media element of the page is of a frame's document (its pictures and controls are drawn into the frame's painting). */
int
page_media_in_frames(
	const struct page *page)
{
	const struct page_media *media;
	size_t index;

	/* The first of a document other than the page's own. */
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media *const *)wb_vector_at(&page->media, index);
		if (media->element != NULL && media->element->node.document != page->document)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Follows each media: the resource an element chose is fetched, the blocks
 * the engine's reads asked for are fetched, and the engine's state moves
 * the element on, the size its video came with (the page is laid out
 * again), and the picture whose time has come (the page is painted again).
 * A video whose engine the view's presenter takes pictures from does not
 * take them here: the page follows only the first picture, the size of
 * the pictures and the route they go by.
 */
void
page_media_process(
	struct page *page)
{
	const struct bind_window *window;
	struct dom_document *document;
	struct page_media *media;
	size_t index;

	/* Each media whose element is there. */
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->element == NULL)
			continue;

		/* A media of a frame document whose window went (the frame was taken away, or shows another document) is given up. */
		document = media->element->node.document;
		window = document->view;
		if (document != page->document && window != NULL && window->detached) {
			media_lose(page, media);
			continue;
		}

		/* The element is kept while the round works on it. */
		media->held++;
		media_round(page, media);
		media->held--;

		/* What it holds outside the heap after the round. */
		media_told_follow(page, media);
	}

	/* The records whose elements are gone. */
	media_lost_settle(page);

#if VM_HEAP_NEW
	/* Many whose elements may be gone, but for a collection that finds it. */
	media_idle_settle(page);
#endif
}

/* Reports how many bytes a bitmap's pixels take, 0 for none. */
static size_t
media_bitmap_bytes(
	const struct img_bitmap *bitmap)
{
	/* No pixels, or no size. */
	if (bitmap->pixels == NULL || bitmap->width <= 0 || bitmap->height <= 0)
		return 0;

	/* Four bytes each. */
	return (size_t)bitmap->width * (size_t)bitmap->height * sizeof(*bitmap->pixels);
}

/*
 * Reports how many bytes outside the heap a record holds: itself, what was
 * fetched, the stores of its MediaSource, its pictures, and about what its engine
 * decoded.
 */
static size_t
media_bytes(
	const struct page_media *media)
{
	size_t bytes;
	size_t index;

	/* The record, and the resource. */
	bytes = sizeof(*media) + media->length;
	if (media->range != NULL)
		bytes += media_range_bytes(media->range);
	if (media->mse != NULL)
		bytes += mse_source_bytes(media->mse->source);

	/* The pictures the page draws and the ones it draws them into. */
	bytes += media_bitmap_bytes(&media->bitmap);
	bytes += media_bitmap_bytes(&media->still);
	for (index = 0; index < MEDIA_SPARES; index++)
		bytes += media_bitmap_bytes(&media->spare[index]);

	/* The engine's own pictures. */
	if (media->engine != NULL && media->status.width > 0 && media->status.height > 0)
		bytes += (size_t)media->status.width * (size_t)media->status.height * 3U / 2U * MEDIA_ENGINE_PICTURES;
	return bytes;
}

/*
 * Tells the heap what a record holds outside it now, for the element that a
 * collection finds is what lets go of it.  The last telling (0, media_free)
 * takes back all that the others told.
 */
static void
media_told_follow(
	struct page *page,
	struct page_media *media)
{
	size_t bytes;

	/* The change since the last time. */
	bytes = media_bytes(media);
	bind_external_tell(page->heap, &media->told, bytes);
}

#if VM_HEAP_NEW
/*
 * Asks for a collection of the heap when many media are outside the document
 * with nothing to do: a script may have dropped them, and only a collection
 * tells.  Media that a script does refer to are no reason to ask again until
 * there are twice as many as a collection left.
 */
static void
media_idle_settle(
	struct page *page)
{
	const struct page_media *media;
	struct vm_heap_stats stats;
	size_t index;
	size_t idle;
	int busy;

	/* The media whose elements alone keep them. */
	idle = 0;
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->element == NULL || media->connected)
			continue;

		/* The layout made while it was in the document keeps its element until the next one. */
		if (media->left && page->laid_out && media->left_layout == page->layout_serial)
			continue;

		/* A busy one keeps its element itself. */
		busy = media_busy(media);
		if (!busy)
			idle++;
	}

	/* The first look, and the look after the collection that was asked for: what is left is referred to. */
	if (page->media_idle_most == 0U)
		page->media_idle_most = MEDIA_IDLE_LEAST;
	if (page->media_idle_asked) {
		vm_heap_stats(page->heap, &stats);
		if (stats.old_collections == page->media_idle_olds)
			return;
		page->media_idle_asked = 0;
		page->media_idle_most = SIZE_MAX;
	}

	/* Twice what is left is the next reason, or less when more of them went since. */
	if (idle < page->media_idle_most / 2U) {
		page->media_idle_most = idle * 2U;
		if (page->media_idle_most < MEDIA_IDLE_LEAST)
			page->media_idle_most = MEDIA_IDLE_LEAST;
	}

	/* Too few to be worth it. */
	if (idle < page->media_idle_most)
		return;

	/* Asked for once, at the next place that may free the elements. */
	vm_heap_stats(page->heap, &stats);
	page->media_idle_olds = stats.old_collections;
	page->media_idle_asked = 1;
	vm_heap_want_collect(page->heap);
}
#endif

/*
 * Reads an engine's state into the element's record, with the position no
 * further than the element's duration: a MediaSource's engine knows no
 * length, and its clock runs on while it decodes pictures that came late.
 */
void
media_status_read(
	struct page_media *media)
{
	/* The engine's state. */
	media_engine_status(media->engine, &media->status);

	/* Within the duration, when it is known (one without an end bounds nothing). */
	if (isnan(media->duration))
		return;
	if (media->status.position > media->duration)
		media->status.position = media->duration;
}

/* Follows one media in a round (page_media_process). */
static void
media_round(
	struct page *page,
	struct page_media *media)
{
	unsigned before;
	unsigned events;
	int connected;
	int drawn;
	int sounds;

	/*
	 * One taken out of its document since the round before, and not put back, is paused (an element never in it is not), also one
	 * that went into the document and out again between the two rounds.
	 */
	connected = dom_is_connected(&media->element->node);
	if ((media->connected || media->element->media_left) && !connected) {
		media_element_pause_steps(media);
		media->left = 1;
		media->left_layout = page->layout_serial;
	} else if (connected) {
		media->left = 0;
	}
	media->connected = connected;
	media->element->media_left = 0;

	/* A resource to choose, at this stable state. */
	media_element_select_run(media);

	/* The blocks the engine's reads asked for are fetched, before the engine is looked at. */
	media_range_pump(media);
	if (media->engine == NULL) {
		/* Updates audio or stopped video overlay state even when no engine is active. */
		drawn = media_overlay_moved(media);
		if (drawn)
			page->media_generation++;
		return;
	}

	/* What the presenter did since the last round, read before the engine's state so that the state counts the pictures it tells of. */
	events = 0U;
	if (media->presenting)
		events = view_video_source_events(page->video, media->engine);

	/* The engine's state, the picture, and the element that follows. */
	before = media->status.state;
	media_status_read(media);
	if (media->mse != NULL)
		media_mse_note(media, &media->status);
	drawn = 0;
	if (media->presenting)
		drawn = media_present_events(media, events);
	media_route_update(media);
	if (media->presenting)
		drawn |= media_present(media);
	else
		drawn = media_follow(media, before);
	media_element_follow(media, before);
	if (drawn)
		page->media_picture_generation++;

	/* A new picture a script waits to be told of (requestVideoFrameCallback). */
	if (media->frames_wanted)
		media_frame_note(media);

	/* When the page was last heard, for its timers while it is not seen. */
	sounds = media_sounds(media);
	if (sounds)
		page->media_sounded_us = wb_stats_now_us();

	/* The controls drawn over the picture moved: the page's list is made again (it draws them). */
	if (media_overlay_moved(media))
		page->media_generation++;
}

/*
 * Whether the seek under way (the engine has done it) has its first
 * picture where the page can read it: taken by the engine, and, for the
 * presenter's video, posted (not being posted).  A media without video, a
 * bitmap route that has no picture to wait for, and a seek that has waited
 * MEDIA_SEEK_PICTURE_US (counted from the first look) are done.
 */
int
media_seek_pictured(
	struct page_media *media)
{
	uint64_t now;

	if (!media->status.has_video)
		return 1;
	if (!media->presenting && media->route == PAGE_MEDIA_BITMAP && media->bitmap.pixels == NULL)
		return 1;
	now = (uint64_t)wb_stats_now_us();
	if (media->seek_carried_us == 0U)
		media->seek_carried_us = now;
	if (now - media->seek_carried_us >= MEDIA_SEEK_PICTURE_US)
		return 1;

	/* The engine's first picture after the seek, then the presenter's post of it. */
	if (media->status.seek_shown < media->seeks_asked)
		return 0;
	if (media->presenting && view_video_source_busy(media->page->video, media->engine))
		return 0;
	return 1;
}

/*
 * Asks a media element to play or to pause (the controls' button); one
 * without media does nothing.  Returns 0, or ENOENT when the element has
 * none.
 */
int
page_media_play(
	struct page *page,
	const struct dom_element *element,
	int play)
{
	struct page_media *media;

	/* The element's media. */
	media = media_find(page, element);
	if (media == NULL)
		return ENOENT;

	/* The steps of play() or pause(); a media whose preload was none starts fetching when it is played. */
	if (play) {
		(void)media_element_play(media);
		if (media->range != NULL && !media->range_started)
			media_range_begin(media);
	} else {
		media_element_pause(media);
	}
	return 0;
}

/*
 * The default action of a click on a <video> or <audio> with controls:
 * for <video>, on the bar's button or above the bar it plays or pauses, on
 * the track it seeks, and on the button at the bar's right end it goes into
 * the full screen or out of it; for <audio>, the left zone toggles play/pause, the
 * track seeks, and other areas do nothing.  x and y are the click's place in
 * the document (pixels).  Returns 1 when the click was the media's.
 */
int
page_media_click(
	struct page *page,
	struct dom_element *element,
	int x,
	int y)
{
	struct page_media *media;
	struct media_video_point point;
	const struct vm_string *controls;
	double fraction;
	int bar;
	int audio;
	int button;
	int found;
	int moved;

	/* Requires the controls attribute on the media element. */
	controls = dom_attribute_ascii(element, "controls");
	if (controls == NULL)
		return 0;

	/* The click that ends a press on the track did its work at the press. */
	if (page->media_sought) {
		page->media_sought = 0;
		return 1;
	}

	/* Looks up the page's media record for the element. */
	media = media_find(page, element);

	/* Handles <audio controls> by box dimensions even without an engine or bitmap. */
	audio = media_is_audio(element);
	if (audio) {
		found = media_audio_click(page, media, element, x, y);
		return found;
	}

	/* A <video> requires a record; one with nothing loaded yet has its poster's controls. */
	if (media == NULL)
		return 0;

	/* The place on the picture the controls are drawn over (nothing is drawn without one). */
	found = media_video_point_at(page, element, x, y, &point);
	if (!found)
		return 0;
	bar = media_bar_height(point.height);

	/* On the button at the right end of the bar: into the full screen or out of it. */
	button = media_bar_button(element, point.width, bar);
	if (button &&
	    point.y >= (double)(point.height - bar) &&
	    point.y < (double)point.height &&
	    point.x >= (double)(point.width - bar)) {
		bind_fullscreen_button_press(element);
		return 1;
	}

	/* Off the bar, or on its button: play or pause. */
	if (point.y < (double)(point.height - bar) ||
	    point.y >= (double)point.height ||
	    point.x < (double)bar) {
		(void)page_media_play(page, element, media->paused);
		moved = media_overlay_moved(media);
		if (moved)
			page->media_generation++;
		return 1;
	}

	/* On the track: the time at that place, when the length is known. */
	found = media_track_at(page, media, x, y, 1, &fraction);
	if (!found)
		return 1;
	media_element_seek(media, fraction * media->duration, 0);
	moved = media_overlay_moved(media);
	if (moved)
		page->media_generation++;

	/* Succeeded: the video controls consumed the click. */
	return 1;
}

/*
 * Begins to seek with the mouse on the track of a media element's controls.
 *
 * The element goes to the time under the press, and is the mouse's until the
 * release; one that plays stands still meanwhile.  A press elsewhere on the
 * element, and a finger's tap, are left to the click.
 */
void
page_media_track_press(
	struct page *page,
	struct dom_element *element,
	const struct page_pointer *pointer)
{
	struct page_media *media;
	double fraction;
	int found;

	/* A tap has no drag: its click seeks. */
	if (pointer->contact != 0U)
		return;

	/* The element's media, and the place on its track. */
	media = media_find(page, element);
	if (media == NULL)
		return;
	(void)page_layout_current(page);
	found = media_track_at(page, media, pointer->x, pointer->y, 1, &fraction);
	if (!found)
		return;

	/* The press is the track's: the mouse is captured, and the click at its end does nothing more. */
	page->media_pressed = element;
	page->media_sought = 1;
	page_pointer_drag(page, element);

	/* The time under the press. */
	media_track_take(media, fraction);
}

/*
 * Follows the mouse along the track of the media element it was pressed on.
 *
 * The time is that of the place on the track nearest to the pointer, wherever
 * the pointer is.
 */
void
page_media_track_drag(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct page_media *media;
	double fraction;
	int found;

	/* The media pressed, and the place on its track nearest to the pointer. */
	media = media_find(page, page->media_pressed);
	if (media == NULL)
		return;
	(void)page_layout_current(page);
	found = media_track_at(page, media, pointer->x, pointer->y, 0, &fraction);
	if (!found)
		return;

	/* The time there. */
	media_track_move(media, fraction);
}

/*
 * Ends the press on the track of a media element's controls.
 *
 * One that played before goes on from where it was sought.
 */
void
page_media_track_release(
	struct page *page)
{
	struct dom_element *element;
	struct page_media *media;

	/* No track is held. */
	element = page->media_pressed;
	if (element == NULL)
		return;

	/* The mouse is no longer the track's. */
	page->media_pressed = NULL;
	page_pointer_drag(page, NULL);

	/* Its media is let go, when it still has one. */
	media = media_find(page, element);
	if (media != NULL)
		media_track_leave(media);
}

/*
 * Tells whether a media element whose track was taken can still be dragged.
 *
 * A script may have taken it out, or its controls or its media away.
 */
int
page_media_track_held(
	const struct page *page,
	const struct dom_element *element)
{
	const struct page_media *media;
	const struct vm_string *controls;
	int connected;

	/* It has a media. */
	media = media_find(page, element);
	if (media == NULL)
		return 0;

	/* It is in a document, with its controls. */
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;
	controls = dom_attribute_ascii(element, "controls");
	if (controls == NULL)
		return 0;

	/* Succeeded: the drag goes on. */
	return 1;
}

/*
 * Tells whether a point of the document (pixels) is on the track of an
 * element's controls.
 *
 * It is not for an element that is no media.
 */
int
page_media_track_hit(
	struct page *page,
	const struct dom_element *element,
	int x,
	int y)
{
	const struct page_media *media;
	double fraction;
	int found;

	/* The element's media. */
	media = media_find(page, element);
	if (media == NULL)
		return 0;

	/* The place on its track. */
	found = media_track_at(page, media, x, y, 1, &fraction);
	if (!found)
		return 0;

	/* Succeeded: the point is on the track. */
	return 1;
}

/*
 * Carries out what a finger that has the track of a media element's controls
 * does.
 *
 * It goes down on the track (PAGE_TOUCH_DOWN), moves along it
 * (PAGE_TOUCH_MOVE) or is gone (PAGE_TOUCH_UP, which reads no pointer).
 * Returns 0 for an element that is no media, 1 otherwise.
 */
int
page_media_track_finger(
	struct page *page,
	const struct dom_element *element,
	int what,
	const struct page_pointer *pointer)
{
	struct page_media *media;
	double fraction;
	int found;

	/* The element's media. */
	media = media_find(page, element);
	if (media == NULL)
		return 0;

	/* The finger is gone. */
	if (what == PAGE_TOUCH_UP) {
		media_track_leave(media);
		return 1;
	}

	/* The place on the track nearest to the finger. */
	(void)page_layout_current(page);
	found = media_track_at(page, media, pointer->x, pointer->y, 0, &fraction);
	if (!found)
		return 1;

	/* The time there. */
	if (what == PAGE_TOUCH_DOWN) {
		media_track_take(media, fraction);
	} else {
		media_track_move(media, fraction);
	}

	/* Succeeded: the media follows the finger. */
	return 1;
}

/*
 * Handles keyboard shortcuts for a focused <audio controls> or <video controls>
 * element: Space toggles playback and ArrowLeft/ArrowRight seek backward or
 * forward by MEDIA_AUDIO_KEY_SEEK_S seconds.  A key held down repeats the seek,
 * not the toggle.  Keys held with Ctrl, Alt or Meta are ignored.  Sets *handled
 * to 1 when the media element consumes the key.
 */
int
page_media_key(
	struct page *page,
	const char *key,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *element;
	struct page_media *media;
	const struct vm_string *controls;
	double target;
	int is_space;
	int is_left;
	int is_right;
	int usable;
	int moved;

	/* Leaves modified command chords to the program. */
	*handled = 0;
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* Applies only to a focused HTML <audio> or <video> with controls. */
	element = page_focused_element(page);
	if (element == NULL || element->ns != DOM_NS_HTML)
		return 0;
	if (element->tag != DOM_TAG_AUDIO && element->tag != DOM_TAG_VIDEO)
		return 0;
	controls = dom_attribute_ascii(element, "controls");
	if (controls == NULL)
		return 0;

	/* Matches Space, ArrowLeft, and ArrowRight. */
	is_space = 0;
	is_left = 0;
	is_right = 0;
	moved = strcmp(key, " ");
	if (moved == 0) {
		is_space = 1;
	} else {
		moved = strcmp(key, "ArrowLeft");
		if (moved == 0) {
			is_left = 1;
		} else {
			moved = strcmp(key, "ArrowRight");
			if (moved == 0)
				is_right = 1;
		}
	}
	if (!is_space && !is_left && !is_right)
		return 0;

	/* Consumes the key so Space does not scroll the page while the media has focus. */
	*handled = 1;
	media = media_find(page, element);
	usable = media_audio_usable(media);
	if (!usable)
		return 0;

	/* A Space held down toggled at its first press: its repeats do nothing more. */
	if (is_space && page->key_repeated)
		return 0;

	/* Toggles play/pause on Space, or seeks on Left/Right when duration is finite. */
	if (is_space) {
		(void)page_media_play(page, element, media->paused);
		moved = media_overlay_moved(media);
		if (moved)
			page->media_generation++;
		return 0;
	}
	if (!isnan(media->duration) && !isinf(media->duration) && media->duration > 0.0) {
		target = media->current_time - MEDIA_AUDIO_KEY_SEEK_S;
		if (is_right)
			target = media->current_time + MEDIA_AUDIO_KEY_SEEK_S;
		if (target < 0.0)
			target = 0.0;
		if (target > media->duration)
			target = media->duration;
		media_element_seek(media, target, 0);
		moved = media_overlay_moved(media);
		if (moved)
			page->media_generation++;
	}

	/* Succeeded: key action applied to the focused media element. */
	return 0;
}

/*
 * The scripts' questions about a media element (bind_host.media): its
 * state, and what the script asks of it (play, pause, seek, load, the
 * rates, the volume).  An element a script asks something of before the
 * page found it is made then.  Returns 0, or ENOTSUP for a play of an
 * element whose source cannot be played and a rate that cannot be, or
 * what making the element gave.
 */
int
page_media_host(
	void *context,
	struct dom_element *element,
	int request,
	double value,
	struct bind_media *state)
{
	struct page_media *media;
	struct page *page;
	int moved;
	int error;

	/* The element's media; a question about the state does not make one. */
	page = page_of_document(context, element->node.document);
	error = 0;
	media = media_find(page, element);
	if (media == NULL && request != BIND_MEDIA_STATE) {
		error = media_add(page, element, &media);
		if (error != 0)
			media = NULL;
	}

	/* What is asked. */
	if (media != NULL) {
		switch (request) {
		case BIND_MEDIA_PLAY:
			error = media_element_play(media);
			if (error == 0 && media->range != NULL && !media->range_started)
				media_range_begin(media);
			break;

		case BIND_MEDIA_PAUSE:
			media_element_pause(media);
			break;

		case BIND_MEDIA_SEEK:
			media_element_seek(media, value, 0);
			break;

		case BIND_MEDIA_LOAD:
			if (value < 0.0)
				error = media_element_load(media, -1);
			else
				error = media_element_load(media, value != 0.0);
			break;

		case BIND_MEDIA_RATE:
			error = media_element_rate(media, value, 0);
			break;

		case BIND_MEDIA_DEFAULT_RATE:
			error = media_element_rate(media, value, 1);
			break;

		case BIND_MEDIA_VOLUME:
			media_element_volume(media, value);
			break;

		case BIND_MEDIA_MUTED:
			media_element_mute(media, value != 0.0);
			break;

		case BIND_MEDIA_PRESERVES_PITCH:
			media->preserves_pitch = value != 0.0;
			break;

		case BIND_MEDIA_CUE_AT:
			media->cue_at = value;
			break;

		case BIND_MEDIA_FRAMES:
			media_frames_want(media, value != 0.0);
			break;

		default:
			break;
		}

		/* Triggers repaint promptly when script actions change visible controls state. */
		if (request != BIND_MEDIA_STATE) {
			moved = media_overlay_moved(media);
			if (moved)
				page->media_generation++;
		}
	}

	/* The state as the element has it: the defaults for an element without media. */
	if (state != NULL)
		media_state_fill(media, state);

	/* The request failed: the caller reports it. */
	if (error != 0)
		return error;

	/* Succeeded: the request is carried out and the state is filled. */
	return 0;
}

/*
 * The window's call for an element's sound going into Web Audio
 * (bind_host.media_tap): from now on the tap has it, over every engine the
 * element opens.  An element is tapped once.
 *
 * Returns 0, EBUSY (it has a tap), ENOMEM, or EINVAL (not a media element).
 */
int
page_media_tap_host(
	void *context,
	struct dom_element *element,
	struct webaudio_tap *tap)
{
	struct page_media *media;
	struct page *page;
	int error;

	/* The element's media, made if it has none. */
	page = page_of_document(context, element->node.document);
	media = media_find(page, element);
	if (media == NULL) {
		error = media_add(page, element, &media);
		if (error != 0)
			return error;
	}

	/* One tap for an element, for as long as it lives. */
	if (media->tap != NULL)
		return EBUSY;
	media->tap = webaudio_tap_keep(tap);

	/* The sound it has now goes there at once. */
	media_tap_attach(media);

	/* Succeeded: the element's sound goes to the tap. */
	return 0;
}

/*
 * Appends an element's time ranges (bind_host.media_ranges) as pairs of
 * doubles; an element without media has none.
 */
int
page_media_ranges(
	void *context,
	struct dom_element *element,
	int which,
	struct wb_vector *ranges)
{
	struct page_media *media;
	int error;

	/* The element's media. */
	media = media_find(page_of_document(context, element->node.document), element);
	if (media == NULL)
		return 0;

	/* The ranges of the element. */
	error = media_element_ranges(media, which, ranges);
	if (error != 0)
		return error;

	/* Succeeded: the ranges are in the vector. */
	return 0;
}

/*
 * Appends an element's text (bind_host.media_text): which 0 is its
 * currentSrc, 1 its error's message; an element without either has "".
 */
int
page_media_text(
	void *context,
	struct dom_element *element,
	int which,
	struct wb_buffer *text)
{
	struct page_media *media;
	const char *chosen;

	/* The element's media. */
	media = media_find(page_of_document(context, element->node.document), element);
	if (media == NULL)
		return 0;

	/* The text asked for. */
	chosen = media->current_src;
	if (which == 1)
		chosen = media->error_message;
	if (chosen == NULL)
		return 0;
	return wb_buffer_append_string(text, chosen);
}

/*
 * Starts the media of a node's <video> and <audio> descendants (and its own),
 * and adds the page's document's elements that show a document to the page's
 * list.  Returns 0 or ENOMEM.
 */
static int
media_walk(
	struct page *page,
	struct dom_node *node,
	int depth)
{
	struct page_media *known;
	struct page_media *added;
	struct dom_element *element;
	struct dom_node *child;
	int embeds;
	int error;

	/* Stops at the depth the parser stops at. */
	if (depth > MEDIA_DEPTH)
		return 0;

	/* A <video> or an <audio>: a new one is made and loads, one that is empty is looked at again. */
	if (node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
		if (element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_VIDEO || element->tag == DOM_TAG_AUDIO)) {
			known = media_find(page, element);
			if (known == NULL) {
				error = media_add(page, element, &added);
				if (error != 0)
					return error;
				error = media_element_load(added, -1);
				if (error != 0)
					return error;
			} else {
				media_element_resume(known);
				added = known;
			}
			media_tracks_note(added);
		}

		/* An iframe, object or embed: the page's document's own are listed, for the document each shows to be looked at again. */
		embeds = page_frame_embeds(element);
		if (embeds && node->document == page->document) {
			error = wb_vector_push(&page->media_frames, &element);
			if (error != 0)
				return error;
		}

		/* The media of the document it shows. */
		if (embeds) {
			error = media_walk_frame(page, element, depth);
			if (error != 0)
				return error;
		}
	}

	/* The children, in document order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = media_walk(page, child, depth + 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the subtree's media are started. */
	return 0;
}

/*
 * Starts the media of the document an iframe, object or embed shows, the
 * element being at a depth of the walk.  A document of this agent has its
 * media played by this page too; one of another agent plays its own.
 * Returns 0 or ENOMEM.
 */
static int
media_walk_frame(
	struct page *page,
	struct dom_element *element,
	int depth)
{
	const struct bind_window *window;
	int error;

	/* One that shows nothing, or a document of another agent. */
	if (element->child_context == NULL)
		return 0;

	/* A window that is closed or has no document yet. */
	window = ((const struct vm_realm *)element->child_context)->host;
	if (window == NULL || window->detached || window->document == NULL)
		return 0;

	/* Every element of its document. */
	error = media_walk(page, &window->document->node, depth + 1);
	if (error != 0)
		return error;

	/* Succeeded: the document's media are started. */
	return 0;
}

/*
 * Starts the new media of the documents the page's iframes, objects and
 * embeds show, by the list the last walk of the page's document made.
 * Returns 0 or ENOMEM.
 */
static int
media_walk_frames(
	struct page *page)
{
	const struct dom_node *node;
	struct dom_element *element;
	size_t index;
	int depth;
	int error;

	/* Each of the elements. */
	for (index = 0; index < page->media_frames.count; index++) {
		element = *(struct dom_element **)wb_vector_at(&page->media_frames, index);

		/* Counts the depth the walk met it at. */
		depth = 0;
		for (node = element->node.parent; node != NULL; node = node->parent)
			depth++;

		/* The media of the document it shows. */
		error = media_walk_frame(page, element, depth);
		if (error != 0)
			return error;
	}

	/* Succeeded: the media of every document shown are started. */
	return 0;
}

/*
 * Tells a media element's script side when it has other <track> children than
 * it was last told of, for it to take their text tracks and load them.
 */
static void
media_tracks_note(
	struct page_media *media)
{
	const struct dom_element *element;
	struct bind_window *window;
	struct dom_node *child;
	unsigned count;
	int error;

	/* How many <track> children it has now. */
	count = 0;
	for (child = media->element->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)child;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_TRACK)
			count++;
	}
	if (count == media->tracks)
		return;

	/* The script side looks at its tracks in a task of its own. */
	window = media_window(media);
	if (window == NULL)
		return;
	media->tracks = count;
	error = bind_media_notify(window, media->element, BIND_MEDIA_NOTIFY_ADDED, NULL, NULL);
	(void)error;

	/* Succeeded: the script side knows. */
}

/*
 * Adds a media element to the table with the state of an element that has
 * loaded nothing; its resource is chosen by the element's load.  *added is
 * the new entry.
 */
static int
media_add(
	struct page *page,
	struct dom_element *element,
	struct page_media **added)
{
	struct page_media *media;
	struct media_keep *keep;
	int error;

	/* Only a <video> or an <audio> has media. */
	if (element->ns != DOM_NS_HTML || (element->tag != DOM_TAG_VIDEO && element->tag != DOM_TAG_AUDIO))
		return EINVAL;

	/* The entry, allocated alone so that its bitmap stays where it is while the table grows. */
	media = calloc(1, sizeof(*media));
	if (media == NULL)
		return ENOMEM;
	media->element = element;
	media->page = page;
	media->connected = dom_is_connected(&element->node);
	element->media_left = 0;

	/* A video the view can show in a layer has the layer's number. */
	if (page->video != NULL && element->tag == DOM_TAG_VIDEO)
		media->layer_id = view_video_layer_new(page->video);

	/* The element's defaults. */
	media_element_init(media);

	/*
	 * The cell that keeps the element.  It names the record only once the
	 * record is in the table, so that a collection meanwhile reads nothing of
	 * it; the element is the caller's until then.
	 */
#if VM_HEAP_NEW
	keep = (struct media_keep *)(void *)vm_native_new(page->heap, &media_keep_class, sizeof(*keep));
#else
	keep = vm_heap_alloc(page->heap, &media_keep_type, sizeof(*keep));
#endif
	if (keep == NULL) {
		media_element_release(media);
		free(media);
		return ENOMEM;
	}
	media->keep = keep;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&media->keep);
	if (error != 0) {
		media_element_release(media);
		free(media);
		return error;
	}

	/* In the table. */
	error = wb_vector_push(&page->media, &media);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&media->keep);
		media_element_release(media);
		free(media);
		return error;
	}

	/*
	 * The cell holds the element from here on.  A DOM node's cell is made old
	 * and never moved, so a minor collection neither frees it nor looks at how
	 * busy the media is, and a major one stops the page and reads that then:
	 * a change of the media's state needs no barrier, only a new reference.
	 */
	keep->media = media;
	vm_heap_barrier(page->heap, &keep->cell, element);
#if VM_HEAP_NEW

	/* Links the element to this record so finalization marks the record lost when collected. */
	element->media_record = media;
	element->media_lost = media_element_lost;
	element->media_source = media->select_pointer;
#endif

	/* Succeeded: the entry. */
	wb_stats_add(WB_STAT_MEDIA_ELEMENTS, 1);
	*added = media;
	return 0;
}

/*
 * Starts the fetching of the media an element chose, from its location
 * (resolved): a local path is played at once, a remote source is fetched by
 * ranges or whole, a data: URL is decoded.  A source that cannot be had
 * fails the element.  Returns 0, or ENOMEM.
 */
int
media_fetch_start(
	struct page_media *media,
	const char *location)
{
	struct net_send send;
	struct net_response response;
	struct wb_buffer final;
	struct wb_buffer rules;
	struct page *page;
	char lines[MEDIA_CORS_LINE_MAX];
	int remote;
	int own;
	int given;
	int refused;
	int error;

	/* The location kept. */
	page = media->page;
	media->location = strdup(location);
	if (media->location == NULL)
		return ENOMEM;

	/* How the crossorigin attribute asks, which every request of this fetching follows. */
	media->cors = page_cors_mode(media->element);

	/* The window's media-src is asked, except about the media the page's document was made around. */
	given = 0;
	if (!wb_os_path_is_absolute(media->location))
		given = media_given_wanted(media);
	if (!given) {
		refused = media_policy_refused(media, media->location, NULL);
		if (refused) {
			media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
			return 0;
		}
	}

	/* A local file by its path, which only a document of the file profile reads: any other's source fails, whether or not the file exists. */
	if (wb_os_path_is_absolute(media->location)) {
		own = bind_origin_owns_url(media_document_origin(media), media->location);
		if (!own) {
			media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
			return 0;
		}
		media->local = 1;
		media_start(media, NULL, 0U);
		return 0;
	}

	/* The media the page's document was made around is played from the bytes of the page's response: nothing is fetched. */
	if (given) {
		media_given(media);
		return 0;
	}

	/* A remote source with the loader is fetched by ranges when the cache can be made (without threads it cannot), else whole. */
	remote = net_loader_takes(media->location);
	if (page->loader != NULL && remote) {
		error = media_range_prepare(media);
		if (error == 0) {
			if (media->preload != MEDIA_PRELOAD_NONE || media_wants_play(media))
				media_range_begin(media);
			else
				media_element_network(media, MEDIA_NET_DONE);
			return 0;
		}
		memset(&send, 0, sizeof(send));
		wb_buffer_init(&final);
		wb_buffer_init(&rules);
		lines[0] = '\0';
		error = page_referrer_send(page, media_window(media), &final, &send);
		if (error == 0)
			error = media_cors_send(media, &send, lines, sizeof(lines));
		if (error == 0)
			error = media_policy_hops(media, &send, &rules);
		if (error == 0)
			error = net_loader_client_send(page_client(page), media->location, NET_FETCH_MEDIA, &send, media_arrived, media, &media->request);
		wb_buffer_release(&rules);
		wb_buffer_release(&final);
		if (error != 0)
			media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return 0;
	}

	/*
	 * Otherwise its bytes at once (a data: URL, or no loader).  A web one's response says where it came from and
	 * by what way; any other is read as page_fetch reads it, which keeps a web page from a local file.
	 */
	net_response_init(&response);
	net_http_set_kind(NET_FETCH_MEDIA);
	if (remote && media->cors != PAGE_CORS_NONE) {
		memset(&send, 0, sizeof(send));
		lines[0] = '\0';
		error = media_cors_send(media, &send, lines, sizeof(lines));
		if (error == 0)
			error = net_http_fetch_send(page_cookies(page), media->location, &send, &response);
	} else if (remote) {
		error = page_fetch_response(page_cookies(page), page->base, media->location, &response);
	} else {
		error = page_fetch(page_cookies(page), page_window_fetch_base(page, media_window(media)), media->location, &response.body, NULL);
	}
	net_http_set_kind(NET_FETCH_DOCUMENT);

	/* Without the loader a redirect is followed before the policies can be asked: where it came to is judged after. */
	if (error == 0 && remote && response.url.length != 0U && strcmp(wb_buffer_string(&response.url), media->location) != 0) {
		refused = media_policy_refused(media, media->location, wb_buffer_string(&response.url));
		if (refused) {
			media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
			net_response_release(&response);
			return 0;
		}
	}

	/* An answer the crossorigin attribute does not let the document read is not played. */
	refused = media_cors_refused(media, &response, error);
	if (refused) {
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		net_response_release(&response);
		return 0;
	}
	if (error == 0) {
		media_note_origin(media, &response);
		media_start(media, response.body.data, response.body.length);
		media_element_network(media, MEDIA_NET_DONE);
	} else {
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
	}
	net_response_release(&response);
	return 0;
}

/*
 * Tells whether the element is to play as soon as it can (a play() came, or
 * a muted autoplay), so that a fetching that waits for a play starts.
 */
static int
media_wants_play(
	struct page_media *media)
{
	struct wb_buffer value;
	int autoplay;

	/* A play() came. */
	if (!media->paused)
		return 1;

	/* A muted autoplay plays by itself. */
	wb_buffer_init(&value);
	autoplay = media_attribute(media->page, media->element, "autoplay", &value);
	wb_buffer_release(&value);
	if (autoplay && media->muted)
		return 1;
	return 0;
}

/* Reads an attribute of an element into a buffer (emptied first); 1 when the element has it. */
int
media_attribute(
	struct page *page,
	const struct dom_element *element,
	const char *name,
	struct wb_buffer *value)
{
	const struct dom_attribute *attribute;
	struct vm_string *atom;
	int error;

	/* The attribute by its name. */
	wb_buffer_clear(value);
	atom = vm_atom_from_ascii(page->heap, name);
	if (atom == NULL)
		return 0;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, atom);
	if (attribute == NULL)
		return 0;

	/* Its value. */
	error = vm_string_to_utf8(attribute->value, value);
	return error == 0;
}

/*
 * Gives up an element's fetching and engine in the order that lets the
 * engine's thread end: the block cache is stopped (the thread does not wait
 * for the network), the engine closed, then its sound, then the requests
 * cancelled and the cache freed.
 */
void
media_engine_stop(
	struct page_media *media)
{
	struct media_status last;
	int slot;

	/* The presenter takes nothing from the engine from here on (a take under way is finished first), before its layer ends. */
	media_source_remove(media);

	/* A video shown in a layer ends it with the engine, and the next engine starts with the pictures scaled into the bitmap. */
	media_layer_end(media);

	/* No engine draws into the spares any more. */
	media_spares_release(media);

	/* The canvas's still goes with the engine. */
	img_bitmap_release(&media->still);
	if (media->still_scaler != NULL)
		media_scaler_free(media->still_scaler);
	media->still_scaler = NULL;
	media->still_from = MEDIA_STILL_NONE;

	/* The next engine has taken no picture yet: the page's canvas shows nothing of this one's. */
	media->pictures = 0U;

	/* The pictures the engine counted are kept for the element's quality (the count of a closed engine is not added twice). */
	if (media->engine != NULL) {
		media_engine_status(media->engine, &last);
		media->quality_decoded += last.decoded;
		media->quality_dropped += last.dropped;
		media->frames_before += last.picture;
	}
	media->status.picture = 0U;
	media->status.decoded = 0U;
	media->status.dropped = 0U;

	/* The cache stops, and the engine that read through it ends. */
	media_range_stop(media->range);
	media_engine_close(media->engine);
	media->engine = NULL;

	/* The sound is the engine's sink, so it goes after the engine. */
	media_sound_close(media);

	/* The requests out are cancelled (no answer comes for them), and the cache freed. */
	net_request_cancel(media->request);
	media->request = NULL;
	for (slot = 0; slot < MEDIA_RANGE_REQUESTS; slot++) {
		if (media->fetches[slot].busy)
			net_request_cancel(media->fetches[slot].request);
		media->fetches[slot].busy = 0;
		media->fetches[slot].request = NULL;
	}
	media_range_destroy(media->range);
	media->range = NULL;
}

/*
 * Takes the picture of a resource given up away, at the load of another:
 * the video shows its poster or nothing, and has no size of its own, until
 * a picture of the next one is there.
 */
void
media_picture_clear(
	struct page_media *media)
{
	/* Nothing to take away. */
	if (media->bitmap.pixels == NULL && media->bitmap.layer == 0U)
		return;

	/* The bitmap (a frame that still draws its pixels holds them), and the box laid out without it. */
	img_bitmap_release(&media->bitmap);
	media_sized_layout(media);
}

/*
 * Frees what an element's fetching kept (its bytes, location and validator)
 * and puts its fetching back to the start, for a load of another resource or
 * the end of the page.  The engine is given up already.
 */
void
media_fetch_clear(
	struct page_media *media)
{
	/* What was fetched. */
	free(media->bytes);
	media->bytes = NULL;
	media->length = 0U;
	free(media->location);
	media->location = NULL;
	free(media->validator);
	media->validator = NULL;

	/* How it was being fetched. */
	media->local = 0;
	media->answered = 0;
	media->foreign = 0;
	media->cors = PAGE_CORS_NONE;
	media->policy_told = 0;
	media->preload = 0U;
	media->range_started = 0;
	media->range_mode = MEDIA_RANGE_UNKNOWN;
	media->short_answers = 0U;

	/* The engine's state as of a new engine. */
	memset(&media->status, 0, sizeof(media->status));
	media->engine_rate = 1.0;

	/* Nothing is known of where the next one comes from. */
	media_tap_follow(media);
}

/*
 * Opens the sound source of an element on the process's mixer, its gain
 * the element's volume (or 0 when muted), and the sink that gives the engine
 * the source.  Returns 0, or the error (no threads, no memory): the engine
 * is then opened without a sink and keeps time by its own clock.
 */
int
media_sound_open(
	struct page_media *media)
{
	struct wb_audio_mixer *mixer;
	int error;

	/* The process's mixer. */
	error = wb_audio_mixer_process(&mixer);
	if (error != 0)
		return error;

	/* A source of it. */
	error = wb_audio_source_open(mixer, &media->sound);
	if (error != 0) {
		media->sound = NULL;
		return error;
	}

	/* The sink the engine writes the sound to. */
	memset(&media->sink, 0, sizeof(media->sink));
	media->sink.context = media->sound;
	media->sink.rate = WB_AUDIO_RATE;
	media->sink.write = media_sink_write;
	media->sink.heard = media_sink_heard;
	media->sink.flush = media_sink_flush;
	media->sink.start = media_sink_start;
	media->sink.stop = media_sink_stop;

	/* The element's volume. */
	media_sound_gain(media);

	/* A tapped element's sound goes to its tap from the start. */
	media_tap_attach(media);
	return 0;
}

/* Sets the sound source's gain to the element's volume, 0 while it is muted. */
void
media_sound_gain(
	struct page_media *media)
{
	/* An element without a sound source has none to set. */
	if (media->sound == NULL)
		return;
	if (media->muted)
		wb_audio_source_set_gain(media->sound, 0.0f);
	else
		wb_audio_source_set_gain(media->sound, (float)media->volume);
}

/*
 * Gives the engine the element's playback rate (not 0: that holds the
 * engine in pause instead).  A sound alone is played at 4 times at most,
 * the sound's own limit; the element's rate stays what the script set.
 */
void
media_engine_rate(
	struct page_media *media)
{
	double rate;
	int error;

	/* An engine that is open. */
	if (media->engine == NULL || media->status.state == MEDIA_OPENING)
		return;

	/* Zero is a pause, and a rate that is the engine's already is not given again (it makes the engine seek). */
	rate = media->playback_rate;
	if (rate == 0.0)
		return;
	if (!media->status.has_video && rate > MEDIA_RATE_SOUND_MAX)
		rate = MEDIA_RATE_SOUND_MAX;
	if (rate == media->engine_rate)
		return;

	/* The engine's rate. */
	error = media_engine_set_rate(media->engine, rate);
	if (error == 0)
		media->engine_rate = rate;
}

/*
 * Tells whether a media element asks for the sound or the video its page's document was made around, to be played from
 * the bytes of the page's own response: only while they are kept, only at their location and only for the page's own
 * document.
 */
static int
media_given_wanted(
	const struct page_media *media)
{
	const struct page *page;
	int differs;

	/* Only bytes kept for a media are taken. */
	page = media->page;
	if (!page->media_document || page->given.length == 0 || page->given_location == NULL)
		return 0;

	/* A frame's document is not the page's own. */
	if (media->element->node.document != page->document)
		return 0;

	/* Another location is fetched. */
	differs = strcmp(media->location, page->given_location);
	if (differs != 0)
		return 0;

	/* Succeeded: these are its bytes. */
	return 1;
}

/*
 * Plays the kept bytes of the page's response: they move to the element, which no size limit of a fetched copy is for,
 * and are taken once.
 */
static void
media_given(
	struct page_media *media)
{
	struct page *page;

	/* The bytes move. */
	page = media->page;
	media->bytes = page->given.data;
	media->length = page->given.length;
	wb_buffer_init(&page->given);
	page_given_release(page);

	/* Judged as an answer from its own location, as a fetched one: an opaque origin does not own it. */
	media_note_origin_url(media, NULL, 0);

	/* The engine reads them; nothing more is fetched. */
	media_start_bytes(media);
	media_element_network(media, MEDIA_NET_DONE);
}

/*
 * Starts an element's engine: from its path (bytes NULL), or from a copy of
 * the bytes fetched, which the engine reads from memory.  A failure fails
 * the element.
 */
static void
media_start(
	struct page_media *media,
	const unsigned char *bytes,
	size_t length)
{
	int error;

	/* A local file by its path. */
	if (bytes == NULL) {
		error = media_open_engine(media, media->location, NULL);
		if (error != 0)
			media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/* The bytes kept, read through a source. */
	if (length > MEDIA_BODY_MAX || length == 0U) {
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/* The copy. */
	media->bytes = malloc(length);
	if (media->bytes == NULL) {
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/* Read through a source. */
	memcpy(media->bytes, bytes, length);
	media->length = length;
	media_start_bytes(media);
}

/*
 * Plays the Blob or File an object URL (blob:...) names, for the element's window.  Its bytes are copied out of the
 * script's side once, here, and are the element's own from then on: the URL may be revoked while they are played.  A
 * URL that names no Blob the window may read, and an empty one, fail the element.
 */
void
media_blob_start(
	struct page_media *media,
	const char *location)
{
	struct wb_buffer bytes;
	struct wb_buffer final;
	struct wb_buffer type;
	struct bind_window *window;
	unsigned char *fitted;
	int status;
	int error;

	/* The Blob, read as the window's scripts would read it (its type is not asked: the bytes tell what they are). */
	wb_buffer_init(&bytes);
	wb_buffer_init(&final);
	wb_buffer_init(&type);
	window = media_window(media);
	error = ENOENT;
	if (window != NULL)
		error = page_script_fetch_blob(media->page, window, location, &bytes, &final, &type, &status);
	wb_buffer_release(&type);
	wb_buffer_release(&final);
	if (error != 0 || bytes.length == 0U) {
		wb_buffer_release(&bytes);
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/* The bytes move to the element, without the room the buffer grew beyond them. */
	media->bytes = bytes.data;
	media->length = bytes.length;
	wb_buffer_init(&bytes);
	fitted = realloc(media->bytes, media->length);
	if (fitted != NULL)
		media->bytes = fitted;

	/* Only the window's own origin reads the Blob, so a canvas may read the pictures back. */
	media->answered = 1;

	/* The engine reads them; nothing is fetched. */
	media_start_bytes(media);
	media_element_network(media, MEDIA_NET_DONE);
}

/* Opens an element's engine over the bytes it holds.  A failure fails the element. */
static void
media_start_bytes(
	struct page_media *media)
{
	struct media_source source;
	int error;

	/* The bytes, read through a source. */
	source.read_at = media_read_at;
	source.size = media->length;
	source.context = media;
	error = media_open_engine(media, NULL, &source);
	if (error != 0)
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
}

/*
 * Opens the engine over a path or a source with the element's sound as its
 * sink (without one when the sound could not be made).  The seeks asked
 * count from this open.  Returns 0, or the open's error.
 */
static int
media_open_engine(
	struct page_media *media,
	const char *path,
	const struct media_source *source)
{
	const struct media_sound *sink;
	int error;

	/* The sound source; failing, the engine keeps time by itself. */
	sink = NULL;
	error = media_sound_open(media);
	if (error == 0)
		sink = &media->sink;

	/* A new engine starts with no seeks asked, the normal rate, and nothing read. */
	media->seeks_asked = 0U;
	media->engine_rate = 1.0;
	memset(&media->status, 0, sizeof(media->status));

	/* The engine; the sound goes with it when it does not open. */
	error = media_engine_open(path, source, sink, MEDIA_SOUND, &media_threads, media_waker(media), media, &media->engine);
	if (error != 0) {
		media->engine = NULL;
		media_sound_close(media);
		return error;
	}

	/* A video's pictures are taken by the view's presenter. */
	media_source_add(media);
	return 0;
}

/*
 * Opens the engine over a feed (a MediaSource's stores) with the element's
 * sound as its sink (without one when the sound could not be made).  The
 * seeks asked count from this open.  Returns 0, or the open's error.
 */
int
media_open_feed(
	struct page_media *media,
	const struct media_feed *feed)
{
	const struct media_sound *sink;
	int error;

	/* The sound source; failing, the engine keeps time by itself. */
	sink = NULL;
	error = media_sound_open(media);
	if (error == 0)
		sink = &media->sink;

	/* A new engine starts with no seeks asked, the normal rate, and nothing read. */
	media->seeks_asked = 0U;
	media->engine_rate = 1.0;
	memset(&media->status, 0, sizeof(media->status));

	/* The engine; the sound goes with it when it does not open. */
	error = media_engine_open_feed(feed, sink, MEDIA_SOUND, &media_threads, media_waker(media), media, &media->engine);
	if (error != 0) {
		media->engine = NULL;
		media_sound_close(media);
		return error;
	}

	/* A video's pictures are taken by the view's presenter. */
	media_source_add(media);

	/* Succeeded: the engine plays what the feed hands over. */
	return 0;
}

/* Closes the sound source of an element (its engine is closed already). */
static void
media_sound_close(
	struct page_media *media)
{
	/* The tap's node reads it no more, before it goes. */
	if (media->tap != NULL)
		webaudio_tap_source(media->tap, NULL);

	/* The mixer stops reading the source and frees it. */
	wb_audio_source_close(media->sound);
	media->sound = NULL;
}

/* Gives an element's sound source to its tap, if it has both: the mixer reads it no more. */
static void
media_tap_attach(
	struct page_media *media)
{
	/* An element that is not tapped, or has no source now, is left as it is. */
	if (media->tap == NULL || media->sound == NULL)
		return;

	/* Whether it may be heard is told before any of it can be read. */
	media_tap_follow(media);
	wb_audio_source_divert(media->sound, 1);
	webaudio_tap_source(media->tap, media->sound);
}

/* Tells an element's tap whether a script may hear the sound: the rule of a canvas that draws the pictures. */
static void
media_tap_follow(
	const struct page_media *media)
{
	int clean;

	/* An element that is not tapped has nobody to tell. */
	if (media->tap == NULL)
		return;

	clean = media_origin_clean(media);
	webaudio_tap_clean(media->tap, clean);
}

/* The sink's write: frames to the source's ring. */
static size_t
media_sink_write(
	void *context,
	const int16_t *frames,
	size_t count)
{
	/* The context is the source. */
	return wb_audio_source_write(context, frames, count);
}

/* The sink's heard: how many of the written frames were heard. */
static uint64_t
media_sink_heard(
	void *context)
{
	/* The context is the source. */
	return wb_audio_source_heard(context);
}

/* The sink's flush: what was written and not heard is dropped. */
static void
media_sink_flush(
	void *context)
{
	/* The context is the source. */
	wb_audio_source_flush(context);
}

/* The sink's start: the mixer reads the source. */
static void
media_sink_start(
	void *context)
{
	/* The context is the source. */
	wb_audio_source_play(context, 1);
}

/* The sink's stop: the mixer holds the source. */
static void
media_sink_stop(
	void *context)
{
	/* The context is the source. */
	wb_audio_source_play(context, 0);
}

/* Starts an engine's thread through the program's threads (the engine's start). */
static int
media_thread_start(
	void *context,
	const char *name,
	void (*run)(void *argument),
	void *argument,
	void **thread)
{
	struct wb_thread started;
	int error;

	UNUSED_PARAMETER(context);

	/* The thread, with the system's stack. */
	error = wb_thread_start(name, 0, run, argument, &started);
	if (error != 0)
		return error;

	/* Succeeded: the engine keeps the handle. */
	*thread = started.handle;
	return 0;
}

/* Waits for an engine's thread to end (the engine's join). */
static void
media_thread_join(
	void *context,
	void *thread)
{
	struct wb_thread started;

	UNUSED_PARAMETER(context);

	/* The thread, by its handle. */
	started.handle = thread;
	wb_thread_join(&started);
}

/*
 * Gives the wake an engine of a media calls: one that wakes the page's
 * thread, so that it hears when the engine's state changed or a picture
 * came (a page with neither a loader nor a wake of its own, none: the
 * engine is followed when the page runs for other reasons, a playing one
 * at its pictures' times).
 */
static media_wake_function
media_waker(
	const struct page_media *media)
{
	/* A page with nobody to wake has none, but a video the presenter takes pictures from. */
	if (media->page->loader == NULL && media->page->wake == NULL && (media->page->video == NULL || media->layer_id == 0U))
		return NULL;

	/* The page's wake, and the presenter's. */
	return media_wake;
}

/*
 * An engine's wake, on the engine's thread or the page's: the presenter is
 * woken and so is the page's thread (page_wake).  The engines end before
 * the page goes (page_media_release), so the page outlives every call.
 */
static void
media_wake(
	void *context)
{
	struct page_media *media;

	/* The presenter looks at the engines' pictures, and the page's thread follows the engines. */
	media = context;
	if (media->page->video != NULL && media->layer_id != 0U)
		view_video_source_wake(media->page->video);
	page_wake(media->page);
}

/*
 * Asks the media-src of the element's window about a source: location is the
 * one asked for, reached the one a redirect came to (NULL: none).  A refusal
 * is told of as the policies report it, and a check that cannot be made
 * refuses.  1 when the source is refused.
 */
int
media_policy_refused(
	struct page_media *media,
	const char *location,
	const char *reached)
{
	struct bind_window *window;
	struct bind_csp_request request;
	int allowed;
	int error;

	/* A window with no policy takes any source. */
	window = media_window(media);
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* The source, or where its redirect led. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_MEDIA;
	request.url = location;
	if (reached != NULL) {
		request.asked = location;
		request.url = reached;
		request.redirected = 1;
	}
	allowed = 0;
	error = bind_csp_check(window, &request, &allowed, NULL);
	if (error != 0 || !allowed)
		return 1;

	/* Succeeded: the source may be had. */
	return 0;
}

/*
 * Gives a request of a media element asked with a crossorigin attribute its
 * CORS mode, its cookies (an anonymous one sends them only while it stays in
 * the document's origin) and its Origin line, appended to the header lines in
 * lines (empty, or the request's own), as a request of an image with the
 * attribute has them.  A request without the attribute, or not over HTTP, is
 * left as it is.  Returns 0, or ENOBUFS when lines cannot hold the line.
 */
static int
media_cors_send(
	const struct page_media *media,
	struct net_send *send,
	char *lines,
	size_t size)
{
	const struct bind_origin *origin;
	size_t used;
	int remote;
	int own;
	int opaque;
	int count;

	/* Only a request over HTTP of a media with the attribute. */
	remote = net_loader_takes(media->location);
	if (media->cors == PAGE_CORS_NONE || !remote)
		return 0;

	/* The mode, and the cookies the attribute allows. */
	origin = media_document_origin(media);
	send->mode = NET_MODE_CORS;
	send->credentials = NET_CREDENTIALS_INCLUDE;
	if (media->cors == PAGE_CORS_ANONYMOUS) {
		send->credentials = NET_CREDENTIALS_OMIT;
		own = bind_origin_owns_url(origin, media->location);
		if (own)
			send->credentials = NET_CREDENTIALS_SAME_ORIGIN;
	}

	/* The server is told which origin asks: a tuple one, or "null" for one made opaque. */
	if (origin == &media->page->origin)
		opaque = page_origin_sandboxed(media->page);
	else
		opaque = origin->kind == BIND_ORIGIN_OPAQUE;
	if (origin->kind != BIND_ORIGIN_TUPLE && !opaque)
		return 0;
	used = strlen(lines);
	count = snprintf(lines + used, size - used, "Origin: %s\r\n", origin->text);
	if (count < 0 || (size_t)count >= size - used) {
		lines[used] = '\0';
		return ENOBUFS;
	}
	send->headers = lines;

	/* Succeeded: the request asks as the attribute says. */
	return 0;
}

/*
 * Gives a request of a media the rules its redirects are asked against
 * before they are followed; rules holds the text until the request is sent.
 * 0 or ENOMEM.
 */
static int
media_policy_hops(
	const struct page_media *media,
	struct net_send *send,
	struct wb_buffer *rules)
{
	const struct bind_window *window;
	int error;

	/* A window with no policy asks nothing. */
	window = media_window(media);
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* The rules of media-src, when a policy that is enforced has them. */
	error = bind_csp_hop_rules(window, BIND_CSP_MEDIA, rules);
	if (error == 0 && rules->length != 0U) {
		send->hop_check = bind_csp_hop_refused;
		send->hop_rules = wb_buffer_string(rules);
	}
	return error;
}

/*
 * Tells the policies of the redirect an answered request took: one they
 * stopped, or (once in a fetching, for the policies that only report) one
 * that was followed.  1 when the source is refused.
 */
static int
media_policy_answered(
	struct page_media *media,
	const struct net_request *request,
	int error)
{
	const struct net_response *response;
	const char *reached;
	int differs;

	/* A redirect stopped before it was followed. */
	if (error == EPERM) {
		reached = net_request_stopped(request);
		if (reached == NULL)
			return 0;
		(void)media_policy_refused(media, media->location, reached);
		return 1;
	}

	/* A redirect that was followed. */
	if (error != 0 || media->policy_told)
		return 0;
	response = net_request_response(request);
	if (response->url.length == 0U)
		return 0;
	differs = strcmp(wb_buffer_string(&response->url), media->location);
	if (differs == 0)
		return 0;
	media->policy_told = 1;
	return media_policy_refused(media, media->location, wb_buffer_string(&response->url));
}

/*
 * Judges an answer of a media element asked with a crossorigin attribute,
 * before its body goes anywhere: an answer of the document's own origin is
 * taken, and another origin's only when its headers let the document's origin
 * read it (with credentials for use-credentials; "null" once a redirect made
 * the request's origin opaque).  error is the request's: a redirect the loader
 * would not follow (EACCES) is a refusal, and any other failure is left to be
 * handled as one.  Returns 1 when the answer is refused.  A media without the
 * attribute refuses nothing: another origin's answer makes it foreign instead
 * (media_note_origin_url).
 */
static int
media_cors_refused(
	const struct page_media *media,
	const struct net_response *response,
	int error)
{
	const struct bind_origin *origin;
	const char *url;
	const char *requester;
	int credentials;
	int own;
	int allowed;

	/* Without the attribute nothing is refused. */
	if (media->cors == PAGE_CORS_NONE)
		return 0;

	/* A redirect without leave, and any other failure. */
	if (error == EACCES)
		return 1;
	if (error != 0)
		return 0;

	/* An answer of the document's own origin is read as it is. */
	origin = media_document_origin(media);
	url = media->location;
	if (response->url.length != 0U)
		url = wb_buffer_string(&response->url);
	own = bind_origin_owns_response(origin, url, response->origin_changes);
	if (own)
		return 0;

	/* Another's only with its leave. */
	requester = origin->text;
	if (response->origin_tainted)
		requester = "null";
	credentials = media->cors == PAGE_CORS_CREDENTIALS;
	allowed = page_cors_allows_origin(requester, (const char *)response->headers.data, response->headers.length, credentials);
	if (!allowed)
		return 1;

	/* Succeeded: the document may read the answer. */
	return 0;
}

/*
 * Notes the origin a response of the media came from (the final URL, after
 * the redirects): the media is of the page's origin only while every answer
 * so far was, or was one the crossorigin attribute let the document read.
 * What a canvas needs to know of a video it draws.
 */
static void
media_note_origin(
	struct page_media *media,
	const struct net_response *response)
{
	int refused;

	/* An answer the attribute lets the document read does not make the media foreign. */
	if (media->cors != PAGE_CORS_NONE) {
		refused = media_cors_refused(media, response, 0);
		if (!refused) {
			media->answered = 1;
			media_tap_follow(media);
			return;
		}
	}

	/* Any other counts by its origin. */
	media_note_origin_url(media, response->url.length != 0U ? wb_buffer_string(&response->url) : NULL, response->origin_changes);
}

/*
 * Notes an answer's final URL (NULL: the location asked for) and the redirects that changed origin on the way:
 * the media is of the page's origin only while every answer so far was.
 */
static void
media_note_origin_url(
	struct page_media *media,
	const char *url,
	int origin_changes)
{
	if (url == NULL || url[0] == '\0')
		url = media->location;
	media->answered = 1;
	if (url == NULL || !bind_origin_owns_response(media_document_origin(media), url, origin_changes))
		media->foreign = 1;

	/* A script may hear a sound only as it may read the pictures. */
	media_tap_follow(media);
}

/* The loader's callback for a media: its answer is taken while the element is kept. */
static void
media_arrived(
	void *context,
	struct net_request *request)
{
	struct page_media *media;

	/* The media, which waits no longer. */
	media = context;
	media->request = NULL;

	/* A lost record takes no answer: its engine and fetching wait to be given up. */
	if (media->element == NULL)
		return;

	/* The element is kept while the answer is taken. */
	media->held++;
	media_arrived_answer(media, request);
	media->held--;
}

/* Plays a media's body when it came (a failure, or a status other than 2xx, fails the element). */
static void
media_arrived_answer(
	struct page_media *media,
	struct net_request *request)
{
	const struct net_response *response;
	int refused;
	int error;

	/* A response with the media's bytes. */
	error = net_request_error(request);
	response = net_request_response(request);
	refused = media_policy_answered(media, request, error);
	if (refused) {
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/* Nor is one the crossorigin attribute does not let the document read. */
	refused = media_cors_refused(media, response, error);
	if (refused) {
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}
	if (error == 0)
		media_note_origin(media, response);
	if (error == 0 && (response->status < 200 || response->status > 299))
		error = EINVAL;
	if (error != 0) {
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return;
	}

	/* Played from a copy of the body; there is no more to fetch. */
	media_start(media, (const unsigned char *)response->body.data, response->body.length);
	media_element_network(media, MEDIA_NET_DONE);
}

/*
 * Reads the media's preload attribute and makes its block cache (the
 * media is then fetched by ranges).  Returns 0, or the error of making
 * the cache (a program without threads gives ENOTSUP), after which the
 * media is fetched whole.
 */
static int
media_range_prepare(
	struct page_media *media)
{
	struct wb_buffer value;
	const char *text;
	size_t length;
	int matches;
	int found;
	int error;

	/* The preload attribute: none, metadata or auto; anything else, and no attribute, is the element's default, metadata. */
	wb_buffer_init(&value);
	media->preload = MEDIA_PRELOAD_METADATA;
	found = media_attribute(media->page, media->element, "preload", &value);
	if (found) {
		text = wb_buffer_string(&value);
		length = strlen(text);
		matches = media_equal_nocase(text, length, "none");
		if (matches)
			media->preload = MEDIA_PRELOAD_NONE;
		matches = media_equal_nocase(text, length, "auto");
		if (matches)
			media->preload = MEDIA_PRELOAD_AUTO;
	}
	wb_buffer_release(&value);

	/* The block cache; the engine's reads wake the page's thread when they lack a block. */
	error = media_range_create(MEDIA_RANGE_BUDGET, media_wake, media, &media->range);
	if (error != 0) {
		media->range = NULL;
		return error;
	}

	/* A preload of auto reads further ahead than the default. */
	if (media->preload == MEDIA_PRELOAD_AUTO)
		media_range_set_ahead(media->range, MEDIA_RANGE_AHEAD_AUTO);

	/* Succeeded: the cache is made and the media's first request is not yet sent. */
	return 0;
}

/*
 * Sends the first request of a media fetched by ranges (its first block:
 * the answer tells the file's size and whether the server gives ranges at
 * all), once.  A failure marks the media failed.
 */
static void
media_range_begin(
	struct page_media *media)
{
	uint64_t first;
	uint64_t last;
	int error;

	/* Once, and only for a media with a cache. */
	if (media->range == NULL || media->range_started)
		return;
	media->range_started = 1;

	/* The first block is asked for, and taken as the request to send. */
	error = media_range_want(media->range, 0U, 1U);
	if (error == 0)
		error = media_range_next(media->range, &first, &last);
	if (error == 0)
		error = media_range_send(media, first, last);

	/* The first block could not be asked for: the media cannot play. */
	if (error != 0) {
		media->range_mode = MEDIA_RANGE_DEAD;
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
	}
}

/*
 * Sends the requests for the blocks the cache wants, while a request slot
 * is free (the page's thread, from its process and after each answer).  A
 * media whose size is not known yet has its first request out and sends
 * nothing more.
 */
static void
media_range_pump(
	struct page_media *media)
{
	uint64_t first;
	uint64_t last;
	int slot;
	int error;

	/* Only a media read by ranges. */
	if (media->range == NULL || media->range_mode != MEDIA_RANGE_RANGES)
		return;

	/* The wanted blocks, one request each, while a slot is free. */
	slot = media_range_free_slot(media);
	while (slot >= 0) {
		error = media_range_next(media->range, &first, &last);
		if (error != 0)
			return;
		error = media_range_send(media, first, last);
		if (error != 0) {
			/* The reads that wait for the block end with an error (a later read asks again). */
			media_range_fail(media->range, first);
			return;
		}
		slot = media_range_free_slot(media);
	}
}

/* Finds a request slot of a media that is not out; -1 for none. */
static int
media_range_free_slot(
	const struct page_media *media)
{
	int slot;

	/* Each slot. */
	for (slot = 0; slot < MEDIA_RANGE_REQUESTS; slot++) {
		if (!media->fetches[slot].busy)
			return slot;
	}

	/* All are out. */
	return -1;
}

/* Tells whether none of a media's range requests is out. */
static int
media_range_idle(
	const struct page_media *media)
{
	int slot;

	/* Each slot. */
	for (slot = 0; slot < MEDIA_RANGE_REQUESTS; slot++) {
		if (media->fetches[slot].busy)
			return 0;
	}

	/* All are free. */
	return 1;
}

/*
 * Sends the request for a block's bytes (a Range request, with the
 * validator once there is one) in a free slot.  Returns 0, EBUSY (no slot
 * is free), or the error of the request.
 */
static int
media_range_send(
	struct page_media *media,
	uint64_t first,
	uint64_t last)
{
	struct media_fetch *fetch;
	struct wb_buffer referrer;
	struct wb_buffer rules;
	struct net_send send;
	char headers[MEDIA_RANGE_HEADERS_MAX + MEDIA_CORS_LINE_MAX];
	int slot;
	int error;

	/* A slot to keep the request in. */
	slot = media_range_free_slot(media);
	if (slot < 0)
		return EBUSY;

	/* The header lines of the range. */
	error = media_range_request_headers(first, last, media->validator, headers, MEDIA_RANGE_HEADERS_MAX);
	if (error != 0)
		return error;

	/* The slot's record, which the loader gives back with the answer. */
	fetch = &media->fetches[slot];
	fetch->media = media;
	fetch->request = NULL;
	fetch->first = first;
	fetch->last = last;
	fetch->busy = 1;

	/* The GET with the range (the loader keeps its own copy of the headers). */
	memset(&send, 0, sizeof(send));
	send.method = "GET";
	send.headers = headers;
	wb_buffer_init(&referrer);
	wb_buffer_init(&rules);
	error = page_referrer_send(media->page, media_window(media), &referrer, &send);
	if (error == 0)
		error = media_cors_send(media, &send, headers, sizeof(headers));
	if (error == 0)
		error = media_policy_hops(media, &send, &rules);
	if (error == 0)
		error = net_loader_client_send(page_client(media->page), media->location, NET_FETCH_MEDIA, &send, media_range_arrived, fetch, &fetch->request);
	wb_buffer_release(&rules);
	wb_buffer_release(&referrer);
	if (error != 0) {
		fetch->busy = 0;
		fetch->request = NULL;
		return error;
	}

	/* Succeeded: the request is out. */
	media_element_network(media, MEDIA_NET_SENT);
	return 0;
}

/*
 * The loader's callback for a request of a media's ranges: its answer is
 * taken while the element is kept.
 */
static void
media_range_arrived(
	void *context,
	struct net_request *request)
{
	struct media_fetch *fetch;
	struct page_media *media;

	/* The slot is free again, and the answer is the loader's to keep until this returns. */
	fetch = context;
	media = fetch->media;
	fetch->busy = 0;
	fetch->request = NULL;

	/* A lost record takes no answer: its engine and fetching wait to be given up. */
	if (media->element == NULL)
		return;

	/* The element is kept while the answer is taken. */
	media->held++;
	media_range_answer(media, fetch, request);
	media->held--;
}

/*
 * Takes an answer of a media's ranges: the first tells how the media is read,
 * the later ones deliver blocks; then the blocks still wanted are sent.
 */
static void
media_range_answer(
	struct page_media *media,
	struct media_fetch *fetch,
	struct net_request *request)
{
	const struct net_response *response;
	int refused;
	int error;

	/* Reads the request's result, and the origin of an answer that came. */
	error = net_request_error(request);
	response = net_request_response(request);
	refused = media_policy_answered(media, request, error);
	if (refused) {
		media_range_give_up(media);
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/*
	 * Every block is judged against the crossorigin attribute before it reaches the cache the engine reads: one the
	 * document may not read ends the media (before the metadata as an unsupported source, after it as a network error).
	 */
	refused = media_cors_refused(media, response, error);
	if (refused) {
		media_range_give_up(media);
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return;
	}
	if (error == 0)
		media_note_origin(media, response);

	/* The answer by how the media is read: the first, or a later one; an answer after the media was given up is ignored. */
	if (media->range_mode == MEDIA_RANGE_UNKNOWN)
		media_range_first_answer(media, response, error);
	else if (media->range_mode == MEDIA_RANGE_RANGES)
		media_range_later_answer(media, fetch, response, error);

	/* The blocks asked meanwhile. */
	media_range_pump(media);

	/* Nothing is out and nothing more is wanted: the fetching has paused. */
	if (media->range_mode == MEDIA_RANGE_RANGES && media_range_idle(media))
		media_element_network(media, MEDIA_NET_DONE);
}

/*
 * Reads the first answer of a media's ranges.  A 206 gives the size and
 * the first block, and the engine is opened on the block cache; a 200
 * means the server ignores ranges, so the body (the whole file) is played
 * as a file fetched whole; anything else fails the media.
 */
static void
media_range_first_answer(
	struct page_media *media,
	const struct net_response *response,
	int error)
{
	uint64_t first;
	uint64_t last;
	uint64_t total;

	/* The request failed. */
	if (error != 0) {
		media_range_give_up(media);
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return;
	}

	/* A server that ignores ranges sent the whole file: it is played from the bytes, and the cache is not needed. */
	if (response->status == 200) {
		media->range_mode = MEDIA_RANGE_WHOLE;
		media_range_destroy(media->range);
		media->range = NULL;
		media_start(media, (const unsigned char *)response->body.data, response->body.length);
		media_element_network(media, MEDIA_NET_DONE);
		return;
	}

	/* Anything but a partial answer fails the media. */
	if (response->status != 206) {
		media_range_give_up(media);
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return;
	}

	/* The range answered is the file's start, and the file's size is known. */
	error = media_range_content_range(response, &first, &last, &total);
	if (error == 0 && first != 0U)
		error = EINVAL;
	if (error == 0)
		error = media_range_set_size(media->range, total);
	if (error != 0) {
		media_range_give_up(media);
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return;
	}

	/* The validator the later requests carry, and the block that came. */
	media_range_pick_validator(media, response);
	media->range_mode = MEDIA_RANGE_RANGES;
	media_range_store(media, 0U, MEDIA_RANGE_BLOCK - 1U, response);

	/* The engine reads the file through the cache. */
	media_range_open(media, total);
}

/*
 * Reads a later answer of a media's ranges.  A 206 for the range asked
 * gives its block; a 200 (the validator no longer matched: the resource
 * changed), another status or a failure ends the reads waiting for the
 * block with an error, and a 200 or a changed size ends the media's reads
 * for good.
 */
static void
media_range_later_answer(
	struct page_media *media,
	struct media_fetch *fetch,
	const struct net_response *response,
	int error)
{
	uint64_t first;
	uint64_t last;
	uint64_t total;

	/* The request failed: the reads waiting for the block end with an error. */
	if (error != 0) {
		media_range_fail(media->range, fetch->first);
		return;
	}

	/* The whole resource instead of the range: it is not the file the engine opened. */
	if (response->status == 200) {
		media_range_fail(media->range, fetch->first);
		media_range_give_up(media);
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return;
	}

	/* Anything but a partial answer. */
	if (response->status != 206) {
		media_range_fail(media->range, fetch->first);
		return;
	}

	/* The range answered is the one asked, of a file of the size known. */
	error = media_range_content_range(response, &first, &last, &total);
	if (error != 0 || first != fetch->first) {
		media_range_fail(media->range, fetch->first);
		return;
	}
	if (total != media_range_size(media->range)) {
		media_range_fail(media->range, fetch->first);
		media_range_give_up(media);
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return;
	}

	/* The block that came. */
	media_range_store(media, fetch->first, fetch->last, response);
}

/*
 * Delivers the body of an answer to the cache.  An answer shorter than
 * the range asked leaves its last block unstored (it is asked again); a
 * server that keeps answering short fails the block's reads.
 */
static void
media_range_store(
	struct page_media *media,
	uint64_t first,
	uint64_t last,
	const struct net_response *response)
{
	uint64_t size;
	uint64_t expected;
	int error;

	/* The bytes the range asked for, up to the file's end. */
	size = media_range_size(media->range);
	if (last >= size)
		last = size - 1U;
	expected = last - first + 1U;

	/* The body into the cache. */
	error = media_range_deliver(media->range, first, (const unsigned char *)response->body.data, response->body.length);
	if (error != 0) {
		media_range_fail(media->range, first);
		return;
	}

	/* The bytes that came are progress. */
	media_element_network(media, MEDIA_NET_BYTES);

	/* An answer that came whole ends the run of short ones. */
	if (response->body.length >= expected) {
		media->short_answers = 0U;
		return;
	}

	/* A short answer: the block is asked again, up to a limit. */
	media->short_answers++;
	if (media->short_answers > MEDIA_RANGE_SHORT_MAX) {
		media->short_answers = 0U;
		media_range_fail(media->range, first);
	}
}

/* Opens the engine on the block cache of a file of total bytes; a failure marks the media failed. */
static void
media_range_open(
	struct page_media *media,
	uint64_t total)
{
	struct media_source source;
	int error;

	/* The engine reads through the cache; its thread waits there for the blocks. */
	source.read_at = media_range_read_at;
	source.size = total;
	source.context = media->range;
	error = media_open_engine(media, NULL, &source);
	if (error != 0) {
		media_range_give_up(media);
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
	}
}

/* Ends the media's fetching by ranges: no more requests, and the engine's reads end with an error. */
static void
media_range_give_up(
	struct page_media *media)
{
	/* No request is sent after this, and no answer is read. */
	media->range_mode = MEDIA_RANGE_DEAD;
	media_range_stop(media->range);
}

/*
 * Reads the range an answer's Content-Range header gives.  Returns 0, or
 * ENOENT (no such header, or an unknown total) or EINVAL (not a range).
 */
static int
media_range_content_range(
	const struct net_response *response,
	uint64_t *first,
	uint64_t *last,
	uint64_t *total)
{
	const char *value;
	size_t length;
	int found;
	int error;

	/* The header. */
	found = media_response_header(response, "content-range", &value, &length);
	if (!found)
		return ENOENT;

	/* Its range and total. */
	error = media_range_parse_content_range(value, length, first, last, total);
	if (error != 0)
		return error;

	/* Succeeded: the range and the total are read. */
	return 0;
}

/*
 * Keeps the validator the later requests of a media carry: the answer's
 * strong ETag, else its Last-Modified when the answer's Date is at least
 * a second later (a strong date); else none, and the later requests carry
 * no If-Range.
 */
static void
media_range_pick_validator(
	struct page_media *media,
	const struct net_response *response)
{
	const char *etag;
	const char *modified;
	const char *date;
	size_t etag_length;
	size_t modified_length;
	size_t date_length;
	int64_t modified_seconds;
	int64_t date_seconds;
	int found;
	int valid;

	/* None until one is found. */
	free(media->validator);
	media->validator = NULL;

	/* A strong entity tag (a weak one, W/"...", does not say the bytes are the same). */
	etag = (const char *)response->etag.data;
	etag_length = response->etag.length;
	if (etag_length > 0U) {
		if (etag_length < 2U || etag[0] != 'W' || etag[1] != '/') {
			media->validator = media_validator_copy(etag, etag_length);
			if (media->validator != NULL)
				return;
		}
	}

	/* Otherwise the Last-Modified date, when it is a second before the answer's own date. */
	found = media_response_header(response, "last-modified", &modified, &modified_length);
	if (!found)
		return;
	found = media_response_header(response, "date", &date, &date_length);
	if (!found)
		return;
	valid = page_http_date(modified, modified_length, &modified_seconds);
	if (!valid)
		return;
	valid = page_http_date(date, date_length, &date_seconds);
	if (!valid)
		return;
	if (date_seconds - modified_seconds < 1)
		return;

	/* A strong date: the later requests carry it. */
	media->validator = media_validator_copy(modified, modified_length);
}

/* Copies a validator's text (NULL when it is empty, too long, or holds a control character, which a header line cannot). */
static char *
media_validator_copy(
	const char *text,
	size_t length)
{
	unsigned char c;
	size_t index;
	char *copy;

	/* A length a header carries. */
	if (length == 0U || length > MEDIA_VALIDATOR_MAX)
		return NULL;

	/* Each character is printable. */
	for (index = 0; index < length; index++) {
		c = (unsigned char)text[index];
		if (c < 0x20U || c == 0x7fU)
			return NULL;
	}

	/* The copy. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length);
	copy[length] = '\0';

	/* Succeeded: the copy is the caller's to free. */
	return copy;
}

/*
 * Finds a header of an answer by its name (lower case in name): *value
 * and *length are its text without the whitespace around it.  Returns 1
 * when it is there.
 */
static int
media_response_header(
	const struct net_response *response,
	const char *name,
	const char **value,
	size_t *length)
{
	const char *text;
	size_t total;
	size_t name_length;
	size_t position;
	size_t end;
	size_t start;
	int matches;

	/* The lines, each ending in LF. */
	text = (const char *)response->headers.data;
	total = response->headers.length;
	name_length = strlen(name);
	position = 0U;

	/* Each line, until the one with the name. */
	while (position < total) {
		end = position;
		while (end < total && text[end] != '\n')
			end++;

		/* The name, a colon. */
		if (end - position > name_length && text[position + name_length] == ':') {
			matches = media_equal_nocase(text + position, name_length, name);
			if (matches) {
				/* The value without the whitespace around it. */
				start = position + name_length + 1U;
				while (start < end && (text[start] == ' ' || text[start] == '\t'))
					start++;
				while (end > start && (text[end - 1U] == ' ' || text[end - 1U] == '\t' || text[end - 1U] == '\r'))
					end--;
				*value = text + start;
				*length = end - start;
				return 1;
			}
		}
		position = end + 1U;
	}

	/* Not there. */
	return 0;
}

/* Tells whether a text of a length is the lower-case text, ignoring the case of its letters. */
static int
media_equal_nocase(
	const char *text,
	size_t length,
	const char *lower)
{
	size_t index;
	int c;

	/* The same length. */
	if (strlen(lower) != length)
		return 0;

	/* Each letter. */
	for (index = 0; index < length; index++) {
		c = (unsigned char)text[index];
		if (c >= 'A' && c <= 'Z')
			c += 0x20;
		if (c != (unsigned char)lower[index])
			return 0;
	}

	/* The same. */
	return 1;
}

/* Reads count decimal digits of a text; 0 when one is not a digit. */
static int
media_digits(
	const char *text,
	size_t count,
	int64_t *value)
{
	size_t index;
	int64_t number;

	/* Each digit. */
	number = 0;
	for (index = 0; index < count; index++) {
		if (text[index] < '0' || text[index] > '9')
			return 0;
		number = number * 10 + (text[index] - '0');
	}

	/* Succeeded: the number is read. */
	*value = number;
	return 1;
}

/* The engine's source of fetched bytes: a copy of the bytes asked (they stay while the engine lives). */
static int
media_read_at(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	struct page_media *media;

	/* Within the bytes. */
	media = context;
	if (offset > media->length || size > media->length - offset)
		return EINVAL;
	memcpy(data, media->bytes + offset, size);
	return 0;
}

/* Finds an element's media in the table. */
struct page_media *
media_find(
	const struct page *page,
	const struct dom_element *element)
{
	struct page_media *media;
	size_t index;

	/* Each media of the table. */
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->element == element)
			return media;
	}

	/* Not in the table. */
	return NULL;
}

/*
 * Tells the window of the document a media element is in: a frame's for a
 * frame document of this agent, NULL when that frame's window went (its
 * element tells its scripts nothing), and the page's for the page's own
 * document and a document without a window.
 */
struct bind_window *
media_window(
	const struct page_media *media)
{
	struct bind_window *window;

	window = media->element->node.document->view;
	if (media->element->node.document == media->page->document || window == NULL)
		return media->page->window;
	if (window->detached)
		return NULL;
	return window;
}

/* Tells the origin of the document a media element is in: its window's, or the page's. */
static const struct bind_origin *
media_document_origin(
	const struct page_media *media)
{
	const struct bind_window *window;

	window = media->element->node.document->view;
	if (media->element->node.document == media->page->document || window == NULL)
		return &media->page->origin;
	return bind_window_origin(window);
}

/*
 * Writes a source of a media element resolved against its document's base
 * URL (the page's, or a frame document's own).  Returns 0, EINVAL for a
 * source that is not a URL, or ENOMEM.
 */
int
media_resolve(
	struct page_media *media,
	const char *href,
	struct wb_buffer *location)
{
	struct dom_document *document;
	struct net_url url;
	struct wb_buffer base;
	int error;

	/* The page's own document (and one without a window): the page's base. */
	document = media->element->node.document;
	if (document == media->page->document || document->view == NULL)
		return page_resolve_href(media->page, href, location);

	/* A frame's: its document's base. */
	wb_buffer_init(&base);
	error = bind_reflection_base(document, &url);
	if (error == 0) {
		error = net_url_serialize(&url, 0, &base);
		net_url_release(&url);
	} else if (error != ENOMEM) {
		error = EINVAL;
	}
	if (error == 0)
		error = page_resolve_location(wb_buffer_string(&base), href, location);
	wb_buffer_release(&base);
	if (error == 0)
		error = bind_csp_upgrade(document->view, location);
	return error;
}

/*
 * Draws an engine's picture: when it opened, the video's picture of its
 * size is made and the video's box laid out at that size (both again when
 * the pictures come in another size); then the picture whose time has come
 * is scaled into it.
 * The engine's state (before: the round before's) is read already.  A video
 * whose pictures are taken as they are (a layer asked for, or shown) takes
 * them instead (media_follow_take).  Returns 1 when the page is to be
 * painted again.
 */
static int
media_follow(
	struct page_media *media,
	unsigned before)
{
	uint32_t *pixels;
	double next;
	int resized;
	int drawn;
	int error;

	/* Opened: the video's picture of its size, which the video's layer's number marks for the list, and its box at that size. */
	resized = 0;
	if (before == MEDIA_OPENING && media->status.state == MEDIA_PAUSED) {
		if (media->status.width > 0 && media->status.height > 0 && media->bitmap.pixels == NULL) {
			error = img_bitmap_create(&media->bitmap, media->status.width, media->status.height);
			if (error == 0) {
				media->bitmap.layer = media->layer_id;
				media->bitmap.blank = 1;
				media_sized_layout(media);
				resized = 1;
			}
		}
	}

	/* A sound alone in a <video> with controls has a box of the default size, clear, for the controls to be drawn over. */
	if (before == MEDIA_OPENING && media->status.state == MEDIA_PAUSED)
		resized |= media_sound_box(media);

	/* The pictures come in another size: the picture follows it. */
	resized |= media_size_follow(media);

	/* The time of the next picture is known only when one was let go. */
	media->let_go_wait = 0;

	/* A video that does not play draws seldom: the spares' memory goes. */
	if (media->status.state != MEDIA_PLAYING)
		media_spares_release(media);

	/*
	 * A page that is not seen draws no picture: the one whose time has come is taken and let go, so that the engine reads
	 * and decodes on (a picture left untaken would fill its ring, and the sound behind it would wait).  A seek's picture
	 * is followed as before, as the page's seeked waits for it.
	 */
	if (media->page->background && !media->seeking && media->status.state == MEDIA_PLAYING) {
		media_picture_let_go(media);
		return resized;
	}

	/* The pictures taken as they are. */
	if (media->route != PAGE_MEDIA_BITMAP)
		return media_follow_take(media) | resized;

	/* The picture whose time has come, into the bitmap (a new serial: the GPU takes it anew). */
	if (media->bitmap.pixels == NULL)
		return resized;

	/* Pixels a committed frame still draws are not drawn over: the picture goes into others (without memory, no picture this time). */
	pixels = media_target(media);
	if (pixels == NULL)
		return resized;
	drawn = media_engine_picture(media->engine, pixels, (size_t)media->bitmap.width, media->bitmap.width, media->bitmap.height, &next);
	if (drawn <= 0)
		return resized;
	media->pictures++;

	/* The drawn pixels are the bitmap's, with a new serial. */
	media_target_done(media, pixels);
	return media_picture_done(media);
}

/*
 * Gives a <video> with controls whose media has no pictures a clear bitmap of the default size, which its controls are
 * drawn over (no layer: nothing is shown in it).  Returns 1 when it was made.
 */
static int
media_sound_box(
	struct page_media *media)
{
	int is_video;
	int error;

	/* Only a <video> with controls and no picture of its own yet. */
	if (media->status.width != 0 || media->bitmap.pixels != NULL)
		return 0;
	is_video = dom_element_is(&media->element->node, DOM_NS_HTML, DOM_TAG_VIDEO);
	if (!is_video || dom_attribute_ascii(media->element, "controls") == NULL)
		return 0;

	/* The bitmap, clear; without memory the element stays without controls. */
	error = img_bitmap_create(&media->bitmap, MEDIA_DEFAULT_WIDTH, MEDIA_DEFAULT_HEIGHT);
	if (error != 0)
		return 0;

	/* Its size is not a picture's: a width alone does not give it a height. */
	media->bitmap.no_ratio = 1;
	media->bitmap.blank = 1;
	media_sized_layout(media);

	/* Succeeded: the box is there. */
	return 1;
}

/*
 * Follows a change of the size the engine's pictures come in (the one it
 * told when it opened, or a later picture's): a bitmap with pixels is made
 * again at the new size with the last picture drawn into it (without
 * memory the old one is kept, the pictures scaled into it), the layer's
 * stand-in takes the size, and the video's box is laid out again.  A video
 * with no bitmap yet has nothing to follow.  Returns 1 when the bitmap
 * changed (the page is painted again).
 */
static int
media_size_follow(
	struct page_media *media)
{
	struct img_bitmap made;
	int width;
	int height;

	/* A bitmap of another size than the pictures'. */
	width = media->status.width;
	height = media->status.height;
	if (width <= 0 || height <= 0 || media->bitmap.width <= 0 || (media->bitmap.width == width && media->bitmap.height == height))
		return 0;

	/* The layer's stand-in: the size alone. */
	if (media->bitmap.pixels == NULL) {
		media->bitmap.width = width;
		media->bitmap.height = height;
		img_bitmap_renew(&media->bitmap);
		media_sized_layout(media);
		return 1;
	}

	/* Pixels: a bitmap of the new size in place of the old, with the layer's number the list reads. */
	if (img_bitmap_create(&made, width, height) != 0)
		return 0;
	made.layer = media->layer_id;
	if (media->pictures == 0U)
		made.blank = 1;
	img_bitmap_release(&media->bitmap);
	media->bitmap = made;
	media_spares_release(media);

	/* The last picture into it (the engine's), then the layout and the serial. */
	if (media->route == PAGE_MEDIA_BITMAP)
		(void)media_engine_redraw(media->engine, media->bitmap.pixels, (size_t)width, width, height);
	media_sized_layout(media);
	return media_picture_done(media);
}

/*
 * Lays out again, when a video's size is known or changes,
 * what its size changes: the video's box alone, for one of the page's own document that had a box in
 * the last layout (the other boxes are taken from it as they were).  One
 * not in its document's tree, or one that had no box (not displayed), is
 * not laid out: a layout that gives it a box makes the box anew, which
 * takes the picture the video has then.  One of a frame's document, whose
 * boxes this page's layout is not made of, lays out its document again, as
 * for a picture of it that arrived.
 */
static void
media_sized_layout(
	struct page_media *media)
{
	struct page *page;
	struct dom_element *element;

	/* One with no box: not in the tree. */
	page = media->page;
	element = media->element;
	if (!dom_is_connected(&element->node))
		return;

	/* One of a frame's document: its document alone is laid out again. */
	if (element->node.document != page->document) {
		page->images_generation++;
		element->node.document->images_generation++;
		dom_note_change(&element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
		return;
	}

	/* One with no box in the last layout. */
	if (page->laid_out && !page->laying_out && !page->gate_verifying && page->painting == 0 && !page_node_has_box(page, &element->node))
		return;

	/* The video's box. */
	page->images_generation++;
	dom_note_change(&element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
}

/* Notes that a video played or was sought since its load: its poster gives way to its pictures. */
void
media_poster_end(
	struct page_media *media)
{
	/* Once since the load. */
	if (media->poster_done)
		return;
	media->poster_done = 1;
	media_poster_changed(media);

	/* The captions held since before it are drawn from now. */
	if (media->caption_count != 0)
		media->page->media_generation++;
}

/* Lays the box of a video with a poster out again, for it to take the picture shown now. */
static void
media_poster_changed(
	struct page_media *media)
{
	const struct vm_string *value;

	/* Without a poster the box has the media's picture already. */
	value = dom_attribute_ascii(media->element, "poster");
	if (value != NULL)
		media_sized_layout(media);
}

/* Finishes a picture drawn into the bitmap: a serial the GPU takes it anew by.  Returns 1 (drawn). */
static int
media_picture_done(
	struct page_media *media)
{
	/* The first picture drawn into the bitmap is one to show, in place of the poster. */
	if (media->pictures != 0U && media->bitmap.blank) {
		media->bitmap.blank = 0;
		if (media->poster_done)
			media_poster_changed(media);
	}

	/* The new serial. */
	img_bitmap_renew(&media->bitmap);

	/* Drawn. */
	return 1;
}

/*
 * Gives the pixels a whole picture of the video is drawn into, every one
 * of them drawn over (nothing is copied, but for a video that does not
 * play): the bitmap's when nobody else holds them, otherwise a spare's (a
 * picture before, which no frame holds any more), made anew when every
 * spare is still held or none is kept.  A video that does not play keeps
 * no spare: its bitmap is made its own.
 * media_target_done makes them the bitmap's once drawn; pixels not drawn
 * stay the spare's.  Returns NULL without memory.
 */
static uint32_t *
media_target(
	struct page_media *media)
{
	struct img_bitmap fresh;
	struct img_bitmap *spare;
	int index;

	/* The bitmap's own. */
	if (!img_bitmap_shared(&media->bitmap))
		return media->bitmap.pixels;

	/* A video that does not play draws seldom: the bitmap is made its own (one copy for a picture drawn), and no spare is kept. */
	if (media->status.state != MEDIA_PLAYING) {
		if (img_bitmap_writable(&media->bitmap) != 0)
			return NULL;
		return media->bitmap.pixels;
	}

	/* A spare that is free, of the bitmap's size. */
	for (index = 0; index < MEDIA_SPARES; index++) {
		spare = &media->spare[index];
		if (spare->pixels != NULL && !img_bitmap_shared(spare) && spare->width == media->bitmap.width &&
		    spare->height == media->bitmap.height)
			return spare->pixels;
	}

	/* New pixels, in place of a spare that is empty or of another size, else of the first (the frame that holds its pixels keeps them). */
	if (img_bitmap_create(&fresh, media->bitmap.width, media->bitmap.height) != 0)
		return NULL;
	spare = &media->spare[0];
	for (index = MEDIA_SPARES - 1; index >= 0; index--) {
		if (media->spare[index].pixels == NULL || media->spare[index].width != media->bitmap.width ||
		    media->spare[index].height != media->bitmap.height)
			spare = &media->spare[index];
	}
	img_bitmap_release(spare);
	*spare = fresh;
	return spare->pixels;
}

/*
 * Makes the pixels a picture was drawn into (media_target's) the bitmap's:
 * the spare's change places with the bitmap's, which a committed frame
 * may still hold.  The bitmap keeps its size, serial and lineage.
 */
static void
media_target_done(
	struct page_media *media,
	const uint32_t *pixels)
{
	struct img_bitmap *spare;
	struct img_hold *hold;
	uint32_t *before;
	int index;

	/* The bitmap's own were drawn into: nothing changes places. */
	if (pixels == media->bitmap.pixels)
		return;

	/* The spare drawn into. */
	for (index = 0; index < MEDIA_SPARES; index++) {
		spare = &media->spare[index];
		if (spare->pixels == pixels) {
			/* The two change places. */
			before = media->bitmap.pixels;
			hold = media->bitmap.hold;
			media->bitmap.pixels = spare->pixels;
			media->bitmap.hold = spare->hold;
			spare->pixels = before;
			spare->hold = hold;
			return;
		}
	}
}

/* Lets go of the spares' pixels (a frame that holds them keeps them). */
static void
media_spares_release(
	struct page_media *media)
{
	int index;

	/* Each spare. */
	for (index = 0; index < MEDIA_SPARES; index++)
		img_bitmap_release(&media->spare[index]);
}

/* Takes the picture whose time has come and lets it go undrawn, and notes when the next one is due when that is soon. */
static void
media_picture_let_go(
	struct page_media *media)
{
	struct media_frame *frame;
	double next;
	int taken;

	/* The latest due, if any. */
	frame = NULL;
	next = -1.0;
	taken = media_engine_take(media->engine, &frame, &next);
	if (taken > 0 && frame != NULL)
		media_frame_free(&frame);

	/* The ring gave its last picture: the engine fills it at once, so it is looked at again soon. */
	if (next < 0.0) {
		if (taken > 0)
			media->let_go_wait = MEDIA_LET_GO_LEAST_MS;
		return;
	}

	/* The next one's time, at the rate played, when it is sooner than the pace the sound is looked after at. */
	if (media->engine_rate > 0.0)
		next /= media->engine_rate;
	next = ceil(next * 1000.0);
	if (next >= MEDIA_IDLE_POLL_MS)
		return;
	media->let_go_wait = next > MEDIA_LET_GO_LEAST_MS ? (int)next : MEDIA_LET_GO_LEAST_MS;
}

/*
 * Takes the picture whose time has come as the engine has it (a video whose
 * pictures are not scaled by the engine): one the GPU holds goes to the
 * view's layer, one in the CPU's memory is scaled into the bitmap.  Returns
 * 1 when the bitmap changed (the page is painted again).
 */
static int
media_follow_take(
	struct page_media *media)
{
	struct media_gpu_picture described;
	struct media_frame *frame;
	double next;
	int taken;

	/* The picture, the latest that is due. */
	frame = NULL;
	taken = media_engine_take(media->engine, &frame, &next);
	if (taken <= 0 || frame == NULL)
		return 0;
	if (media_frame_gpu(frame, &described) == 0)
		return media_take_gpu(media, frame);
	return media_take_cpu(media, frame);
}

/*
 * Takes a picture the GPU holds: while the video has no layer asked for it
 * is not wanted (the engine is still being asked to give pictures in the
 * CPU's memory), otherwise it goes to the layer, and the bitmap becomes the
 * layer's stand-in (its size, no pixels) at the first.  A picture the
 * compositor cannot show (no scanout capability) is given back and the
 * layer is refused.  Returns 1 when the bitmap became the stand-in.
 */
static int
media_take_gpu(
	struct page_media *media,
	struct media_frame *frame)
{
	struct browser_video_picture *picture;
	int width;
	int height;
	int blank;
	int drawn;

	/* Pictures after the engine was asked for the CPU's again are not wanted. */
	if (media->route == PAGE_MEDIA_ASK_CPU || media->route == PAGE_MEDIA_TAKE_CPU || media->page->video == NULL) {
		media_frame_free(&frame);
		return 0;
	}

	/* A picture the layer cannot show: back, and the layer is given up. */
	picture = view_video_picture_new(frame);
	if (picture == NULL) {
		media_frame_free(&frame);
		media_layer_refuse(media);
		return 0;
	}

	/* The first picture: the bitmap keeps its size and loses its pixels, which the list paints a hole for. */
	drawn = 0;
	if (media->bitmap.pixels != NULL) {
		width = media->bitmap.width;
		height = media->bitmap.height;
		blank = media->bitmap.blank;
		img_bitmap_release(&media->bitmap);
		media_spares_release(media);
		media->bitmap.width = width;
		media->bitmap.height = height;
		media->bitmap.layer = media->layer_id;
		img_bitmap_renew(&media->bitmap);
		drawn = 1;

		/* The first picture of one that plays takes the poster's place. */
		if (blank && media->poster_done)
			media_poster_changed(media);
	}
	media->route = PAGE_MEDIA_LAYER;
	media->ineligible_since_us = wb_stats_now_us();

	/* The picture is the layer's (and the page is told of the change when the bitmap changed). */
	view_video_post(media->page->video, media->layer_id, picture);
	return drawn;
}

/*
 * Takes a picture in the CPU's memory: scaled into the bitmap (made again
 * when it was the layer's stand-in), and the layer, when there was one,
 * ends.  Returns 1 when the bitmap changed.
 */
static int
media_take_cpu(
	struct page_media *media,
	struct media_frame *frame)
{
	uint32_t *pixels;
	int width;
	int height;
	int error;

	/* The bitmap, made again when the layer's stand-in has none (at its size, with the layer's number the list reads). */
	if (media->bitmap.pixels == NULL) {
		width = media->bitmap.width;
		height = media->bitmap.height;
		if (width <= 0 || height <= 0) {
			media_frame_free(&frame);
			return 0;
		}
		error = img_bitmap_create(&media->bitmap, width, height);
		if (error != 0) {
			media->bitmap.width = width;
			media->bitmap.height = height;
			media->bitmap.layer = media->layer_id;
			media_frame_free(&frame);
			return 0;
		}
		media->bitmap.layer = media->layer_id;
	}

	/* Pixels a committed frame still draws are not drawn over. */
	pixels = media_target(media);
	error = ENOMEM;
	if (pixels != NULL)
		error = media_frame_scale(frame, &media->scaler, pixels, (size_t)media->bitmap.width * sizeof(uint32_t),
		    media->bitmap.width, media->bitmap.height);
	media_frame_free(&frame);
	if (error != 0)
		return 0;
	media_target_done(media, pixels);
	media->pictures++;

	/* A layer that was shown ends with the first picture the page draws itself. */
	if (media->route == PAGE_MEDIA_LAYER || media->route == PAGE_MEDIA_ASK_CPU) {
		view_video_retire(media->page->video, media->layer_id);
		media->route = PAGE_MEDIA_TAKE_CPU;
	}

	/* The serial. */
	return media_picture_done(media);
}

/*
 * Registers the engine of a video with the view's presenter, which takes
 * its pictures from then on, on its own thread (a script that keeps the
 * page's thread busy does not stop them).  Only a video of a view that has
 * a presenter has its pictures taken so (its controls are items of the
 * page's list, drawn over the picture); others stay with the page
 * (media_follow).
 */
static void
media_source_add(
	struct page_media *media)
{
	int error;
	int width;
	int height;
	uint64_t posted;

	/* Not registered yet. */
	media->presenting = 0;
	media->source_route = VIEW_VIDEO_ROUTE_CPU;
	if (media->page->video == NULL || media->layer_id == 0U || media->engine == NULL)
		return;

	/* The pictures the layer's slot holds from an earlier engine are not this engine's (read before the engine is registered: only its presenter posts to the slot, and it may post at once). */
	media->board_base = 0U;
	if (view_video_cpu_info(media->page->video, media->layer_id, &width, &height, &posted))
		media->board_base = posted;

	/* The pictures go as the CPU's until the page asks for a layer. */
	error = view_video_source_add(media->page->video, media->engine, media->layer_id, VIEW_VIDEO_ROUTE_CPU, 0, 0);
	if (error != 0)
		return;
	media->presenting = 1;
	media->board = 1;
}

/*
 * Takes the engine out of the presenter's table, after the take under way
 * (the engine may be closed after it).
 */
static void
media_source_remove(
	struct page_media *media)
{
	/* A video the page follows has nothing to take out. */
	if (!media->presenting)
		return;
	view_video_source_remove(media->page->video, media->engine);
	media->presenting = 0;
}

/*
 * Tells the presenter how the engine's pictures go: those the GPU holds go
 * to the layer while the video asks for one, has it, or gave it up and
 * waits for the CPU's pictures (they come from the engine's next key frame,
 * and the video would stand still until then), the others are the
 * drawing's.
 */
static void
media_source_sync(
	struct page_media *media)
{
	int want;

	/* A video the presenter takes from, whose route differs from the one it was given. */
	if (!media->presenting)
		return;
	want = VIEW_VIDEO_ROUTE_CPU;
	if (media->route == PAGE_MEDIA_ASK_GPU || media->route == PAGE_MEDIA_LAYER || (media->route == PAGE_MEDIA_ASK_CPU && !media->layer_refused))
		want = VIEW_VIDEO_ROUTE_LAYER;
	if (want == media->source_route)
		return;
	if (view_video_source_update(media->page->video, media->engine, want, 0, 0) == 0)
		media->source_route = want;
}

/*
 * Follows what the presenter did with the pictures: the first picture the
 * GPU holds shown in the layer makes the layer's route, one in the CPU's
 * memory that came after it (or after the layer was given up) ends the
 * layer, and a picture the layer could not show gives it up.  Returns 1
 * when the page is to be painted again.
 */
static int
media_present_events(
	struct page_media *media,
	unsigned events)
{
	int changed;

	/* The layer shows the first picture. */
	changed = 0;
	if ((events & VIEW_VIDEO_EVENT_GPU_SHOWN) != 0U && media->route == PAGE_MEDIA_ASK_GPU) {
		media->route = PAGE_MEDIA_LAYER;
		media->ineligible_since_us = wb_stats_now_us();
		changed = 1;
	}

	/* A picture the program cannot show: given up for the CPU's pictures, and not asked for again (the presenter counted it). */
	if ((events & VIEW_VIDEO_EVENT_REFUSED) != 0U && !media->layer_refused &&
	    (media->route == PAGE_MEDIA_ASK_GPU || media->route == PAGE_MEDIA_LAYER)) {
		media->layer_refused = 1;
		media_layer_demote(media, PAGE_MEDIA_ASK_CPU);
	}

	/* The first picture in the CPU's memory after the layer's (or the layer's given up): the layer ends with it. */
	if ((events & VIEW_VIDEO_EVENT_CPU) != 0U && (media->route == PAGE_MEDIA_LAYER || media->route == PAGE_MEDIA_ASK_CPU)) {
		view_video_unclaim(media->page->video, media->layer_id);
		media->route = PAGE_MEDIA_TAKE_CPU;
		media_source_sync(media);
		changed = 1;
	}
	return changed;
}

/*
 * The video's picture for the page whose engine's pictures the presenter
 * takes: the bitmap is the stand-in the page's list paints a video item
 * for (the video's size, no pixels), made when the engine has told its
 * size, which lays the video's box out at that size.  A change of the size
 * the pictures come in is told to the item and lays the box out again.
 * The pictures themselves do not touch the page.
 * Returns 1 when the page is to be painted again.
 */
static int
media_present(
	struct page_media *media)
{
	int changed;

	/* A sound's clear box gives way when pictures come after it (the element's next source is a video). */
	if (media->bitmap.pixels != NULL && media->bitmap.layer == 0U && media->status.width > 0)
		img_bitmap_release(&media->bitmap);

	/* A sound alone has its box here too: the page of a presenter's media does not follow it in media_follow. */
	changed = 0;
	if (media->status.state != MEDIA_OPENING && media->status.state != MEDIA_FAILED)
		changed = media_sound_box(media);

	/* The stand-in, and the video's box, at the size the video came with. */
	if (media->bitmap.width == 0 && media->status.width > 0 && media->status.height > 0) {
		media->bitmap.width = media->status.width;
		media->bitmap.height = media->status.height;
		media->bitmap.layer = media->layer_id;
		img_bitmap_renew(&media->bitmap);
		media_sized_layout(media);
		changed = 1;
	}
	if (media->bitmap.layer == 0U || media->status.picture == 0U)
		return changed;

	/* The pictures come in another size: the item is painted with it, and the video's box laid out again. */
	changed |= media_size_follow(media);
	return changed;
}

/*
 * Decides, once each round, whether the video's pictures go to a layer:
 * a video the page's list says a layer could show for a second, that plays,
 * while the program can show an NV12 layer below its frame and no other
 * video of the view has the layer, is asked of the engine as pictures the
 * GPU holds; a layer that cannot be shown for a second, or that the program
 * cannot show any more (or not at the size the video has come to), is
 * given up (the engine is asked for pictures in the CPU's memory again,
 * which come from its next key frame).
 */
static void
media_route_update(
	struct page_media *media)
{
	struct view_video *video;
	int64_t now;
	int caps;

	/* Only a video with a layer's number and an engine. */
	video = media->page->video;
	if (video == NULL || media->layer_id == 0U || media->engine == NULL)
		return;
	now = wb_stats_now_us();
	caps = view_video_caps(video, media->status.width, media->status.height);

	/* A video only its size keeps from a layer is told to the log once. */
	if (caps == VIEW_VIDEO_CAPS_NONE && media->layer_eligible && !media->layer_too_large &&
	    view_video_caps(video, 0, 0) == VIEW_VIDEO_CAPS_NV12_BELOW) {
		media->layer_too_large = 1;
		fprintf(stderr, "BROWSER MEDIA %dx%d is larger than the largest layer; drawn from the CPU's memory\n",
			media->status.width, media->status.height);
	}

	/* The numbers of the pictures the GPU holds, for the view's counters. */
	if (media->route != PAGE_MEDIA_BITMAP)
		view_video_gauges(video, media->status.gpu_hold, media->status.gpu_waits, media->status.gpu_readback);

	/* A video that draws itself asks for a layer when it can have one for a second. */
	if (media->route == PAGE_MEDIA_BITMAP || media->route == PAGE_MEDIA_TAKE_CPU) {
		if (caps != VIEW_VIDEO_CAPS_NV12_BELOW || !media->layer_eligible || media->layer_refused || media->gpu_denied)
			return;

		/* A turned video is drawn into the window: a layer would show the samples as they are stored. */
		if (media->status.turn != 0U)
			return;
		if (media->status.state != MEDIA_PLAYING || !media->status.has_video)
			return;
		if (now - media->eligible_since_us < MEDIA_LAYER_HOLD_US)
			return;
		if (!view_video_claim(video, media->layer_id))
			return;
		media->route = PAGE_MEDIA_ASK_GPU;
		media_source_sync(media);
		(void)media_engine_set_gpu(media->engine, 1U);
		view_video_count(video, VIEW_VIDEO_COUNT_PROMOTION);
		return;
	}

	/* The engine was asked for pictures the GPU holds and read them back instead: not asked again. */
	if (media->route == PAGE_MEDIA_ASK_GPU) {
		if (media->status.gpu_readback) {
			media->gpu_denied = 1;
			media_layer_demote(media, PAGE_MEDIA_TAKE_CPU);
			return;
		}
		if (caps == VIEW_VIDEO_CAPS_NONE || (!media->layer_eligible && now - media->ineligible_since_us >= MEDIA_LAYER_HOLD_US))
			media_layer_demote(media, PAGE_MEDIA_TAKE_CPU);
		return;
	}

	/* A layer that cannot be shown any more is given up. */
	if (media->route == PAGE_MEDIA_LAYER) {
		if (caps == VIEW_VIDEO_CAPS_NONE || (!media->layer_eligible && now - media->ineligible_since_us >= MEDIA_LAYER_HOLD_US))
			media_layer_demote(media, PAGE_MEDIA_ASK_CPU);
	}
}

/*
 * Gives a layer up: the engine is asked for pictures in the CPU's memory,
 * the claim is let go and the route is the one told (ASK_CPU for a layer
 * that was shown, which ends with the first picture in the CPU's memory;
 * TAKE_CPU for one that never showed a picture).
 */
static void
media_layer_demote(
	struct page_media *media,
	int route)
{
	/* The engine gives the pictures in the CPU's memory again. */
	media->route = route;
	media_source_sync(media);
	(void)media_engine_set_gpu(media->engine, 0U);
	if (route == PAGE_MEDIA_TAKE_CPU)
		view_video_unclaim(media->page->video, media->layer_id);
	view_video_count(media->page->video, VIEW_VIDEO_COUNT_DEMOTION);
}

/*
 * Ends the video's layer with its engine: what the board has of it is let
 * go, the claim too, and the next engine starts with its pictures scaled
 * into the bitmap (the layer's stand-in, which has no pixels, gets them at
 * the next engine's open).  The pictures the page kept are freed.
 */
static void
media_layer_end(
	struct page_media *media)
{
	/* The board's pictures and the claim, for a video that had a layer asked for. */
	if (media->page->video != NULL && media->layer_id != 0U && media->route != PAGE_MEDIA_BITMAP) {
		if (media->board)
			view_video_layer_release(media->page->video, media->layer_id);
		else
			view_video_retire(media->page->video, media->layer_id);
		view_video_unclaim(media->page->video, media->layer_id);
	}
	media->route = PAGE_MEDIA_BITMAP;
	media->layer_refused = 0;
	media->gpu_denied = 0;
	media->layer_too_large = 0;

	/* The scaler. */
	if (media->scaler != NULL) {
		media_scaler_free(media->scaler);
		media->scaler = NULL;
	}
}

/*
 * Gives a layer up for a picture the program cannot show: the engine is
 * asked for pictures in the CPU's memory and the video is not asked for a
 * layer again with this engine.
 */
static void
media_layer_refuse(
	struct page_media *media)
{
	/* Not asked again. */
	media->layer_refused = 1;
	view_video_count(media->page->video, VIEW_VIDEO_COUNT_REFUSED);

	/* The engine's pictures come in the CPU's memory from its next key frame; the layer ends at the first. */
	media_layer_demote(media, PAGE_MEDIA_ASK_CPU);
}

/*
 * Fills the state of a media element for a script: the defaults of an
 * element without media (NULL), else what the element is.
 */
static void
media_state_fill(
	const struct page_media *media,
	struct bind_media *state)
{
	/* An element without media is paused, has nothing, and has the defaults. */
	memset(state, 0, sizeof(*state));
	state->paused = 1;
	state->duration = NAN;
	state->playback_rate = 1.0;
	state->default_playback_rate = 1.0;
	state->volume = 1.0;
	state->preserves_pitch = 1;
	if (media == NULL)
		return;

	/* What the element is; the position is the default start while it has not loaded enough to play. */
	state->has = 1;
	state->network_state = media->network_state;
	state->ready_state = media->ready_state;
	state->paused = media->paused;
	state->ended = media_element_ended(media);
	state->seeking = media->seeking;
	state->current_time = media->current_time;
	if (media->default_start != 0.0)
		state->current_time = media->default_start;
	state->duration = media->duration;
	state->playback_rate = media->playback_rate;
	state->default_playback_rate = media->default_rate;
	state->volume = media->volume;
	state->muted = media->muted;
	state->preserves_pitch = media->preserves_pitch;
	state->error = media->error;

	/* The video's size once the metadata is there, and the pictures the engine decoded and dropped. */
	if (media->ready_state >= BIND_MEDIA_HAVE_METADATA) {
		state->width = media->status.width;
		state->height = media->status.height;
	}
	state->decoded = media->quality_decoded + media->status.decoded;
	state->dropped = media->quality_dropped + media->status.dropped;

	/* The picture requestVideoFrameCallback was last told of. */
	state->presented = media->frame_told;
	state->picture_time = media->frame_time;
	state->picture_seen = media->frame_seen;
}

/* The pictures a media's engines took since the load, and the latest one's time in the media (0 without an engine). */
static uint64_t
media_frame_count(
	const struct page_media *media,
	double *time)
{
	struct media_status latest;

	/* Without an engine, what the closed ones took. */
	*time = 0.0;
	if (media->engine == NULL)
		return media->frames_before;

	/* The engine's count now: a picture taken after the round's status is counted too. */
	media_engine_status(media->engine, &latest);
	*time = latest.picture_time;

	/* Succeeded: the pictures since the load. */
	return media->frames_before + latest.picture;
}

/*
 * A script waits to be told of the video's new pictures, or none does any
 * more (BIND_MEDIA_FRAMES).  The picture shown when it begins to wait is not
 * a new one.
 */
static void
media_frames_want(
	struct page_media *media,
	int wanted)
{
	double time;

	/* The count is noted when the waiting begins. */
	if (!wanted) {
		media->frames_wanted = 0;
		return;
	}
	if (media->frames_wanted)
		return;
	media->frames_wanted = 1;
	media->frame_told = media_frame_count(media, &time);
}

/*
 * Has the next rendering update call the video frame callbacks when the video
 * has a picture that was not told of, once the seek under way (if any) is done.
 */
static void
media_frame_note(
	struct page_media *media)
{
	struct bind_window *window;
	uint64_t count;
	double time;
	double seen;
	int error;

	/* A seek under way has its picture told when it is done. */
	if (media->seeking)
		return;

	/* A picture of this engine that was not told of. */
	count = media_frame_count(media, &time);
	if (count == media->frames_before || count == media->frame_told)
		return;

	/* The script's side is told at the update; without memory, the next round tries again. */
	window = media_window(media);
	if (window == NULL)
		return;
	error = bind_video_frame_seen(window, &seen);
	if (error != 0)
		return;
	media->frame_told = count;
	media->frame_time = time;
	media->frame_seen = seen;
}

/*
 * Finds where a point of the document (pixels) is on the picture a <video>
 * shows, as the painting places it in the video's box.  Returns 0 for a video
 * that is not laid out or shows no picture, 1 otherwise.
 */
static int
media_video_point_at(
	struct page *page,
	const struct dom_element *element,
	int x,
	int y,
	struct media_video_point *point)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit frame_left;
	layout_unit frame_top;
	layout_unit content_x;
	layout_unit content_y;
	layout_unit point_x;
	layout_unit point_y;
	layout_unit left;
	layout_unit top;
	layout_unit width;
	layout_unit height;
	int found;
	int placed;

	/* Locates the video's layout tree and box, accounting for same-agent iframes. */
	point_x = (layout_unit)x * LAYOUT_UNIT;
	point_y = (layout_unit)y * LAYOUT_UNIT;
	found = page_frame_tree_at(page, element->node.document, point_x, point_y, &tree, &frame_left, &frame_top);
	if (!found)
		return 0;
	point_x -= frame_left;
	point_y -= frame_top;
	box = layout_box_of(tree, &element->node);
	if (box == NULL)
		return 0;

	/* Refuses a box that shows no picture. */
	if (box->image == NULL ||
	    box->image->width <= 0 ||
	    box->image->height <= 0)
		return 0;

	/* Resolves the video's content box origin and undoes transforms on the box. */
	placed = page_box_content_origin(tree, box, &element->node, &content_x, &content_y);
	if (!placed)
		return 0;
	placed = layout_point_into(box, &point_x, &point_y);
	if (!placed)
		return 0;

	/* The picture's rectangle in the content box, which object-fit may leave smaller than the box. */
	paint_image_place(box, &left, &top, &width, &height);
	if (width <= 0 || height <= 0)
		return 0;

	/* The point in the picture's pixels. */
	point->width = box->image->width;
	point->height = box->image->height;
	point->x = (double)(point_x - content_x - left) * (double)point->width / (double)width;
	point->y = (double)(point_y - content_y - top) * (double)point->height / (double)height;

	/* Succeeded: the point is on the picture, or beside it. */
	return 1;
}

/*
 * Finds the place on the track of a media element's controls under a point of
 * the document (pixels), as a fraction of the track from its start.  inside
 * asks for a point on the track's part of the bar; without it any point is
 * taken to the nearest end of the track.  Returns 0 when there is no such
 * place, the controls have no track, or the media's length is not known.
 */
static int
media_track_at(
	struct page *page,
	const struct page_media *media,
	int x,
	int y,
	int inside,
	double *fraction)
{
	struct media_audio_layout layout;
	struct media_audio_point heard;
	struct media_video_point seen;
	const struct vm_string *controls;
	double at;
	double track_left;
	double track_width;
	int bar;
	int audio;
	int button;
	int usable;
	int found;

	/* Only controls that show, of a media whose length is known. */
	controls = dom_attribute_ascii(media->element, "controls");
	if (controls == NULL)
		return 0;
	if (isnan(media->duration) ||
	    isinf(media->duration) ||
	    !(media->duration > 0.0))
		return 0;

	/* The track of an <audio>, which has room for none when it is narrow, and of a <video>. */
	audio = media_is_audio(media->element);
	if (audio) {
		usable = media_audio_usable(media);
		if (!usable)
			return 0;
		found = media_audio_point_at(page, media->element, x, y, &heard);
		if (!found)
			return 0;
		media_audio_geometry((int)(heard.width + 0.5), (int)(heard.height + 0.5), &layout);
		track_left = (double)layout.track_x;
		track_width = (double)layout.track_width;
		at = heard.x;

		/* Off the bar, or beside its track. */
		if (inside &&
		    (heard.y < (double)layout.bar_top ||
		     heard.y > heard.height ||
		     at < track_left ||
		     at > track_left + track_width))
			return 0;
	} else {
		found = media_video_point_at(page, media->element, x, y, &seen);
		if (!found)
			return 0;
		bar = media_bar_height(seen.height);
		track_left = (double)bar;
		track_width = (double)media_track_width(media->element, seen.width, bar);
		at = seen.x;

		/* Off the bar, or on its button at the left. */
		if (inside &&
		    (seen.y < (double)(seen.height - bar) ||
		     seen.y >= (double)seen.height ||
		     at < track_left))
			return 0;

		/* On its button at the right. */
		button = media_bar_button(media->element, seen.width, bar);
		if (inside &&
		    button &&
		    at >= (double)(seen.width - bar))
			return 0;
	}

	/* A bar with no room for a track has none. */
	if (!(track_width > 0.0))
		return 0;

	/* The fraction, within the track. */
	*fraction = (at - track_left) / track_width;
	if (*fraction < 0.0)
		*fraction = 0.0;
	if (*fraction > 1.0)
		*fraction = 1.0;

	/* Succeeded: the point has a place on the track. */
	return 1;
}

/*
 * Takes the track of a media's controls at a fraction of it: the media seeks
 * there, and one that plays stands still until the track is let go.
 */
static void
media_track_take(
	struct page_media *media,
	double fraction)
{
	int moved;

	/* It stands still meanwhile. */
	media->track_resumes = 0;
	if (!media->paused) {
		media->track_resumes = 1;
		media_element_pause(media);
	}

	/* The time there, and the controls as they show it. */
	media_element_seek(media, fraction * media->duration, 0);
	moved = media_overlay_moved(media);
	if (moved)
		media->page->media_generation++;
}

/*
 * Moves the track of a media's controls to a fraction of it.  While a seek is
 * under way the next one waits for its end, and only the last place is kept:
 * each seek shows its picture.
 */
static void
media_track_move(
	struct page_media *media,
	double fraction)
{
	int moved;

	/* The time there, at once or when the seek under way ends. */
	if (media->seeking) {
		media->seek_next = fraction * media->duration;
	} else {
		media_element_seek(media, fraction * media->duration, 0);
	}

	/* The controls show the new place. */
	moved = media_overlay_moved(media);
	if (moved)
		media->page->media_generation++;
}

/*
 * Lets go of the track of a media's controls: the last place it was moved to
 * is sought, and a media that played goes on.
 */
static void
media_track_leave(
	struct page_media *media)
{
	/* The last place is sought now, whatever seek is under way. */
	if (!isnan(media->seek_next))
		media_element_seek(media, media->seek_next, 0);

	/* It plays again. */
	if (media->track_resumes)
		(void)page_media_play(media->page, media->element, 1);
	media->track_resumes = 0;
}

/* The time a <video>'s controls show: where a drag of their track or a seek is going, else where the engine is. */
static double
media_shown_time(
	const struct page_media *media)
{
	/* A drag ahead of the seek under way. */
	if (!isnan(media->seek_next))
		return media->seek_next;

	/* A seek under way, whose end the element stands at already. */
	if (media->seeking)
		return media->current_time;

	/* Otherwise it is where the engine is. */
	return media->status.position;
}

/* The height of the controls' bar for a video of a height (pixels of the video). */
static int
media_bar_height(
	int height)
{
	int bar;

	/* A share of the height, within limits, never more than the video. */
	bar = height / MEDIA_BAR_SHARE;
	if (bar < MEDIA_BAR_MIN)
		bar = MEDIA_BAR_MIN;
	if (bar > MEDIA_BAR_MAX)
		bar = MEDIA_BAR_MAX;
	if (bar > height)
		bar = height;
	return bar;
}

/*
 * Tells whether the controls' bar of a video of a width has the full screen
 * button, a square at its right end: the document may go fullscreen, and the
 * play button leaves room.
 */
static int
media_bar_button(
	const struct dom_element *element,
	int width,
	int bar)
{
	int able;

	/* No room for both. */
	if (width < bar * 2)
		return 0;

	/* The document and the program. */
	able = bind_fullscreen_button_able(element);
	if (!able)
		return 0;

	/* Succeeded: it has the button. */
	return 1;
}

/*
 * The width of the track of a video's controls, which begins right of the play
 * button (pixels of the video; 0 or less: no room for one).
 */
static int
media_track_width(
	const struct dom_element *element,
	int width,
	int bar)
{
	int button;

	/* Up to the full screen button, with a gap. */
	button = media_bar_button(element, width, bar);
	if (button)
		return width - bar * 2 - bar / 4;

	/* Up to a gap at the bar's end. */
	return width - bar - bar / 2;
}

/*
 * Adds the full screen button's sign, in the square of a bar at x and y: the
 * four corners of a frame, which point out, or in when the video is
 * fullscreen.  Returns the count of the rectangles after it.
 */
static size_t
media_fullscreen_sign(
	struct layout_overlay_rect *rects,
	size_t count,
	size_t capacity,
	int x,
	int y,
	int bar,
	int inward)
{
	int arm;
	int corner;
	int edge_x;
	int edge_y;
	int line;
	int side;
	int step;

	/* The frame is half the bar wide; each corner has two arms of a third of it. */
	side = bar / 2;
	arm = side / 3;
	line = side / 10 + 1;
	x += (bar - side) / 2;
	y += (bar - side) / 2;

	/* The corners: bit 0 the right ones, bit 1 the lower ones. */
	for (corner = 0; corner < 4; corner++) {
		/* The corner's arm across, at the frame's outer edge, or at the arm's inner end. */
		edge_x = x;
		if ((corner & 1) != 0)
			edge_x = x + side - arm;
		step = 0;
		if (inward)
			step = arm - line;
		edge_y = y + step;
		if ((corner & 2) != 0)
			edge_y = y + side - line - step;
		count = media_overlay_add(rects, count, capacity, edge_x, edge_y, arm, line, MEDIA_BAR_MARK);

		/* Its arm down, alike. */
		edge_x = x + step;
		if ((corner & 1) != 0)
			edge_x = x + side - line - step;
		edge_y = y;
		if ((corner & 2) != 0)
			edge_y = y + side - arm;
		count = media_overlay_add(rects, count, capacity, edge_x, edge_y, line, arm, MEDIA_BAR_MARK);
	}

	/* Succeeded: the sign is added. */
	return count;
}

/*
 * Gives what the list draws over a video's picture or an audio's box of a
 * size (pixels): its controls, when the element has the controls attribute,
 * as rectangles in those pixels and an optional ASCII label in *text.  Called
 * while the list is made (the page's thread waits for it).  Returns the count
 * of rectangles.
 */
size_t
page_media_overlay(
	void *context,
	const struct dom_element *element,
	int width,
	int height,
	int dark,
	struct layout_overlay_rect *rects,
	size_t capacity,
	struct layout_overlay_text *text)
{
	const struct page_media *media;
	const struct vm_string *controls;
	size_t count;
	int bar;
	int top;
	int mark;
	int row;
	int half;
	int line;
	int track_width;
	int audio;
	int button;
	int inward;

	/* Clears any optional text output up front. */
	if (text != NULL)
		text->text[0] = '\0';

	/* Requires a non-empty area and the controls attribute. */
	if (width <= 0 || height <= 0)
		return 0;
	controls = dom_attribute_ascii(element, "controls");
	if (controls == NULL)
		return 0;

	/* Looks up the media record; audio renders disabled controls even before a record exists. */
	media = media_find(context, element);
	audio = media_is_audio(element);
	if (audio) {
		count = media_audio_overlay(media, width, height, dark, rects, capacity, text);
		return count;
	}
	if (media == NULL)
		return 0;

	/* The band. */
	bar = media_bar_height(height);
	top = height - bar;
	count = media_overlay_add(rects, 0, capacity, 0, top, width, bar, MEDIA_BAR_GROUND);

	/* The sign in a square at the left: two bars while playing, a triangle otherwise (a rectangle a row). */
	mark = bar / 2;
	if (!media->paused) {
		count = media_overlay_add(rects, count, capacity, bar / 2 - mark / 2, top + bar / 4, mark / 3, mark, MEDIA_BAR_MARK);
		count = media_overlay_add(rects, count, capacity, bar / 2 + mark / 6, top + bar / 4, mark / 3, mark, MEDIA_BAR_MARK);
	} else {
		half = mark / 2;
		for (row = 0; row < mark; row++) {
			/* The triangle's width at the row: widest in its middle. */
			if (row < half)
				line = row;
			else
				line = mark - 1 - row;
			count = media_overlay_add(rects, count, capacity, bar / 2 - half / 2, top + bar / 4 + row, line + 1, 1, MEDIA_BAR_MARK);
		}
	}

	/* The full screen button at the right. */
	button = media_bar_button(element, width, bar);
	if (button) {
		inward = 0;
		if (element->fullscreen == 1)
			inward = 1;
		count = media_fullscreen_sign(rects, count, capacity, width - bar, top, bar, inward);
	}

	/* The track and the part played. */
	track_width = media_track_width(element, width, bar);
	if (track_width <= 0)
		return count;
	count = media_overlay_add(rects, count, capacity, bar, top + bar / 2 - 2, track_width, 4, MEDIA_BAR_TRACK);
	return media_overlay_add(rects, count, capacity, bar, top + bar / 2 - 2, media_overlay_played(media, width, bar), 4,
	    MEDIA_BAR_PLAYED);
}

/*
 * Gives the cues a <video>'s captions show, and the height its controls take
 * at the bottom of its picture.  Nothing shows before the video played or was
 * sought.  Called while the list is made (the page's thread waits for it).
 * Returns the count of cues.
 */
size_t
page_media_captions(
	void *context,
	const struct dom_element *element,
	const struct layout_caption **captions,
	int *reserved)
{
	const struct page_media *media;
	const struct vm_string *controls;

	/* Only a video that played or was sought shows its captions. */
	*captions = NULL;
	*reserved = 0;
	media = media_find(context, element);
	if (media == NULL || !media->poster_done || media->caption_count == 0)
		return 0;

	/* The controls' bar is drawn over the picture, which captions stay above. */
	controls = dom_attribute_ascii(element, "controls");
	if (controls != NULL && media->bitmap.height > 0)
		*reserved = media_bar_height(media->bitmap.height);

	/* Succeeded: the cues as the script last gave them. */
	*captions = media->captions;
	return media->caption_count;
}

/* Tells whether two lists of captions show the same. */
static int
media_captions_same(
	const struct layout_caption *first,
	const struct layout_caption *second,
	size_t count)
{
	size_t index;
	size_t bytes;
	int differ;

	/* Every cue's words and place. */
	for (index = 0; index < count; index++) {
		if (first[index].length != second[index].length ||
		    first[index].line_auto != second[index].line_auto ||
		    first[index].line != second[index].line ||
		    first[index].snap != second[index].snap ||
		    first[index].position_auto != second[index].position_auto ||
		    first[index].position != second[index].position ||
		    first[index].size != second[index].size ||
		    first[index].align != second[index].align)
			return 0;
		bytes = first[index].length * sizeof(uint16_t);
		differ = bytes == 0 ? 0 : memcmp(first[index].units, second[index].units, bytes);
		if (differ != 0)
			return 0;
	}

	/* Succeeded: the same captions. */
	return 1;
}

/*
 * Takes the cues a video shows now in place of those it showed before (the
 * page's thread, which alone reads them while the list is made).  An element
 * without media has none.
 */
int
page_media_captions_host(
	void *context,
	struct dom_element *element,
	const struct bind_caption *captions,
	size_t count)
{
	struct page_media *media;
	struct page *page;
	struct layout_caption *made;
	uint16_t *words;
	size_t units;
	size_t index;
	int same;

	/* The element's media. */
	page = page_of_document(context, element->node.document);
	media = media_find(page, element);
	if (media == NULL)
		return 0;

	/* One block holds the cues and their words. */
	made = NULL;
	if (count != 0) {
		units = 0;
		for (index = 0; index < count; index++)
			units += captions[index].length;
		made = malloc(count * sizeof(*made) + units * sizeof(uint16_t));
		if (made == NULL)
			return ENOMEM;
		words = (uint16_t *)(made + count);
		for (index = 0; index < count; index++) {
			made[index].units = words;
			made[index].length = captions[index].length;
			made[index].line = captions[index].line;
			made[index].line_auto = captions[index].line_auto;
			made[index].snap = captions[index].snap;
			made[index].position = captions[index].position;
			made[index].position_auto = captions[index].position_auto;
			made[index].size = captions[index].size;
			made[index].align = captions[index].align;
			if (captions[index].length != 0)
				memcpy(words, captions[index].units, captions[index].length * sizeof(uint16_t));
			words += captions[index].length;
		}
	}

	/* The same captions change nothing. */
	if (count == media->caption_count) {
		same = media_captions_same(made, media->captions, count);
		if (same) {
			free(made);
			return 0;
		}
	}

	/* The new ones are drawn when the list is made again. */
	free(media->captions);
	media->captions = made;
	media->caption_count = count;
	page->media_generation++;

	/* Succeeded: the captions are kept. */
	return 0;
}

/* Tells whether an element is an HTML <audio> element. */
static int
media_is_audio(
	const struct dom_element *element)
{
	/* Matches only HTML namespace <audio> elements. */
	if (element == NULL)
		return 0;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_AUDIO)
		return 1;

	/* Not an HTML <audio> element. */
	return 0;
}

/* Tells whether a media record has a playable or startable source. */
static int
media_audio_usable(
	const struct page_media *media)
{
	/* Missing or errored media cannot be operated from controls. */
	if (media == NULL || media->error != 0)
		return 0;

	/* Metadata loaded means duration and seeking are available. */
	if (media->ready_state >= BIND_MEDIA_HAVE_METADATA)
		return 1;

	/* An open engine that did not fail can be controlled. */
	if (media->engine != NULL && media->status.state != MEDIA_OPENING && media->status.state != MEDIA_FAILED)
		return 1;

	/* A preload=none range stream starts fetching when the user clicks play. */
	if (media->range != NULL && !media->range_started)
		return 1;

	/* No usable media is ready yet. */
	return 0;
}

/* Computes the <audio controls> pill, time label, track, and volume regions in CSS pixels. */
static void
media_audio_geometry(
	int width,
	int height,
	struct media_audio_layout *layout)
{
	int bar_height;
	int track_end;

	/* Caps the pill bar at 54 CSS pixels anchored to the bottom of the box. */
	memset(layout, 0, sizeof(*layout));
	bar_height = height;
	if (bar_height > MEDIA_AUDIO_BAR_HEIGHT)
		bar_height = MEDIA_AUDIO_BAR_HEIGHT;
	layout->bar_height = bar_height;
	layout->bar_top = height - bar_height;
	layout->mid_y = layout->bar_top + bar_height / 2;

	/* Places the play button hit zone on the left. */
	layout->play_end = MEDIA_AUDIO_PLAY_END;
	if (layout->play_end > width)
		layout->play_end = width;

	/* Places time label, timeline track, and volume toggle according to available width. */
	if (width >= 240) {
		layout->time_mode = 2;
		layout->time_x = MEDIA_AUDIO_TIME_X;
		layout->track_x = MEDIA_AUDIO_TRACK_X_FULL;
		track_end = width - MEDIA_AUDIO_TRACK_RIGHT;
		if (track_end > layout->track_x)
			layout->track_width = track_end - layout->track_x;
		layout->volume_shown = 1;
	} else if (width >= 180) {
		layout->time_mode = 1;
		layout->time_x = MEDIA_AUDIO_TIME_X;
		layout->track_x = MEDIA_AUDIO_TRACK_X_SHORT;
		track_end = width - MEDIA_AUDIO_TRACK_RIGHT;
		if (track_end > layout->track_x)
			layout->track_width = track_end - layout->track_x;
		layout->volume_shown = 1;
	} else if (width >= 140) {
		layout->track_x = MEDIA_AUDIO_PLAY_END;
		track_end = width - MEDIA_AUDIO_TRACK_RIGHT;
		if (track_end > layout->track_x)
			layout->track_width = track_end - layout->track_x;
		layout->volume_shown = 1;
	} else if (width >= 70) {
		layout->track_x = 58;
		track_end = width - 50;
		if (track_end > layout->track_x)
			layout->track_width = track_end - layout->track_x;
	}

	/* Anchors the volume icon and its hit box relative to the right edge of the bar. */
	if (layout->volume_shown) {
		layout->volume_x = width - MEDIA_AUDIO_VOL_OFFSET;
		layout->volume_hit_left = width - MEDIA_AUDIO_VOL_HIT_LEFT;
		layout->volume_hit_right = width - MEDIA_AUDIO_VOL_HIT_RIGHT;
	}
}

/* Computes the played portion of an <audio controls> timeline track in CSS pixels. */
static int
media_audio_played(
	const struct page_media *media,
	int track_width)
{
	double position;
	double duration;
	int played;

	/* No progress is drawn without a valid track and finite positive duration. */
	if (media == NULL || track_width <= 0)
		return 0;

	/* Prefers the element's official position and duration, falling back to engine status. */
	duration = media->duration;
	position = media->current_time;
	if (isnan(duration) || isinf(duration) || !(duration > 0.0)) {
		duration = media->status.duration;
		position = media->status.position;
	}
	if (isnan(duration) || isinf(duration) || !(duration > 0.0))
		return 0;

	/* Scales position to [0, track_width]. */
	played = (int)((double)track_width * position / duration);
	if (played < 0)
		played = 0;
	if (played > track_width)
		played = track_width;

	/* Succeeded: reports the played track length in pixels. */
	return played;
}

/* Converts a playback timestamp in seconds into a clamped non-negative whole second count. */
static long
media_audio_seconds(
	double value)
{
	/* Treats NaN, infinity, and non-positive values as zero seconds. */
	if (isnan(value) || isinf(value) || value <= 0.0)
		return 0L;
	if (value > 359999.0)
		return 359999L;

	/* Succeeded: reports whole elapsed seconds. */
	return (long)floor(value);
}

/* Formats a non-negative whole second count as M:SS or H:MM:SS. */
static void
media_audio_format_time(
	long seconds,
	char *buffer,
	size_t capacity)
{
	long hours;
	long minutes;
	long secs;

	/* Splits total seconds into hours, minutes, and remaining seconds. */
	if (seconds < 0L)
		seconds = 0L;
	hours = seconds / 3600L;
	minutes = (seconds % 3600L) / 60L;
	secs = seconds % 60L;
	if (hours > 0L)
		snprintf(buffer, capacity, "%ld:%02ld:%02ld", hours, minutes, secs);
	else
		snprintf(buffer, capacity, "%ld:%02ld", minutes, secs);
}

/* Adds the speaker icon rectangles (sound waves when unmuted, cross when muted) at (x, mid_y). */
static size_t
media_audio_volume_icon(
	struct layout_overlay_rect *rects,
	size_t count,
	size_t capacity,
	int x,
	int mid_y,
	int muted,
	uint32_t color)
{
	/* Draws the speaker body and widening cone (5 rectangles, x..x+9). */
	count = media_overlay_add(rects, count, capacity, x, mid_y - 3, 4, 6, color);
	count = media_overlay_add(rects, count, capacity, x + 4, mid_y - 4, 1, 8, color);
	count = media_overlay_add(rects, count, capacity, x + 5, mid_y - 5, 1, 10, color);
	count = media_overlay_add(rects, count, capacity, x + 6, mid_y - 6, 1, 12, color);
	count = media_overlay_add(rects, count, capacity, x + 7, mid_y - 7, 2, 14, color);

	/* Draws either a small mute cross or two sound wave arcs to the right of the cone. */
	if (muted) {
		count = media_overlay_add(rects, count, capacity, x + 11, mid_y - 3, 2, 2, color);
		count = media_overlay_add(rects, count, capacity, x + 11, mid_y + 1, 2, 2, color);
		count = media_overlay_add(rects, count, capacity, x + 13, mid_y - 1, 2, 2, color);
		count = media_overlay_add(rects, count, capacity, x + 15, mid_y - 3, 2, 2, color);
		count = media_overlay_add(rects, count, capacity, x + 15, mid_y + 1, 2, 2, color);
	} else {
		count = media_overlay_add(rects, count, capacity, x + 11, mid_y - 3, 1, 6, color);
		count = media_overlay_add(rects, count, capacity, x + 12, mid_y - 2, 1, 4, color);
		count = media_overlay_add(rects, count, capacity, x + 14, mid_y - 5, 1, 10, color);
		count = media_overlay_add(rects, count, capacity, x + 15, mid_y - 3, 1, 6, color);
	}

	/* Succeeded: reports the updated rectangle count. */
	return count;
}

/* Builds the overlay rectangles and optional time label for an <audio controls> bar in unzoomed CSS pixels. */
static size_t
media_audio_overlay(
	const struct page_media *media,
	int width,
	int height,
	int dark,
	struct layout_overlay_rect *rects,
	size_t capacity,
	struct layout_overlay_text *text)
{
	struct media_audio_layout layout;
	char cur_buf[16];
	char dur_buf[16];
	uint32_t mark_color;
	uint32_t track_color;
	uint32_t played_color;
	uint32_t text_color;
	size_t count;
	long cur_sec;
	long dur_sec;
	int usable;
	int paused;
	int muted;
	int half;
	int mark_x;
	int row;
	int distance;
	int line;
	int played;
	int unbounded;

	/* Computes shared pill, time, track, and volume layout. */
	media_audio_geometry(width, height, &layout);
	usable = media_audio_usable(media);
	paused = 1;
	if (media != NULL && !media->paused)
		paused = 0;
	muted = 0;
	if (media != NULL && (media->muted || media->volume <= 0.0))
		muted = 1;

	/* Selects light or dark scheme colours for active and disabled states. */
	if (dark) {
		mark_color = usable ? MEDIA_AUDIO_MARK_DARK : MEDIA_AUDIO_MARK_DARK_OFF;
		track_color = usable ? MEDIA_AUDIO_TRACK_DARK : MEDIA_AUDIO_TRACK_DARK_OFF;
		played_color = MEDIA_AUDIO_PLAYED_DARK;
		text_color = usable ? MEDIA_AUDIO_TEXT_DARK : MEDIA_AUDIO_TEXT_DARK_OFF;
	} else {
		mark_color = usable ? MEDIA_AUDIO_MARK : MEDIA_AUDIO_MARK_OFF;
		track_color = usable ? MEDIA_AUDIO_TRACK : MEDIA_AUDIO_TRACK_OFF;
		played_color = MEDIA_AUDIO_PLAYED;
		text_color = usable ? MEDIA_AUDIO_TEXT : MEDIA_AUDIO_TEXT_OFF;
	}

	/* Draws the play triangle or two pause bars on the left of the bar. */
	count = 0;
	half = MEDIA_AUDIO_PLAY_HALF;
	if (layout.bar_height < 16)
		half = (layout.bar_height - 2) / 2;
	mark_x = MEDIA_AUDIO_PLAY_X;
	if (mark_x + MEDIA_AUDIO_PLAY_WIDTH > width)
		mark_x = (width - MEDIA_AUDIO_PLAY_WIDTH) / 2;
	if (half >= 1 && mark_x >= 0) {
		if (!paused && usable) {
			/* Two vertical bars indicate active playback. */
			count = media_overlay_add(rects, count, capacity, mark_x, layout.mid_y - half, 3, half * 2 + 1, mark_color);
			count = media_overlay_add(rects, count, capacity, mark_x + 7, layout.mid_y - half, 3, half * 2 + 1, mark_color);
		} else {
			/* A right-pointing triangle widest at mid_y indicates paused or unusable state. */
			for (row = 0; row <= half * 2; row++) {
				if (row <= half)
					distance = half - row;
				else
					distance = row - half;
				line = 1 + (MEDIA_AUDIO_PLAY_WIDTH - 1) * (half - distance) / half;
				count = media_overlay_add(rects, count, capacity, mark_x, layout.mid_y - half + row, line, 1, mark_color);
			}
		}
	}

	/* Draws the rounded timeline track and played segment when the bar fits one. */
	if (layout.track_width > 0 && layout.bar_height >= 8) {
		count = media_overlay_add_rounded(rects, count, capacity, layout.track_x, layout.mid_y - 2, layout.track_width, 4, track_color, MEDIA_AUDIO_TRACK_RADIUS);
		if (usable) {
			played = media_audio_played(media, layout.track_width);
			count = media_overlay_add_rounded(rects, count, capacity, layout.track_x, layout.mid_y - 2, played, 4, played_color, MEDIA_AUDIO_TRACK_RADIUS);
		}
	}

	/* Draws the speaker/mute icon on the right when width and height permit. */
	if (layout.volume_shown && layout.bar_height >= 16)
		count = media_audio_volume_icon(rects, count, capacity, layout.volume_x, layout.mid_y, muted, mark_color);

	/* Populates the optional time readout (current / duration, or current alone when narrow). */
	if (text != NULL && layout.time_mode != 0 && layout.bar_height >= 16) {
		cur_sec = 0L;
		dur_sec = 0L;
		unbounded = 0;
		if (media != NULL) {
			cur_sec = media_audio_seconds(media->current_time);
			if (isinf(media->duration))
				unbounded = 1;
			else
				dur_sec = media_audio_seconds(media->duration);
		}
		media_audio_format_time(cur_sec, cur_buf, sizeof(cur_buf));
		if (layout.time_mode == 2 && !unbounded) {
			media_audio_format_time(dur_sec, dur_buf, sizeof(dur_buf));
			snprintf(text->text, sizeof(text->text), "%s / %s", cur_buf, dur_buf);
		} else {
			snprintf(text->text, sizeof(text->text), "%s", cur_buf);
		}
		text->x = layout.time_x;
		text->y = layout.mid_y;
		text->size = 14;
		if (layout.bar_height < 36)
			text->size = 12;
		text->color = text_color;
	}

	/* Succeeded: reports the count of audio control rectangles. */
	return count;
}

/*
 * Finds where a point of the document (pixels) is on an <audio>'s controls.
 * Returns 0 for an element that is not laid out or has no room for them, 1
 * otherwise.
 */
static int
media_audio_point_at(
	struct page *page,
	const struct dom_element *element,
	int x,
	int y,
	struct media_audio_point *point)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit frame_left;
	layout_unit frame_top;
	layout_unit content_x;
	layout_unit content_y;
	layout_unit point_x;
	layout_unit point_y;
	double zoom;
	int found;
	int placed;

	/* Locates the audio box in its own document's layout tree (including same-agent iframes). */
	point_x = (layout_unit)x * LAYOUT_UNIT;
	point_y = (layout_unit)y * LAYOUT_UNIT;
	found = page_frame_tree_at(page, element->node.document, point_x, point_y, &tree, &frame_left, &frame_top);
	if (!found)
		return 0;
	point_x -= frame_left;
	point_y -= frame_top;
	box = layout_box_of(tree, &element->node);
	if (box == NULL)
		return 0;

	/* Resolves the content box origin and undoes transforms on the box. */
	placed = page_box_content_origin(tree, box, &element->node, &content_x, &content_y);
	if (!placed)
		return 0;
	placed = layout_point_into(box, &point_x, &point_y);
	if (!placed)
		return 0;

	/* Converts click offset and content size into unzoomed CSS pixels. */
	zoom = 1.0;
	if (box->style != NULL && box->style->zoom_eff > 0.0f)
		zoom = (double)box->style->zoom_eff;
	point->x = (double)layout_to_px(point_x - content_x) / zoom;
	point->y = (double)layout_to_px(point_y - content_y) / zoom;
	point->width = (double)layout_to_px(box->width) / zoom;
	point->height = (double)layout_to_px(box->height) / zoom;
	if (point->width < 1.0 || point->height < 1.0)
		return 0;

	/* Succeeded: the point is on the controls, or beside them. */
	return 1;
}

/* Handles a click on an <audio controls> element; returns 1 when handled or absorbed. */
static int
media_audio_click(
	struct page *page,
	struct page_media *media,
	struct dom_element *element,
	int x,
	int y)
{
	struct media_audio_layout layout;
	struct media_audio_point point;
	double fraction;
	int usable;
	int found;
	int moved;

	/* The place on the controls. */
	found = media_audio_point_at(page, element, x, y, &point);
	if (!found)
		return 0;

	/* Absorbs clicks on unusable audio controls without changing playback state. */
	usable = media_audio_usable(media);
	if (!usable)
		return 1;

	/* Ignores clicks outside the pill bar region while still absorbing the click. */
	media_audio_geometry((int)(point.width + 0.5), (int)(point.height + 0.5), &layout);
	if (point.y < (double)layout.bar_top ||
	    point.y > point.height ||
	    point.x < 0.0 ||
	    point.x > point.width)
		return 1;

	/* Toggles playback when clicking the left play/pause button zone. */
	if (point.x < (double)layout.play_end) {
		(void)page_media_play(page, element, media->paused);
		moved = media_overlay_moved(media);
		if (moved)
			page->media_generation++;
		return 1;
	}

	/* Seeks when clicking on the timeline track, once the length is known. */
	found = media_track_at(page, media, x, y, 1, &fraction);
	if (found) {
		media_element_seek(media, fraction * media->duration, 0);
		moved = media_overlay_moved(media);
		if (moved)
			page->media_generation++;
		return 1;
	}

	/* Toggles mute when clicking the volume icon hit zone. */
	if (layout.volume_shown &&
	    point.x >= (double)layout.volume_hit_left &&
	    point.x < (double)layout.volume_hit_right) {
		media_element_mute(media, !media->muted);
		moved = media_overlay_moved(media);
		if (moved)
			page->media_generation++;
		return 1;
	}

	/* Succeeded: absorbed click on an inactive area of the audio controls. */
	return 1;
}

/* Finds the unzoomed CSS pixel size of an <audio> element's content box from the page's layout. */
static int
media_audio_box_size(
	struct page_media *media,
	int *width,
	int *height)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	float zoom;
	float css_width;
	float css_height;
	int found;

	/* Defaults to zero when no box is currently laid out. */
	*width = 0;
	*height = 0;
	if (media == NULL || media->page == NULL || media->element == NULL)
		return 0;

	/* Looks up the element's box in its document's layout tree. */
	found = page_frame_tree(media->page, media->element->node.document, &tree, &left, &top);
	if (!found)
		return 0;
	box = layout_box_of(tree, &media->element->node);
	if (box == NULL || box->width <= 0 || box->height <= 0)
		return 0;

	/* Divides out effective zoom to match the overlay coordinate space. */
	zoom = 1.0f;
	if (box->style != NULL && box->style->zoom_eff > 0.0f)
		zoom = box->style->zoom_eff;
	css_width = layout_to_px(box->width) / zoom;
	css_height = layout_to_px(box->height) / zoom;
	if (css_width < 1.0f || css_height < 1.0f)
		return 0;
	if (css_width > 1000000.0f)
		css_width = 1000000.0f;
	if (css_height > 1000000.0f)
		css_height = 1000000.0f;
	*width = (int)(css_width + 0.5f);
	*height = (int)(css_height + 0.5f);

	/* Succeeded: reports the box's CSS dimensions. */
	return 1;
}

/* Adds a rectangle of the controls, when it has an area and there is room: the count of them after it. */
static size_t
media_overlay_add(
	struct layout_overlay_rect *rects,
	size_t count,
	size_t capacity,
	int x,
	int y,
	int width,
	int height,
	uint32_t color)
{
	size_t next;

	/* Appends a sharp rectangle with zero corner radius. */
	next = media_overlay_add_rounded(rects, count, capacity, x, y, width, height, color, 0);

	/* Succeeded: reports the updated rectangle count. */
	return next;
}

/* Adds a rectangle with an optional corner radius (0: sharp) when non-empty and capacity remains. */
static size_t
media_overlay_add_rounded(
	struct layout_overlay_rect *rects,
	size_t count,
	size_t capacity,
	int x,
	int y,
	int width,
	int height,
	uint32_t color,
	int radius)
{
	if (width <= 0 || height <= 0 || count >= capacity)
		return count;
	rects[count].x = x;
	rects[count].y = y;
	rects[count].width = width;
	rects[count].height = height;
	rects[count].color = color;
	rects[count].radius = radius;
	return count + 1U;
}

/* The width of the part played of the track of the controls of a picture of a width, whose bar is of a height (pixels). */
static int
media_overlay_played(
	const struct page_media *media,
	int width,
	int bar)
{
	double position;
	int track_width;
	int played;

	/* A bar with no room for a track, or a media of no known length, shows none. */
	track_width = media_track_width(media->element, width, bar);
	if (track_width <= 0 || !(media->status.duration > 0.0))
		return 0;

	/* The part up to the time shown, within the track. */
	position = media_shown_time(media);
	played = (int)((double)track_width * position / media->status.duration);
	if (played < 0)
		played = 0;
	if (played > track_width)
		played = track_width;
	return played;
}

/*
 * Tells whether the controls the list draws over a video's picture or an
 * audio's box moved since the list was last asked to be made again for them:
 * shown or not, usable state, play/pause, mute, size, displayed seconds, or
 * played progress (looked at once a quarter of a second, and only when the
 * bar width or displayed time changes).
 */
static int
media_overlay_moved(
	struct page_media *media)
{
	struct media_audio_layout layout;
	const struct vm_string *controls;
	long time_sec;
	long dur_sec;
	int audio;
	int shown;
	int usable;
	int muted;
	int width;
	int height;
	int quarter;
	int played;

	/* Reads the controls attribute once for both audio and video paths. */
	controls = dom_attribute_ascii(media->element, "controls");
	audio = media_is_audio(media->element);

	/* Computes current visible controls state for audio or video. */
	muted = 0;
	if (media->muted || media->volume <= 0.0)
		muted = 1;
	time_sec = 0L;
	dur_sec = 0L;
	if (audio) {
		shown = 0;
		if (controls != NULL)
			shown = 1;
		if (!shown && !media->overlay_shown)
			return 0;
		usable = 0;
		if (shown)
			usable = media_audio_usable(media);
		(void)media_audio_box_size(media, &width, &height);
		media_audio_geometry(width, height, &layout);
		quarter = (int)(media->current_time * 4.0);
		time_sec = media_audio_seconds(media->current_time);
		dur_sec = media_audio_seconds(media->duration);
		played = 0;
		if (usable)
			played = media_audio_played(media, layout.track_width);
	} else {
		shown = 0;
		if (media->bitmap.width > 0 && media->bitmap.height > 0 && controls != NULL)
			shown = 1;
		if (!shown && !media->overlay_shown)
			return 0;
		usable = shown;
		width = media->bitmap.width;
		height = media->bitmap.height;
		quarter = (int)(media_shown_time(media) * 4.0);
		played = 0;
		if (shown)
			played = media_overlay_played(media, width, media_bar_height(height));
	}

	/* Reports no change when every visible field matches the last snapshot. */
	if (shown == media->overlay_shown &&
	    usable == media->overlay_usable &&
	    media->paused == media->overlay_paused &&
	    muted == media->overlay_muted &&
	    width == media->overlay_width &&
	    height == media->overlay_height &&
	    time_sec == media->overlay_time_sec &&
	    dur_sec == media->overlay_dur_sec &&
	    (played == media->overlay_played || quarter == media->overlay_quarter))
		return 0;

	/* Records the new snapshot so the next poll detects further movement. */
	media->overlay_shown = shown;
	media->overlay_usable = usable;
	media->overlay_paused = media->paused;
	media->overlay_muted = muted;
	media->overlay_width = width;
	media->overlay_height = height;
	media->overlay_played = played;
	media->overlay_quarter = quarter;
	media->overlay_time_sec = time_sec;
	media->overlay_dur_sec = dur_sec;

	/* Succeeded: reports that the controls overlay must be rebuilt. */
	return 1;
}

/* Writes one of libmedia's log lines on standard error. */
static void
media_log_line(
	void *context,
	const char *line)
{
	/* The line, marked as the browser's. */
	(void)context;
	fprintf(stderr, "BROWSER MEDIA %s\n", line);
}
