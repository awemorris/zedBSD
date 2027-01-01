/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page's web fonts: the faces the @font-face rules of its style sheets
 * name.  A rule's face is only declared when its sheet arrives; it is
 * fetched when a character in its unicode-range is first measured or drawn
 * (the text system then marks it wanted, and the page starts the fetch once
 * its thread has the page again).  The face is fetched from the first of its
 * sources this pass reads (WOFF, WOFF2, TrueType), turned into an sfnt file and
 * opened in the page's text system when the page is next laid out; a source
 * that cannot be fetched or read is followed by the face's next one.
 *
 * With the embedder's loader an http or https font is fetched without
 * blocking: the page is laid out with the fonts it has until the loader's
 * callback counts the arrival in the page's fonts_generation, which lays
 * the page out again.  A face none of whose sources can be fetched or read
 * is remembered as failed, and its family falls to the next one of the
 * style.
 *
 * The faces of each document are its own: a frame's document's are declared
 * when the page lays it out, in the scope of that document, and a style
 * finds only the faces of its document.  A frame's document laid out before
 * the text system knew its faces (while the page is painted) asked for none
 * of them: fonts_generation moves when they become known, so that it is laid
 * out again.
 *
 * While a face loads, its font-display says what its text shows, with the
 * limits Chromium keeps from the start of its fetch (the page's clock
 * moves only at its turns, and a layout that wants a face may be long, so
 * the limits count from the first turn after the fetch began): in the
 * block period the text takes its place without showing, in the swap
 * period it shows in the fallback, and in the failure period the face is
 * given up: its text keeps the fallback, and the face is not opened when
 * it arrives.  Its fetch goes on all the same, so that document.fonts and
 * the page's load see it come (and the loader may keep it), as they do in
 * Chromium.  block keeps the block period for 3 seconds, fallback for 0.1
 * second and then swaps until 3 seconds, swap and optional never block,
 * and optional gives a face up whose text was laid out when it has not
 * come in 0.1 second.
 * auto is block, but no longer blocks once the page is 2 seconds old.
 *
 * A page with a loader does not unpack a WOFF or WOFF 2.0 file on its own
 * thread: the file is handed to the process's font threads (at most
 * FONTS_WORKERS of them, started as they are needed and kept for the rest
 * of the process), and the face is decoding until the page's next turn
 * after its sfnt came; the thread that unpacked it wakes the page's thread
 * (page_wake: the loader's own client, or the frame's own thread).
 * A face freed meanwhile leaves its file to the thread, which frees it.
 * Without a loader, or when no thread can be started, the file is unpacked
 * at once.
 *
 * The process keeps the sfnt file of a font its response let be cached
 * (max-age, not no-store or no-cache) for as long as that says, per
 * instance, top-level site (scheme and registrable domain), the origin that
 * fetched it and its URL, up to FONTS_KEPT_BYTES; the faces that use it
 * share it (text_bytes).  A face that is kept opens from it, with no fetch
 * and no unpacking: the face that is first wanted by a layout opens in that
 * layout (page_fonts_wanted), as a fetch Chromium's memory cache answers
 * does, so that layout measures with the web font and the page is not laid
 * out and painted again when it comes.  A face first wanted while the page
 * is painted is fetched instead, and comes at once (fonts_start).
 *
 * A script declares faces of its own (FontFace and document.fonts): each
 * is an entry apart from the sheets' faces, with a number that drops it
 * again.  The script faces of the same sources share the file the first of
 * them got, so a face loaded and then added is not fetched twice.
 *
 * The active sheet faces of each document are tracked in cascade order by
 * their rank (place) across sheet gatherings: a face whose rule leaves the
 * document's sheets stays in the page's table with place zero rather than
 * being freed, so a rule that returns reuses its loaded entry without
 * fetching again, and a settled failed or expired entry is reset and tried
 * anew without growing the table.  Faces entering or leaving the active list
 * queue a family-wide layout invalidation (coalesced per family) so boxes
 * outside a face's unicode-range still pick up weight or style changes, while
 * a change in the relative order of kept faces invalidates the whole layout.
 * When the listed faces or their order change, the text system receives the
 * full ordered list of active sheet faces followed by live script faces
 * (text_order_faces), so script faces take precedence over sheet faces of the
 * same family.  Each active sheet face also carries a document-set
 * identifier (sheet_id, kept across hide/show unless reset or edited in place)
 * and a copy of its non-src descriptors so document.fonts can enumerate, describe,
 * load, and report events for sheet faces lazily without retaining JS objects
 * in C.
 */

#include "page/page.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "bind/internal.h"
#include "net/net.h"
#include "userland/desktop/website/psl.h"
#include "storage/instance.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * One web font of the page (one @font-face rule's face): its family,
 * weights, style and unicode-range, the measures its rule overrides, the
 * locations of its sources this pass
 * reads (in the rule's order) and the one being tried, its sfnt file once
 * it arrived (until the text system takes it), its number in the text
 * system's declared faces (-1 until it is declared), and where it is.  While
 * a source is fetched it has its request and the page it is for.
 */
struct page_font {
	/* The number of the document whose rule declared it. */
	uint32_t scope;
	struct vm_string *family;
	int weight_min;
	int weight_max;
	int weight_auto;
	/* The widths its rule covers (both 0: none given) and its font-variation-settings (an atom; NULL for normal). */
	float stretch_min;
	float stretch_max;
	const struct vm_string *variation_settings;
	int italic;
	struct text_range *ranges;
	size_t range_count;
	struct text_adjust adjust;
	char *sources[CSS_FONT_SOURCES];
	/* For a local() source (sources[] its name), the file of the system's font of that name; NULL for a url(). */
	const char *local[CSS_FONT_SOURCES];
	int source_count;
	int source;
	int entry;
	struct wb_buffer data;
	int state;
	/* Read while a script ran: what came waits for the page's next turn (page_fonts_release_held). */
	int held;
	/* Its fetch began and the document's set has not been told (page_fonts_announce). */
	int just_started;
	struct page *page;
	struct net_request *request;
	/* The page's preload of its source it waits for, which has not ended (NULL for none). */
	struct page_prefetched *waiting_on;
	/*
	 * The face of the same document whose fetch of the same source it waits for (NULL: none).  A face leaves
	 * the page's table only when the whole table goes (page_fonts_release), so a leader never goes before its
	 * followers.
	 */
	struct page_font *leader;
	/* A frame document's face: the referrer its fetches carry (NULL: none) and its policy, as the document gave them when it was declared. */
	int framed;
	char *referrer;
	int referrer_policy;
	/* The origin of that document, the initiator of its fetches' cookies (NULL: the page's). */
	char *initiator;
	/* Its font-display, when its first fetch started (the page's time; negative before) and whether that is the time of the first turn after it, whether its text asked for it, whether its text is hidden, and whether its failure period gave it up. */
	int display;
	double started;
	int timed;
	int drawn;
	int hidden;
	int given_up;
	/* While it is decoding, its file on the font threads. */
	struct fonts_job *job;
	/* Its sfnt file once it came, held (in place of data) when the process keeps it, and how long its response said it stays fresh (milliseconds; 0: not kept). */
	struct text_bytes *bytes;
	uint64_t keep_ms;
	/*
	 * The number a script's face was declared with (0: a sheet's face), and whether the script took it away again.  A
	 * script's face keeps its file (bytes) once it came, for the other script faces of the same sources.
	 */
	uint32_t script_id;
	int dropped;
	/* A face a script made from bytes: the number of its first declaration (0: a face of a src), and its file as given until it is read. */
	uint32_t file;
	struct wb_buffer given;
	/* Whether document.fonts.load asked for it (a text of the page uses it too: drawn, or the text system's word). */
	int asked;
	/* Whether no page text names it (a script's load of a face that is not in document.fonts): the document's set does not wait for it. */
	int quiet;
	/* How many times it failed before it was reset to be tried anew: the count of failures a script's set compares never goes down. */
	int failures;
	/* Whether text_fail_face has already been notified for this face. */
	int failed_in_text;
	/* Whether a settled failed or expired entry was reset and must be reset in the text system on the next open pass. */
	int reset_in_text;
	/* The last gathering pass that met this sheet face, its 1-based rank in that pass, and its current rank (0: unlisted). */
	uint32_t gathering;
	uint32_t met;
	uint32_t place;
	/* Identifier exposed to document.fonts for a sheet face (allocated from fonts_script_id on first visibility, reset, or descriptor edit). */
	uint32_t sheet_id;
	/* Nonzero when this face was already ADDED or UNUSED at the time its current sheet_id was assigned. */
	int in_before;
	/* Nonzero when non-src descriptors were replaced in place during gathering and require a fresh sheet_id. */
	int descriptors_changed;
	/* Non-src descriptors as written in the @font-face rule, owned by this entry (NULL for script faces or when empty). */
	uint16_t *descriptors;
	size_t descriptors_length;
	/*
	 * The rule's source atoms when every source resolves independent of document base changes (written_count 0 otherwise),
	 * with a bit set in written_local for each local() one.
	 */
	struct vm_string *written[CSS_FONT_SOURCES];
	int written_count;
	unsigned written_local;
	/* The order it left the page's choice in (0: it is in it), and the layout pass it waits for a free slot until (0: none). */
	uint64_t left;
	uint32_t slot_wait;
	/* Set when its entry of the table is to be removed. */
	int gone;
};

/* One face that left the page's choice, with its order of leaving and the bytes it holds. */
struct fonts_left {
	struct page_font *font;
	uint64_t left;
	size_t size;
};

/*
 * One queued web font change awaiting the next layout pass: the face whose
 * state or list membership changed, and whether every box naming its family
 * in its document scope must be invalidated regardless of unicode-range.
 */
struct fonts_change {
	struct page_font *font;
	int whole_family;
};

/*
 * One kept face's old and new ranks during page_fonts_gather_end, sorted by
 * new_place to test whether the relative cascade order of kept faces changed.
 */
struct fonts_pair {
	uint32_t new_place;
	uint32_t old_place;
};

/*
 * One active sheet face queued for text_order_faces, sorted by cascade rank
 * (with scope and entry breaking ties deterministically across documents).
 */
struct fonts_order_entry {
	uint32_t place;
	uint32_t scope;
	int entry;
};

/*
 * One visible sheet face queued for page_fonts_list, sorted by ascending
 * cascade rank before emitting struct bind_font_place entries.
 */
struct fonts_list_item {
	uint32_t place;
	uint32_t id;
	int state;
};

/*
 * An sfnt file the process keeps for the pages that ask for it again: its
 * key (the instance, the top-level site, the origin that fetched it and
 * the URL), its bytes (held), and until when it is fresh (the monotonic
 * clock, nanoseconds).  Under fonts_kept_lock, most recently used first.
 */
struct fonts_kept {
	struct fonts_kept *next;
	char *key;
	struct text_bytes *bytes;
	uint64_t until;
};

/*
 * A font file handed to the font threads: its bytes (the job's own copy),
 * the sfnt they become and what unpacking them reported, where it is, and
 * the page whose thread is woken when it is done.  Under fonts_jobs_lock:
 * next, stage and dropped (the face was freed: the thread that has it frees
 * the job).  A font thread touches the page only under the lock and only
 * while the job is not dropped: the page frees its faces, and so drops
 * their jobs, before it goes.
 */
struct fonts_job {
	struct fonts_job *next;
	unsigned char *bytes;
	size_t length;
	struct wb_buffer sfnt;
	int error;
	int stage;
	int dropped;
	struct page *page;
};

/* Where a job is: waiting for a thread, being unpacked, or done. */
enum fonts_stage {
	FONTS_JOB_QUEUED,
	FONTS_JOB_RUNNING,
	FONTS_JOB_DONE
};

/* The most font threads of the process. */
#define FONTS_WORKERS		1U

/* The font threads' queue (first to last), their wake, how many were started and how many wait. */
static struct wb_static_mutex fonts_jobs_lock = WB_STATIC_MUTEX_INIT;
static struct wb_cond fonts_jobs_wake;
static struct fonts_job *fonts_jobs_first;
static struct fonts_job *fonts_jobs_last;
static unsigned fonts_workers;
static unsigned fonts_idle;

/* The most bytes of the sfnt files the process keeps. */
#define FONTS_KEPT_BYTES	((size_t)16 * 1024 * 1024)

/*
 * How much of the fonts that left the page's choice (a sheet's face no rule
 * declares any more, a script's face taken away) the page keeps for them to
 * come back without being fetched again; beyond either, the one that left
 * longest ago is let go first.
 */
#define PAGE_FONTS_KEEP_BYTES	((size_t)16 * 1024 * 1024)
#define PAGE_FONTS_KEEP_COUNT	64U

/* The files the process keeps, and their bytes. */
static struct wb_static_mutex fonts_kept_lock = WB_STATIC_MUTEX_INIT;
static struct fonts_kept *fonts_kept_first;
static size_t fonts_kept_bytes;

/* The limits of a face's loading after its fetch starts, and the page's age after which font-display: auto no longer blocks (milliseconds). */
#define FONTS_SHORT_MS		100.0
#define FONTS_LONG_MS		3000.0
#define FONTS_AUTO_MS		2000.0

/* Selection filter for fonts_match: omit quiet script faces. */
#define FONTS_MATCH_NO_QUIET	0x1U

/* What a loading face's text does: hide, show in the fallback, or give the face up. */
enum fonts_period {
	FONTS_BLOCK,
	FONTS_SWAP,
	FONTS_FAILURE
};

/*
 * Where a web font is: known and not needed (the text system says when it
 * is), its next source waiting to be fetched, fetched, arrived and waiting
 * for the next layout, open in the text system, arrived after it was given
 * up (in, but never opened), or failed.
 */
enum fonts_state {
	FONTS_DECLARED,
	FONTS_WANTED,
	FONTS_FETCHING,
	FONTS_DECODING,
	FONTS_ARRIVED,
	FONTS_ADDED,
	FONTS_UNUSED,
	FONTS_FAILED
};

static int fonts_open_arrived(struct page *page, int declare);
static uint64_t fonts_oldest_layout(struct page *page, uint64_t need);
static void fonts_release_left(struct page *page, int all);
static int fonts_has_left(const struct page *page, const struct page_font *font);
static int fonts_queued(const struct page *page, const struct page_font *font);
static size_t fonts_held_bytes(const struct page *page, const struct page_font *font);
static int fonts_left_order(const void *first, const void *second);
static void fonts_number(struct page *page, struct dom_document *document);
static int fonts_unlisted(const struct page_font *font);
static int fonts_reusable(const struct page *page, const struct page_font *font);
static void fonts_reset_entry(struct page_font *font);
static void fonts_meet(struct page *page, struct page_font *font, size_t index);
static void fonts_restyle(struct page *page, struct page_font *other, const struct page_font *font);
static int fonts_matches_fast(const struct page *page, const struct page_font *candidate, uint32_t scope, const struct css_font_face *face);
static uint32_t fonts_family_hash(const struct vm_string *family);
static int fonts_family_table_init(const struct page *page, uint32_t scope, size_t toggled, size_t **slots_out, size_t *mask_out);
static int fonts_family_table_add(struct page *page, struct page_font *font, size_t *slots, size_t mask);
static int fonts_pair_order(const void *first, const void *second);
static int fonts_order_entry_compare(const void *first, const void *second);
static int fonts_list_item_compare(const void *first, const void *second);
static int fonts_sheet_bind_state(const struct page_font *font);
static int fonts_document_detached(const struct page *page, const struct dom_document *document);
static int fonts_refresh(struct page *page, struct dom_document *document);
static void fonts_gather_begin(struct page *page);
static int fonts_gather_end(struct page *page, struct dom_document *document);
static int fonts_add_sheet(struct page *page, struct dom_document *document, const struct css_engine *engine, const struct css_sheet *sheet);
static int fonts_gather(struct page *page, struct dom_document *document, const struct css_engine *engine, int *changed);
static void fonts_ask(struct page *page, struct page_font *face);
static int fonts_match(struct page *page, struct dom_document *document, const struct css_canvas_font *font, const uint32_t *points, size_t count, unsigned int flags, struct wb_vector *matched);
static int fonts_append_escaped_source(const char *location, struct wb_units *out);
static int fonts_reorder(struct page *page);
static int fonts_add_face(struct page *page, struct dom_document *document, const struct css_font_face *face, uint32_t script_id, struct page_font **added);
static int fonts_sources_same(const struct page_font *left, const struct page_font *right);
static int fonts_share_allowed(const struct page_font *left, const struct page_font *right);
static void fonts_share(struct page_font *from, struct page_font *to);
static void fonts_share_later(struct page_font *from);
static int fonts_source_readable(const struct css_font_face *face, size_t index);
static int fonts_same_visual(const struct page_font *left, const struct page_font *right, int widths);
static int fonts_same(const struct page_font *left, const struct page_font *right);
static uint16_t fonts_fold(uint16_t unit);
static int fonts_family_units(const struct vm_string *family, const uint16_t *units, size_t length);
static struct bind_window *fonts_window(const struct page *page, const struct page_font *font);
static int fonts_policy_refused(struct page *page, const struct page_font *font, const char *location, const char *reached);
static int fonts_origin(const struct page *page, const struct page_font *font, struct wb_buffer *origin);
static int fonts_cors_allowed(const struct page *page, const struct page_font *font, const char *location, const char *final_url, int origin_changes, int origin_tainted, const char *headers, size_t headers_length);
static void fonts_start(struct page_font *font);
static struct page_font *fonts_find_leader(struct page_font *font, const char *location);
static void fonts_settle_followers(struct page_font *leader);
static void fonts_next_source(struct page_font *font);
static void fonts_read(struct page_font *font, const unsigned char *bytes, size_t length);
static void fonts_unpacked(struct page_font *font, int error);
static int fonts_decode_later(struct page_font *font, const unsigned char *bytes, size_t length);
static void fonts_worker(void *argument);
static void fonts_job_free(struct fonts_job *job);
static void fonts_drop_job(struct page_font *font);
static void fonts_arrived(void *context, struct net_request *request);
static void fonts_free(struct page_font *font);
static int fonts_period(const struct page_font *font, double now);
static int fonts_loading(const struct page_font *font);
static int fonts_kept_host_is_address(const char *host);
static int fonts_kept_site(const char *origin, size_t length, struct wb_buffer *key);
static int fonts_kept_key(const struct page_font *font, const char *location, struct wb_buffer *key);
static struct text_bytes *fonts_kept_find(const struct page_font *font, const char *location);
static void fonts_keep(struct page_font *font);
static int fonts_scope_coming(const struct page *page, uint32_t scope, int quiet_too);
static int fonts_scope_started(const struct page *page, uint32_t scope);
static int fonts_announce_window(struct page *page, struct bind_window *window, unsigned depth, int *told);
static void fonts_queue_changed(struct page *page, struct page_font *font, int whole_family);
static void fonts_note_changed(struct page *page, struct page_font *font, int whole_family);
static int fonts_style_uses_family(const struct css_style *style, const void *family);
static int fonts_utf16_covered(const struct page_font *font, const uint16_t *text, size_t length);
static int fonts_box_matches(const struct layout_box *box, const struct page_font *font);
static int fonts_style_matches_hashed(const struct page *page, const struct layout_box *box, const struct css_style *style, const size_t *buckets, const size_t *next, size_t mask);
static int fonts_box_matches_hashed(const struct page *page, const struct layout_box *box, const size_t *buckets, const size_t *next, size_t mask);
static int fonts_owner_push(const struct layout_box *box, struct wb_vector *owners);
static int fonts_owner_order(const void *first, const void *second);
static int fonts_owner_found(const struct wb_vector *owners, const struct dom_node *node);

/*
 * Starts a page's table of web fonts empty.
 */
void
page_fonts_init(
	struct page *page)
{
	/* No font yet. */
	wb_vector_init(&page->fonts, sizeof(struct page_font *));
	wb_vector_init(&page->fonts_changed, sizeof(struct fonts_change));
	page->fonts_marking = 0;
	page->fonts_generation = 0;
	page->fonts_whole_generation = 0;
	page->fonts_hidden_generation = 0;
	page->painted_fonts_hidden = 0;
	page->laid_out_fonts = 0;
	page->laid_out_fonts_whole = 0;
	page->fonts_held = 0;
	page->fonts_script_id = 0;
	page->fonts_left_serial = 0U;
	page->fonts_passes = 0U;
	page->fonts_slot_waiting = 0;
	page->fonts_watched = 0;
	page->fonts_start_due = 0;
	page->fonts_gathering = 0U;
	page->fonts_met = 0U;
	page->fonts_expected = 0U;
	page->fonts_apart = 0;
	page->fonts_reorder = 0;
}

/*
 * Starts a sheet-gathering pass that records which @font-face rules are still
 * present and their cascade rank.
 */
static void
fonts_gather_begin(
	struct page *page)
{
	/* Advances the gathering stamp, skipping zero which means never met. */
	page->fonts_gathering++;
	if (page->fonts_gathering == 0U)
		page->fonts_gathering = 1U;
	page->fonts_met = 0U;
	page->fonts_expected = 0U;
}

/*
 * Finishes a sheet-gathering pass for one document: updates each sheet face's
 * active rank (place), notes added, removed, or reordered faces for layout,
 * and marks the text system's face order for update.  Returns 1 when the
 * listed faces or their relative order changed, 0 otherwise.
 */
static int
fonts_gather_end(
	struct page *page,
	struct dom_document *document)
{
	struct fonts_pair stack_pairs[64];
	struct fonts_pair *heap_pairs;
	struct fonts_pair *pairs;
	struct page_font *font;
	size_t *slots;
	size_t mask;
	size_t tail_start;
	size_t tail_count;
	uint32_t scope;
	uint32_t old_place;
	uint32_t new_place;
	uint32_t prev_new;
	uint32_t prev_old;
	size_t index;
	size_t toggled;
	size_t kept;
	size_t filled;
	int any_diff;
	int in_order;
	int reordered;
	int changed;
	int whole;
	int reset;
	int error;

	/* Documents that never declared a sheet face have nothing to reconcile. */
	scope = document->font_scope;
	if (scope == 0U)
		return 0;

	/* Counts rank differences, entries toggled on or off, and kept entries. */
	any_diff = 0;
	toggled = 0U;
	kept = 0U;
	in_order = 1;
	prev_new = 0U;
	prev_old = 0U;
	for (index = 0U; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (font->scope != scope || font->script_id != 0U)
			continue;

		/* Computes the face's rank in this gathering pass (0 when absent). */
		old_place = font->place;
		new_place = 0U;
		if (font->gathering == page->fonts_gathering)
			new_place = font->met;

		/* Tracks whether any rank or edited descriptor changed, toggled, or broke order. */
		if (new_place != old_place)
			any_diff = 1;
		if (font->descriptors_changed)
			any_diff = 1;
		if ((old_place == 0U) != (new_place == 0U))
			toggled++;
		if (old_place != 0U && new_place != 0U) {
			if (kept != 0U && (new_place <= prev_new || old_place <= prev_old))
				in_order = 0;
			prev_new = new_place;
			prev_old = old_place;
			kept++;
		}
	}

	/* Nothing changed in this document's sheet faces. */
	if (!any_diff)
		return 0;

	/* Checks whether the relative cascade order of faces present in both passes changed. */
	reordered = 0;
	if (kept >= 2U && !in_order) {
		/* Uses the stack buffer for small face counts and allocates only for large sheets. */
		heap_pairs = NULL;
		pairs = stack_pairs;
		if (kept > 64U) {
			heap_pairs = malloc(kept * sizeof(*heap_pairs));
			pairs = heap_pairs;
		}

		/* Sorts kept pairs by new rank, or falls back conservatively on allocation failure. */
		if (pairs == NULL) {
			reordered = 1;
		} else {
			/* Collects (new_place, old_place) pairs for faces present in both passes. */
			filled = 0U;
			for (index = 0U; index < page->fonts.count; index++) {
				font = *(struct page_font **)wb_vector_at(&page->fonts, index);
				if (font->scope != scope || font->script_id != 0U)
					continue;
				if (font->place == 0U || font->gathering != page->fonts_gathering)
					continue;

				pairs[filled].new_place = font->met;
				pairs[filled].old_place = font->place;
				filled++;
			}

			/* Sorts the pairs by their new cascade rank. */
			qsort(pairs, filled, sizeof(*pairs), fonts_pair_order);

			/* Any non-increasing old_place in new_place order means relative order changed. */
			for (index = 1U; index < filled; index++) {
				if (pairs[index].old_place <= pairs[index - 1U].old_place) {
					reordered = 1;
					break;
				}
			}

			/* Releases the heap buffer when one was allocated. */
			free(heap_pairs);
		}
	}

	/* Decides whether the active set or order changed; only relative reordering falls back to a whole layout. */
	changed = 0;
	if (reordered || toggled != 0U)
		changed = 1;
	whole = 0;
	if (reordered)
		whole = 1;

	/* Prepares O(1) family deduplication when many faces toggled or queued changes already wait. */
	slots = NULL;
	mask = 0U;
	if (!whole && toggled != 0U) {
		page->fonts_generation++;
		tail_start = page->fonts_marking;
		if (tail_start > page->fonts_changed.count)
			tail_start = page->fonts_changed.count;
		tail_count = page->fonts_changed.count - tail_start;
		if (toggled > 8U || tail_count > 8U) {
			error = fonts_family_table_init(page, scope, toggled, &slots, &mask);
			if (error != 0) {
				page->fonts_whole_generation++;
				whole = 1;
			}
		}
	}

	/* Commits the new ranks, fresh document.fonts ids, and layout invalidations. */
	for (index = 0U; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (font->scope != scope || font->script_id != 0U)
			continue;

		/* Computes the old and new ranks. */
		old_place = font->place;
		new_place = 0U;
		if (font->gathering == page->fonts_gathering)
			new_place = font->met;
		font->place = new_place;

		/* Resets a settled failed or expired face returning to the active list. */
		reset = 0;
		if (old_place == 0U && new_place != 0U) {
			if (font->state == FONTS_FAILED || font->given_up) {
				fonts_reset_entry(font);
				reset = 1;
			}
		}

		/*
		 * Assigns a fresh document.fonts identifier on first visibility, after a reset,
		 * or after an in-place descriptor edit; returning faces keep their previous id.
		 */
		if (new_place != 0U && (font->sheet_id == 0U || reset || font->descriptors_changed)) {
			page->fonts_script_id++;
			if (page->fonts_script_id == 0U)
				page->fonts_script_id = 1U;
			font->sheet_id = page->fonts_script_id;
			font->in_before = 0;
			if (font->state == FONTS_ADDED || font->state == FONTS_UNUSED)
				font->in_before = 1;
		}
		font->descriptors_changed = 0;

		/* Queues a family-wide layout invalidation for each face entering or leaving the list. */
		if (!whole && ((old_place == 0U) != (new_place == 0U))) {
			if (slots != NULL) {
				error = fonts_family_table_add(page, font, slots, mask);
				if (error != 0) {
					page->fonts_whole_generation++;
					whole = 1;
				}
			} else {
				fonts_queue_changed(page, font, 1);
			}
		}
	}

	/* Releases the temporary family hash table when one was allocated. */
	free(slots);

	/* Marks a whole layout invalidation when relative cascade order changed. */
	if (reordered)
		fonts_note_changed(page, NULL, 0);

	/* Requests the text system's composite chains to be rebuilt on the next open/install pass. */
	if (changed)
		page->fonts_reorder = 1;

	/* Succeeded: reports whether the active face list or order changed. */
	return changed;
}

/*
 * Declares the faces a style sheet's @font-face rules name that the page
 * does not have yet, those under an @media that does not hold in the engine
 * left out.  Nothing is fetched until a character needs a face.
 */
static int
fonts_add_sheet(
	struct page *page,
	struct dom_document *document,
	const struct css_engine *engine,
	const struct css_sheet *sheet)
{
	const struct css_font_face *face;
	size_t count;
	size_t index;
	int holds;
	int error;

	/* Nothing to declare. */
	count = css_sheet_font_face_count(sheet);
	if (count == 0)
		return 0;

	/* The document's number for its fonts. */
	fonts_number(page, document);

	/* Each rule's face. */
	for (index = 0; index < count; index++) {
		face = css_sheet_font_face(sheet, index);
		if (face->media != NULL) {
			holds = css_engine_media_holds(engine, face->media);
			if (!holds)
				continue;
		}
		error = fonts_add_face(page, document, face, 0U, NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: the sheet's faces are declared. */
	return 0;
}

/*
 * Gathers the faces of the sheets of an engine that are the document's (those
 * of the document tree whose media hold), reconciles the active list with
 * them, and notes what the media answered.  Reports in changed whether the
 * list changed.  Does nothing while gathering for a scratch engine.
 */
static int
fonts_gather(
	struct page *page,
	struct dom_document *document,
	const struct css_engine *engine,
	int *changed)
{
	size_t count;
	size_t index;
	int shown;
	int error;

	/* Scratch engines must not disturb the page's active face list. */
	*changed = 0;
	if (page->fonts_apart)
		return 0;

	/* Every sheet whose faces are the document's, in cascade order. */
	fonts_gather_begin(page);
	count = css_engine_sheet_count(engine);
	for (index = 0; index < count; index++) {
		shown = css_engine_sheet_fonts(engine, index);
		if (!shown)
			continue;
		error = fonts_add_sheet(page, document, engine, css_engine_sheet(engine, index));
		if (error != 0)
			return error;
	}

	/* The active list, and the media's answers it was made with. */
	*changed = fonts_gather_end(page, document);
	document->font_media = css_engine_font_media(engine);

	/* Succeeded: the list holds the document's faces. */
	return 0;
}

/* Gathers the faces of the page's own document from the page's engine, which holds all its sheets. */
int
page_fonts_gather_sheets(
	struct page *page)
{
	int changed;
	int error;

	/* What changed is queued for the layout by the gathering itself. */
	error = fonts_gather(page, page->document, page->css, &changed);
	if (error != 0)
		return error;

	/* Succeeded: the page's faces are its sheets'. */
	return 0;
}

/* Gathers the page's faces again when the media that decide them answer otherwise than at the last gathering. */
int
page_fonts_media_update(
	struct page *page)
{
	uint64_t media;
	int error;

	/* Nothing to gather from. */
	if (page->css == NULL || page->document == NULL)
		return 0;

	/* The same answers name the same faces. */
	media = css_engine_font_media(page->css);
	if (media == page->document->font_media)
		return 0;

	/* Again, with the new answers. */
	error = page_fonts_gather_sheets(page);
	if (error != 0)
		return error;

	/* Succeeded: the faces follow the media. */
	return 0;
}

/*
 * Declares one face a script made for a document, from the text of an
 * @font-face rule.  *id is the number that drops it again.  The face waits
 * for a character to need it, or takes the file of another script face of
 * the same sources that has it already.  With quiet, no page text names the
 * face, so the page is not laid out again for it.  Returns 0, EINVAL when
 * the text names no face to fetch, or ENOMEM.
 */
int
page_fonts_declare(
	void *context,
	struct dom_document *document,
	const uint16_t *units,
	size_t length,
	int quiet,
	const struct bind_font_file *file,
	uint32_t *id)
{
	struct page *page;
	struct css_sheet *sheet;
	struct page_font *font;
	struct page_font *other;
	size_t count;
	size_t index;
	int same;
	int error;

	/* The page of the document, and no number yet. */
	page = page_of_document(context, document);
	*id = 0U;

	/* The rule is parsed as a sheet of its own. */
	sheet = NULL;
	error = css_sheet_create(&sheet, page->heap, units, length);
	if (error != 0)
		return error;

	/* A text without a face (a rule with no source to read) declares nothing. */
	count = css_sheet_font_face_count(sheet);
	if (count == 0) {
		css_sheet_destroy(sheet);
		return EINVAL;
	}

	/* The face is declared as an entry of its own, with the next number. */
	fonts_number(page, document);
	page->fonts_script_id++;
	if (page->fonts_script_id == 0U)
		page->fonts_script_id = 1U;
	font = NULL;
	error = fonts_add_face(page, document, css_sheet_font_face(sheet, 0), page->fonts_script_id, &font);
	css_sheet_destroy(sheet);
	if (error != 0)
		return error;

	/* A face with no source this pass reads is not declared. */
	if (font == NULL)
		return EINVAL;

	/* A face made from bytes is told by the number of its first declaration. */
	if (file != NULL) {
		font->file = file->first;
		if (font->file == 0U)
			font->file = font->script_id;
	}

	/* The file another script face of the same sources has is this one's too, so it is not fetched again. */
	for (index = 0; index < page->fonts.count && font->bytes == NULL; index++) {
		other = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (other == font)
			continue;
		same = fonts_share_allowed(other, font);
		if (same)
			fonts_share(other, font);
	}

	/* With none, the bytes are kept as they were given until a text needs them. */
	if (file != NULL && font->bytes == NULL) {
		error = wb_buffer_append(&font->given, file->bytes, file->length);
		if (error != 0) {
			page->fonts.count--;
			fonts_free(font);
			return error;
		}
	}

	/* The page is laid out again with it (not for a face no text names), and the script gets its number. */
	font->quiet = quiet;
	if (!quiet)
		fonts_note_changed(page, font, 1);
	*id = font->script_id;

	/* Succeeded: the face is declared. */
	return 0;
}

/*
 * Takes away the face a script declared with a number: its fetch is let go,
 * its family no longer has it, and the faces that waited for its fetch fetch
 * their own.  A number the document has no face for changes nothing.
 */
void
page_fonts_drop(
	void *context,
	struct dom_document *document,
	uint32_t id)
{
	struct page *page;
	struct page_font *font;
	struct page_font *other;
	size_t index;

	/* The entry of the number. */
	page = page_of_document(context, document);
	font = NULL;
	for (index = 0; index < page->fonts.count; index++) {
		other = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (other->script_id == id && other->scope == document->font_scope && !other->dropped)
			font = other;
	}
	/* A number with no face of the document (none, or taken away already) changes nothing. */
	if (font == NULL)
		return;

	/* The fetch, the preload it waits for and its file on the font threads are let go. */
	net_request_cancel(font->request);
	font->request = NULL;

	/* A preload it waits for forgets it. */
	if (font->waiting_on != NULL) {
		font->waiting_on->font_waiter = NULL;
		font->waiting_on->used = 0;
		font->waiting_on = NULL;
	}
	fonts_drop_job(font);
	wb_buffer_release(&font->data);
	wb_buffer_release(&font->given);
	font->leader = NULL;
	font->held = 0;

	/* The faces that waited for its fetch fetch their own. */
	for (index = 0; index < page->fonts.count; index++) {
		other = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (other->leader != font)
			continue;
		other->leader = NULL;
		if (other->given_up) {
			other->state = FONTS_UNUSED;
		} else {
			other->state = FONTS_WANTED;
		}
	}

	/* Its family no longer has it, and the page is laid out again without it (it keeps its file for a face declared later). */
	font->dropped = 1;
	font->state = FONTS_FAILED;

	/* The text system gives up the face it declared for it. */
	if (page->text_open && font->entry >= 0) {
		text_fail_face(&page->text, font->entry);
		font->failed_in_text = 1;
	}

	/* The next layout picks the family again. */
	fonts_note_changed(page, font, 1);
}

/*
 * Retires active sheet faces of a detached child document's scope by clearing
 * their cascade rank (any in-flight fetches finish under normal page cleanup).
 */
void
page_fonts_detach_scope(
	struct page *page,
	uint32_t scope)
{
	struct page_font *font;
	size_t index;
	int changed;

	/* Documents that never declared a web font have nothing to retire. */
	if (scope == 0U)
		return;

	/* Clears the active rank of every sheet face belonging to this scope. */
	changed = 0;
	for (index = 0U; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (font->scope != scope || font->script_id != 0U)
			continue;
		if (font->place != 0U) {
			font->place = 0U;
			changed = 1;
		}
	}

	/* Marks the text system composite lists to drop the retired entries. */
	if (changed)
		page->fonts_reorder = 1;
}

/*
 * Tells where the face of a document with a script or sheet identifier is, as
 * an enum bind_fonts_state: unasked also for a number the document has no face
 * for, and for a script face whose file is in (another face's) that nothing
 * asked for and no text was looked up in.  For a sheet face, ADDED and UNUSED
 * are IN, and start begins fetching an idle DECLARED face.  Number 0 is every
 * face of the document: coming while a layout's fetch is on its way, unasked
 * while only a sheet of it is (it may name faces), else in.
 */
int
page_fonts_state(
	void *context,
	struct dom_document *document,
	uint32_t id,
	int start)
{
	struct page *page;
	struct page_font *font;
	size_t index;
	int detached;
	int coming;
	int state;

	/* The page of the document. */
	page = page_of_document(context, document);

	/* A detached or viewless secondary document exposes no active faces. */
	detached = fonts_document_detached(page, document);
	if (detached) {
		if (id == 0U)
			return BIND_FONTS_IN;
		return BIND_FONTS_UNASKED;
	}

	/* Number 0: the faces a layout asked for, then the sheets that may name more (a document no window shows takes none). */
	if (id == 0U) {
		coming = fonts_scope_coming(page, document->font_scope, 0);
		if (coming)
			return BIND_FONTS_COMING;
		if (document == page->document)
			coming = page_sheets_pending(page);
		else if (page_document_shown(page, document))
			coming = page_sheets_frame_pending(page, document);
		if (coming)
			return BIND_FONTS_UNASKED;
		return BIND_FONTS_IN;
	}

	/* Looks up the script or sheet face matching id in this document's scope. */
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (font->scope != document->font_scope)
			continue;

		/* Handles a sheet face identified by sheet_id. */
		if (font->script_id == 0U) {
			if (font->sheet_id != id)
				continue;

			/* Starts fetching an idle sheet face when FontFace.load() requests it. */
			if (start && font->state == FONTS_DECLARED) {
				fonts_ask(page, font);
				(void)fonts_open_arrived(page, 1);
			}

			/* Reports the sheet face's current bind state. */
			state = fonts_sheet_bind_state(font);
			return state;
		}

		/* Handles a live script face identified by script_id. */
		if (font->script_id != id || font->dropped)
			continue;
		if (font->held || font->state == FONTS_WANTED || font->state == FONTS_FETCHING || font->state == FONTS_DECODING)
			return BIND_FONTS_COMING;
		if (font->state == FONTS_DECLARED)
			return BIND_FONTS_UNASKED;
		if (font->state == FONTS_FAILED)
			return BIND_FONTS_FAILED;
		if (font->state == FONTS_UNUSED || font->asked || font->drawn || (page->text_open && text_face_used(&page->text, font->entry)))
			return BIND_FONTS_IN;
		return BIND_FONTS_UNASKED;
	}

	/* No face has the number. */
	return BIND_FONTS_UNASKED;
}

/*
 * Lists the active sheet faces of a document in cascade order into
 * faces (struct bind_font_place), refreshing the document's sheets first.
 * Returns 0 or ENOMEM.
 */
int
page_fonts_list(
	void *context,
	struct dom_document *document,
	struct wb_vector *faces)
{
	struct fonts_list_item stack_items[64];
	struct fonts_list_item *heap_items;
	struct fonts_list_item *items;
	struct bind_font_place place;
	struct page *page;
	const struct page_font *font;
	uint32_t scope;
	uint32_t prev_place;
	size_t count;
	size_t filled;
	size_t index;
	int detached;
	int in_order;
	int error;

	/* Detached or viewless secondary documents expose no active sheet faces. */
	page = page_of_document(context, document);
	detached = fonts_document_detached(page, document);
	if (detached)
		return 0;

	/* Brings the document's sheets and active web face list up to date. */
	error = fonts_refresh(page, document);
	if (error != 0)
		return error;

	/* Documents that never declared a face have an empty list. */
	scope = document->font_scope;
	if (scope == 0U)
		return 0;

	/* Counts active sheet faces and checks whether table order is already cascade order. */
	count = 0U;
	in_order = 1;
	prev_place = 0U;
	for (index = 0U; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->scope != scope || font->script_id != 0U)
			continue;
		if (font->place == 0U || font->sheet_id == 0U)
			continue;

		if (count != 0U && font->place <= prev_place)
			in_order = 0;
		prev_place = font->place;
		count++;
	}

	/* Nothing to list when no visible sheet face is active. */
	if (count == 0U)
		return 0;

	/* Emits faces directly without sorting when table order already matches cascade order. */
	if (in_order) {
		for (index = 0U; index < page->fonts.count; index++) {
			font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
			if (font->scope != scope || font->script_id != 0U)
				continue;
			if (font->place == 0U || font->sheet_id == 0U)
				continue;

			place.id = font->sheet_id;
			place.state = fonts_sheet_bind_state(font);
			if (place.state == BIND_FONTS_IN && font->in_before)
				place.state = BIND_FONTS_IN_BEFORE;
			error = wb_vector_push(faces, &place);
			if (error != 0)
				return error;
		}

		/* Succeeded: active sheet faces were appended in cascade order. */
		return 0;
	}

	/* Uses the stack buffer for small lists and allocates only for larger documents. */
	heap_items = NULL;
	items = stack_items;
	if (count > 64U) {
		if (count > SIZE_MAX / sizeof(*heap_items))
			return ENOMEM;
		heap_items = malloc(count * sizeof(*heap_items));
		if (heap_items == NULL)
			return ENOMEM;
		items = heap_items;
	}

	/* Collects active visible sheet faces with their ranks and states. */
	filled = 0U;
	for (index = 0U; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->scope != scope || font->script_id != 0U)
			continue;
		if (font->place == 0U || font->sheet_id == 0U)
			continue;

		items[filled].place = font->place;
		items[filled].id = font->sheet_id;
		items[filled].state = fonts_sheet_bind_state(font);
		if (items[filled].state == BIND_FONTS_IN && font->in_before)
			items[filled].state = BIND_FONTS_IN_BEFORE;
		filled++;
	}

	/* Orders the collected faces by ascending cascade rank. */
	qsort(items, filled, sizeof(*items), fonts_list_item_compare);

	/* Writes the sorted faces into the caller's output vector. */
	error = 0;
	for (index = 0U; index < filled; index++) {
		place.id = items[index].id;
		place.state = items[index].state;
		error = wb_vector_push(faces, &place);
		if (error != 0)
			break;
	}

	/* Releases the temporary sorting buffer when allocated on the heap. */
	free(heap_items);
	if (error != 0)
		return error;

	/* Succeeded: active sheet faces were sorted and appended. */
	return 0;
}

/*
 * Writes the parsed family name, non-src descriptors, and resolved CSS src
 * list of one sheet face identifier into the caller's UTF-16 buffers.  Returns
 * 0, ENOENT when no sheet face in the document has id, or ENOMEM.
 */
int
page_fonts_describe(
	void *context,
	struct dom_document *document,
	uint32_t id,
	struct wb_units *family,
	struct wb_units *descriptors,
	struct wb_units *sources)
{
	static const uint16_t url_prefix[5] = { 'u', 'r', 'l', '(', '"' };
	static const uint16_t local_prefix[7] = { 'l', 'o', 'c', 'a', 'l', '(', '"' };
	static const uint16_t url_suffix[2] = { '"', ')' };
	struct page *page;
	const struct page_font *font;
	const struct page_font *other;
	uint16_t comma;
	size_t index;
	int detached;
	int src_index;
	int error;

	/* Rejects detached secondary documents, invalid identifiers, or scopeless documents. */
	page = page_of_document(context, document);
	detached = fonts_document_detached(page, document);
	if (detached || id == 0U || document->font_scope == 0U)
		return ENOENT;

	/* Finds the sheet face with the requested identifier in this document's scope. */
	font = NULL;
	for (index = 0U; index < page->fonts.count; index++) {
		other = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (other->scope == document->font_scope && other->script_id == 0U && other->sheet_id == id) {
			font = other;
			break;
		}
	}

	/* Reports absence when no sheet face holds id. */
	if (font == NULL)
		return ENOENT;

	/* Writes the parsed unquoted family name. */
	error = vm_string_append_units(font->family, family);
	if (error != 0)
		return error;

	/* Writes the non-src descriptors as captured from the @font-face rule. */
	if (font->descriptors != NULL && font->descriptors_length != 0U) {
		error = wb_units_append(descriptors, font->descriptors, font->descriptors_length);
		if (error != 0)
			return error;
	}

	/* Serializes each resolved source location as url("...") or local("..."), separated by commas. */
	comma = ',';
	for (src_index = 0; src_index < font->source_count; src_index++) {
		if (src_index > 0) {
			error = wb_units_append(sources, &comma, 1U);
			if (error != 0)
				return error;
		}

		/* Emits url(" before the escaped source location, or local(" before a local() source's name. */
		if (font->local[src_index] != NULL)
			error = wb_units_append(sources, local_prefix, 7U);
		else
			error = wb_units_append(sources, url_prefix, 5U);
		if (error != 0)
			return error;

		/* Escapes quotes and backslashes in the resolved URL. */
		error = fonts_append_escaped_source(font->sources[src_index], sources);
		if (error != 0)
			return error;

		/* Closes the item. */
		error = wb_units_append(sources, url_suffix, 2U);
		if (error != 0)
			return error;
	}

	/* Succeeded: family, descriptors, and sources are populated. */
	return 0;
}

/*
 * Lists the uint32_t identifiers of active non-quiet faces of a
 * document matching font and text code points into ids (sheet faces in cascade
 * order, followed by script faces).  Returns 0 or ENOMEM.
 */
int
page_fonts_matching(
	void *context,
	struct dom_document *document,
	const struct css_canvas_font *font,
	const uint32_t *points,
	size_t count,
	struct wb_vector *ids)
{
	struct fonts_list_item stack_items[64];
	struct fonts_list_item *heap_items;
	struct fonts_list_item *items;
	struct wb_vector matched;
	struct page *page;
	const struct page_font *face;
	uint32_t id;
	size_t sheet_count;
	size_t filled;
	size_t index;
	int detached;
	int error;

	/* Empty text selects no font faces. */
	if (count == 0U)
		return 0;

	/* Detached or viewless secondary documents match no faces. */
	page = page_of_document(context, document);
	detached = fonts_document_detached(page, document);
	if (detached)
		return 0;

	/* Brings the document's sheets and active web face list up to date. */
	error = fonts_refresh(page, document);
	if (error != 0)
		return error;

	/* Documents that never declared a face match nothing. */
	if (document->font_scope == 0U)
		return 0;

	/* Collects matching visible faces using the shared selection rule. */
	wb_vector_init(&matched, sizeof(struct page_font *));
	error = fonts_match(page, document, font, points, count, FONTS_MATCH_NO_QUIET, &matched);
	if (error != 0) {
		wb_vector_release(&matched);
		return error;
	}

	/* Counts matched sheet faces so they can be emitted in cascade order before script faces. */
	sheet_count = 0U;
	for (index = 0U; index < matched.count; index++) {
		face = *(struct page_font *const *)wb_vector_at(&matched, index);
		if (face->script_id == 0U && face->sheet_id != 0U)
			sheet_count++;
	}

	/* Emits matched sheet face identifiers sorted by ascending cascade rank. */
	if (sheet_count != 0U) {
		heap_items = NULL;
		items = stack_items;
		if (sheet_count > 64U) {
			if (sheet_count > SIZE_MAX / sizeof(*heap_items)) {
				wb_vector_release(&matched);
				return ENOMEM;
			}
			heap_items = malloc(sheet_count * sizeof(*heap_items));
			if (heap_items == NULL) {
				wb_vector_release(&matched);
				return ENOMEM;
			}
			items = heap_items;
		}

		/* Collects matched sheet faces with their cascade ranks. */
		filled = 0U;
		for (index = 0U; index < matched.count; index++) {
			face = *(struct page_font *const *)wb_vector_at(&matched, index);
			if (face->script_id != 0U || face->sheet_id == 0U)
				continue;

			items[filled].place = face->place;
			items[filled].id = face->sheet_id;
			items[filled].state = 0;
			filled++;
		}

		/* Orders matched sheet faces by ascending cascade rank. */
		if (filled > 1U)
			qsort(items, filled, sizeof(*items), fonts_list_item_compare);

		/* Appends the ordered sheet face identifiers. */
		for (index = 0U; index < filled; index++) {
			id = items[index].id;
			error = wb_vector_push(ids, &id);
			if (error != 0)
				break;
		}

		/* Releases the temporary sorting buffer when heap-allocated. */
		free(heap_items);
		if (error != 0) {
			wb_vector_release(&matched);
			return error;
		}
	}

	/* Appends matched script face identifiers after sheet faces. */
	for (index = 0U; index < matched.count; index++) {
		face = *(struct page_font *const *)wb_vector_at(&matched, index);
		if (face->script_id == 0U)
			continue;

		id = face->script_id;
		error = wb_vector_push(ids, &id);
		if (error != 0) {
			wb_vector_release(&matched);
			return error;
		}
	}

	/* Releases the temporary matched-face vector. */
	wb_vector_release(&matched);

	/* Succeeded: matching face identifiers are populated. */
	return 0;
}

/*
 * Notes that a set of faces of a document wants to hear of fetches that
 * begin from now on, and gives how many faces of the document's sheets
 * failed (bind's fonts_watch).
 */
int
page_fonts_watch(
	void *context,
	struct dom_document *document)
{
	struct page *page;
	const struct page_font *font;
	size_t index;
	int failed;

	/* The page of the document marks the fetches that begin. */
	page = page_of_document(context, document);
	page->fonts_watched = 1;

	/* The failures of the sheets' faces of the document so far: a face that left the sheets still counts, so that a new failure always adds one. */
	failed = 0;
	if (document->font_scope == 0)
		return failed;
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->scope != document->font_scope || font->script_id != 0U || font->dropped)
			continue;
		failed += font->failures;
		if (font->state == FONTS_FAILED)
			failed++;
	}

	/* Succeeded: how many failed. */
	return failed;
}

/*
 * Tells the sets of the documents whose faces began to be fetched since the
 * last turn, so that a set says loading (and later loadingdone) of what a
 * layout asked for.  The page's thread calls it before document.fonts.ready
 * is settled.  Returns 0, or what stopped the task.
 */
int
page_fonts_announce(
	struct page *page)
{
	struct page_font *font;
	size_t index;
	int told;
	int error;

	/* No fetch began since the last turn. */
	if (!page->fonts_start_due)
		return 0;
	page->fonts_start_due = 0;

	/* The documents of the page and of its frames. */
	told = 0;
	error = 0;
	if (page->window != NULL)
		error = fonts_announce_window(page, page->window, 0U, &told);

	/* The marks go with this turn, whether or not a document had a set to tell. */
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		font->just_started = 0;
	}

	/* A task that was stopped stays stopped. */
	if (error != 0)
		return error;

	/* What the sets queued runs now. */
	if (!told)
		return 0;
	error = page_task_checkpoint(page);
	if (error != 0)
		return error;

	/* Succeeded: the sets are told. */
	return 0;
}

/* Whether a face of a document (by its number for its fonts) began to be fetched since the last turn. */
static int
fonts_scope_started(
	const struct page *page,
	uint32_t scope)
{
	const struct page_font *font;
	size_t index;

	/* A document that declared no face. */
	if (scope == 0)
		return 0;

	/* A marked face of the document, not one taken away. */
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->scope == scope && font->just_started && !font->dropped)
			return 1;
	}

	/* Succeeded: none began. */
	return 0;
}

/* Calls the set of one window's document and of the frames under it whose faces began to be fetched; *told says one was called. */
static int
fonts_announce_window(
	struct page *page,
	struct bind_window *window,
	unsigned depth,
	int *told)
{
	struct dom_embedder_cursor cursor;
	struct dom_element *walk;
	struct bind_window *child;
	struct dom_document *document;
	vm_value returned;
	int began;
	int status;
	size_t mark;
	int error;

	/* A window with no document to tell. */
	if (window->detached || window->document == NULL || depth >= 64U)
		return 0;

	/* Whether a face of the window's document began. */
	document = window->document;
	began = fonts_scope_started(page, document->font_scope);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	/* The document's own set is told, when a script asked for it. */
	if (document->font_started != NULL && began) {
		status = vm_call(window->realm, vm_value_cell(document->font_started), VM_VALUE_UNDEFINED, NULL, 0, &returned);
		error = bind_callback_status(window, status, "document.fonts");
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
		*told = 1;
	}

	/* Then the frames of the document. */
	for (walk = dom_embedder_first(&cursor, document); walk != NULL; walk = dom_embedder_next(&cursor)) {
		child = bind_frame_child(&walk->node);
		if (child == NULL)
			continue;
		error = fonts_announce_window(page, child, depth + 1U, told);
		if (error != 0)
			return vm_pin_return(window->realm->heap, mark, error);
	}

	/* Succeeded: the sets under this window are told. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Declares the faces of the sheets of a frame's document (an engine of its
 * own) once for each generation of the document and each answer of the media
 * that decide them; new ones make the page lay itself out again, which
 * declares them in the text system.
 */
int
page_fonts_add_frame(
	struct page *page,
	struct dom_document *document,
	const struct css_engine *engine)
{
	size_t count;
	uint64_t media;
	int changed;
	int error;

	/* The sheets of this generation were declared already, with the media answering as now. */
	count = css_engine_sheet_count(engine);
	media = css_engine_font_media(engine);
	if (document->font_sheets == document->generation + 1U && document->font_sheet_count == count && document->font_media == media)
		return 0;

	/* Gathers every sheet's faces of the frame's engine and reconciles the active list. */
	error = fonts_gather(page, document, engine, &changed);
	if (error != 0)
		return error;
	document->font_sheets = document->generation + 1U;
	document->font_sheet_count = count;

	/* Active face list changed: the page is laid out again. */
	if (changed) {
		page->fonts_generation++;
		page->fonts_whole_generation++;
	}

	/* Succeeded: the frame's sheets are accounted for. */
	return 0;
}

/*
 * Declares the faces the text system does not know yet, opens the fonts
 * that arrived in the page's text system (its fonts must be open) and tells
 * it about the ones that failed, so that the next layout finds their
 * families.  A face that arrived and does not open goes on to its next
 * source.  Returns ENOMEM when a font could not be opened for want of
 * memory (it is tried again at the next install).
 */
int
page_fonts_install(
	struct page *page)
{
	int error;

	/* The faces declared and the fonts that arrived opened. */
	error = fonts_open_arrived(page, 1);
	if (error != 0)
		return error;

	/* The layout that follows has every font that arrived. */
	page->laid_out_fonts = page->fonts_generation;
	page->laid_out_fonts_whole = page->fonts_whole_generation;

	/* A font waits for a slot the next layout closes: the page is laid out again for it. */
	if (page->fonts_slot_waiting) {
		page->fonts_slot_waiting = 0;
		page->fonts_generation++;
	}

	/* Succeeded: the fonts that arrived are open. */
	return 0;
}

/*
 * Opens the fonts that arrived in the page's text system, as
 * page_fonts_install does, but without saying that a layout has them: the
 * styles are computed from them before the layout that follows.  Returns 0,
 * or ENOMEM (it is tried again at the next install).
 */
int
page_fonts_open(
	struct page *page)
{
	int error;

	/* The faces declared and the fonts that arrived opened. */
	error = fonts_open_arrived(page, 1);
	if (error != 0)
		return error;

	/* Succeeded: the fonts are open. */
	return 0;
}

/*
 * Closes the web font slots of faces let go before that no layout kept names
 * any more, then lets go of the fonts that left the page's choice beyond what
 * it keeps of them.  Called before a layout of the page is built.
 */
void
page_fonts_collect(
	struct page *page)
{
	uint64_t need;
	uint64_t safe;

	/* One more pass; a face waiting for a slot is tried again in it. */
	page->fonts_passes++;
	if (!page->text_open)
		return;

	/* The slots retired before, when the layouts left were all made since. */
	need = text_retired_serial(&page->text);
	if (need != 0U) {
		safe = fonts_oldest_layout(page, need);
		text_close_retired(&page->text, safe);
	}

	/* The faces that left, over what is kept of them. */
	fonts_release_left(page, 0);
}

/*
 * The oldest select serial a layout the page keeps was prepared under (0:
 * unknown, so nothing is closed): its own, the one before, a skipped
 * content's, and the frames'.  Frame layouts older than need that nothing
 * holds are let go.
 */
static uint64_t
fonts_oldest_layout(
	struct page *page,
	uint64_t need)
{
	uint64_t oldest;
	uint64_t frames;

	/* A view transition's pictures may be drawn again from before. */
	if (page->transition_on)
		return 0U;

	/* The frames' layouts, then the page's own. */
	oldest = page_child_tree_fonts_oldest(page, need);
	frames = page_frames_fonts_oldest(page);
	if (frames < oldest)
		oldest = frames;
	if (page->laid_out && page->layout.font_prepared < oldest)
		oldest = page->layout.font_prepared;
	if (page->previous_laid_out && page->previous_layout.font_prepared < oldest)
		oldest = page->previous_layout.font_prepared;
	if (page->unskipped_on && page->unskipped_tree.font_prepared < oldest)
		oldest = page->unskipped_tree.font_prepared;

	/* Succeeded: the oldest of them. */
	return oldest;
}

/*
 * Lets go of the faces that left the page's choice: all of them, or those
 * beyond the count and bytes kept, the ones that left longest ago first.  A
 * sheet's face is declared anew (and fetched again) when a rule names it
 * again; a script's face taken away leaves the table.  Without memory for the
 * list nothing goes this time.
 */
static void
fonts_release_left(
	struct page *page,
	int all)
{
	struct fonts_left *list;
	struct page_font *font;
	struct page_font **slots;
	size_t count;
	size_t index;
	size_t bytes;
	size_t kept;
	int has_left;
	int released;
	int removed;

	/* A script's face declared again gets an entry of its own, so the table is the only list of them. */
	if (!page->text_open || page->fonts.count == 0U)
		return;
	list = malloc(page->fonts.count * sizeof(*list));
	if (list == NULL)
		return;

	/* The faces that left, numbered in the order they were seen to. */
	count = 0U;
	for (index = 0U; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		has_left = fonts_has_left(page, font);
		if (!has_left) {
			font->left = 0U;
			continue;
		}
		if (font->left == 0U) {
			page->fonts_left_serial++;
			font->left = page->fonts_left_serial;
		}
		list[count].font = font;
		list[count].left = font->left;
		list[count].size = fonts_held_bytes(page, font);
		count++;
	}

	/* The ones that left last are kept, within the count and the bytes. */
	qsort(list, count, sizeof(*list), fonts_left_order);
	bytes = 0U;
	released = 0;
	removed = 0;
	for (index = 0U; index < count; index++) {
		bytes += list[index].size;
		if (!all && index < PAGE_FONTS_KEEP_COUNT && bytes <= PAGE_FONTS_KEEP_BYTES)
			continue;
		font = list[index].font;

		/* A change of it not yet laid out names it: it goes a pass later. */
		if (font->script_id != 0U && fonts_queued(page, font))
			continue;

		/* The text system gives its file up; a sheet's face starts over, a script's goes. */
		if (font->entry >= 0)
			text_retire_face(&page->text, font->entry);
		if (font->script_id == 0U) {
			fonts_reset_entry(font);
			font->left = 0U;
			font->slot_wait = 0U;
		} else {
			font->gone = 1;
			removed = 1;
		}
		released = 1;
	}
	free(list);

	/* The script faces let go leave the table, the others keeping their order. */
	if (removed) {
		slots = (struct page_font **)page->fonts.items;
		kept = 0U;
		for (index = 0U; index < page->fonts.count; index++) {
			font = slots[index];
			if (font->gone) {
				fonts_free(font);
				continue;
			}
			slots[kept] = font;
			kept++;
		}
		page->fonts.count = kept;
	}

	/* No box of an earlier layout is taken (it may name a slot let go), and the composites are made again. */
	if (released) {
		page->fonts_whole_generation++;
		page->fonts_generation++;
		page->fonts_reorder = 1;
	}
}

/*
 * Whether a face has left the page's choice and holds nothing on its way: a
 * sheet's face no rule declares any more, or a script's face taken away, or
 * one only loaded under a family no text names.
 */
static int
fonts_has_left(
	const struct page *page,
	const struct page_font *font)
{
	const struct page_font *other;
	size_t index;
	int unlisted;

	/* Nothing of it is on its way or waits for it. */
	if (font->request != NULL || font->waiting_on != NULL || font->job != NULL || font->leader != NULL || font->held)
		return 0;

	/* A sheet's face out of the lists whose file the text holds. */
	if (font->script_id == 0U) {
		unlisted = fonts_unlisted(font);
		if (!unlisted || font->state != FONTS_ADDED || font->entry < 0)
			return 0;
	} else if (!font->dropped && !(font->quiet && font->state == FONTS_ADDED)) {
		return 0;
	}

	/* No face waits for its fetch. */
	for (index = 0U; index < page->fonts.count; index++) {
		other = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (other->leader == font)
			return 0;
	}

	/* Succeeded: it has left. */
	return 1;
}

/* Whether a change of a face waits for the next layout to mark it. */
static int
fonts_queued(
	const struct page *page,
	const struct page_font *font)
{
	const struct fonts_change *change;
	size_t index;

	for (index = 0U; index < page->fonts_changed.count; index++) {
		change = (const struct fonts_change *)wb_vector_at(&page->fonts_changed, index);
		if (change->font == font)
			return 1;
	}

	/* None does. */
	return 0;
}

/* The bytes a face that left holds: its file, and a script's face's sources (a data: URL holds the whole file). */
static size_t
fonts_held_bytes(
	const struct page *page,
	const struct page_font *font)
{
	size_t size;
	int index;

	/* The file it keeps, else the one its open face holds. */
	if (font->bytes != NULL)
		size = font->bytes->data.length;
	else
		size = text_face_file_size(&page->text, font->entry);
	if (font->script_id == 0U)
		return size;
	size += font->given.length;
	for (index = 0; index < font->source_count; index++)
		size += strlen(font->sources[index]);

	/* Succeeded: what it holds. */
	return size;
}

/* Orders the faces that left, the one that left last first. */
static int
fonts_left_order(
	const void *first,
	const void *second)
{
	const struct fonts_left *one;
	const struct fonts_left *other;

	one = first;
	other = second;
	if (one->left > other->left)
		return -1;
	if (one->left < other->left)
		return 1;

	/* Reports the same order. */
	return 0;
}

/*
 * Declares the faces the text system does not know yet (when told to) and
 * opens the fonts that arrived, without saying that the layout has them
 * (page_fonts_install does, for the layout it comes before).  0, or ENOMEM.
 */
static int
fonts_open_arrived(
	struct page *page,
	int declare)
{
	struct page_font *font;
	struct text_axes settings;
	size_t index;
	int should_declare;
	int unlisted;
	int declared;
	int framed;
	int error;
	int result;
	int crowded;

	/* Nothing is declared before the text system is open. */
	if (!page->text_open)
		return 0;

	/* Each font. */
	declared = 0;
	framed = 0;
	result = 0;
	crowded = 0;
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);

		/* A face the text system does not know is declared (unlisted idle sheet faces stay undeclared). */
		should_declare = 0;
		if (declare && font->entry < 0 && font->state != FONTS_FAILED && font->source_count != 0) {
			if (font->script_id != 0U || font->place != 0U || font->state != FONTS_DECLARED)
				should_declare = 1;
		}
		if (should_declare) {
			error = text_declare_face(&page->text, font->scope, font->family, font->weight_min, font->weight_max, font->stretch_min, font->stretch_max, font->italic, font->ranges, font->range_count, &font->entry);
			if (error != 0) {
				fonts_drop_job(font);
				font->entry = -1;
				font->state = FONTS_FAILED;
				font->failed_in_text = 1;
				page->fonts_whole_generation++;
				fonts_settle_followers(font);
			} else {
				declared = 1;

				/* An unlisted face declared to finish an in-flight load must be unlinked from its composite. */
				unlisted = fonts_unlisted(font);
				if (unlisted)
					page->fonts_reorder = 1;
				if (font->scope != page->document->font_scope)
					framed = 1;
				if (font->weight_auto)
					text_auto_weight(&page->text, font->entry);
				(void)text_adjust_face(&page->text, font->entry, &font->adjust);
				layout_variation_settings(font->variation_settings, &settings);
				(void)text_face_settings(&page->text, font->entry, &settings);
				if (font->script_id != 0)
					text_script_face(&page->text, font->entry);
				font->hidden = fonts_period(font, page->now) == FONTS_BLOCK;
				(void)text_hide_face(&page->text, font->entry, font->hidden);
			}
		}

		/* Resets a reused text entry back to unloaded before opening, failing, or reordering it. */
		if (declare && font->reset_in_text && font->entry >= 0) {
			text_reset_face(&page->text, font->entry);
			font->reset_in_text = 0;
			declared = 1;
			if (font->scope != page->document->font_scope)
				framed = 1;
			font->hidden = fonts_period(font, page->now) == FONTS_BLOCK;
			(void)text_hide_face(&page->text, font->entry, font->hidden);
		}

		/* A font read while a script ran is not opened or failed before the page's next turn. */
		if (font->held)
			continue;

		/* A font that arrived is opened under its family (once its face is declared). */
		if (font->state == FONTS_ARRIVED && font->entry >= 0) {
			error = 0;
			if (font->bytes == NULL)
				error = text_bytes_make(&font->data, &font->bytes);
			if (error != 0) {
				/* Not the file's fault: its data stays, and the font stays arrived for the next install. */
				result = error;
				break;
			}
			error = text_load_face_bytes(&page->text, font->entry, font->bytes);
			if (error == 0) {
				font->state = FONTS_ADDED;
				font->slot_wait = 0U;
			} else if (error == ENOSPC && (font->slot_wait == 0U || page->fonts_passes < font->slot_wait)) {
				/*
				 * No slot is free: every face that left the choice is let go, and this one stays arrived until
				 * a layout pass has closed their slots; with none then, it fails.
				 */
				if (font->slot_wait == 0U) {
					font->slot_wait = page->fonts_passes + 1U;
					crowded = 1;
				}
				page->fonts_slot_waiting = 1;
				continue;
			} else if (error == ENOSPC) {
				text_fail_face(&page->text, font->entry);
				font->state = FONTS_FAILED;
			} else if (error == ENOMEM) {
				/* Not the file's fault: the font stays arrived for the next install, and the error is reported. */
				result = error;
				break;
			} else {
				fonts_next_source(font);
			}
			wb_buffer_release(&font->data);
			/* A script's face that opened keeps its file for the other script faces of its sources. */
			if (font->script_id == 0 || font->state != FONTS_ADDED) {
				text_bytes_release(font->bytes);
				font->bytes = NULL;
			}
		}

		/* A face that failed or was given up (here or on the page's thread) is no font of its family. */
		if ((font->state == FONTS_FAILED || font->given_up) && font->entry >= 0) {
			text_fail_face(&page->text, font->entry);
			if (!font->failed_in_text) {
				font->failed_in_text = 1;
				page->fonts_whole_generation++;
			}
		}
	}

	/* The glyphs drawn before the faces were declared may now come from them. */
	if (declared)
		text_faces_declared(&page->text);

	/* A face found no slot: the ones that left give theirs up. */
	if (crowded)
		fonts_release_left(page, 1);

	/* Rebuilds the text system's composite lists in active cascade and script order. */
	if (declare && page->fonts_reorder && result == 0) {
		error = fonts_reorder(page);
		if (error != 0)
			result = error;
	}

	/* A frame's document laid out since its sheets named the faces asked for none of them: that layout no longer stands. */
	if (framed)
		page->fonts_generation++;

	/* Out of memory: the layout does not go on. */
	if (result != 0)
		return result;

	/* Succeeded: the fonts that arrived are open. */
	return 0;
}

/*
 * Gives the fonts a canvas measures and draws its text with
 * (bind_host.text_system; its context is the page), or NULL when the page has
 * none.  A script may ask before the first layout, which would open them: they
 * are opened here then, with the web fonts the document's sheets declare so
 * far, so that the text asks for its web font and is measured with the
 * fallback meanwhile.
 */
struct text_system *
page_text_system(
	void *context)
{
	struct page *page;
	int error;

	/* The fonts a layout or an earlier text opened. */
	page = context;
	if (page->text_open)
		return &page->text;

	/* Opens them; a page whose view has given it no fonts yet has none. */
	if (page->font_paths == NULL)
		return NULL;
	error = page_open_fonts(page, page->font_paths);
	if (error != 0)
		return NULL;

	/* The web fonts of the sheets as they are now (without them the text takes the fallback, and the next layout declares them). */
	error = page_update_styles(page);
	if (error == 0)
		(void)fonts_open_arrived(page, 1);

	/* Succeeded: the fonts are open. */
	return &page->text;
}

/* Tells whether a face's unicode-range covers one of a text's code points (one without ranges covers all). */
static int
fonts_covers(
	const struct page_font *font,
	const uint32_t *points,
	size_t count)
{
	size_t point;
	size_t range;

	if (font->range_count == 0)
		return 1;
	for (point = 0; point < count; point++) {
		for (range = 0; range < font->range_count; range++) {
			if (points[point] >= font->ranges[range].first && points[point] <= font->ranges[range].last)
				return 1;
		}
	}
	return 0;
}

/* Tells whether a secondary document has no active browsing-context view attached to this page. */
static int
fonts_document_detached(
	const struct page *page,
	const struct dom_document *document)
{
	const struct bind_window *window;

	/* The page's primary document is always owned by this page. */
	if (document == page->document)
		return 0;

	/* A secondary document without a live view cannot query sheet faces. */
	window = document->view;
	if (window == NULL || window->detached)
		return 1;

	/* The secondary document has a live browsing-context view. */
	return 0;
}

/* Brings a document's style sheets and active web font list up to date outside layout or paint. */
static int
fonts_refresh(
	struct page *page,
	struct dom_document *document)
{
	struct css_engine *engine;
	int shown;
	int width;
	int height;
	int error;

	/* Leaves styling untouched while a layout, paint, or verification pass is active. */
	if (page->laying_out || page->painting != 0 || page->gate_verifying)
		return 0;

	/* Updates the main document's sheets in place. */
	if (document == page->document) {
		error = page_update_styles(page);
		if (error != 0)
			return error;
		error = page_fonts_media_update(page);
		if (error != 0)
			return error;

		/* Succeeded: main document sheets and faces are current. */
		return 0;
	}

	/* Updates a shown frame document's sheets and active web font list. */
	shown = page_document_shown(page, document);
	if (shown) {
		engine = NULL;
		error = bind_window_child_styles(document->view, &engine, &width, &height);
		if (error != 0)
			return error;
		if (engine != NULL) {
			error = page_fonts_add_frame(page, document, engine);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the document's sheets are current. */
	return 0;
}

/* Starts fetching an idle face when explicitly requested by document.fonts.load or FontFace.load. */
static void
fonts_ask(
	struct page *page,
	struct page_font *face)
{
	/* A face nothing asked for yet is fetched now (the text system no longer waits to ask). */
	face->asked = 1;
	if (face->state == FONTS_DECLARED) {
		if (page->text_open && face->entry >= 0)
			(void)text_take_wanted(&page->text, face->entry);
		fonts_start(face);
		while (face->state == FONTS_WANTED)
			fonts_start(face);
	}
}

/* Collects the active faces of a document matching font and text code points (deduplicated). */
static int
fonts_match(
	struct page *page,
	struct dom_document *document,
	const struct css_canvas_font *font,
	const uint32_t *points,
	size_t count,
	unsigned int flags,
	struct wb_vector *matched)
{
	struct page_font *face;
	const struct page_font *best;
	const struct page_font *existing;
	size_t member;
	size_t index;
	size_t seen;
	int unlisted;
	int family_match;
	int covered;
	struct text_fit fit;
	struct text_fit best_fit;
	int better;
	int duplicate;
	int error;

	/* Each family's best composite, then its faces whose unicode-range covers the text. */
	for (index = 0U; index < font->family_count; index++) {
		/* A generic family is none of the page's, whatever a face is named. */
		if (((font->family_generics >> index) & 1U) != 0)
			continue;

		/* Picks the best matching style and weight composite for this family. */
		best = NULL;
		for (member = 0U; member < page->fonts.count; member++) {
			face = *(struct page_font **)wb_vector_at(&page->fonts, member);
			unlisted = fonts_unlisted(face);
			if (face->dropped || unlisted || face->scope != document->font_scope)
				continue;
			if ((flags & FONTS_MATCH_NO_QUIET) != 0U && face->quiet)
				continue;

			/* Checks whether this face belongs to the requested family. */
			family_match = fonts_family_units(face->family, font->family[index], font->family_length[index]);
			if (!family_match)
				continue;

			/* Prefers the nearest width, then matching italic style, then the nearest weight. */
			text_fit_of(face->stretch_min, face->stretch_max, face->italic, face->weight_min, face->weight_max, 100.0f, font->italic, font->weight, &fit);
			better = 0;
			if (best == NULL)
				better = 1;
			else
				better = text_fit_better(&fit, &best_fit);
			if (better) {
				best = face;
				best_fit = fit;
			}
		}
		if (best == NULL)
			continue;

		/* Collects every face belonging to the chosen composite whose range covers a code point. */
		for (member = 0U; member < page->fonts.count; member++) {
			face = *(struct page_font **)wb_vector_at(&page->fonts, member);
			unlisted = fonts_unlisted(face);
			if (face->dropped || unlisted || face->scope != best->scope)
				continue;
			if ((flags & FONTS_MATCH_NO_QUIET) != 0U && face->quiet)
				continue;

			/* Requires the same family, style, and weight range as the chosen composite. */
			family_match = page_fonts_family_same(face->family, best->family);
			if (!family_match || face->italic != best->italic)
				continue;
			if (face->weight_min != best->weight_min || face->weight_max != best->weight_max)
				continue;
			if (face->stretch_min != best->stretch_min || face->stretch_max != best->stretch_max)
				continue;

			/* Requires at least one code point of the sample text to fall inside unicode-range. */
			covered = fonts_covers(face, points, count);
			if (!covered)
				continue;

			/* Avoids repeating the same face when a font list names the same family twice. */
			duplicate = 0;
			for (seen = 0U; seen < matched->count; seen++) {
				existing = *(struct page_font *const *)wb_vector_at(matched, seen);
				if (existing == face) {
					duplicate = 1;
					break;
				}
			}
			if (duplicate)
				continue;

			/* Appends the matched face pointer. */
			error = wb_vector_push(matched, &face);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: matching faces are collected. */
	return 0;
}

/*
 * Goes over the faces of a document that a font (document.fonts.load and
 * check) names for a text: for each family, the faces of its best composite
 * (the style asked for first, then the nearest weight) whose unicode-range
 * covers a code point of the text.  With start, those not asked for are
 * fetched (a file at once).  Otherwise tells in coming, unasked and failed
 * what the faces are doing.  0, or ENOMEM.
 */
static int
fonts_scan(
	struct page *page,
	struct dom_document *document,
	const struct css_canvas_font *font,
	const uint32_t *points,
	size_t count,
	int start,
	int *coming,
	int *unasked,
	int *failed)
{
	struct wb_vector matched;
	struct page_font *face;
	size_t index;
	int error;

	/* Selects the matching faces (keeping quiet script faces used by FontFace.load). */
	wb_vector_init(&matched, sizeof(struct page_font *));
	error = fonts_match(page, document, font, points, count, 0U, &matched);
	if (error != 0) {
		wb_vector_release(&matched);
		return error;
	}

	/* Starts fetching or summarizes the status of each matched face. */
	for (index = 0U; index < matched.count; index++) {
		face = *(struct page_font **)wb_vector_at(&matched, index);
		if (start) {
			fonts_ask(page, face);
			continue;
		}
		if (face->held ||
		    face->state == FONTS_WANTED ||
		    face->state == FONTS_FETCHING ||
		    face->state == FONTS_DECODING ||
		    face->state == FONTS_ARRIVED)
			*coming = 1;
		else if (face->state == FONTS_DECLARED)
			*unasked = 1;
		else if (face->state == FONTS_FAILED)
			*failed = 1;
	}

	/* Releases the temporary matched-face vector. */
	wb_vector_release(&matched);

	/* Succeeded: the faces are gone over. */
	return 0;
}

/*
 * Tells where the faces of a document that a font (document.fonts.load and
 * check) names for a text are, as a bind_fonts_state (failed before coming,
 * coming before unasked).  With start, the faces
 * not asked for are fetched first and the fonts that arrived are opened when
 * the text system is, so a canvas draws with them at once; the layout still
 * lays the page out again.  0, or ENOMEM.
 */
int
page_fonts_load(
	void *context,
	struct dom_document *document,
	const struct css_canvas_font *font,
	const uint32_t *points,
	size_t count,
	int start,
	int *state)
{
	struct page *page;
	int detached;
	int coming;
	int unasked;
	int failed;
	int error;

	/* Empty sample text selects no font faces and counts as loaded. */
	*state = BIND_FONTS_IN;
	if (count == 0U)
		return 0;

	/* Detached or viewless secondary documents match no faces. */
	page = page_of_document(context, document);
	detached = fonts_document_detached(page, document);
	if (detached)
		return 0;

	coming = 0;
	unasked = 0;
	failed = 0;

	/* Brings the document's sheets and active faces up to date before scanning. */
	error = fonts_refresh(page, document);
	if (error != 0)
		return error;
	if (document->font_scope == 0)
		return 0;

	/* First the faces nothing asked for are fetched and the fonts that arrived opened. */
	if (start) {
		error = fonts_scan(page, document, font, points, count, 1, &coming, &unasked, &failed);
		if (error != 0)
			return error;
		error = fonts_open_arrived(page, 1);
		if (error != 0)
			return error;
	}

	/* Then where the faces are, after they are opened. */
	error = fonts_scan(page, document, font, points, count, 0, &coming, &unasked, &failed);
	if (error != 0)
		return error;
	/* One face that failed is told first: load() rejects then, without waiting for the others. */
	if (failed)
		*state = BIND_FONTS_FAILED;
	else if (coming)
		*state = BIND_FONTS_COMING;
	else if (unasked)
		*state = BIND_FONTS_UNASKED;

	/* Succeeded: where the faces are. */
	return 0;
}

/*
 * Starts fetching the faces the text system wants (a character in their
 * range was measured or drawn) and the next sources of the faces whose
 * source failed.  The page's thread calls it when it has the page again.
 */
void
page_fonts_fetch_wanted(
	struct page *page)
{
	struct page_font *font;
	size_t index;
	int taken;

	/* Nothing is wanted before the text system is open. */
	if (!page->text_open)
		return;

	/* Each font. */
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);

		/* A declared face the text system wants, or a face whose next source waits. */
		taken = 0;
		if (font->state == FONTS_DECLARED && font->entry >= 0 && !font->reset_in_text)
			taken = text_take_wanted(&page->text, font->entry);
		if (!taken && font->state != FONTS_WANTED)
			continue;
		if (taken)
			font->drawn = 1;

		/* A source that fails here at once is followed by the next. */
		fonts_start(font);
		while (font->state == FONTS_WANTED)
			fonts_start(font);
	}
}

/* A ready promise waits until every font asked for has finished fetching and been laid out. */
int
page_fonts_pending(
	const struct page *page)
{
	const struct page_font *font;
	size_t index;

	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->held || font->state == FONTS_FETCHING || font->state == FONTS_WANTED || font->state == FONTS_DECODING || font->state == FONTS_ARRIVED)
			return 1;
	}
	return 0;
}

/*
 * Marks the page's document.fonts.ready due once every sheet and font is in
 * (it is settled at the page's next turn, which may run a script).  A layout
 * looks, and so does a worker's loop, which lays nothing out.
 */
void
page_fonts_check(
	struct page *page)
{
	/* Settled once. */
	if (page->document->fonts_settled)
		return;
	if (page_sheets_pending(page))
		return;
	if (page_fonts_pending(page))
		return;
	page->fonts_ready_due = 1;
}

/*
 * Lets the next layout have the fonts read while a script ran: what came
 * for them is the page's next turn's, as a fetch that ends later is, so the
 * queries of the script that met them keep the layout they had.  The fonts
 * the loader brought since the last turn are opened with them, so that a
 * canvas measures with them before the next layout.  The page's thread
 * calls it at each turn, before the timers.
 */
void
page_fonts_release_held(
	struct page *page)
{
	struct page_font *font;
	size_t index;
	int arrived;
	int held;
	int worker;

	/* The faces whose files the font threads unpacked are arrived (or go on to their next sources). */
	page_fonts_take(page);

	/* Each font read meanwhile, then one more layout for them all. */
	held = page->fonts_held;
	arrived = held;
	if (held) {
		page->fonts_held = 0;
		for (index = 0; index < page->fonts.count; index++) {
			font = *(struct page_font **)wb_vector_at(&page->fonts, index);
			if (font->held) {
				font->held = 0;
				fonts_note_changed(page, font, 0);
			}
		}
	}

	/* A font the loader brought waits for no layout either (the faces of a frame not laid out again stay undeclared: its fonts.ready waits for that layout). */
	for (index = 0; index < page->fonts.count && !arrived; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (font->state == FONTS_ARRIVED)
			arrived = 1;
	}

	/* Nothing to open. */
	if (!arrived)
		return;

	/*
	 * They are open at once for a canvas (one that cannot be opened for want of memory is tried again at the next layout).
	 * A worker has no layout to open the text system and to declare the faces its script added, so both are done here.
	 */
	worker = page->window != NULL && page->window->worker;
	if (worker)
		(void)page_text_system(page);
	(void)fonts_open_arrived(page, held || worker);
}

/* Whether a web font of one document (its number for its fonts; 0: it declared none) is still on its way. */
int
page_fonts_pending_scope(
	const struct page *page,
	uint32_t scope)
{
	return page_fonts_unlaid_scope(page, scope) || page_fonts_loading_scope(page, scope);
}

/* Whether a web font of one document that a layout asked for is being fetched, unpacked or opened (0: it declared none). */
int
page_fonts_loading_scope(
	const struct page *page,
	uint32_t scope)
{
	int coming;

	/* Every face of the document, the ones no page text names too. */
	coming = fonts_scope_coming(page, scope, 1);

	/* Succeeded: whether one is on its way. */
	return coming;
}

/*
 * Whether a web font of one document (by its number for its fonts) is on its
 * way: fetched, unpacked or waiting to be opened.  A face no page text names
 * counts only with quiet_too.
 */
static int
fonts_scope_coming(
	const struct page *page,
	uint32_t scope,
	int quiet_too)
{
	const struct page_font *font;
	size_t index;

	if (scope == 0)
		return 0;
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->scope != scope || (font->quiet && !quiet_too))
			continue;
		if (font->held || font->state == FONTS_FETCHING || font->state == FONTS_WANTED || font->state == FONTS_DECODING || font->state == FONTS_ARRIVED)
			return 1;
	}
	return 0;
}

/* Whether a web font of the page's own document is declared and no layout has met it yet (none asked whether its text wants it). */
int
page_fonts_unlaid(
	const struct page *page)
{
	return page_fonts_unlaid_scope(page, page->document->font_scope);
}

/* Whether a web font of one document is declared and no layout has met it yet (0: it declared none). */
int
page_fonts_unlaid_scope(
	const struct page *page,
	uint32_t scope)
{
	const struct page_font *font;
	size_t index;
	int unlisted;

	if (scope == 0)
		return 0;
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		unlisted = fonts_unlisted(font);
		if (unlisted)
			continue;
		if (font->scope == scope && font->state == FONTS_DECLARED && font->source_count != 0 && (font->entry < 0 || font->reset_in_text))
			return 1;
	}
	return 0;
}

/*
 * Frees the page's web fonts, cancelling the fetches under way.
 */
void
page_fonts_release(
	struct page *page)
{
	struct page_font *font;
	size_t index;

	/* Each entry. */
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		fonts_free(font);
	}

	/* The table itself. */
	wb_vector_release(&page->fonts_changed);
	page->fonts_marking = 0;
	wb_vector_release(&page->fonts);
}

/* Gives a document its number for its web fonts, when it has none yet. */
static void
fonts_number(
	struct page *page,
	struct dom_document *document)
{
	/* It keeps the number it has. */
	if (document->font_scope != 0)
		return;

	/* The page's next one. */
	page->font_scopes++;
	document->font_scope = page->font_scopes;
}

/* Tells whether a sheet face is currently outside its document's active face list. */
static int
fonts_unlisted(
	const struct page_font *font)
{
	/* Script faces are tracked by dropped rather than place. */
	if (font->script_id != 0U)
		return 0;

	/* A sheet face with place zero is not in the current list. */
	if (font->place == 0U)
		return 1;

	/* The sheet face is active. */
	return 0;
}

/* Tells whether an existing sheet face entry may be matched and reused in a gathering pass. */
static int
fonts_reusable(
	const struct page *page,
	const struct page_font *font)
{
	const struct page_font *other;
	size_t index;

	/* An active face is always matched in place. */
	if (font->place != 0U)
		return 1;

	/* An unlisted face that neither failed nor expired keeps its entry across removal. */
	if (font->state != FONTS_FAILED && !font->given_up)
		return 1;

	/* An unlisted failed or expired face is reused only once settled with no active references. */
	if (font->state != FONTS_FAILED && font->state != FONTS_UNUSED)
		return 0;

	/* Rejects an entry that still owns a network request, preload wait, decode job, or leader. */
	if (font->request != NULL || font->waiting_on != NULL || font->job != NULL || font->leader != NULL)
		return 0;

	/* Rejects an entry that any other face still follows. */
	for (index = 0U; index < page->fonts.count; index++) {
		other = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (other->leader == font)
			return 0;
	}

	/* Succeeded: the settled failed or expired entry can be reset and reused. */
	return 1;
}

/* Resets a settled failed or expired sheet face so it is fetched anew after re-entering the active list. */
static void
fonts_reset_entry(
	struct page_font *font)
{
	/* A failure that is forgotten here stays counted. */
	if (font->state == FONTS_FAILED)
		font->failures++;

	/* Discards any leftover payload and restores initial fetch and display state. */
	wb_buffer_release(&font->data);
	text_bytes_release(font->bytes);
	font->bytes = NULL;
	font->source = 0;
	font->state = FONTS_DECLARED;
	font->held = 0;
	font->just_started = 0;
	font->started = -1.0;
	font->timed = 0;
	font->drawn = 0;
	font->hidden = 0;
	font->given_up = 0;
	font->asked = 0;
	font->failed_in_text = 0;
	font->in_before = 0;
	font->keep_ms = 0U;

	/* Schedules a reset of the text system entry on the next open pass. */
	if (font->entry >= 0)
		font->reset_in_text = 1;
}

/* Records that the current gathering pass met font at table index and advances fonts_expected. */
static void
fonts_meet(
	struct page *page,
	struct page_font *font,
	size_t index)
{
	/* This pass met it. */
	font->gathering = page->fonts_gathering;

	/* Stamps the 1-based rank; repeated rules keep the later rank. */
	page->fonts_met++;
	font->met = page->fonts_met;
	page->fonts_expected = index + 1U;
}

/* Maps a sheet face's internal loading state to enum bind_fonts_state (ADDED and UNUSED are IN). */
static int
fonts_sheet_bind_state(
	const struct page_font *font)
{
	/* Any in-flight, decoding, held, or not-yet-opened face is still loading. */
	if (font->held ||
	    font->state == FONTS_WANTED ||
	    font->state == FONTS_FETCHING ||
	    font->state == FONTS_DECODING ||
	    font->state == FONTS_ARRIVED)
		return BIND_FONTS_COMING;

	/* An idle declared face has not been asked for yet. */
	if (font->state == FONTS_DECLARED)
		return BIND_FONTS_UNASKED;

	/* A face whose sources failed reports error. */
	if (font->state == FONTS_FAILED)
		return BIND_FONTS_FAILED;

	/* Opened or expired-after-arrival sheet faces report loaded. */
	if (font->state == FONTS_ADDED || font->state == FONTS_UNUSED)
		return BIND_FONTS_IN;

	/* Defaults any unexpected state to unasked. */
	return BIND_FONTS_UNASKED;
}

/* Orders visible sheet faces by ascending cascade rank for page_fonts_list and page_fonts_matching. */
static int
fonts_list_item_compare(
	const void *first,
	const void *second)
{
	const struct fonts_list_item *one;
	const struct fonts_list_item *other;

	/* Compares cascade ranks first, breaking ties by identifier. */
	one = first;
	other = second;
	if (one->place < other->place)
		return -1;
	if (one->place > other->place)
		return 1;
	if (one->id < other->id)
		return -1;
	if (one->id > other->id)
		return 1;

	/* Reports equal items. */
	return 0;
}

/* Appends a UTF-8 source URL into out as UTF-16 units with quotes and backslashes escaped for CSS url("..."). */
static int
fonts_append_escaped_source(
	const char *location,
	struct wb_units *out)
{
	const unsigned char *bytes;
	uint16_t escape_unit;
	uint32_t code_point;
	size_t length;
	size_t offset;
	size_t used;
	int error;

	/* Decodes each UTF-8 code point and escapes CSS double-quote string delimiters. */
	bytes = (const unsigned char *)location;
	length = strlen(location);
	escape_unit = '\\';
	offset = 0U;
	while (offset < length) {
		used = wb_utf8_decode(bytes + offset, length - offset, &code_point);
		if (code_point == '"' || code_point == '\\') {
			error = wb_units_append(out, &escape_unit, 1U);
			if (error != 0)
				return error;
		}
		error = wb_units_append_code_point(out, code_point);
		if (error != 0)
			return error;
		offset += used;
	}

	/* Succeeded: the escaped URL was appended. */
	return 0;
}

/* Tells whether candidate matches face without resolving URLs or allocating memory. */
static int
fonts_matches_fast(
	const struct page *page,
	const struct page_font *candidate,
	uint32_t scope,
	const struct css_font_face *face)
{
	size_t index;
	int reusable;
	int readable;
	int same;

	/* Only a sheet face of the same document matches. */
	if (candidate->scope != scope || candidate->script_id != 0U)
		return 0;

	/* Requires cached source atoms matching the rule's source count. */
	if (candidate->written_count <= 0 || (size_t)candidate->written_count != face->source_count)
		return 0;

	/* Checks weight, style, display, range count, and metric overrides. */
	if (candidate->weight_min != face->weight_min || candidate->weight_max != face->weight_max)
		return 0;
	if (candidate->weight_auto != face->weight_auto || candidate->italic != face->italic)
		return 0;
	if (candidate->stretch_min != face->stretch_min || candidate->stretch_max != face->stretch_max ||
	    candidate->variation_settings != face->variation_settings)
		return 0;
	if (candidate->display != face->display || candidate->range_count != face->range_count)
		return 0;
	if (candidate->adjust.ascent != face->ascent_override ||
	    candidate->adjust.descent != face->descent_override ||
	    candidate->adjust.line_gap != face->line_gap_override ||
	    candidate->adjust.size != face->size_adjust)
		return 0;

	/* Checks family name match. */
	same = page_fonts_family_same(candidate->family, face->family);
	if (!same)
		return 0;

	/* Verifies every source is still readable and points to the exact same source atom. */
	for (index = 0U; index < face->source_count; index++) {
		readable = fonts_source_readable(face, index);
		if (!readable)
			return 0;
		if (candidate->written[index] != face->sources[index])
			return 0;
		if (((candidate->written_local >> index) & 1U) != (unsigned)(face->formats[index] == CSS_FONT_FORMAT_LOCAL))
			return 0;
	}

	/* Verifies every unicode-range entry matches. */
	for (index = 0U; index < face->range_count; index++) {
		if (candidate->ranges[index].first != face->ranges[index].first)
			return 0;
		if (candidate->ranges[index].last != face->ranges[index].last)
			return 0;
	}

	/* Verifies non-src descriptors match so descriptor edits produce a fresh face. */
	if (candidate->descriptors_length != face->descriptors_length)
		return 0;
	if (face->descriptors_length != 0U) {
		same = memcmp(candidate->descriptors, face->descriptors, face->descriptors_length * sizeof(*face->descriptors));
		if (same != 0)
			return 0;
	}

	/* The same face is met only when its entry may be used again (last, as it may look at every face). */
	reusable = fonts_reusable(page, candidate);
	if (!reusable)
		return 0;

	/* Succeeded: candidate is the exact same face. */
	return 1;
}

/* Orders two kept-face rank pairs by ascending new_place for relative-order comparison. */
static int
fonts_pair_order(
	const void *first,
	const void *second)
{
	const struct fonts_pair *one;
	const struct fonts_pair *other;

	/* Compares the two new cascade ranks. */
	one = first;
	other = second;
	if (one->new_place < other->new_place)
		return -1;
	if (one->new_place > other->new_place)
		return 1;

	/* Reports equal ranks. */
	return 0;
}

/* Orders active sheet faces by ascending cascade rank, breaking ties deterministically. */
static int
fonts_order_entry_compare(
	const void *first,
	const void *second)
{
	const struct fonts_order_entry *one;
	const struct fonts_order_entry *other;

	/* Orders by cascade rank first, then document scope and text entry index. */
	one = first;
	other = second;
	if (one->place < other->place)
		return -1;
	if (one->place > other->place)
		return 1;
	if (one->scope < other->scope)
		return -1;
	if (one->scope > other->scope)
		return 1;
	if (one->entry < other->entry)
		return -1;
	if (one->entry > other->entry)
		return 1;

	/* Reports identical entries. */
	return 0;
}

/* Pushes the ordered list of active sheet faces followed by live script faces to the text system. */
static int
fonts_reorder(
	struct page *page)
{
	struct fonts_order_entry *ordered;
	const struct page_font *font;
	int *entries;
	size_t sheet_count;
	size_t script_count;
	size_t total;
	size_t index;
	size_t pos;
	int error;

	/* Counts declared active sheet faces and live script faces. */
	sheet_count = 0U;
	script_count = 0U;
	for (index = 0U; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->entry < 0)
			continue;

		if (font->script_id == 0U) {
			if (font->place != 0U)
				sheet_count++;
		} else if (!font->dropped) {
			script_count++;
		}
	}

	/* Empties every composite list when no declared face remains active. */
	total = sheet_count + script_count;
	if (total == 0U) {
		error = text_order_faces(&page->text, NULL, 0U);
		if (error != 0)
			return error;

		page->fonts_reorder = 0;

		/* Succeeded: all composite lists are now empty. */
		return 0;
	}

	/* Allocates the flat entry list passed to text_order_faces. */
	entries = malloc(total * sizeof(*entries));
	if (entries == NULL)
		return ENOMEM;

	/* Sorts active sheet faces by cascade rank and appends their text entries first. */
	pos = 0U;
	if (sheet_count != 0U) {
		/* Allocates the sortable array of active sheet faces. */
		ordered = malloc(sheet_count * sizeof(*ordered));
		if (ordered == NULL) {
			free(entries);
			return ENOMEM;
		}

		/* Gathers every declared active sheet face with its rank and scope. */
		for (index = 0U; index < page->fonts.count; index++) {
			font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
			if (font->entry < 0 || font->script_id != 0U || font->place == 0U)
				continue;

			ordered[pos].place = font->place;
			ordered[pos].scope = font->scope;
			ordered[pos].entry = font->entry;
			pos++;
		}

		/* Sorts active sheet faces in ascending cascade order. */
		qsort(ordered, pos, sizeof(*ordered), fonts_order_entry_compare);

		/* Copies the sorted sheet entries into the output array. */
		for (index = 0U; index < pos; index++)
			entries[index] = ordered[index].entry;

		/* Releases the temporary sorting buffer. */
		free(ordered);
	}

	/* Appends live script faces in table order so they win over sheet faces of the same family. */
	for (index = 0U; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->entry < 0 || font->script_id == 0U || font->dropped)
			continue;

		entries[pos] = font->entry;
		pos++;
	}

	/* Applies the new order to the text system and frees the entry list. */
	error = text_order_faces(&page->text, entries, pos);
	free(entries);
	if (error != 0)
		return error;

	/* Marks the text system synchronized with the active face list. */
	page->fonts_reorder = 0;

	/* Succeeded: the text system reflects the active face list and order. */
	return 0;
}

/*
 * Declares one @font-face rule's face of a document (script_id 0 for a
 * sheet's, the number of a script's face otherwise): nothing when it has
 * no source this pass reads or the page has a sheet's face of it already;
 * otherwise an entry that waits until a character needs it, which *added
 * (when not NULL) is then.
 */
static int
fonts_add_face(
	struct page *page,
	struct dom_document *document,
	const struct css_font_face *face,
	uint32_t script_id,
	struct page_font **added)
{
	struct wb_buffer resolved;
	struct page_font *candidate;
	struct page_font *font;
	struct page_font *other;
	struct wb_buffer location;
	struct wb_units name;
	struct net_send send;
	const char *chosen;
	const char *written_text;
	size_t index;
	int matched;
	int blank;
	int blanks;
	int file_url;
	int written_ok;
	int resolve_error;
	int differs;
	int reusable;
	int same;
	int readable;
	int locals;
	int found;
	int own;
	int widths;
	int error;

	/* Fast path for unchanged or returning sheet faces: checks the expected table slot without allocating or resolving URLs. */
	if (script_id == 0U && page->fonts_expected < page->fonts.count) {
		candidate = *(struct page_font **)wb_vector_at(&page->fonts, page->fonts_expected);
		matched = fonts_matches_fast(page, candidate, document->font_scope, face);
		if (matched) {
			fonts_meet(page, candidate, page->fonts_expected);
			return 0;
		}
	}

	/* The new entry, for the face's family, weights, style and unicode-range. */
	own = document == page->document;
	font = calloc(1, sizeof(*font));
	if (font == NULL)
		return ENOMEM;
	font->scope = document->font_scope;
	font->family = face->family;
	font->weight_min = face->weight_min;
	font->weight_max = face->weight_max;
	font->weight_auto = face->weight_auto;
	font->stretch_min = face->stretch_min;
	font->stretch_max = face->stretch_max;
	font->variation_settings = face->variation_settings;
	font->italic = face->italic;
	font->adjust.ascent = face->ascent_override;
	font->adjust.descent = face->descent_override;
	font->adjust.line_gap = face->line_gap_override;
	font->adjust.size = face->size_adjust;
	font->adjust.weight = 0.0f;
	font->page = page;
	font->state = FONTS_DECLARED;
	font->entry = -1;
	font->display = face->display;
	font->started = -1.0;
	font->script_id = script_id;
	wb_buffer_init(&font->data);
	wb_buffer_init(&font->given);

	/* Its ranges are its own. */
	if (face->range_count != 0) {
		font->ranges = malloc(face->range_count * sizeof(*font->ranges));
		if (font->ranges == NULL) {
			fonts_free(font);
			return ENOMEM;
		}
		for (index = 0; index < face->range_count; index++) {
			font->ranges[index].first = face->ranges[index].first;
			font->ranges[index].last = face->ranges[index].last;
		}
		font->range_count = face->range_count;
	}

	/* Copies non-src descriptors for sheet faces so document.fonts can materialize FontFace objects later. */
	if (script_id == 0U && face->descriptors != NULL && face->descriptors_length != 0U) {
		font->descriptors = malloc(face->descriptors_length * sizeof(*font->descriptors));
		if (font->descriptors == NULL) {
			fonts_free(font);
			return ENOMEM;
		}
		memcpy(font->descriptors, face->descriptors, face->descriptors_length * sizeof(*font->descriptors));
		font->descriptors_length = face->descriptors_length;
	}

	/*
	 * The locations of its sources this pass reads, in the rule's order (resolved with the sheet's URLs already).  A local()
	 * source is the name of one of the system's fonts: one no font has is dropped here, so it takes none of the fetches.
	 */
	written_ok = 1;
	blanks = 0;
	locals = 0;
	for (index = 0; index < face->source_count; index++) {
		readable = fonts_source_readable(face, index);
		if (!readable) {
			written_ok = 0;
			continue;
		}
		wb_buffer_init(&location);
		error = vm_string_to_utf8(face->sources[index], &location);
		if (error != 0) {
			wb_buffer_release(&location);
			fonts_free(font);
			return error;
		}
		written_text = wb_buffer_string(&location);

		if (face->formats[index] == CSS_FONT_FORMAT_LOCAL) {
			locals = 1;
			font->written[index] = face->sources[index];
			font->written_local |= 1U << index;
			wb_units_init(&name);
			error = vm_string_append_units(face->sources[index], &name);
			if (error != 0) {
				wb_units_release(&name);
				wb_buffer_release(&location);
				fonts_free(font);
				return error;
			}
			found = text_local_font(name.data, name.length, &font->local[font->source_count]);
			wb_units_release(&name);
			if (found == 0) {
				font->sources[font->source_count] = strdup(written_text);
				if (font->sources[font->source_count] == NULL) {
					wb_buffer_release(&location);
					fonts_free(font);
					return ENOMEM;
				}
				font->source_count++;
			}
			wb_buffer_release(&location);
			continue;
		}

		/* A source that names nothing is not the document's own bytes. */
		blank = page_url_blank(written_text);
		if (blank) {
			blanks = 1;
			written_ok = 0;
			wb_buffer_release(&location);
			continue;
		}

		/* A source of the page's own document is made absolute against the document's base URL (a frame's was by its own sheets). */
		wb_buffer_init(&resolved);
		chosen = written_text;
		if (own) {
			resolve_error = page_resolve_href(page, written_text, &resolved);
			if (resolve_error == 0) {
				chosen = wb_buffer_string(&resolved);
				differs = strcmp(chosen, written_text);
				file_url = strncmp(written_text, "file:///", 8U);
				if (differs != 0 && file_url != 0)
					written_ok = 0;
			} else {
				written_ok = 0;
			}
		}
		font->sources[font->source_count] = strdup(chosen);
		wb_buffer_release(&resolved);
		wb_buffer_release(&location);
		if (font->sources[font->source_count] == NULL) {
			fonts_free(font);
			return ENOMEM;
		}
		font->written[index] = face->sources[index];
		font->source_count++;
	}

	/* Records the written source atoms only when every rule source kept a base-independent location (or was a local() one). */
	if (written_ok)
		font->written_count = (int)face->source_count;
	else
		font->written_count = 0;

	/*
	 * A face without a source this pass reads is not kept, except a sheet's face that names nothing to fetch (a src of
	 * local() sources no font has, or an empty url()): it is a face that fails when it is loaded.
	 */
	if (font->source_count == 0 && (script_id != 0U || (!locals && !blanks))) {
		fonts_free(font);
		return 0;
	}

	/* A sheet's face the page has already is reused unless it is still busy after expiring. */
	for (index = 0; index < page->fonts.count && script_id == 0U; index++) {
		other = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (other->script_id != 0U)
			continue;
		same = fonts_same(other, font);
		if (!same)
			continue;
		reusable = fonts_reusable(page, other);
		if (reusable) {
			fonts_meet(page, other, index);
			fonts_free(font);
			return 0;
		}
	}

	/*
	 * When only non-src descriptors changed (such as font-stretch edits) and an unmet
	 * entry matches the rule, replace its descriptor text in place so the fetched font
	 * is reused without an extra entry or network fetch.  An entry of the same widths
	 * and axis settings is taken first, then one the edit gave others.
	 */
	for (widths = 1; widths >= 0 && script_id == 0U; widths--) {
		for (index = 0U; index < page->fonts.count; index++) {
			other = *(struct page_font **)wb_vector_at(&page->fonts, index);
			if (other->script_id != 0U || other->gathering == page->fonts_gathering)
				continue;
			same = fonts_same_visual(other, font, widths);
			if (!same)
				continue;
			reusable = fonts_reusable(page, other);
			if (!reusable)
				continue;
			fonts_restyle(page, other, font);
			free(other->descriptors);
			other->descriptors = font->descriptors;
			other->descriptors_length = font->descriptors_length;
			font->descriptors = NULL;
			font->descriptors_length = 0U;
			other->descriptors_changed = 1;
			fonts_meet(page, other, index);
			fonts_free(font);
			return 0;
		}
	}

	/* A frame document's face is asked for as that document asks now (it may be gone when a character needs the face). */
	if (!own) {
		font->framed = 1;
		error = 0;
		wb_buffer_init(&location);
		memset(&send, 0, sizeof(send));
		if (page_document_shown(page, document))
			error = page_referrer_send(page, document->view, &location, &send);
		if (error == 0 && send.referrer != NULL) {
			font->referrer = strdup(send.referrer);
			if (font->referrer == NULL)
				error = ENOMEM;
		}
		if (error == 0 && page_document_shown(page, document)) {
			font->initiator = strdup(bind_window_origin(document->view)->text);
			if (font->initiator == NULL)
				error = ENOMEM;
		}
		font->referrer_policy = send.referrer_policy;
		wb_buffer_release(&location);
		if (error != 0) {
			fonts_free(font);
			return error;
		}
	}

	/* The entry goes into the table. */
	error = wb_vector_push(&page->fonts, &font);
	if (error != 0) {
		fonts_free(font);
		return error;
	}

	/* Records the new sheet face in the current gathering pass. */
	if (script_id == 0U)
		fonts_meet(page, font, page->fonts.count - 1U);

	/* The caller that keeps track of the entry gets it. */
	if (added != NULL)
		*added = font;

	/* Succeeded: the face is declared. */
	return 0;
}

/* Tells whether two faces name the same sources in the same order. */
static int
fonts_sources_same(
	const struct page_font *left,
	const struct page_font *right)
{
	int index;
	int differs;

	/* Lists of different lengths differ. */
	if (left->source_count != right->source_count)
		return 0;

	/* Each source in turn (a local() name is not the url() of the same text). */
	for (index = 0; index < left->source_count; index++) {
		if ((left->local[index] == NULL) != (right->local[index] == NULL))
			return 0;
		differs = strcmp(left->sources[index], right->sources[index]);
		if (differs != 0)
			return 0;
	}

	/* The same sources. */
	return 1;
}

/*
 * Tells whether two script faces may share a file: they name the same
 * sources, and belong to one document or to documents of one origin (a
 * FontFace a script of one is added to the other, and keeps its file).
 */
static int
fonts_share_allowed(
	const struct page_font *left,
	const struct page_font *right)
{
	const char *one;
	const char *other;
	int differs;
	int same;

	/* Only script faces of the same sources. */
	if (left->script_id == 0 || right->script_id == 0)
		return 0;

	/* Those made from bytes share within the declarations of one FontFace for one document. */
	if (left->file != right->file || (left->file != 0U && left->scope != right->scope))
		return 0;
	same = fonts_sources_same(left, right);
	if (!same)
		return 0;

	/* One document's faces share. */
	if (left->scope == right->scope)
		return 1;

	/* A frame whose document was gone when it declared a face has no origin to share by. */
	if ((left->framed && left->initiator == NULL) || (right->framed && right->initiator == NULL))
		return 0;

	/* The origins of the documents that fetch them: a frame's own, the page's otherwise. */
	one = left->page->origin.text;
	if (left->framed && left->initiator != NULL)
		one = left->initiator;
	other = right->page->origin.text;
	if (right->framed && right->initiator != NULL)
		other = right->initiator;

	/* An opaque origin is no other's. */
	differs = strcmp(one, "null");
	if (differs == 0)
		return 0;
	differs = strcmp(one, other);
	if (differs != 0)
		return 0;

	/* Documents of one origin. */
	return 1;
}

/* Gives a face the file another face of its sources has, if it has one: it has arrived, and waits for the next layout. */
static void
fonts_share(
	struct page_font *from,
	struct page_font *to)
{
	int error;

	/* A file not yet held (an arrived one before the text system is open) is held first. */
	if (from->bytes == NULL && from->state == FONTS_ARRIVED) {
		error = text_bytes_make(&from->data, &from->bytes);
		if (error != 0)
			return;
	}
	/* Nothing to give while it has none. */
	if (from->bytes == NULL)
		return;

	/* The same file, held by both, and the source it came from. */
	portable_atomic_fetch_add(&from->bytes->refs, 1U, PORTABLE_RELAXED);
	to->bytes = from->bytes;
	to->source = from->source;
	to->state = FONTS_ARRIVED;

	/* A face made from bytes need not keep those it was given. */
	wb_buffer_release(&to->given);
}

/* Gives a script's face's file to the other script faces of its sources that were declared while it was on its way. */
static void
fonts_share_later(
	struct page_font *from)
{
	struct page *page;
	struct page_font *other;
	size_t index;
	int same;

	/* Only a script's face shares its file so. */
	if (from->script_id == 0)
		return;

	/* Each script face of the same sources that has not asked for its file. */
	page = from->page;
	for (index = 0; index < page->fonts.count; index++) {
		other = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (other == from || other->state != FONTS_DECLARED)
			continue;
		same = fonts_share_allowed(other, from);
		if (same)
			fonts_share(from, other);
	}
}

/*
 * Tells whether one of a face's sources is one this pass reads: a local()
 * one, a declared WOFF, WOFF2 or TrueType (or OpenType) one, or one without
 * a format,
 * whatever its name ends in (its bytes say what it is once it came, and one
 * that is not read is followed by the face's next source).
 */
static int
fonts_source_readable(
	const struct css_font_face *face,
	size_t index)
{
	int format;

	/* A format this pass reads, or none declared; a local() source's name. */
	format = face->formats[index];
	if (format == CSS_FONT_FORMAT_UNKNOWN || format == CSS_FONT_FORMAT_LOCAL)
		return 1;
	if (format == CSS_FONT_FORMAT_WOFF || format == CSS_FONT_FORMAT_WOFF2 || format == CSS_FONT_FORMAT_TRUETYPE)
		return 1;

	/* A source this pass does not read. */
	return 0;
}

/*
 * Gives an entry the widths and the axis settings of the rule read again (font),
 * which its declared face takes without its file being fetched again.
 */
static void
fonts_restyle(
	struct page *page,
	struct page_font *other,
	const struct page_font *font)
{
	struct text_axes settings;

	/* The same ones change nothing. */
	if (other->stretch_min == font->stretch_min && other->stretch_max == font->stretch_max &&
	    other->variation_settings == font->variation_settings)
		return;
	other->stretch_min = font->stretch_min;
	other->stretch_max = font->stretch_max;
	other->variation_settings = font->variation_settings;

	/* A face not declared yet takes them when it is. */
	if (!page->text_open || other->entry < 0)
		return;
	layout_variation_settings(other->variation_settings, &settings);
	(void)text_restyle_face(&page->text, other->entry, other->stretch_min, other->stretch_max, &settings);
}

/*
 * Tells whether two faces match in every rendering property and source list
 * (ignoring raw non-src descriptors); widths 0 leaves out the widths and the
 * axis settings.
 */
static int
fonts_same_visual(
	const struct page_font *left,
	const struct page_font *right,
	int widths)
{
	size_t index;
	int differs;
	int same;

	if (left->scope != right->scope || !page_fonts_family_same(left->family, right->family) || left->italic != right->italic)
		return 0;
	if (left->weight_min != right->weight_min || left->weight_max != right->weight_max)
		return 0;
	if (left->weight_auto != right->weight_auto || left->display != right->display)
		return 0;
	if (widths && (left->stretch_min != right->stretch_min || left->stretch_max != right->stretch_max ||
	    left->variation_settings != right->variation_settings))
		return 0;
	if (left->range_count != right->range_count)
		return 0;
	for (index = 0; index < left->range_count; index++) {
		if (left->ranges[index].first != right->ranges[index].first)
			return 0;
		if (left->ranges[index].last != right->ranges[index].last)
			return 0;
	}

	/* Rules that override the measures differently are faces of their own. */
	differs = memcmp(&left->adjust, &right->adjust, sizeof(left->adjust));
	if (differs != 0)
		return 0;

	/* Compares every readable source in order. */
	same = fonts_sources_same(left, right);
	if (!same)
		return 0;

	/* Succeeded: both faces match in every rendering property and source. */
	return 1;
}

/* Tells whether two fonts are the same face: the family, weights, style, display, unicode-range, overrides, descriptors and sources are the same. */
static int
fonts_same(
	const struct page_font *left,
	const struct page_font *right)
{
	int differs;
	int same;

	/* Compares every rendering property and source list first. */
	same = fonts_same_visual(left, right, 1);
	if (!same)
		return 0;

	/* Rules whose non-src descriptors differ produce distinct FontFace objects. */
	if (left->descriptors_length != right->descriptors_length)
		return 0;
	if (left->descriptors_length != 0U) {
		differs = memcmp(left->descriptors, right->descriptors, left->descriptors_length * sizeof(*left->descriptors));
		if (differs != 0)
			return 0;
	}

	/* Succeeded: both faces match in every descriptor and source. */
	return 1;
}

/*
 * Finds the face of the page whose fetch of a location a face can wait for
 * instead of fetching it too: one of the same document (and frame), not
 * given up and not waiting itself, whose current source is the location and
 * that has it on its way (a fetch, a preload or the font threads).  NULL for
 * none.  A face others wait for is never given one.
 */
static struct page_font *
fonts_find_leader(
	struct page_font *font,
	const char *location)
{
	struct page *page;
	struct page_font *other;
	size_t index;

	page = font->page;
	for (index = 0; index < page->fonts.count; index++) {
		other = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (other->leader == font)
			return NULL;
	}
	for (index = 0; index < page->fonts.count; index++) {
		other = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (other == font || other->leader != NULL || other->given_up)
			continue;
		if (other->scope != font->scope || other->framed != font->framed)
			continue;
		if (other->request == NULL && other->waiting_on == NULL && other->state != FONTS_DECODING)
			continue;
		if (other->source >= other->source_count)
			continue;
		if (strcmp(other->sources[other->source], location) == 0)
			return other;
	}
	return NULL;
}

/*
 * Ends the wait of the faces that waited for a face's fetch, once it
 * settled: its file is theirs too (shared, held) when it arrived, they go on
 * to their next sources when its source failed, and they fetch their own
 * when it was given up (or its bytes could not be held).
 */
static void
fonts_settle_followers(
	struct page_font *leader)
{
	struct page *page;
	struct page_font *other;
	size_t index;
	int shared;

	/* The file the followers share: held once, by the leader. */
	page = leader->page;
	shared = leader->state == FONTS_ARRIVED;
	if (shared && leader->bytes == NULL && text_bytes_make(&leader->data, &leader->bytes) != 0)
		shared = 0;
	for (index = 0; index < page->fonts.count; index++) {
		other = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (other->leader != leader)
			continue;
		other->leader = NULL;
		if (leader->state == FONTS_ARRIVED && shared) {
			if (other->given_up) {
				other->state = FONTS_UNUSED;
				continue;
			}
			portable_atomic_fetch_add(&leader->bytes->refs, 1U, PORTABLE_RELAXED);
			other->bytes = leader->bytes;
			other->state = FONTS_ARRIVED;
			fonts_queue_changed(page, other, 0);
		} else if (leader->state == FONTS_WANTED || leader->state == FONTS_FAILED) {
			fonts_next_source(other);
			fonts_queue_changed(page, other, 0);
		} else if (other->given_up) {
			other->state = FONTS_UNUSED;
		} else {
			other->state = FONTS_WANTED;
		}
	}
}

/* Returns the live window whose CSP governs a font's fetches, or NULL. */
static struct bind_window *
fonts_window(
	const struct page *page,
	const struct page_font *font)
{
	struct bind_window *window;

	if (page == NULL || page->window == NULL || page->window->detached)
		return NULL;
	if (!font->framed)
		return page->window;
	for (window = page->windows; window != NULL; window = window->list_next) {
		if (!window->detached && window->document != NULL && window->document->font_scope == font->scope)
			return window;
	}
	return NULL;
}

/* Tells whether the font's document's Content-Security-Policy refuses location (or a redirect to reached). */
static int
fonts_policy_refused(
	struct page *page,
	const struct page_font *font,
	const char *location,
	const char *reached)
{
	struct bind_window *window;
	struct bind_csp_request request;
	int allowed;
	int error;

	window = fonts_window(page, font);
	if (window == NULL || window->csp_count == 0)
		return 0;
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_FONT;
	request.url = location;
	if (reached != NULL) {
		request.asked = location;
		request.url = reached;
		request.redirected = 1;
	}
	allowed = 0;
	error = bind_csp_check(window, &request, &allowed, NULL);
	return error != 0 || !allowed;
}

/* Writes the requesting document's serialized origin for a font fetch. */
static int
fonts_origin(
	const struct page *page,
	const struct page_font *font,
	struct wb_buffer *origin)
{
	if (font->framed && font->initiator != NULL)
		return wb_buffer_append_string(origin, font->initiator);
	return page_origin_text(page, origin);
}

/* Tells whether a font response is same-origin (untainted by cross-origin redirects) or carries a permitting CORS header. */
static int
fonts_cors_allowed(
	const struct page *page,
	const struct page_font *font,
	const char *location,
	const char *final_url,
	int origin_changes,
	int origin_tainted,
	const char *headers,
	size_t headers_length)
{
	struct wb_buffer origin;
	const char *reached;
	int allowed;

	wb_buffer_init(&origin);
	if (fonts_origin(page, font, &origin) != 0) {
		wb_buffer_release(&origin);
		return 0;
	}
	reached = final_url != NULL && final_url[0] != '\0' ? final_url : location;
	allowed = origin_changes == 0 &&
	    page_origin_owns(wb_buffer_string(&origin), location) &&
	    page_origin_owns(wb_buffer_string(&origin), reached);
	if (!allowed)
		allowed = page_cors_allows_origin(origin_tainted ? "null" : wb_buffer_string(&origin), headers, headers_length, 0);
	wb_buffer_release(&origin);
	return allowed;
}

/*
 * Starts fetching a font's current source: an http or https one with a
 * loader without blocking (the callback follows), any other now.  A source
 * that cannot be fetched or read here goes on to the next (the font is then
 * wanted again, or failed).  A fetch finished now makes the page lay itself
 * out again.
 */
static void
fonts_start(
	struct page_font *font)
{
	struct net_send send;
	struct page_prefetched *taken;
	struct page_font *leader;
	struct page *page;
	struct bind_window *window;
	struct wb_buffer bytes;
	struct wb_buffer csp_rules;
	struct wb_buffer origin;
	struct wb_buffer cors_header;
	const char *location;
	int64_t begun;
	int refused;
	int remote;
	int local;
	int error;

	/* The source being tried (the periods of its font-display count from the first). */
	page = font->page;
	font->state = FONTS_FETCHING;
	font->in_before = 0;
	font->keep_ms = 0U;
	location = font->sources[font->source];
	if (font->started < 0.0)
		font->started = page->now;

	/* A set of faces a script asked for hears of it at the page's next turn (a page with none takes no mark). */
	if (page->fonts_watched && !font->quiet) {
		font->just_started = 1;
		page->fonts_start_due = 1;
	}

	/*
	 * A face with no source to fetch, and one whose source Content-Security-Policy font-src refuses, fails at once, before
	 * caches, preloads, or the network are consulted.  A local() source is one of the system's own fonts, which no policy
	 * refuses: its file comes at once, with no cache, preload nor network.
	 */
	refused = location == NULL;
	local = !refused && font->local[font->source] != NULL;
	if (!refused && !local && font->file == 0U)
		refused = fonts_policy_refused(page, font, location, NULL);
	if (refused) {
		fonts_next_source(font);
		fonts_settle_followers(font);
		if (vm_script_depth(page->heap) != 0) {
			font->held = 1;
			page->fonts_held = 1;
			return;
		}
		fonts_note_changed(page, font, 0);
		return;
	}

	/* An http or https font the process keeps fresh comes at once; any other with a loader is fetched without blocking. */
	remote = font->file == 0U && !local && net_loader_takes(location);
	if (page->loader != NULL && remote)
		font->bytes = fonts_kept_find(font, location);
	if (local) {
		error = text_local_bytes(font->local[font->source], &font->bytes);
		if (error != 0)
			font->bytes = NULL;
	}
	/* A face of the same document whose fetch of the same source is on its way is waited for (fonts_settle_followers). */
	if (font->bytes == NULL && page->loader != NULL && remote) {
		leader = fonts_find_leader(font, location);
		if (leader != NULL) {
			font->leader = leader;
			return;
		}
	}
	taken = NULL;
	if (font->bytes == NULL && page->loader != NULL && remote && !font->framed) {
		wb_buffer_init(&origin);
		if (fonts_origin(page, font, &origin) == 0)
			taken = page_preload_take(page, location, NET_FETCH_FONT, PAGE_CORS_ANONYMOUS, wb_buffer_string(&origin), 1);
		wb_buffer_release(&origin);
	}
	if (font->bytes != NULL) {
		font->state = FONTS_ARRIVED;
	} else if (local) {
		/* The system's font could not be read: the next source. */
		fonts_next_source(font);
	} else if (taken != NULL && taken->pending) {
		/* The page's preload of it, still on its way, is waited for (page_fonts_preload_end). */
		font->waiting_on = taken;
		taken->font_waiter = font;
		return;
	} else if (taken != NULL) {
		/* The page's preload of it came: enforce redirect CSP and CORS before reading. */
		if ((taken->final_url != NULL && strcmp(taken->final_url, location) != 0 &&
		    fonts_policy_refused(page, font, location, taken->final_url)) ||
		    !fonts_cors_allowed(page, font, location, taken->final_url, taken->origin_changes, taken->origin_tainted,
		    (const char *)taken->headers.data, taken->headers.length))
			fonts_next_source(font);
		else
			fonts_read(font, (const unsigned char *)taken->bytes.data, taken->bytes.length);
		wb_buffer_release(&taken->bytes);
	} else if (page->loader != NULL && remote) {
		memset(&send, 0, sizeof(send));
		wb_buffer_init(&bytes);
		wb_buffer_init(&csp_rules);
		wb_buffer_init(&origin);
		wb_buffer_init(&cors_header);
		error = page_referrer_send(page, NULL, &bytes, &send);
		if (font->framed) {
			send.referrer = font->referrer;
			send.referrer_policy = font->referrer_policy;
			page_cookie_send(page, font->initiator, &send);
		}
		if (error == 0)
			error = fonts_origin(page, font, &origin);
		if (error == 0)
			error = page_script_cors_fill(wb_buffer_string(&origin), PAGE_CORS_ANONYMOUS, location, &cors_header, &send);
		window = fonts_window(page, font);
		if (error == 0 && window != NULL && window->csp_count != 0) {
			error = bind_csp_hop_rules(window, BIND_CSP_FONT, &csp_rules);
			if (error == 0 && csp_rules.length != 0) {
				send.hop_check = bind_csp_hop_refused;
				send.hop_rules = wb_buffer_string(&csp_rules);
			}
		}
		if (error == 0)
			error = net_loader_client_send(page_client(page), location, NET_FETCH_FONT, &send, fonts_arrived, font, &font->request);
		wb_buffer_release(&cors_header);
		wb_buffer_release(&origin);
		wb_buffer_release(&csp_rules);
		wb_buffer_release(&bytes);
		if (error != 0) {
			fonts_next_source(font);
			fonts_note_changed(page, font, 0);
		}
		return;
	} else if (remote) {
		struct net_response response;

		/* Synchronous HTTP/HTTPS font fetch still enforces CSP hop rules and CORS anonymous mode. */
		memset(&send, 0, sizeof(send));
		wb_buffer_init(&csp_rules);
		wb_buffer_init(&origin);
		wb_buffer_init(&cors_header);
		net_response_init(&response);
		begun = wb_stats_now_us();
		error = fonts_origin(page, font, &origin);
		if (error == 0)
			error = page_script_cors_fill(wb_buffer_string(&origin), PAGE_CORS_ANONYMOUS, location, &cors_header, &send);
		window = fonts_window(page, font);
		if (error == 0 && window != NULL && window->csp_count != 0) {
			error = bind_csp_hop_rules(window, BIND_CSP_FONT, &csp_rules);
			if (error == 0 && csp_rules.length != 0) {
				send.hop_check = bind_csp_hop_refused;
				send.hop_rules = wb_buffer_string(&csp_rules);
			}
		}
		if (error == 0) {
			send.keep_kind = 1;
			net_http_set_kind(NET_FETCH_FONT);
			error = net_http_fetch_send(page_cookies(page), location, &send, &response);
			net_http_set_kind(NET_FETCH_DOCUMENT);
		}
		if (error == EPERM && response.url.length != 0)
			(void)fonts_policy_refused(page, font, location, wb_buffer_string(&response.url));
		if (error == 0 && response.url.length != 0 && strcmp(wb_buffer_string(&response.url), location) != 0) {
			if (fonts_policy_refused(page, font, location, wb_buffer_string(&response.url)))
				error = EACCES;
		}
		if (error == 0 && (response.status < 200 || response.status > 299))
			error = EINVAL;
		if (error == 0 && !fonts_cors_allowed(page, font, location, wb_buffer_string(&response.url),
		    response.origin_changes, response.origin_tainted, (const char *)response.headers.data, response.headers.length))
			error = EACCES;
		if (error == 0 && font->scope == page->document->font_scope)
			page_resource_timing_sync(page, "css", location, wb_buffer_string(&response.url), response.origin_changes,
			    response.status, (const char *)response.headers.data, response.headers.length,
			    wb_buffer_string(&response.content_type), response.content_type.length, response.body.length, begun, 0);
		if (error == 0)
			fonts_read(font, response.body.data, response.body.length);
		else
			fonts_next_source(font);
		net_response_release(&response);
		wb_buffer_release(&cors_header);
		wb_buffer_release(&origin);
		wb_buffer_release(&csp_rules);
	} else if (font->file != 0U) {
		/* A face made from bytes: its file as given, whose bytes are turned into the font's own (or the font threads'). */
		fonts_read(font, (const unsigned char *)font->given.data, font->given.length);
		wb_buffer_release(&font->given);
	} else {
		/* Local or data: location is read directly. */
		wb_buffer_init(&bytes);
		window = fonts_window(page, font);
		net_http_set_kind(NET_FETCH_FONT);
		error = EACCES;
		if (window != NULL || !font->framed)
			error = page_fetch(page_cookies(page), page_window_fetch_base(page, window), location, &bytes, NULL);
		net_http_set_kind(NET_FETCH_DOCUMENT);
		if (error == 0) {
			fonts_read(font, (const unsigned char *)bytes.data, bytes.length);
		} else {
			fonts_next_source(font);
		}

		/* The file's bytes were turned into the font's own (or the font threads'). */
		wb_buffer_release(&bytes);
	}

	/* A file the font threads unpack lays the page out again at the turn it comes in. */
	if (font->state == FONTS_DECODING)
		return;

	/* Read while a script runs: the script's queries keep their layout, and the next turn lays the page out again (as a fetch that ends then would). */
	if (vm_script_depth(page->heap) != 0) {
		font->held = 1;
		page->fonts_held = 1;
		return;
	}

	/* The page was laid out before this font was read: it is laid out again. */
	fonts_note_changed(page, font, 0);
}

/* An ASCII upper-case letter as its lower case (a family name is matched ignoring ASCII case). */
static uint16_t
fonts_fold(
	uint16_t unit)
{
	if (unit >= 'A' && unit <= 'Z')
		return (uint16_t)(unit + 0x20U);
	return unit;
}

/*
 * Tells whether two families (atoms: the text system's keys of the page's
 * faces) name one family, ignoring ASCII case.
 */
int
page_fonts_family_same(
	const void *left,
	const void *right)
{
	int same;

	/* The comparison the style rules use too. */
	same = css_family_same(left, right);
	return same;
}

/* Tells whether a family (an atom) is the one a font's text names, ignoring ASCII case. */
static int
fonts_family_units(
	const struct vm_string *family,
	const uint16_t *units,
	size_t length)
{
	size_t index;

	if (family->length != length)
		return 0;
	for (index = 0; index < length; index++) {
		if (fonts_fold(vm_string_at(family, index)) != fonts_fold(units[index]))
			return 0;
	}
	return 1;
}

/* Goes on to a font's next source, which waits to be fetched; with none left (or once the font was given up) the font failed. */
static void
fonts_next_source(
	struct page_font *font)
{
	if (font->given_up) {
		font->state = FONTS_FAILED;
		return;
	}
	font->source++;
	if (font->source < font->source_count) {
		font->state = FONTS_WANTED;
	} else {
		font->state = FONTS_FAILED;
	}
}

/* Turns a font's bytes into its sfnt file, which the next layout opens (one given up is in, but not opened); a file this pass does not read goes on to the next source. */
static void
fonts_read(
	struct page_font *font,
	const unsigned char *bytes,
	size_t length)
{
	int error;

	/* A packed file of a page with a loader is unpacked on the font threads. */
	if (font->page->loader != NULL && text_font_packed(bytes, length)) {
		error = fonts_decode_later(font, bytes, length);
		if (error == 0)
			return;
	}

	/* The sfnt file, now. */
	error = text_font_file(bytes, length, &font->data);
	fonts_unpacked(font, error);
}

/*
 * Settles a font whose file was unpacked into its data (with error, what
 * unpacking reported): a file this pass does not read goes on to the next
 * source, one given up is in but not opened, and any other waits for the
 * next layout.
 */
static void
fonts_unpacked(
	struct page_font *font,
	int error)
{
	/* Not read: the next source. */
	if (error != 0) {
		wb_buffer_release(&font->data);
		fonts_next_source(font);
		fonts_settle_followers(font);
		return;
	}

	/* A file its response lets be kept is the process's too (one given up included). */
	if (font->keep_ms != 0U)
		fonts_keep(font);

	/* Given up: its text keeps the fallback. */
	if (font->given_up) {
		wb_buffer_release(&font->data);
		text_bytes_release(font->bytes);
		font->bytes = NULL;
		font->state = FONTS_UNUSED;
		fonts_settle_followers(font);
		return;
	}

	/* It waits for the next layout. */
	font->state = FONTS_ARRIVED;
	fonts_settle_followers(font);
	fonts_share_later(font);
}

/*
 * The loader's callback for a font: its body read when it came (a failure,
 * or a status other than 2xx, goes on to the next source), and the page
 * told to lay itself out again (which starts the next source's fetch).
 */
static void
fonts_arrived(
	void *context,
	struct net_request *request)
{
	const struct net_response *response;
	struct page_font *font;
	uint64_t max_age;
	int error;

	/* The font, which waits no longer. */
	font = context;
	font->request = NULL;

	/* A response with the font's bytes. */
	error = net_request_error(request);
	response = net_request_response(request);
	if (font->scope == font->page->document->font_scope)
		page_resource_timing_request(font->page, "css", font->sources[font->source], 0, request, 0);
	if (error == EPERM && net_request_stopped(request) != NULL)
		(void)fonts_policy_refused(font->page, font, font->sources[font->source], net_request_stopped(request));
	if (error == 0 && response->url.length != 0 && strcmp(wb_buffer_string(&response->url), font->sources[font->source]) != 0) {
		if (fonts_policy_refused(font->page, font, font->sources[font->source], wb_buffer_string(&response->url)))
			error = EACCES;
	}
	if (error == 0 && (response->status < 200 || response->status > 299))
		error = EINVAL;
	if (error == 0 && !fonts_cors_allowed(font->page, font, font->sources[font->source],
	    wb_buffer_string(&response->url), response->origin_changes, response->origin_tainted,
	    (const char *)response->headers.data, response->headers.length))
		error = EACCES;
	font->keep_ms = 0U;
	if (error == 0 && response->max_age > 0 && !response->no_store && !response->no_cache && (response->url.length == 0 || strcmp(wb_buffer_string(&response->url), font->sources[font->source]) == 0)) {
		/* At most 2^31 seconds, as a cache's age is bounded (counted in 64 bits, as long may have 32). */
		max_age = (uint64_t)response->max_age;
		if (max_age > UINT64_C(2147483648))
			max_age = UINT64_C(2147483648);
		font->keep_ms = max_age * 1000U;
	}
	if (error == 0) {
		fonts_read(font, (const unsigned char *)response->body.data, response->body.length);
	} else {
		fonts_next_source(font);
		fonts_settle_followers(font);
	}

	/* The page is laid out again with it (a file the font threads unpack, once it comes in). */
	if (font->state != FONTS_DECODING)
		fonts_note_changed(font->page, font, 0);
}

/*
 * Ends a font's wait for the page's preload of its source: read when it came
 * well (its bytes are given up then), fetched again by the font otherwise.
 * The page is laid out again with it.
 */
void
page_fonts_preload_end(
	struct page_font *font,
	struct page_prefetched *entry)
{
	struct page *page;
	struct page_font *other;
	size_t index;

	/* The font waits no longer. */
	font->waiting_on = NULL;

	/* One that ended badly (or was let go): the font's own fetch, and the faces that waited for it fetch their own. */
	if (entry->error != 0 || entry->status < 200 || entry->status > 299 ||
	    (entry->final_url != NULL && strcmp(entry->final_url, font->sources[font->source]) != 0 &&
	    fonts_policy_refused(font->page, font, font->sources[font->source], entry->final_url)) ||
	    !fonts_cors_allowed(font->page, font, font->sources[font->source], entry->final_url, entry->origin_changes,
	    entry->origin_tainted, (const char *)entry->headers.data, entry->headers.length)) {
		page = font->page;
		for (index = 0; index < page->fonts.count; index++) {
			other = *(struct page_font **)wb_vector_at(&page->fonts, index);
			if (other->leader != font)
				continue;
			other->leader = NULL;
			other->state = other->given_up ? FONTS_UNUSED : FONTS_WANTED;
		}
		fonts_start(font);
		return;
	}

	/* One that came: read, then given up. */
	fonts_read(font, (const unsigned char *)entry->bytes.data, entry->bytes.length);
	wb_buffer_release(&entry->bytes);
	if (font->state != FONTS_DECODING)
		fonts_note_changed(font->page, font, 0);
}

/* Tells whether a face is on its way: its fetch started and it neither came nor failed (nor was given up). */
static int
fonts_loading(
	const struct page_font *font)
{
	if (font->started < 0.0 || font->held || font->given_up)
		return 0;
	return font->state == FONTS_WANTED || font->state == FONTS_FETCHING || font->state == FONTS_DECODING;
}

/* Tells the period of a face's font-display at a time of the page (before its fetch starts, its first). */
static int
fonts_period(
	const struct page_font *font,
	double now)
{
	double elapsed;

	/* How long it has been on its way. */
	elapsed = 0.0;
	if (font->started >= 0.0 && now > font->started)
		elapsed = now - font->started;

	/* The periods of each value. */
	switch (font->display) {
	case CSS_FONT_DISPLAY_BLOCK:
		if (elapsed < FONTS_LONG_MS)
			return FONTS_BLOCK;
		return FONTS_SWAP;
	case CSS_FONT_DISPLAY_SWAP:
		return FONTS_SWAP;
	case CSS_FONT_DISPLAY_FALLBACK:
		if (elapsed < FONTS_SHORT_MS)
			return FONTS_BLOCK;
		if (elapsed < FONTS_LONG_MS)
			return FONTS_SWAP;
		return FONTS_FAILURE;
	case CSS_FONT_DISPLAY_OPTIONAL:
		if (font->drawn && elapsed >= FONTS_SHORT_MS)
			return FONTS_FAILURE;
		return FONTS_SWAP;
	default:
		if (now >= FONTS_AUTO_MS || elapsed >= FONTS_LONG_MS)
			return FONTS_SWAP;
		return FONTS_BLOCK;
	}
}

/*
 * Moves the faces on their way to the periods of their font-display at the
 * page's time: a face whose text stops (or starts) hiding paints the page
 * again when the display list drew differently for it, and one in its
 * failure period is given up (its fetch goes on).
 * The page's thread calls it at each turn, before the timers.
 */
void
page_fonts_periods(
	struct page *page)
{
	struct page_font *font;
	size_t index;
	int period;
	int hidden;

	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);

		/* A face nothing fetches yet hides as its period says when it starts (text drawn as nothing while it was wanted is painted again). */
		if (font->state == FONTS_DECLARED && font->entry >= 0 && !font->reset_in_text && page->text_open) {
			font->hidden = fonts_period(font, page->now) == FONTS_BLOCK;
			if (text_hide_face(&page->text, font->entry, font->hidden)) {
				page->fonts_hidden_generation++;
				if (!font->hidden)
					page_images_fonts_shown(page);
			}
			continue;
		}
		/* A fetch started since the last turn counts from this one (the clock did not move while the layout that started it ran). */
		if (font->started >= 0.0 && !font->timed) {
			font->started = page->now;
			font->timed = 1;
		}
		if (!fonts_loading(font))
			continue;
		period = fonts_period(font, page->now);

		/* Given up: its text falls to the next family at the next layout, and what comes later is not used (a file that came is not given up while it is unpacked). */
		if (period == FONTS_FAILURE && font->state != FONTS_DECODING) {
			font->given_up = 1;
			fonts_note_changed(page, font, 1);
			continue;
		}

		/* Its text hides, or shows in the fallback. */
		hidden = period == FONTS_BLOCK;
		if (hidden != font->hidden) {
			font->hidden = hidden;

			/* Hiding changes only what is painted, not the layout: the list is made again when its text drew differently. */
			if (page->text_open && font->entry >= 0 && text_hide_face(&page->text, font->entry, hidden)) {
				page->fonts_hidden_generation++;

				/* An svg's picture holds its text's drawing, which a new list alone does not draw again. */
				if (!hidden)
					page_images_fonts_shown(page);
			}
		}
	}
}

/* Tells when the next face on its way changes the period of its font-display (0: none does). */
int
page_fonts_next_period(
	const struct page *page,
	double *due)
{
	const struct page_font *font;
	double limits[3];
	size_t index;
	size_t limit;
	size_t count;
	int found;

	found = 0;
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);

		if (!fonts_loading(font) || font->display == CSS_FONT_DISPLAY_SWAP)
			continue;

		/* The limits of the periods its font-display has after its start (auto also counts the page's age). */
		count = 0;
		switch (font->display) {
		case CSS_FONT_DISPLAY_BLOCK:
			limits[count++] = font->started + FONTS_LONG_MS;
			break;
		case CSS_FONT_DISPLAY_FALLBACK:
			limits[count++] = font->started + FONTS_SHORT_MS;
			limits[count++] = font->started + FONTS_LONG_MS;
			break;
		case CSS_FONT_DISPLAY_OPTIONAL:
			if (font->drawn)
				limits[count++] = font->started + FONTS_SHORT_MS;
			break;
		default:
			limits[count++] = FONTS_AUTO_MS;
			limits[count++] = font->started + FONTS_LONG_MS;
			break;
		}
		for (limit = 0; limit < count; limit++) {
			if (limits[limit] <= page->now)
				continue;
			if (found && limits[limit] >= *due)
				continue;
			*due = limits[limit];
			found = 1;
		}
	}
	return found;
}

/* Frees one entry: its fetch, bytes, ranges and locations. */
static void
fonts_free(
	struct page_font *font)
{
	int index;

	/* The fetch under way is cancelled (its callback is not called), a preload it waits for forgets it, and a file being unpacked is left to its thread. */
	net_request_cancel(font->request);
	if (font->waiting_on != NULL) {
		font->waiting_on->font_waiter = NULL;
		font->waiting_on->used = 0;
	}
	fonts_drop_job(font);
	wb_buffer_release(&font->data);
	wb_buffer_release(&font->given);
	text_bytes_release(font->bytes);
	for (index = 0; index < font->source_count; index++)
		free(font->sources[index]);
	free(font->descriptors);
	free(font->ranges);
	free(font->referrer);
	free(font->initiator);
	free(font);
}

/*
 * Tells whether a face of the page waits for its file from the network: its
 * own request, the page's preload of it or another face's fetch of it.  The
 * headless modes hold the page's clock to the real time meanwhile, so that a
 * timer due after the file would come does not run before it.
 */
int
page_fonts_fetching(
	const struct page *page)
{
	const struct page_font *font;
	size_t index;

	/* Any face whose fetch started and has not ended. */
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->state == FONTS_FETCHING)
			return 1;
	}

	/* None is on its way. */
	return 0;
}

/*
 * Tells whether a face of the page is decoding and its file is still on
 * the font threads (one that came back waits only for the page's next
 * turn or layout to be taken in).
 */
int
page_fonts_decoding(
	const struct page *page)
{
	const struct page_font *font;
	size_t index;
	int running;

	/* Without a decoding face nothing is on the threads, and the lock is not taken. */
	running = 0;
	for (index = 0; index < page->fonts.count && !running; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->state == FONTS_DECODING)
			running = 1;
	}
	if (!running)
		return 0;

	/* A decoding face has a job, so the lock was made. */
	running = 0;
	(void)wb_static_mutex_lock(&fonts_jobs_lock);

	for (index = 0; index < page->fonts.count && !running; index++) {
		font = *(struct page_font *const *)wb_vector_at(&page->fonts, index);
		if (font->state == FONTS_DECODING && font->job != NULL && font->job->stage != FONTS_JOB_DONE)
			running = 1;
	}

	wb_static_mutex_unlock(&fonts_jobs_lock);
	return running;
}

/*
 * Hands a font's file to the font threads, the font decoding until its sfnt
 * comes in: a copy of the bytes is queued, and a thread is started when
 * none waits and fewer than FONTS_WORKERS run.  Returns 0, ENOMEM, or what
 * starting the first thread reported (the caller then unpacks it at once).
 */
static int
fonts_decode_later(
	struct page_font *font,
	const unsigned char *bytes,
	size_t length)
{
	struct fonts_job *job;
	struct wb_thread thread;
	int error;

	/* The job, with its own copy of the file. */
	job = calloc(1, sizeof(*job));
	if (job == NULL)
		return ENOMEM;
	job->bytes = malloc(length);
	if (job->bytes == NULL) {
		free(job);
		return ENOMEM;
	}
	memcpy(job->bytes, bytes, length);
	job->length = length;
	wb_buffer_init(&job->sfnt);
	job->stage = FONTS_JOB_QUEUED;
	job->page = font->page;

	/* The queue's lock, and its wake made the first time. */
	error = wb_static_mutex_lock(&fonts_jobs_lock);
	if (error != 0) {
		fonts_job_free(job);
		return error;
	}
	if (fonts_jobs_wake.handle == NULL)
		error = wb_cond_init(&fonts_jobs_wake);

	/*
	 * A thread for it when none waits (a failure matters only while none runs).  This holds for one thread only:
	 * a thread woken and not yet running still counts as waiting, so with more threads allowed too few would start
	 * (images.c compares the waiting threads with the queued jobs instead).
	 */
	if (error == 0 && fonts_idle == 0U && fonts_workers < FONTS_WORKERS) {
		error = wb_thread_start("browser-font", 0, fonts_worker, NULL, &thread);
		if (error == 0)
			fonts_workers++;
		else if (fonts_workers != 0U)
			error = 0;
	}

	/* Queued last, and a waiting thread woken. */
	if (error == 0) {
		if (fonts_jobs_last != NULL)
			fonts_jobs_last->next = job;
		else
			fonts_jobs_first = job;
		fonts_jobs_last = job;
		wb_cond_signal(&fonts_jobs_wake);
	}

	wb_static_mutex_unlock(&fonts_jobs_lock);

	/* No thread to unpack it. */
	if (error != 0) {
		fonts_job_free(job);
		return error;
	}

	/* Succeeded: the font decodes. */
	font->job = job;
	font->state = FONTS_DECODING;
	return 0;
}

/*
 * A font thread: takes the queue's jobs in order and unpacks each file;
 * a job whose face was freed meanwhile is freed, any other is done and its
 * page's thread woken.  Runs for the rest of the process.
 */
static void
fonts_worker(
	void *argument)
{
	struct fonts_job *job;
	int error;

	UNUSED_PARAMETER(argument);

	/* The thread started under the queue's lock, which it took once. */
	if (wb_static_mutex_lock(&fonts_jobs_lock) != 0)
		return;
	for (;;) {
		/* The next job, waiting when there is none. */
		while (fonts_jobs_first == NULL) {
			fonts_idle++;
			wb_cond_wait(&fonts_jobs_wake, &fonts_jobs_lock.mutex);
			fonts_idle--;
		}
		job = fonts_jobs_first;
		fonts_jobs_first = job->next;
		if (fonts_jobs_first == NULL)
			fonts_jobs_last = NULL;
		job->next = NULL;
		job->stage = FONTS_JOB_RUNNING;

		wb_static_mutex_unlock(&fonts_jobs_lock);

		/* The file, unpacked outside the lock; its bytes are not needed after. */
		error = text_font_file(job->bytes, job->length, &job->sfnt);
		free(job->bytes);
		job->bytes = NULL;

		(void)wb_static_mutex_lock(&fonts_jobs_lock);

		/* Dropped: freed here (outside the lock). */
		if (job->dropped) {
			wb_static_mutex_unlock(&fonts_jobs_lock);
			fonts_job_free(job);
			(void)wb_static_mutex_lock(&fonts_jobs_lock);
			continue;
		}

		/* Done: the page's thread is woken (under the lock, so that its face and its page cannot go meanwhile). */
		job->error = error;
		job->stage = FONTS_JOB_DONE;
		page_wake(job->page);
	}
}

/* Frees a job: its bytes and its sfnt. */
static void
fonts_job_free(
	struct fonts_job *job)
{
	free(job->bytes);
	wb_buffer_release(&job->sfnt);
	free(job);
}

/*
 * Lets go of a font's file on the font threads: a queued or done job is
 * freed, one being unpacked is left to its thread.
 */
static void
fonts_drop_job(
	struct page_font *font)
{
	struct fonts_job *job;
	struct fonts_job *other;
	struct fonts_job *previous;
	int owned;

	/* Nothing on the threads. */
	job = font->job;
	if (job == NULL)
		return;
	font->job = NULL;

	/* Out of the queue, or left to the thread that has it. */
	owned = 1;
	(void)wb_static_mutex_lock(&fonts_jobs_lock);

	if (job->stage == FONTS_JOB_QUEUED) {
		previous = NULL;
		for (other = fonts_jobs_first; other != NULL; other = other->next) {
			if (other == job)
				break;
			previous = other;
		}
		if (previous != NULL)
			previous->next = job->next;
		else
			fonts_jobs_first = job->next;
		if (fonts_jobs_last == job)
			fonts_jobs_last = previous;
	} else if (job->stage == FONTS_JOB_RUNNING) {
		job->dropped = 1;
		owned = 0;
	}

	wb_static_mutex_unlock(&fonts_jobs_lock);

	/* Freed here unless its thread frees it. */
	if (owned)
		fonts_job_free(job);
}

/*
 * Takes in the faces whose files the font threads unpacked: each sfnt
 * becomes its face's, which waits for the next layout, and a file that
 * could not be unpacked goes on to the face's next source.  The page's
 * thread calls it at each turn.
 */
void
page_fonts_take(
	struct page *page)
{
	struct page_font *font;
	struct fonts_job *job;
	size_t index;
	int done;

	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (font->state != FONTS_DECODING)
			continue;

		/* Whether its file came back. */
		job = font->job;
		(void)wb_static_mutex_lock(&fonts_jobs_lock);
		done = job->stage == FONTS_JOB_DONE;
		wb_static_mutex_unlock(&fonts_jobs_lock);
		if (!done)
			continue;

		/* The sfnt is the face's, settled as a file unpacked at once is. */
		font->job = NULL;
		wb_buffer_release(&font->data);
		font->data = job->sfnt;
		wb_buffer_init(&job->sfnt);
		fonts_unpacked(font, job->error);
		fonts_job_free(job);

		/* The page is laid out again with it. */
		fonts_note_changed(page, font, 0);
	}
}

/*
 * The text system's word that a declared face is first wanted (owner is
 * the page): a face the process keeps fresh opens at once, so the layout
 * that asks for it measures with it, as a fetch the memory cache answers
 * does in Chromium.  Not while the page is painted (its layout measured
 * without it): that face is fetched, and comes at once (fonts_start).
 */
void
page_fonts_wanted(
	void *owner,
	int entry)
{
	struct page_font *font;
	struct text_bytes *bytes;
	struct page *page;
	size_t index;
	int error;

	page = owner;
	if (page->painting != 0 || page->gate_verifying || page->loader == NULL)
		return;
	for (index = 0; index < page->fonts.count; index++) {
		font = *(struct page_font **)wb_vector_at(&page->fonts, index);
		if (font->entry == entry)
			break;
	}
	if (index == page->fonts.count || font->state != FONTS_DECLARED || font->local[font->source] != NULL ||
	    !net_loader_takes(font->sources[font->source]))
		return;
	if (fonts_window(page, font) != NULL && fonts_window(page, font)->csp_count != 0)
		return;

	/* Open from the kept file, as if fetched and laid out. */
	bytes = fonts_kept_find(font, font->sources[font->source]);
	if (bytes == NULL)
		return;
	error = text_open_wanted(&page->text, entry, bytes);
	text_bytes_release(bytes);
	if (error != 0)
		return;
	font->drawn = 1;
	font->state = FONTS_ADDED;
}

/* Tells whether a host is an IP address (a bracketed IPv6 or a dotted IPv4), which has no registrable domain. */
static int
fonts_kept_host_is_address(
	const char *host)
{
	size_t index;

	if (host[0] == '[')
		return 1;
	for (index = 0; host[index] != '\0'; index++) {
		if ((host[index] < '0' || host[index] > '9') && host[index] != '.')
			return 0;
	}
	return index != 0;
}

/* Appends the site of an origin (its scheme and registrable domain, or its host when it has none) to a key; ENOENT for an origin that is no web one. */
static int
fonts_kept_site(
	const char *origin,
	size_t length,
	struct wb_buffer *key)
{
	struct net_url url;
	const char *domain;
	int error;

	if (net_url_parse(origin, length, NULL, &url) != 0)
		return ENOENT;
	if (url.scheme == NULL || url.host == NULL || url.host[0] == '\0') {
		net_url_release(&url);
		return ENOENT;
	}
	domain = fonts_kept_host_is_address(url.host) ? NULL : net_psl_registrable_domain(url.host);
	if (domain == NULL)
		domain = url.host;
	error = wb_buffer_append(key, url.scheme, strlen(url.scheme));
	if (error == 0)
		error = wb_buffer_append(key, "://", 3);
	if (error == 0)
		error = wb_buffer_append(key, domain, strlen(domain));
	net_url_release(&url);
	return error;
}

/* The key a face's file is kept under: the instance's serial, the top-level site, the origin that fetches it and its URL; ENOENT for a page of no web origin. */
static int
fonts_kept_key(
	const struct page_font *font,
	const char *location,
	struct wb_buffer *key)
{
	struct page *page;
	struct browser_instance *instance;
	const char *top;
	const char *end;
	const char *last;
	const char *initiator;
	char serial[24];
	size_t top_length;
	int error;

	page = font->page;
	instance = page_instance(page);
	if (instance == NULL)
		return ENOENT;
	top = page->origin.text;
	top_length = strlen(top);
	if (page->embedder_origins.length != 0) {
		end = (const char *)page->embedder_origins.data + page->embedder_origins.length;
		if (end[-1] == '\n')
			end--;
		last = end;
		while (last > (const char *)page->embedder_origins.data && last[-1] != '\n')
			last--;
		top = last;
		top_length = (size_t)(end - last);
	}
	initiator = font->framed && font->initiator != NULL ? font->initiator : page->origin.text;
	if (top_length == 0 || (top_length == 4 && memcmp(top, "null", 4) == 0) || strcmp(initiator, "null") == 0)
		return ENOENT;

	/* The instance first: what is kept for one is no other's. */
	(void)snprintf(serial, sizeof(serial), "%llu\n", (unsigned long long)instance->serial);
	error = wb_buffer_append(key, serial, strlen(serial));
	if (error == 0)
		error = fonts_kept_site(top, top_length, key);
	if (error == 0)
		error = wb_buffer_append(key, "\n", 1);
	if (error == 0)
		error = wb_buffer_append(key, initiator, strlen(initiator));
	if (error == 0)
		error = wb_buffer_append(key, "\n", 1);
	if (error == 0)
		error = wb_buffer_append(key, location, strlen(location));
	if (error == 0)
		error = wb_buffer_append(key, "", 1);
	return error;
}

/* The file the process keeps fresh for a face's location, held (NULL: none). */
static struct text_bytes *
fonts_kept_find(
	const struct page_font *font,
	const char *location)
{
	struct fonts_kept **link;
	struct fonts_kept *kept;
	struct text_bytes *bytes;
	struct wb_buffer key;
	uint64_t now;

	wb_buffer_init(&key);
	if (fonts_kept_key(font, location, &key) != 0) {
		wb_buffer_release(&key);
		return NULL;
	}
	bytes = NULL;
	now = wb_os_monotonic_ns();
	(void)wb_static_mutex_lock(&fonts_kept_lock);
	for (link = &fonts_kept_first; *link != NULL; link = &(*link)->next) {
		if (strcmp((*link)->key, (const char *)key.data) != 0)
			continue;
		kept = *link;
		*link = kept->next;
		if (now >= kept->until) {
			/* Stale: it goes. */
			fonts_kept_bytes -= kept->bytes->data.length;
			text_bytes_release(kept->bytes);
			free(kept->key);
			free(kept);
			break;
		}
		kept->next = fonts_kept_first;
		fonts_kept_first = kept;
		portable_atomic_fetch_add(&kept->bytes->refs, 1U, PORTABLE_RELAXED);
		bytes = kept->bytes;
		break;
	}
	wb_static_mutex_unlock(&fonts_kept_lock);
	wb_buffer_release(&key);
	return bytes;
}

/* Keeps a face's sfnt file (data, which becomes its held bytes) for the process, in place of an older one of its key; the least recently used go past FONTS_KEPT_BYTES. */
static void
fonts_keep(
	struct page_font *font)
{
	struct fonts_kept **link;
	struct fonts_kept *kept;
	struct fonts_kept *old;
	struct wb_buffer key;

	/* The bytes, held by the face from now on. */
	if (font->bytes == NULL && text_bytes_make(&font->data, &font->bytes) != 0)
		return;
	if (font->bytes->data.length > FONTS_KEPT_BYTES)
		return;
	wb_buffer_init(&key);
	kept = calloc(1, sizeof(*kept));
	if (kept == NULL || fonts_kept_key(font, font->sources[font->source], &key) != 0) {
		free(kept);
		wb_buffer_release(&key);
		return;
	}
	kept->key = strdup((const char *)key.data);
	wb_buffer_release(&key);
	if (kept->key == NULL) {
		free(kept);
		return;
	}
	kept->until = wb_os_monotonic_ns() + font->keep_ms * 1000000U;
	portable_atomic_fetch_add(&font->bytes->refs, 1U, PORTABLE_RELAXED);
	kept->bytes = font->bytes;

	(void)wb_static_mutex_lock(&fonts_kept_lock);
	link = &fonts_kept_first;
	while (*link != NULL) {
		old = *link;
		if (strcmp(old->key, kept->key) != 0) {
			link = &old->next;
			continue;
		}
		*link = old->next;
		fonts_kept_bytes -= old->bytes->data.length;
		text_bytes_release(old->bytes);
		free(old->key);
		free(old);
	}
	kept->next = fonts_kept_first;
	fonts_kept_first = kept;
	fonts_kept_bytes += kept->bytes->data.length;
	while (fonts_kept_bytes > FONTS_KEPT_BYTES) {
		for (link = &fonts_kept_first; (*link)->next != NULL; link = &(*link)->next)
			;
		old = *link;
		*link = NULL;
		fonts_kept_bytes -= old->bytes->data.length;
		text_bytes_release(old->bytes);
		free(old->key);
		free(old);
	}
	wb_static_mutex_unlock(&fonts_kept_lock);
}

/* Computes a case-folded 32-bit FNV-1a hash of a font family atom. */
static uint32_t
fonts_family_hash(
	const struct vm_string *family)
{
	uint32_t hash;
	size_t index;
	uint16_t unit;

	/* Folds ASCII upper-case units so equivalent family names hash identically. */
	hash = 2166136261U;
	for (index = 0U; index < family->length; index++) {
		unit = fonts_fold(vm_string_at(family, index));
		hash ^= (uint32_t)(unit & 0xffU);
		hash *= 16777619U;
		if (unit > 0xffU) {
			hash ^= (uint32_t)(unit >> 8U);
			hash *= 16777619U;
		}
	}

	/* Succeeded: reports the folded hash value. */
	return hash;
}

/* Builds an open-addressed table of queued families in scope for O(1) deduplication during gather_end. */
static int
fonts_family_table_init(
	const struct page *page,
	uint32_t scope,
	size_t toggled,
	size_t **slots_out,
	size_t *mask_out)
{
	const struct fonts_change *existing;
	const struct fonts_change *queued;
	size_t *slots;
	size_t tail_start;
	size_t tail_count;
	size_t max_size;
	size_t need;
	size_t capacity;
	size_t mask;
	size_t index;
	size_t slot;
	int same;

	/* Bounds the capacity calculation against size_t overflow. */
	tail_start = page->fonts_marking;
	if (tail_start > page->fonts_changed.count)
		tail_start = page->fonts_changed.count;
	tail_count = page->fonts_changed.count - tail_start;
	max_size = (size_t)-1;
	if (toggled > max_size / 2U - tail_count)
		return ENOMEM;

	/* Picks a power-of-two capacity keeping load factor at or below one half. */
	need = (tail_count + toggled) * 2U;
	capacity = 32U;
	while (capacity < need) {
		if (capacity > max_size / 2U)
			return ENOMEM;
		capacity *= 2U;
	}

	/* Allocates zeroed slots holding 1-based indices into page->fonts_changed. */
	slots = calloc(capacity, sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;

	/* Seeds the table with un-marked entries already queued for this scope. */
	mask = capacity - 1U;
	for (index = tail_start; index < page->fonts_changed.count; index++) {
		queued = (const struct fonts_change *)wb_vector_at(&page->fonts_changed, index);
		if (queued->font->scope != scope)
			continue;

		/* Inserts the first un-marked entry for each family into its probe slot. */
		slot = (size_t)fonts_family_hash(queued->font->family) & mask;
		for (;;) {
			if (slots[slot] == 0U) {
				slots[slot] = index + 1U;
				break;
			}

			/* Stops if an earlier entry already represents this family. */
			existing = (const struct fonts_change *)wb_vector_at(&page->fonts_changed, slots[slot] - 1U);
			same = page_fonts_family_same(existing->font->family, queued->font->family);
			if (same)
				break;

			/* Advances to the next open-addressed slot. */
			slot = (slot + 1U) & mask;
		}
	}

	/* Succeeded: publishes the initialized hash table and mask. */
	*slots_out = slots;
	*mask_out = mask;
	return 0;
}

/* Coalesces one toggled face into page->fonts_changed as a whole-family change using the hash table. */
static int
fonts_family_table_add(
	struct page *page,
	struct page_font *font,
	size_t *slots,
	size_t mask)
{
	struct fonts_change *existing;
	struct fonts_change entry;
	size_t slot;
	int same;
	int error;

	/* Probes for an existing un-marked entry of the same family or an empty slot. */
	slot = (size_t)fonts_family_hash(font->family) & mask;
	for (;;) {
		if (slots[slot] == 0U) {
			entry.font = font;
			entry.whole_family = 1;
			error = wb_vector_push(&page->fonts_changed, &entry);
			if (error != 0)
				return error;

			slots[slot] = page->fonts_changed.count;

			/* Succeeded: queued a new whole-family change. */
			return 0;
		}

		/* Upgrades an existing un-marked entry for the same family in place. */
		existing = (struct fonts_change *)wb_vector_at(&page->fonts_changed, slots[slot] - 1U);
		same = page_fonts_family_same(existing->font->family, font->family);
		if (same) {
			existing->whole_family = 1;

			/* Succeeded: coalesced into the existing family entry. */
			return 0;
		}

		/* Advances to the next open-addressed slot. */
		slot = (slot + 1U) & mask;
	}
}

/* Queues a changed face for selective layout marking without advancing fonts_generation (ENOMEM falls back to whole-tree discard). */
static void
fonts_queue_changed(
	struct page *page,
	struct page_font *font,
	int whole_family)
{
	struct fonts_change *existing;
	struct fonts_change entry;
	size_t index;
	int same;
	int error;

	/* NULL requests whole-tree invalidation. */
	if (font == NULL) {
		page->fonts_whole_generation++;
		return;
	}

	/* Failed, expired, or dropped faces can change composite selection across their whole family. */
	if (font->state == FONTS_FAILED || font->given_up || font->dropped)
		whole_family = 1;

	/* Deduplicates against un-marked entries, preserving or upgrading whole_family marks. */
	index = page->fonts_marking;
	if (index > page->fonts_changed.count)
		index = page->fonts_changed.count;
	for (; index < page->fonts_changed.count; index++) {
		existing = (struct fonts_change *)wb_vector_at(&page->fonts_changed, index);
		if (whole_family) {
			if (existing->font->scope == font->scope) {
				same = page_fonts_family_same(existing->font->family, font->family);
				if (same) {
					existing->whole_family = 1;
					return;
				}
			}
			continue;
		}

		/* Keeps an already-queued entry for the exact same face without weakening whole_family. */
		if (existing->font == font)
			return;

		/* Skips a range-only update already covered by a queued whole-family entry. */
		if (existing->whole_family && existing->font->scope == font->scope) {
			same = page_fonts_family_same(existing->font->family, font->family);
			if (same)
				return;
		}
	}

	/* Appends the new queued change or falls back to whole-tree invalidation on OOM. */
	entry.font = font;
	entry.whole_family = whole_family;
	error = wb_vector_push(&page->fonts_changed, &entry);
	if (error != 0)
		page->fonts_whole_generation++;
}

/* Advances fonts_generation and queues a changed face for selective layout marking at the next layout. */
static void
fonts_note_changed(
	struct page *page,
	struct page_font *font,
	int whole_family)
{
	/* Always advances fonts_generation so layout, paint keys, and document.fonts stay notified. */
	page->fonts_generation++;
	fonts_queue_changed(page, font, whole_family);
}

/* Tells whether a computed style's font-family list names family (ignoring generic slots). */
static int
fonts_style_uses_family(
	const struct css_style *style,
	const void *family)
{
	int index;

	if (style == NULL || family == NULL)
		return 0;
	for (index = 0; index < style->family_count; index++) {
		if (((style->family_generics >> index) & 1U) != 0)
			continue;
		if (style->families[index] != NULL && page_fonts_family_same(style->families[index], family))
			return 1;
	}
	return 0;
}

/* Tells whether any UTF-16 code point in text falls within font's unicode-range. */
static int
fonts_utf16_covered(
	const struct page_font *font,
	const uint16_t *text,
	size_t length)
{
	uint32_t code_point;
	size_t offset;
	size_t used;

	for (offset = 0; offset < length; offset += used) {
		used = wb_utf16_decode(text + offset, length - offset, &code_point);
		if (fonts_covers(font, &code_point, 1U))
			return 1;
	}
	return 0;
}

/* Tells whether a computed style names at least one non-generic font family. */
static int
fonts_style_has_named(
	const struct css_style *style)
{
	uint32_t mask;

	if (style == NULL || style->family_count <= 0)
		return 0;
	if (style->family_count >= 32)
		return (style->family_generics & ~0U) != ~0U;
	mask = (1U << (unsigned)style->family_count) - 1U;
	return (style->family_generics & mask) != mask;
}

/* Tells whether a box names at least one non-generic font family in any of its styles. */
static int
fonts_box_has_named_family(
	const struct layout_box *box)
{
	return fonts_style_has_named(box->style) ||
	    fonts_style_has_named(box->first_line_style) ||
	    fonts_style_has_named(box->marker_style);
}

/* Tells whether a box names family in any of its styles (ignoring generic slots). */
static int
fonts_box_uses_family(
	const struct layout_box *box,
	const void *family)
{
	return fonts_style_uses_family(box->style, family) ||
	    fonts_style_uses_family(box->first_line_style, family) ||
	    fonts_style_uses_family(box->marker_style, family);
}

/* Tells whether an element's local name matches an ASCII name, ignoring ASCII case. */
static int
fonts_tag_is(
	const struct dom_element *element,
	const char *name)
{
	size_t length;
	size_t index;
	uint16_t unit;
	uint16_t wanted;

	if (element->local_name == NULL)
		return 0;
	length = strlen(name);
	if (element->local_name->length != length)
		return 0;
	for (index = 0; index < length; index++) {
		unit = fonts_fold(vm_string_at(element->local_name, index));
		wanted = fonts_fold((uint16_t)(unsigned char)name[index]);
		if (unit != wanted)
			return 0;
	}
	return 1;
}

/* Tells whether an inline SVG subtree contains text, use, or foreignObject elements that may render web fonts. */
static int
fonts_svg_has_text(
	const struct dom_node *svg)
{
	const struct dom_node *walk;
	const struct dom_element *element;

	for (walk = svg->first_child; walk != NULL; ) {
		if (walk->type == DOM_ELEMENT) {
			element = (const struct dom_element *)walk;
			if (element->ns == DOM_NS_SVG &&
			    (fonts_tag_is(element, "text") || fonts_tag_is(element, "use") || fonts_tag_is(element, "foreignObject")))
				return 1;
		}
		if (walk->first_child != NULL) {
			walk = walk->first_child;
			continue;
		}
		while (walk != svg && walk->next == NULL)
			walk = walk->parent;
		walk = walk == svg ? NULL : walk->next;
	}
	return 0;
}

/* Tells whether a box of the previous layout tree (already matched by family) may be affected by a change to font. */
static int
fonts_box_matches(
	const struct layout_box *box,
	const struct page_font *font)
{
	/* Characters measured even when absent from box->text: strut, control/ch, x-height, soft hyphen, ellipsis/line-clamp. */
	static const uint32_t metric_points[5] = { 0x0020U, 0x0030U, 0x0078U, 0x002dU, 0x2026U };
	const struct css_style *emphasis;
	uint32_t mark_point;
	int unlisted;

	/* A newly declared, reset, failed, dropped, unlisted, or expired face can change family composite liveness outside its unicode-range. */
	unlisted = fonts_unlisted(font);
	if (font->entry < 0 || font->reset_in_text || font->state == FONTS_FAILED || font->dropped || font->given_up || unlisted)
		return 1;

	/* A face covering any of the five metric/synthesized characters invalidates every box of its family. */
	if (fonts_covers(font, metric_points, 5U))
		return 1;

	/* Text boxes, list markers, form controls, and text-emphasis marks covered by the subset. */
	if (box->kind == LAYOUT_TEXT && box->text != NULL && box->text_length != 0 &&
	    fonts_utf16_covered(font, box->text, box->text_length))
		return 1;
	if (box->marker_length != 0 &&
	    fonts_utf16_covered(font, box->marker, box->marker_length))
		return 1;
	if (box->control != DOM_CONTROL_NONE)
		return 1;
	emphasis = box->style;
	if (emphasis != NULL && emphasis->text_emphasis_mark != CSS_EMPHASIS_NONE) {
		mark_point = layout_emphasis_code_point(emphasis, 0);
		if (mark_point != 0U && fonts_covers(font, &mark_point, 1U))
			return 1;
		mark_point = layout_emphasis_code_point(emphasis, 1);
		if (mark_point != 0U && fonts_covers(font, &mark_point, 1U))
			return 1;
	}
	emphasis = box->first_line_style;
	if (emphasis != NULL && emphasis->text_emphasis_mark != CSS_EMPHASIS_NONE) {
		mark_point = layout_emphasis_code_point(emphasis, 0);
		if (mark_point != 0U && fonts_covers(font, &mark_point, 1U))
			return 1;
		mark_point = layout_emphasis_code_point(emphasis, 1);
		if (mark_point != 0U && fonts_covers(font, &mark_point, 1U))
			return 1;
	}
	return 0;
}

/* Tells whether any named family of style hits a matching queued change in the bucket table. */
static int
fonts_style_matches_hashed(
	const struct page *page,
	const struct layout_box *box,
	const struct css_style *style,
	const size_t *buckets,
	const size_t *next,
	size_t mask)
{
	const struct fonts_change *change;
	size_t entry;
	size_t slot;
	int family_index;
	int same;
	int matched;

	/* Styles with no named families cannot match any queued change. */
	if (style == NULL)
		return 0;

	/* Checks each non-generic family in the style against its hash bucket. */
	for (family_index = 0; family_index < style->family_count; family_index++) {
		if (((style->family_generics >> family_index) & 1U) != 0)
			continue;

		/* Skips empty family slots. */
		if (style->families[family_index] == NULL)
			continue;

		/* Walks queued changes hashed to this family's bucket. */
		slot = (size_t)fonts_family_hash(style->families[family_index]) & mask;
		entry = buckets[slot];
		while (entry != 0U) {
			change = (const struct fonts_change *)wb_vector_at(&page->fonts_changed, entry - 1U);
			same = page_fonts_family_same(style->families[family_index], change->font->family);
			if (same) {
				if (change->whole_family)
					return 1;

				/* Checks whether this box's content falls within the face's unicode-range. */
				matched = fonts_box_matches(box, change->font);
				if (matched)
					return 1;
			}

			/* Advances to the next queued change in this hash bucket. */
			entry = next[entry - 1U];
		}
	}

	/* Reports no matching change in this style. */
	return 0;
}

/* Tells whether any of a box's styles hits a matching queued change in the bucket table. */
static int
fonts_box_matches_hashed(
	const struct page *page,
	const struct layout_box *box,
	const size_t *buckets,
	const size_t *next,
	size_t mask)
{
	int matched;

	/* Checks the box's main, first-line, and marker styles in turn. */
	matched = fonts_style_matches_hashed(page, box, box->style, buckets, next, mask);
	if (matched)
		return 1;
	matched = fonts_style_matches_hashed(page, box, box->first_line_style, buckets, next, mask);
	if (matched)
		return 1;
	matched = fonts_style_matches_hashed(page, box, box->marker_style, buckets, next, mask);
	if (matched)
		return 1;

	/* Reports no match for this box. */
	return 0;
}

/* Adds a box's element address (or nearest ancestor element's) without dereferencing box->node. */
static int
fonts_owner_push(
	const struct layout_box *box,
	struct wb_vector *owners)
{
	const struct dom_node *node;

	while (box != NULL && !box->node_element)
		box = box->parent;
	if (box == NULL)
		return 0;
	node = box->node;
	return wb_vector_push(owners, &node);
}

/* Orders two collected element addresses for qsort and bsearch. */
static int
fonts_owner_order(
	const void *first,
	const void *second)
{
	uintptr_t one;
	uintptr_t other;

	one = (uintptr_t)*(const struct dom_node *const *)first;
	other = (uintptr_t)*(const struct dom_node *const *)second;
	if (one < other)
		return -1;
	if (one > other)
		return 1;
	return 0;
}

/* Tells whether a live DOM node address is in the sorted owners array. */
static int
fonts_owner_found(
	const struct wb_vector *owners,
	const struct dom_node *node)
{
	if (owners->count == 0)
		return 0;
	return bsearch(&node, owners->items, owners->count, owners->item_size, fonts_owner_order) != NULL;
}

/*
 * Marks live elements of page->document affected by queued web font changes
 * using the previous layout tree's boxes (collecting only element addresses
 * and matching against the live DOM via dom_shadow_following).  Falls back to
 * fonts_whole_generation++ if the engine changed, no tree is reusable, or
 * allocation fails.  Does not clear page->fonts_changed (cleared on layout
 * completion only).
 */
size_t
page_fonts_mark_changed(
	struct page *page,
	const struct layout_tree *tree)
{
	const struct layout_box *box;
	const struct fonts_change *change;
	const struct page_font *font;
	struct dom_node *walk;
	const struct dom_element *element;
	struct wb_vector owners;
	size_t *buckets;
	size_t *next;
	size_t bucket_count;
	size_t mask;
	size_t max_size;
	size_t need;
	size_t slot;
	size_t count;
	size_t doc_count;
	size_t index;
	int matched;
	int has_named;
	int uses_family;
	int error;

	/* Nothing queued, or whole-tree discard is already requested. */
	count = page->fonts_changed.count;
	page->fonts_marking = count;
	if (count == 0 || page->fonts_whole_generation != page->reuse_fonts_whole)
		return count;

	/* Without a reusable tree from the same style engine and sheet gathering, discard whole without walking. */
	if (tree == NULL || tree->root == NULL || !page->reuse_valid ||
	    page->css != page->reuse_engine || page->gathered != page->reuse_gathered) {
		page->fonts_whole_generation++;
		return count;
	}

	/* Counts queued changes belonging to the main document's font scope. */
	doc_count = 0U;
	for (index = 0U; index < count; index++) {
		change = (const struct fonts_change *)wb_vector_at(&page->fonts_changed, index);
		if (change->font->scope == page->document->font_scope)
			doc_count++;
	}
	if (doc_count == 0U)
		return count;

	/* Builds a chaining hash table by folded family name when many changes are queued. */
	buckets = NULL;
	next = NULL;
	mask = 0U;
	if (doc_count > 16U) {
		/* Guards bucket count calculation against size_t overflow. */
		max_size = (size_t)-1;
		if (doc_count > max_size / 2U) {
			page->fonts_whole_generation++;
			return count;
		}

		/* Selects a power-of-two bucket count keeping load factor at or below one half. */
		need = doc_count * 2U;
		bucket_count = 64U;
		while (bucket_count < need) {
			if (bucket_count > max_size / 2U) {
				page->fonts_whole_generation++;
				return count;
			}
			bucket_count *= 2U;
		}

		/* Allocates bucket heads for the chaining hash table. */
		buckets = calloc(bucket_count, sizeof(*buckets));
		if (buckets == NULL) {
			page->fonts_whole_generation++;
			return count;
		}

		/* Allocates per-entry chain links matching page->fonts_changed indices. */
		next = calloc(count, sizeof(*next));
		if (next == NULL) {
			free(buckets);
			page->fonts_whole_generation++;
			return count;
		}

		/* Inserts every queued change of the main document into its family hash bucket. */
		mask = bucket_count - 1U;
		for (index = 0U; index < count; index++) {
			change = (const struct fonts_change *)wb_vector_at(&page->fonts_changed, index);
			if (change->font->scope != page->document->font_scope)
				continue;

			slot = (size_t)fonts_family_hash(change->font->family) & mask;
			next[index] = buckets[slot];
			buckets[slot] = index + 1U;
		}
	}

	/* Collects affected owner element addresses from the previous layout tree. */
	wb_vector_init(&owners, sizeof(const struct dom_node *));
	for (box = tree->root; box != NULL; ) {
		has_named = fonts_box_has_named_family(box);
		if (has_named) {
			/* Matches the box against queued changes using either the hash table or linear scan. */
			matched = 0;
			if (buckets != NULL) {
				matched = fonts_box_matches_hashed(page, box, buckets, next, mask);
			} else {
				/* Scans the small queued list for any matching family and range. */
				for (index = 0U; index < count; index++) {
					change = (const struct fonts_change *)wb_vector_at(&page->fonts_changed, index);
					font = change->font;
					if (font->scope != page->document->font_scope)
						continue;

					/* Skips changes whose family this box does not name. */
					uses_family = fonts_box_uses_family(box, font->family);
					if (!uses_family)
						continue;

					/* Whole-family changes match every box naming that family. */
					if (change->whole_family) {
						matched = 1;
						break;
					}

					/* Per-face changes match only boxes affected by the face's range or state. */
					matched = fonts_box_matches(box, font);
					if (matched)
						break;
				}
			}

			/* Records the matched box's owning element address for live DOM marking. */
			if (matched) {
				error = fonts_owner_push(box, &owners);
				if (error != 0) {
					free(buckets);
					free(next);
					wb_vector_release(&owners);
					page->fonts_whole_generation++;
					return count;
				}
			}
		}

		/* Next box in tree order. */
		if (box->first_child != NULL) {
			box = box->first_child;
			continue;
		}
		while (box != tree->root && box->next == NULL)
			box = box->parent;
		box = box == tree->root ? NULL : box->next;
	}
	free(buckets);
	free(next);
	if (owners.count != 0)
		qsort(owners.items, owners.count, owners.item_size, fonts_owner_order);

	/* Walks the live DOM (including shadow trees) and marks only matching live elements and inline SVGs. */
	for (walk = page->document->node.first_child; walk != NULL; walk = dom_shadow_following(walk, &page->document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		if (fonts_owner_found(&owners, walk))
			dom_changes_mark_layout(walk);
		element = (const struct dom_element *)walk;
		if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG && fonts_svg_has_text(walk))
			dom_changes_mark_paint(walk);
	}
	wb_vector_release(&owners);

	/* Succeeded: reports the number of queued changes covered by this marking pass. */
	return count;
}

/* Consumes the first count queued web font changes once a layout succeeds, preserving any queued during the layout. */
void
page_fonts_changed_consume(
	struct page *page,
	size_t count)
{
	size_t left;

	page->fonts_marking = 0;
	if (count == 0 || page->fonts_changed.count == 0)
		return;
	if (count >= page->fonts_changed.count) {
		page->fonts_changed.count = 0;
		return;
	}
	left = page->fonts_changed.count - count;
	memmove(page->fonts_changed.items,
	    (char *)page->fonts_changed.items + count * page->fonts_changed.item_size,
	    left * page->fonts_changed.item_size);
	page->fonts_changed.count = left;
}
