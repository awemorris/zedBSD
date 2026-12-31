/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what Photos does with files dropped on its window: each file or
 * folder handed to the media worker once and in the order dropped, although
 * the worker takes one at a time, the drops made while an import runs kept,
 * no more than 256 held, the drag of the window's own and one while the
 * chooser or the delete confirmation is up refused, and what is left when
 * the window closes.  Photos' window code is built into this test; the
 * media worker, the view's notice and the window's drag and drop are the
 * test's own.
 */

#define main photos_unused_main
#include "userland/desktop/photos/main.c"
#undef main

/* How many checks ran and failed. */
static int checks;
static int failures;

/*
 * The worker's stand-in: whether it holds a job, the error it refuses jobs
 * with (0 for none), and every path it took, one a line.
 */
static int busy;
static int refuse;
static char taken_paths[65536];
static unsigned taken_count;

/* What the other stand-ins saw: the notice and the drag's answers. */
static char noticed[160];
static unsigned answered;
static unsigned finished;
static const char *dropped_list;

static void expect(int good, const char *what);
static void reset(void);
static void drop(struct ph_window *photos, const char *list);
static unsigned run(struct ph_window *photos);
static void check_order(struct ph_window *photos);
static void check_busy(struct ph_window *photos);
static void check_many(struct ph_window *photos);
static void check_drag(struct ph_window *photos);
static void check_close(struct ph_window *photos);

/*
 * Runs the checks.
 */
int
main(void)
{
	static struct ph_window photos;

	/* The checks, one after another on the same window. */
	check_order(&photos);
	check_busy(&photos);
	check_many(&photos);
	check_drag(&photos);
	check_close(&photos);

	/* The verdict. */
	if (failures != 0) {
		printf("photos-drop-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("photos-drop-host-test: PASS (%d checks)\n", checks);
	return 0;
}

/* The stand-in for the worker's queue: one job at a time, its path noted. */
int
ph_media_worker_queue(
	const char *path,
	int notice)
{
	size_t used;

	(void)notice;
	if (busy)
		return EBUSY;
	if (refuse != 0)
		return refuse;
	busy = 1;

	/* A refresh has no path and is not counted. */
	if (path == NULL)
		return 0;
	used = strlen(taken_paths);
	(void)snprintf(taken_paths + used, sizeof(taken_paths) - used, "%s\n", path);
	taken_count++;
	return 0;
}

/* The stand-in for the worker's result: the job held is done, an import. */
int
ph_media_worker_take(
	struct ph_media_result *result)
{
	if (!busy)
		return 0;
	busy = 0;
	memset(result, 0, sizeof(*result));
	result->descriptor = -1;
	result->imported = 1;
	result->notice = 1;
	return 1;
}

int
ph_media_worker_busy(void)
{
	return busy;
}

/* The stand-in for the view's notice: its words are noted. */
void
ph_view_notice(
	struct ph_view *view,
	const char *message,
	uint64_t now_us)
{
	(void)view;
	(void)now_us;
	(void)snprintf(noticed, sizeof(noticed), "%s", message);
}

/* The stand-in for the window's answer to a drag. */
void
kl_window_answer_drop(
	struct kl_window *window,
	unsigned actions,
	unsigned preferred)
{
	(void)window;
	(void)preferred;
	answered = actions;
}

/* The stand-in for what was dropped: the test's list. */
int
kl_window_receive_drop(
	struct kl_window *window,
	char **data,
	size_t *length,
	unsigned *type)
{
	(void)window;
	*data = strdup(dropped_list);
	*length = strlen(dropped_list);
	*type = KL_DROP_URIS;
	return 0;
}

/* The stand-in for the drop's end: its action is noted. */
void
kl_window_finish_drop(
	struct kl_window *window,
	unsigned action)
{
	(void)window;
	finished = action;
}

/* The stand-in for the clock. */
uint64_t
kl_clock_us(void)
{
	return 1000000U;
}

/*
 * The stand-ins for the rest of what a result can reach: no result of the
 * test carries a snapshot, and nothing of the view is changed to save.
 */
void
ph_view_remember(
	struct ph_view *view,
	struct ph_view_keep *keep)
{
	(void)view;
	(void)keep;
	failures++;
}

void
ph_view_restore(
	struct ph_view *view,
	struct ph_view_keep *keep)
{
	(void)view;
	(void)keep;
}

int
ph_view_reset(
	struct ph_view *view)
{
	(void)view;
	return 0;
}

void
ph_worker_drop_thumbs(void)
{
}

void
ph_library_release(void)
{
}

int
ph_snapshot_read(
	FILE *stream,
	char *root,
	size_t size)
{
	(void)stream;
	(void)root;
	(void)size;
	return EINVAL;
}

int
ph_snapshot_changes(
	FILE *stream)
{
	(void)stream;
	return EINVAL;
}

struct ph_photo *
ph_photos(
	size_t *count)
{
	*count = 0U;
	return NULL;
}

struct ph_album *
ph_albums(
	size_t *count)
{
	*count = 0U;
	return NULL;
}

int
kl_system_media_apply_begin(
	struct kl_system *system,
	int descriptor,
	uint32_t *request)
{
	(void)system;
	(void)descriptor;
	(void)request;
	return ENOTSUP;
}

/* Counts a check, and names one that does not hold. */
static void
expect(
	int good,
	const char *what)
{
	checks++;
	if (!good) {
		printf("FAIL %s (notice=%s taken=%u)\n", what, noticed, taken_count);
		failures++;
	}
}

/* Forgets what the stand-ins saw. */
static void
reset(void)
{
	busy = 0;
	refuse = 0;
	taken_paths[0] = '\0';
	taken_count = 0U;
	noticed[0] = '\0';
}

/* Drops a list on the window. */
static void
drop(
	struct ph_window *photos,
	const char *list)
{
	ph_drop(photos, list, strlen(list));
}

/* The loop's part: each result received and the next file handed over, until nothing runs.  Returns the results. */
static unsigned
run(
	struct ph_window *photos)
{
	unsigned results;

	for (results = 0U; results < 1000U && busy; results++) {
		ph_media_results(photos);
		ph_drops_next(photos);
	}
	return results;
}

/* Three files and a folder, a link among them: each once, in order. */
static void
check_order(
	struct ph_window *photos)
{
	static const char list[] = "file:///p/a.jpg\r\nhttps://example.org/x\r\nfile:///p/b%20c.png\r\nfile:///p/folder\r\nfile:///p/d.mp4";

	reset();
	drop(photos, list);
	expect(taken_count == 1U, "one at a time");
	expect(strcmp(noticed, "Importing media in the background...") == 0, "told");
	run(photos);
	expect(strcmp(taken_paths, "/p/a.jpg\n/p/b c.png\n/p/folder\n/p/d.mp4\n") == 0, "each once, in order");
	expect(strcmp(noticed, "Media imported into the library.") == 0, "done told");
	expect(photos->drop_count == 0U, "nothing held");

	/* A list without a file of this machine is a failed import. */
	reset();
	drop(photos, "https://example.org/x\r\n");
	expect(taken_count == 0U && strcmp(noticed, "The media operation could not be completed.") == 0, "a link alone");

	/* A worker that refuses: each file is passed over and told. */
	reset();
	refuse = ENOTSUP;
	drop(photos, "file:///p/a.jpg\r\nfile:///p/b.jpg\r\n");
	expect(taken_count == 0U && photos->drop_count == 0U, "refused jobs passed over");
	expect(strcmp(noticed, "The media import could not be started.") == 0, "refusal told");
}

/* Drops while an import runs wait for it, and a second one follows the first. */
static void
check_busy(
	struct ph_window *photos)
{
	reset();
	busy = 1;
	drop(photos, "file:///p/a.jpg\r\nfile:///p/b.jpg\r\n");
	expect(taken_count == 0U, "waits for the import under way");
	run(photos);
	expect(taken_count == 2U, "both taken after it");

	reset();
	drop(photos, "file:///p/a.jpg\r\nfile:///p/b.jpg\r\nfile:///p/c.jpg\r\n");
	ph_media_results(photos);
	ph_drops_next(photos);
	drop(photos, "file:///p/d.jpg\r\n");
	run(photos);
	expect(strcmp(taken_paths, "/p/a.jpg\n/p/b.jpg\n/p/c.jpg\n/p/d.jpg\n") == 0, "a drop during the import follows");
}

/* More files than are held: the first 256, and told once they are done. */
static void
check_many(
	struct ph_window *photos)
{
	static char list[16384];
	size_t used;
	unsigned index;
	int written;

	used = 0U;
	for (index = 0U; index < 300U; index++) {
		written = snprintf(list + used, sizeof(list) - used, "file:///p/%u.jpg\r\n", index);
		used += (size_t)written;
	}
	reset();
	drop(photos, list);
	run(photos);
	expect(taken_count == 256U, "256 taken");
	expect(strstr(taken_paths, "/p/255.jpg\n") != NULL && strstr(taken_paths, "/p/256.jpg\n") == NULL, "the first ones");
	expect(strcmp(noticed, "Only the first 256 files were imported.") == 0, "the rest told at the end");

	/* The next drop is told as usual. */
	reset();
	drop(photos, "file:///p/a.jpg\r\n");
	run(photos);
	expect(strcmp(noticed, "Media imported into the library.") == 0, "told as usual after");
}

/* The window's own drag, and one while the chooser or a confirmation is up, are refused. */
static void
check_drag(
	struct ph_window *photos)
{
	struct kl_window_event event;
	unsigned turn;

	dropped_list = "file:///p/a.jpg\r\n";
	for (turn = 0U; turn < 4U; turn++) {
		reset();
		memset(&event, 0, sizeof(event));
		photos->chooser = NULL;
		photos->removing_count = 0U;
		if (turn == 1U)
			photos->chooser = (struct kl_file_chooser *)&event;
		if (turn == 2U)
			photos->removing_count = 1U;

		/* Entered (the first turn: the window's own), then dropped. */
		event.kind = KL_WINDOW_DROP_ENTER;
		event.pressed = turn == 0U;
		answered = 99U;
		ph_drag(photos, &event);
		event.kind = KL_WINDOW_DROP;
		event.pressed = 0;
		finished = 99U;
		ph_drag(photos, &event);
		if (turn < 3U)
			expect(answered == 0U && finished == 0U && taken_count == 0U, "refused");
		else
			expect(answered == KL_DND_COPY && finished == KL_DND_COPY && taken_count == 1U, "taken");
		run(photos);
	}
}

/* What is not imported yet when the window closes is given up. */
static void
check_close(
	struct ph_window *photos)
{
	reset();
	drop(photos, "file:///p/a.jpg\r\nfile:///p/b.jpg\r\nfile:///p/c.jpg\r\n");
	ph_drops_forget(photos);
	expect(photos->drop_count == 0U && photos->drop_next == 0U && photos->drops[1] == NULL, "given up");
}
