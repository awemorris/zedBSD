/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for pastes whose owner dies part of the way through, in
 * clipboard.c: the data must come whole or not at all.
 *
 * The test plays the owner and the compositor.  The owner is a thread that
 * writes some bytes into the pipe and closes it.  When the owner has died,
 * the compositor's news that the selection is empty comes just before its
 * news_at-th answer to the window (wl_display_sync, wl_display_roundtrip).
 */

#include "userland/desktop/libkeiland/ui/clipboard.c"

#include <pthread.h>
#include <stdio.h>
#include <time.h>

/* A text longer than a pipe holds, and how much of it an owner that dies wrote. */
#define TEST_WHOLE	40000U
#define TEST_PART	20000U

static void case_begin(size_t written, unsigned news, int silent);
static void case_end(void);
static uint32_t start_and_wait(unsigned selection, size_t limit, int32_t *number);
static void compositor_answer(void);
static void *owner_main(void *argument);
static void case_start_whole(void);
static void case_start_part(void);
static void case_start_primary(void);
static void case_start_short(void);
static void case_start_let_go(void);
static void case_paste_whole(void);
static void case_paste_part(void);
static void case_paste_silent(void);
static void case_paste_full(void);
static void expect(const char *name, int holds);

/* The window under test, its clipboard's record, and the two selections' offers (any address). */
static struct kl_window window;
static struct keiui_data_device record;
static char device_token;
static char offer_token;
static char callback_token;

/* What the owner does in this case: the bytes it writes, and whether it then keeps the pipe open. */
static size_t owner_bytes;
static int owner_silent;
static int owner_fd = -1;
static pthread_t owner_thread;
static int owner_running;

/* The compositor: its answers so far, before which one the news of the owner's death comes (0: it lives), and the question not answered yet. */
static unsigned answers;
static unsigned news_at;
static const struct wl_callback_listener *question_listener;
static void *question_data;

/* The last KL_WINDOW_PASTE input. */
static struct kl_window_event pasted;

/* The text, and where a paste puts it. */
static char source[TEST_WHOLE];
static char taken[TEST_WHOLE + 1000U];

/* The conditions that did not hold. */
static unsigned failures;

/*
 * Supplies clipboard.c's clock.
 */
uint64_t
keiui_clock_ms(void)
{
	struct timespec now;

	/* The host's monotonic clock. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/*
 * Takes the window's inputs: only a paste's end is looked at.
 */
struct kl_window_event *
keiui_window_push(
	struct kl_window *target,
	unsigned kind)
{
	(void)target;
	memset(&pasted, 0, sizeof(pasted));
	pasted.kind = kind;
	return &pasted;
}

/*
 * Forgets a paste's input (nothing is queued here).
 */
void
keiui_window_forget_paste(
	struct kl_window *target,
	int32_t number)
{
	(void)target;
	(void)number;
}

/*
 * Starts the owner on the pipe it was given.
 */
void
wl_data_offer_receive(
	struct wl_data_offer *offer,
	const char *type,
	int32_t fd)
{
	(void)offer;
	(void)type;
	owner_fd = dup(fd);
	owner_running = 1;
	(void)pthread_create(&owner_thread, NULL, owner_main, NULL);
}

/*
 * Notes a question to the compositor, answered by compositor_answer.
 */
struct wl_callback *
wl_display_sync(
	struct wl_display *display)
{
	(void)display;
	return (struct wl_callback *)&callback_token;
}

/*
 * Notes who hears the answer.
 */
int
wl_callback_add_listener(
	struct wl_callback *callback,
	const struct wl_callback_listener *listener,
	void *data)
{
	(void)callback;
	question_listener = listener;
	question_data = data;
	return 0;
}

/*
 * Takes a question back: its answer reaches nobody.
 */
void
wl_callback_destroy(
	struct wl_callback *callback)
{
	(void)callback;
	question_listener = NULL;
	question_data = NULL;
}

/*
 * Asks the compositor and waits for its answer.
 */
int
wl_display_roundtrip(
	struct wl_display *display)
{
	(void)display;
	compositor_answer();
	return 0;
}

/* The rest of the library's and the protocol's functions that clipboard.c names: none does anything here. */
double keiui_window_pixels(const struct kl_window *target, double units) { (void)target; return units; }
void keiui_shm_free(struct keiui_shm_buffer *buffer) { (void)buffer; }
double wl_fixed_to_double(wl_fixed_t fixed) { return (double)fixed / 256.0; }
void wl_surface_destroy(struct wl_surface *object) { (void)object; }
int wl_data_offer_add_listener(struct wl_data_offer *offer, const struct wl_data_offer_listener *listener, void *data) { (void)offer; (void)listener; (void)data; return 0; }
void wl_data_offer_accept(struct wl_data_offer *offer, uint32_t serial, const char *type) { (void)offer; (void)serial; (void)type; }
void wl_data_offer_destroy(struct wl_data_offer *offer) { (void)offer; }
void wl_data_offer_set_actions(struct wl_data_offer *offer, uint32_t actions, uint32_t preferred) { (void)offer; (void)actions; (void)preferred; }
void wl_data_source_destroy(struct wl_data_source *object) { (void)object; }
int wl_display_flush(struct wl_display *display) { (void)display; return 0; }
uint32_t wl_proxy_get_version(struct wl_proxy *proxy) { (void)proxy; return 0U; }
void zwp_primary_selection_offer_v1_receive(struct zwp_primary_selection_offer_v1 *offer, const char *type, int32_t fd) { wl_data_offer_receive((struct wl_data_offer *)(void *)offer, type, fd); }

/*
 * Runs the cases and reports how many conditions did not hold.
 */
int
main(void)
{
	size_t index;

	/* An owner whose reader went must not end the test. */
	(void)signal(SIGPIPE, SIG_IGN);

	/* A text in which a lost or moved byte shows. */
	for (index = 0; index < TEST_WHOLE; index++)
		source[index] = (char)('a' + index % 23U);

	/* The pastes read in the dispatches, then those that wait. */
	case_start_whole();
	case_start_part();
	case_start_primary();
	case_start_short();
	case_start_let_go();
	case_paste_whole();
	case_paste_part();
	case_paste_silent();
	case_paste_full();

	/* A condition that did not hold fails the test. */
	if (failures != 0U)
		return 1;

	/* Succeeded: every condition held. */
	return 0;
}

/* Makes the window with the two selections offered, and says what the owner and the compositor do. */
static void
case_begin(
	size_t written,
	unsigned news,
	int silent)
{
	memset(&window, 0, sizeof(window));
	memset(&record, 0, sizeof(record));
	memset(&pasted, 0, sizeof(pasted));
	memset(taken, 0, sizeof(taken));

	/* The record of a compositor that offers a text. */
	record.device = (struct wl_data_device *)&device_token;
	record.offer = (struct wl_data_offer *)&offer_token;
	record.offer_text = 1;
	record.offer_utf8 = 1;
	record.window = &window;
	window.data = &record;
	window.primary_device = (struct zwp_primary_selection_device_v1 *)&device_token;
	window.primary_offer = (struct zwp_primary_selection_offer_v1 *)&offer_token;
	window.primary_offer_text = 1;
	window.primary_offer_utf8 = 1;

	/* The owner and the compositor. */
	owner_bytes = written;
	owner_silent = silent;
	answers = 0U;
	news_at = news;
	question_listener = NULL;
	question_data = NULL;
}

/* Waits for the owner of a case. */
static void
case_end(void)
{
	/* A pipe kept open goes too. */
	if (owner_running)
		(void)pthread_join(owner_thread, NULL);
	owner_running = 0;
	if (owner_fd >= 0)
		close(owner_fd);
	owner_fd = -1;
}

/* Starts a paste and runs dispatches until it is over; returns the code its input tells. */
static uint32_t
start_and_wait(
	unsigned selection,
	size_t limit,
	int32_t *number)
{
	struct pollfd descriptors[KEIUI_PASTES + KEIUI_SENDINGS];
	unsigned count;
	unsigned pass;
	int error;
	int wait;

	/* The paste. */
	error = kl_window_paste_start(&window, selection, "text/plain", limit, number);
	if (error != 0)
		return UINT32_MAX;

	/* Each pass is a dispatch: it waits, hears the compositor, then moves the pastes on. */
	for (pass = 0; pass < 1000U; pass++) {
		count = keiui_clipboard_fds(&window, descriptors, KEIUI_PASTES + KEIUI_SENDINGS);
		wait = keiui_clipboard_wait(&window, 50);
		if (question_listener != NULL)
			wait = 0;
		(void)poll(descriptors, count, wait);
		if (question_listener != NULL)
			compositor_answer();
		keiui_clipboard_step(&window);
		if (pasted.kind == KL_WINDOW_PASTE)
			return pasted.code;
	}

	/* It never ended. */
	return UINT32_MAX;
}

/* The compositor answers: the news of a dead owner first, when it has come to it. */
static void
compositor_answer(void)
{
	const struct wl_callback_listener *listener;
	void *data;

	/* The selections are empty once the owner's connection ended. */
	answers++;
	if (answers == news_at) {
		record.offer = NULL;
		record.offer_text = 0;
		window.primary_offer = NULL;
		window.primary_offer_text = 0;
	}

	/* The answer to a question that waits. */
	listener = question_listener;
	data = question_data;
	question_listener = NULL;
	if (listener != NULL)
		listener->done(data, (struct wl_callback *)&callback_token, 0U);
}

/* The owner: writes its bytes and closes the pipe, unless it stays silent with it open. */
static void *
owner_main(
	void *argument)
{
	size_t done;
	ssize_t count;

	/* All it has to write, or as much as the reader takes. */
	(void)argument;
	done = 0;
	while (done < owner_bytes) {
		count = write(owner_fd, source + done, owner_bytes - done);
		if (count <= 0)
			break;
		done += (size_t)count;
	}

	/* The end of the pipe. */
	if (!owner_silent) {
		close(owner_fd);
		owner_fd = -1;
	}

	return NULL;
}

/* An owner that wrote everything and lives on. */
static void
case_start_whole(void)
{
	const void *data;
	size_t length;
	uint32_t code;
	int32_t number;
	int error;

	case_begin(TEST_WHOLE, 0U, 0);
	code = start_and_wait(KL_SELECTION_CLIPBOARD, sizeof(taken), &number);
	expect("start, whole: ends well", code == 0U);
	error = kl_window_paste_data(&window, number, &data, &length);
	expect("start, whole: all the bytes", error == 0 && length == TEST_WHOLE && memcmp(data, source, TEST_WHOLE) == 0);
	kl_window_paste_end(&window, number);
	case_end();
}

/* An owner that died after a part; the news comes with the first, the second or the third answer. */
static void
case_start_part(void)
{
	const void *data;
	size_t length;
	uint32_t code;
	unsigned news;
	int32_t number;
	int error;

	for (news = 1U; news <= 3U; news++) {
		case_begin(TEST_PART, news, 0);
		code = start_and_wait(KL_SELECTION_CLIPBOARD, sizeof(taken), &number);
		expect("start, owner dead: ECONNRESET", code == (uint32_t)ECONNRESET);
		error = kl_window_paste_data(&window, number, &data, &length);
		expect("start, owner dead: no data", error == ENOENT);
		kl_window_paste_end(&window, number);
		case_end();
	}
}

/* The same of the primary selection. */
static void
case_start_primary(void)
{
	uint32_t code;
	int32_t number;

	case_begin(TEST_PART, 2U, 0);
	code = start_and_wait(KL_SELECTION_PRIMARY, sizeof(taken), &number);
	expect("start, primary's owner dead: ECONNRESET", code == (uint32_t)ECONNRESET);
	kl_window_paste_end(&window, number);
	case_end();
}

/* A short text is whole even when its owner has gone since, and asks nobody. */
static void
case_start_short(void)
{
	uint32_t code;
	int32_t number;

	case_begin(100U, 1U, 0);
	code = start_and_wait(KL_SELECTION_CLIPBOARD, sizeof(taken), &number);
	expect("start, short: ends well", code == 0U);
	expect("start, short: nobody asked", answers == 0U);
	kl_window_paste_end(&window, number);
	case_end();
}

/* A paste let go while it asks: its answer reaches nothing of it. */
static void
case_start_let_go(void)
{
	int32_t number;
	unsigned pass;
	int error;

	/* Until the question is on its way. */
	case_begin(TEST_WHOLE, 0U, 0);
	error = kl_window_paste_start(&window, KL_SELECTION_CLIPBOARD, "text/plain", sizeof(taken), &number);
	for (pass = 0; error == 0 && pass < 1000U && question_listener == NULL; pass++) {
		(void)poll(NULL, 0, 1);
		keiui_clipboard_step(&window);
	}

	/* Let go: the question is taken back. */
	expect("let go: the question was asked", question_listener != NULL);
	kl_window_paste_end(&window, number);
	expect("let go: the question is taken back", question_listener == NULL);
	keiui_clipboard_step(&window);
	expect("let go: no input", pasted.kind != KL_WINDOW_PASTE);
	case_end();
}

/* A paste that waits: an owner that wrote everything and lives on. */
static void
case_paste_whole(void)
{
	size_t length;

	case_begin(TEST_WHOLE, 0U, 0);
	length = kl_window_paste(&window, taken, sizeof(taken));
	expect("paste, whole: all the bytes", length == TEST_WHOLE && memcmp(taken, source, TEST_WHOLE) == 0);
	case_end();
}

/* A paste that waits: an owner that died after a part. */
static void
case_paste_part(void)
{
	size_t length;
	unsigned news;

	for (news = 1U; news <= 3U; news++) {
		case_begin(TEST_PART, news, 0);
		length = kl_window_paste(&window, taken, sizeof(taken));
		expect("paste, owner dead: nothing", length == 0U);
		case_end();
	}
}

/* A paste that waits: an owner that stops after a part with the pipe open (two seconds). */
static void
case_paste_silent(void)
{
	size_t length;

	case_begin(TEST_PART, 0U, 1);
	length = kl_window_paste(&window, taken, sizeof(taken));
	expect("paste, owner silent: nothing", length == 0U);
	case_end();
}

/* A paste that waits: what is longer than the buffer is cut, as before. */
static void
case_paste_full(void)
{
	size_t length;

	case_begin(TEST_WHOLE, 0U, 0);
	length = kl_window_paste(&window, taken, 1000U);
	expect("paste, small buffer: cut", length == 1000U && memcmp(taken, source, 1000U) == 0);
	case_end();
}

/* Notes a condition that does not hold. */
static void
expect(
	const char *name,
	int holds)
{
	if (holds) {
		printf("ok   %s\n", name);
		return;
	}

	printf("FAIL %s\n", name);
	failures++;
}
