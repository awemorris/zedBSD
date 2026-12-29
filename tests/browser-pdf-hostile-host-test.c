/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of broken and hostile PDFs in a view (the view's public calls, pages served on 127.0.0.1 by the shell
 * script).  Each page holds a button and a frame with one PDF; the button is pressed every second while the reader
 * works, and every press has to be answered.  What has to show (a note, or the red page) comes from the served PDF.
 *
 *   host-pdf-hostile HELPER PORT MODE     MODE: caller, threads, or hold (opens many and waits to be killed)
 *
 * The frames' viewers lay a letter page over the middle of a 600 x 480 frame at the top left, so (300, 240) is on it.
 */

#include "browser/browser.h"
#include "pdf/pdf-client.h"
#include "shell/shell.h"
#include "userland/desktop/portable.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define VIEW_WIDTH	800
#define VIEW_HEIGHT	600
#define RED		0xff0000U

/* The documents' bytes of all clients, and the most readers one page may run. */
#define BYTES_MAX	((uint64_t)40 << 20)
#define PAGE_CHILDREN	3U

/* The button's middle, in CSS pixels. */
#define BUTTON_X	50.0f
#define BUTTON_Y	520.0f

/* One PDF and what it has to show: a word of its note (NULL for none), the red page, and the readers started. */
struct hostile {
	const char *name;
	const char *note;
	int red;
	unsigned long spawns_max;
};

static const struct hostile hostile_pdfs[] = {
	{ "good", NULL, 1, 1 },
	{ "count", NULL, 1, 1 },
	{ "xrefloop", NULL, 1, 1 },
	{ "deeparray", NULL, 0, 1 },
	{ "bomb", "\"drawn.\"", 0, 3 },
	{ "ops", "\"drawn.\"", 0, 3 },
	{ "forms", "\"drawn.\"", 0, 3 },
	{ "huge", "\"drawn.\"", 0, 1 },
	{ "zero", "\"drawn.\"", 0, 1 },
	{ "deepdict", "\"damaged.\"", 0, 1 },
	{ "deeppages", "\"damaged.\"", 0, 1 },
	{ "empty", "\"damaged.\"", 0, 1 },
	{ "cut", "\"damaged.\"", 0, 1 },
	{ "junk", "\"damaged.\"", 0, 1 },
	{ "loop", "\"pages.\"", 0, 1 },
	{ "big", NULL, 0, 0 },
};

/* A word of each note, none of which a page without one may show. */
static const char *const note_words[] = { "\"drawn.\"", "\"damaged.\"", "\"pages.\"", "\"load\"", "\"many\"" };

static int failures;
static unsigned long checks;
static char console[65536];
static size_t console_length;
static const char *stack_base;
static char base[64];
static int threads;
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("  FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void pause_ms(long milliseconds);
static double now_s(void);
static void on_console(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void on_wake(void *context);
static struct browser_view *view_new(void);
static void step(struct browser_view *view);
static void run_for(struct browser_view *view, double seconds);
static void press(struct browser_view *view);
static unsigned count_lines(const char *line);
static int painted(struct browser_view *view, const char *words);
static void load(struct browser_view *view, const char *path);
static int wait_ready(struct browser_view *view);
static void try_pdf(struct browser_view *view, const struct hostile *pdf);
static void try_many(struct browser_view *view);
static unsigned memfd_links(void);
static void try_leftovers(struct browser_view *view);
static int hold(struct browser_view *view);

int
main(
	int argc,
	char **argv)
{
	const char *stack = (const char *)PORTABLE_FRAME_ADDRESS();
	struct browser_view *view;
	struct wb_pdf_limits limits;
	static char helper[1024];
	unsigned index;
	int holding;
	int status;
	int error;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc != 4)
		return 2;
	stack_base = stack;
	snprintf(helper, sizeof(helper), "%s", argv[1]);
	snprintf(base, sizeof(base), "http://127.0.0.1:%s", argv[2]);
	threads = strcmp(argv[3], "threads") == 0;
	holding = strcmp(argv[3], "hold") == 0;
	error = browser_threads_set(shell_threads());
	if (error != 0)
		return 2;

	/* Short times, so that a reader which hangs is met soon, and a small total of bytes. */
	wb_pdf_client_limits(&limits);
	limits.helper = helper;
	limits.open_ms = 6000;
	limits.request_ms = 3000;
	limits.bytes_max = BYTES_MAX;
	wb_pdf_client_set_limits(&limits);

	view = view_new();
	if (holding) {
		status = hold(view);
		return status;
	}

	/* Every PDF in turn, then many at once, then what is left once the view goes. */
	for (index = 0U; index < sizeof(hostile_pdfs) / sizeof(hostile_pdfs[0]); index++)
		try_pdf(view, &hostile_pdfs[index]);
	try_many(view);
	try_leftovers(view);

	printf("%s: %lu checks, %d failed\n", argv[3], checks, failures);
	return failures == 0 ? 0 : 1;
}

static void
pause_ms(
	long milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000;
	time.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&time, NULL);
}

static double
now_s(
	void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

static void
on_console(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)view;
	(void)level;
	if (console_length + length + 2 >= sizeof(console))
		return;
	memcpy(console + console_length, text, length);
	console_length += length;
	console[console_length++] = '\n';
	console[console_length] = '\0';
}

static void
on_wake(
	void *context)
{
	(void)context;
}

static struct browser_view *
view_new(
	void)
{
	static struct browser_callbacks callbacks;
	struct browser_view_options options;
	static struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = on_console;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = threads ? BROWSER_THREADING_OWN : BROWSER_THREADING_CALLER;
	options.wake = on_wake;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("view %d\n", error);
		exit(2);
	}
	return view;
}

/* One pass of the view, drawing it so that the viewers come up to the screen. */
static void
step(
	struct browser_view *view)
{
	browser_view_process(view);
	(void)browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4);
	pause_ms(10);
}

static void
run_for(
	struct browser_view *view,
	double seconds)
{
	double end;

	end = now_s() + seconds;
	do {
		step(view);
	} while (now_s() < end);
}

/* Presses the button once. */
static void
press(
	struct browser_view *view)
{
	(void)browser_view_pointer_button(view, BUTTON_X, BUTTON_Y, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(view, BUTTON_X, BUTTON_Y, BROWSER_BUTTON_PRIMARY, 0, 0);
}

/* How many console lines are exactly the line. */
static unsigned
count_lines(
	const char *line)
{
	const char *at;
	const char *end;
	size_t length;
	size_t wanted;
	unsigned count;

	wanted = strlen(line);
	count = 0U;
	for (at = console; *at != '\0'; at = end + 1) {
		end = strchr(at, '\n');
		if (end == NULL)
			break;
		length = (size_t)(end - at);
		if (length == wanted && memcmp(at, line, wanted) == 0)
			count++;
	}
	return count;
}

/* Whether the words are drawn somewhere, as the paint's dump tells them. */
static int
painted(
	struct browser_view *view,
	const char *words)
{
	char *dump;
	size_t length;
	int found;
	int error;

	dump = NULL;
	error = browser_view_dump(view, BROWSER_DUMP_PAINT, &dump, &length);
	if (error != 0 || dump == NULL)
		return 0;
	found = strstr(dump, words) != NULL;
	browser_free(dump);
	return found;
}

static void
load(
	struct browser_view *view,
	const char *path)
{
	char url[256];
	int error;

	console_length = 0;
	console[0] = '\0';
	snprintf(url, sizeof(url), "%s%s", base, path);
	error = browser_view_load(view, url);
	CHECK(error == 0, "load %s: %d", url, error);
}

/*
 * Runs until the new page's script has run (at most 20 s), and clears the pixels then, so that nothing of the page
 * before is taken for the new one's.
 */
static int
wait_ready(
	struct browser_view *view)
{
	unsigned count;
	double end;

	end = now_s() + 20.0;
	while (now_s() < end) {
		step(view);
		count = count_lines("ready");
		if (count != 0U) {
			memset(pixels, 0, sizeof(pixels));
			return 1;
		}
	}
	return 0;
}

/* Opens one PDF in a frame and checks what shows, the button and the readers started. */
static void
try_pdf(
	struct browser_view *view,
	const struct hostile *pdf)
{
	struct wb_pdf_statistics before;
	struct wb_pdf_statistics after;
	char path[64];
	unsigned long spawns;
	unsigned long spawns_min;
	unsigned presses;
	unsigned clicks;
	unsigned index;
	double start;
	double seen_at;
	double elapsed;
	double until;
	int ready;
	int seen;
	int second;
	int found;

	printf("%s\n", pdf->name);
	wb_pdf_client_statistics(&before);
	snprintf(path, sizeof(path), "/in/%s", pdf->name);
	load(view, path);
	ready = wait_ready(view);
	CHECK(ready, "%s: the page did not come", pdf->name);

	/* Until what has to show shows (4 s for a frame that shows nothing), then 2 s more; a press every second. */
	presses = 0U;
	second = 0;
	seen = 0;
	seen_at = 0.0;
	start = now_s();
	until = 20.0;
	for (;;) {
		step(view);
		elapsed = now_s() - start;
		if (!seen) {
			if (pdf->note != NULL)
				found = painted(view, pdf->note);
			else if (pdf->red)
				found = (pixels[240 * VIEW_WIDTH + 300] & 0xffffffU) == RED;
			else
				found = elapsed >= 4.0;
			if (found) {
				seen = 1;
				seen_at = elapsed;
				until = seen_at + 2.0;
			}
		}
		if ((int)elapsed > second) {
			second = (int)elapsed;
			press(view);
			presses++;
		}
		if (elapsed >= until)
			break;
	}
	run_for(view, 1.0);
	CHECK(seen, "%s: nothing showed in 20 s", pdf->name);

	/* Every press was answered. */
	clicks = count_lines("clicked");
	CHECK(presses != 0U && clicks == presses, "%s: clicked %u of %u presses", pdf->name, clicks, presses);

	/* The readers started. */
	wb_pdf_client_statistics(&after);
	spawns = after.spawns - before.spawns;
	spawns_min = pdf->spawns_max == 0U ? 0U : 1U;
	CHECK(spawns >= spawns_min && spawns <= pdf->spawns_max, "%s: %lu readers started", pdf->name, spawns);

	/* A page with no note shows none of them. */
	if (pdf->note == NULL) {
		for (index = 0U; index < sizeof(note_words) / sizeof(note_words[0]); index++) {
			found = painted(view, note_words[index]);
			CHECK(!found, "%s: shows %s", pdf->name, note_words[index]);
		}
	}
	if (pdf->red)
		CHECK((pixels[240 * VIEW_WIDTH + 300] & 0xffffffU) == RED, "%s: page %06x", pdf->name, pixels[240 * VIEW_WIDTH + 300] & 0xffffffU);

	/* The count of pages is that of the pages there are, not what the file claims. */
	if (strcmp(pdf->name, "count") == 0) {
		found = painted(view, "\"/\"");
		CHECK(found, "count: no page count");
		found = painted(view, "1000000000");
		CHECK(!found, "count: the claimed count is shown");
	}
}

/* Twenty frames of large documents at once: the bytes and the readers are held to the limits, and the page answers. */
static void
try_many(
	struct browser_view *view)
{
	struct wb_pdf_statistics statistics;
	uint64_t bytes_most;
	unsigned children_most;
	unsigned presses;
	unsigned clicks;
	double start;
	double elapsed;
	int second;
	int ready;
	int room;
	int many;

	printf("many\n");
	load(view, "/many");
	ready = wait_ready(view);
	CHECK(ready, "many: the page did not come");

	bytes_most = 0U;
	children_most = 0U;
	presses = 0U;
	second = 0;
	start = now_s();
	for (;;) {
		step(view);
		wb_pdf_client_statistics(&statistics);
		if (statistics.bytes > bytes_most)
			bytes_most = statistics.bytes;
		if (statistics.children > children_most)
			children_most = statistics.children;
		elapsed = now_s() - start;
		if ((int)elapsed > second) {
			second = (int)elapsed;
			press(view);
			presses++;
		}
		if (elapsed >= 12.0)
			break;
	}
	run_for(view, 1.0);
	CHECK(bytes_most != 0U && bytes_most <= BYTES_MAX, "many: %llu bytes held", (unsigned long long)bytes_most);
	CHECK(children_most <= PAGE_CHILDREN, "many: %u readers at once", children_most);
	clicks = count_lines("clicked");
	CHECK(presses != 0U && clicks == presses, "many: clicked %u of %u presses", clicks, presses);
	room = painted(view, "\"load\"");
	many = painted(view, "\"many\"");
	CHECK(room || many, "many: no frame says it has no room");

	/* The next good PDF is shown. */
	try_pdf(view, &hostile_pdfs[0]);
}

/* How many of the process's descriptors are nameless files. */
static unsigned
memfd_links(
	void)
{
	DIR *directory;
	struct dirent *entry;
	char path[512];
	char target[512];
	ssize_t length;
	unsigned count;

	count = 0U;
	directory = opendir("/proc/self/fd");
	if (directory == NULL)
		return 1U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		snprintf(path, sizeof(path), "/proc/self/fd/%s", entry->d_name);
		length = readlink(path, target, sizeof(target) - 1U);
		if (length < 0)
			continue;
		target[length] = '\0';
		if (strstr(target, "memfd") != NULL)
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* The view goes: within 3 s no client, reader, byte or shared file is left. */
static void
try_leftovers(
	struct browser_view *view)
{
	struct wb_pdf_statistics statistics;
	unsigned left;
	unsigned files;
	int tries;

	printf("leftovers\n");
	browser_view_destroy(view);
	for (tries = 0; tries < 300; tries++) {
		left = wb_pdf_client_collect();
		if (left == 0U)
			break;
		pause_ms(10);
	}
	CHECK(left == 0U, "leftovers: %u clients not gone", left);
	wb_pdf_client_statistics(&statistics);
	CHECK(statistics.clients == 0U && statistics.children == 0U && statistics.bytes == 0U, "leftovers: clients %u children %u bytes %llu",
	      statistics.clients, statistics.children, (unsigned long long)statistics.bytes);
	files = memfd_links();
	CHECK(files == 0U, "leftovers: %u shared files open", files);
}

/* Opens many documents, says so once a reader runs, and runs on until it is killed (at most 120 s). */
static int
hold(
	struct browser_view *view)
{
	struct wb_pdf_statistics statistics;
	double end;

	load(view, "/many");
	end = now_s() + 30.0;
	for (;;) {
		step(view);
		wb_pdf_client_statistics(&statistics);
		if (statistics.children != 0U)
			break;
		if (now_s() >= end) {
			printf("hold: no reader ran\n");
			return 1;
		}
	}
	printf("hold\n");
	run_for(view, 120.0);
	printf("hold: not killed\n");
	return 1;
}
