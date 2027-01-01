/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the frame Display Sink draws as its window changes size
 * (userland/desktop/dispsink/main.c): main runs on events given by a
 * script, with libkeiland, the discovery and the RDP session stubbed.
 * The stubs write and read every word of a frame of the window's size, so
 * that ASan reports a frame larger than its memory, and the allocation that
 * grows the frame can be made to fail.
 *
 *   sh tests/dispsink-canvas-host-test.sh
 *
 * The last line is `dispsink-canvas-host-test: PASS` or `FAIL (N)`.
 */

#define main dispsink_app_main
#include "userland/desktop/dispsink/main.c"
#undef main

/* The window's first size, which the command line asks for. */
#define TEST_WIDTH	200U
#define TEST_HEIGHT	200U

/* What a step of the script does. */
enum step_kind {
	STEP_RESIZE,
	STEP_OFFER,
	STEP_FRAME,
	STEP_END
};

/*
 * One step: the event given to the application, the window's size from then
 * on, whether memory can be had, and how many frames are expected shown.
 */
struct step {
	const char *name;
	enum step_kind kind;
	uint32_t width;
	uint32_t height;
	int refuse;
	unsigned shown;
};

static const struct step steps[] = {
	{"waiting: larger, no memory", STEP_RESIZE, 400U, 300U, 1, 0U},
	{"waiting: the same size, memory again", STEP_RESIZE, 400U, 300U, 0, 1U},
	{"waiting: smaller needs no memory", STEP_RESIZE, 300U, 200U, 1, 1U},
	{"session starts", STEP_OFFER, 300U, 200U, 0, 0U},
	{"session: a frame", STEP_FRAME, 300U, 200U, 0, 1U},
	{"session: larger, no memory", STEP_RESIZE, 640U, 480U, 1, 0U},
	{"session: a frame, still no memory", STEP_FRAME, 640U, 480U, 1, 0U},
	{"session: a frame, memory again", STEP_FRAME, 640U, 480U, 0, 1U},
	{"session: larger again, no memory", STEP_RESIZE, 800U, 600U, 1, 0U},
	{"session ends, still no memory", STEP_END, 800U, 600U, 1, 0U},
	{"waiting: the window told its size", STEP_RESIZE, 800U, 600U, 0, 1U}
};

/* The window, application and session the stubs hand out; only their addresses are used. */
static char stub_window;
static char stub_application;
static char stub_session;

/* The step given last, and how many were given. */
static size_t step_next;

/* The window's size in words, whether memory is refused, and the frames shown in this step. */
static uint32_t window_width = TEST_WIDTH;
static uint32_t window_height = TEST_HEIGHT;
static int refuse_memory;
static unsigned frames_shown;

/* The sum of the words read, kept so that the reading is not left out. */
static volatile uint32_t words_read;

static unsigned test_checks;
static unsigned test_failures;

void *__real_realloc(void *pointer, size_t size);
void *__wrap_realloc(void *pointer, size_t size);

static void check(const char *name, int condition);
static void step_finish(void);

/* Runs the application through the script. */
int
main(void)
{
	char program[] = "dispsink";
	char width[] = "--width=200";
	char height[] = "--height=200";
	char *arguments[] = {program, width, height, NULL};
	int status;

	/* The application, until the script ends and the window is closed. */
	status = dispsink_app_main(3, arguments);
	check("the application ends well", status == 0);
	check("every step was given", step_next == sizeof(steps) / sizeof(steps[0]));

	/* The outcome. */
	printf("dispsink-canvas-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U) {
		printf("dispsink-canvas-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded. */
	printf("dispsink-canvas-host-test: PASS\n");
	return 0;
}

/* Records one check. */
static void
check(
	const char *name,
	int condition)
{
	test_checks++;
	if (!condition) {
		test_failures++;
		printf("FAIL: %s\n", name);
	}
}

/* Checks the frames shown by the step given last. */
static void
step_finish(void)
{
	if (step_next != 0U)
		check(steps[step_next - 1U].name, frames_shown == steps[step_next - 1U].shown);
	frames_shown = 0U;
}

/* Refuses memory while the step says so. */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	if (refuse_memory)
		return NULL;
	return __real_realloc(pointer, size);
}

/* Gives the next step's event, and the window's close after the last. */
int
kl_app_take(
	struct kl_app *app,
	struct kl_app_event *event)
{
	const struct step *step;

	(void)app;

	/* What the last step showed; the first frame is main's own. */
	step_finish();
	memset(event, 0, sizeof(*event));
	event->window = (struct kl_window *)&stub_window;
	event->kind = KL_APP_WINDOW;
	if (step_next == sizeof(steps) / sizeof(steps[0])) {
		event->input.kind = KL_WINDOW_CLOSE;
		return 1;
	}

	/* The step. */
	step = &steps[step_next++];
	window_width = step->width;
	window_height = step->height;
	refuse_memory = step->refuse;
	if (step->kind == STEP_RESIZE) {
		event->input.kind = KL_WINDOW_RESIZE;
		return 1;
	}

	event->kind = KL_APP_POST;
	if (step->kind == STEP_OFFER)
		event->code = DISPSINK_POST_OFFER;
	if (step->kind == STEP_FRAME)
		event->code = RDP_APP_POST_FRAME;
	if (step->kind == STEP_END)
		event->code = RDP_APP_POST_END;
	return 1;
}

/* Reads every word of a frame of the window's size. */
int
kl_window_present(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride)
{
	size_t index;
	size_t count;

	(void)window;
	check("the stride is the window's width", stride == window_width);
	count = (size_t)window_width * (size_t)window_height;
	for (index = 0U; index < count; index++)
		words_read += pixels[index];
	frames_shown++;
	return 0;
}

int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	(void)window;
	*width = window_width;
	*height = window_height;
	return 0;
}

/* Keeps the pixels and the size, and fills them all. */
int
kl_canvas_init(
	struct kl_canvas *canvas,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	memset(canvas, 0, sizeof(*canvas));
	canvas->pixels = pixels;
	canvas->stride = stride;
	canvas->width = width;
	canvas->height = height;
	return 0;
}

void
kl_canvas_fill(
	struct kl_canvas *canvas,
	const struct kl_rect *rectangle,
	kl_color color)
{
	size_t index;
	size_t count;

	(void)rectangle;
	count = canvas->stride * (size_t)canvas->height;
	for (index = 0U; index < count; index++)
		canvas->pixels[index] = color;
}

/* A remote picture of 64 by 48 words. */
int
rdp_app_session_frame_size(
	struct rdp_app_session *session,
	uint32_t *width,
	uint32_t *height)
{
	(void)session;
	*width = 64U;
	*height = 48U;
	return 1;
}

int
rdp_app_session_copy_frame(
	struct rdp_app_session *session,
	uint32_t *pixels,
	uint32_t width,
	uint32_t height)
{
	(void)session;
	memset(pixels, 0x55, (size_t)width * (size_t)height * sizeof(*pixels));
	return 1;
}

int
rdp_app_session_start(
	struct kl_app *app,
	struct kl_window *window,
	const struct rdp_app_target *target,
	struct rdp_app_session **session)
{
	(void)app;
	(void)window;
	(void)target;
	*session = (struct rdp_app_session *)&stub_session;
	return 0;
}

/* What the script does not reach, or whose outcome does not matter here. */
int dispsink_identity(uint8_t id[NETDISP_DEVICE_ID_LEN]) { memset(id, 1, NETDISP_DEVICE_ID_LEN); return 0; }
struct kl_app *kl_app_open(const struct kl_app_options *o) { (void)o; return (struct kl_app *)&stub_application; }
void kl_app_close(struct kl_app *a) { (void)a; }
struct kl_window *kl_app_window_create(struct kl_app *a, const struct kl_window_options *o) { (void)a; (void)o; return (struct kl_window *)&stub_window; }
void kl_window_close(struct kl_window *w) { (void)w; }
int kl_app_dispatch(struct kl_app *a, int t) { (void)a; (void)t; return 0; }
int kl_app_post(struct kl_app *a, uint32_t c, void *d) { (void)a; (void)c; (void)d; return 0; }
void kl_window_set_cursor_hidden(struct kl_window *w, int h) { (void)w; (void)h; }
void kl_window_set_fullscreen(struct kl_window *w, int f) { (void)w; (void)f; }
int kl_window_fullscreen(const struct kl_window *w) { (void)w; return 0; }
void kl_canvas_release(struct kl_canvas *c) { (void)c; }
void kl_canvas_round(struct kl_canvas *c, float x, float y, float w, float h, float r, uint32_t col) { (void)c; (void)x; (void)y; (void)w; (void)h; (void)r; (void)col; }
void kl_canvas_round_border(struct kl_canvas *c, float x, float y, float w, float h, float r, float t, uint32_t col) { (void)c; (void)x; (void)y; (void)w; (void)h; (void)r; (void)t; (void)col; }
int kl_text_open(struct kl_text *t, const char *p, const char *f) { (void)t; (void)p; (void)f; return -1; }
void kl_text_close(struct kl_text *t) { (void)t; }
int kl_text_draw_fit(struct kl_text *t, struct kl_canvas *c, int x, int y, const char *s, unsigned px, int b, int mw, uint32_t col) { (void)t; (void)c; (void)x; (void)y; (void)s; (void)px; (void)b; (void)mw; (void)col; return 0; }
int rdp_evdev_to_scancode(uint32_t e, uint16_t *s, uint16_t *f) { (void)e; (void)s; (void)f; return 0; }
void rdp_app_session_stop(struct rdp_app_session *s) { (void)s; }
void rdp_app_session_send_key(struct rdp_app_session *s, uint16_t sc, uint16_t fl) { (void)s; (void)sc; (void)fl; }
void rdp_app_session_send_mouse(struct rdp_app_session *s, uint16_t fl, uint16_t x, uint16_t y) { (void)s; (void)fl; (void)x; (void)y; }
void rdp_app_session_request_resize(struct rdp_app_session *s, uint32_t w, uint32_t h) { (void)s; (void)w; (void)h; }
int kl_mutex_init(struct kl_mutex *m) { (void)m; return 0; }
void kl_mutex_destroy(struct kl_mutex *m) { (void)m; }
void kl_mutex_lock(struct kl_mutex *m) { (void)m; }
void kl_mutex_unlock(struct kl_mutex *m) { (void)m; }
int kl_thread_start(const struct kl_thread_options *o, struct kl_thread **t) { (void)o; *t = NULL; return 0; }
int kl_thread_join(struct kl_thread *t) { (void)t; return 0; }
int kl_address_parse(const char *s, uint16_t p, struct kl_address *a) { (void)s; (void)p; (void)a; return -1; }
void kl_address_any(unsigned f, uint16_t p, struct kl_address *a) { (void)f; (void)p; memset(a, 0, sizeof(*a)); }
int kl_socket_open(unsigned f, unsigned k, unsigned l, struct kl_socket **s) { (void)f; (void)k; (void)l; *s = NULL; return 0; }
void kl_socket_close(struct kl_socket *s) { (void)s; }
int kl_socket_set_option(struct kl_socket *s, unsigned o, int v) { (void)s; (void)o; (void)v; return 0; }
int kl_socket_bind(struct kl_socket *s, const struct kl_address *a) { (void)s; (void)a; return 0; }
int kl_socket_local_address(const struct kl_socket *s, struct kl_address *a) { (void)s; memset(a, 0, sizeof(*a)); return 0; }
int kl_socket_send_to(struct kl_socket *s, const void *d, size_t n, const struct kl_address *a, size_t *t) { (void)s; (void)d; (void)n; (void)a; *t = 0U; return 0; }
int kl_socket_receive_from(struct kl_socket *s, void *d, size_t n, struct kl_address *a, size_t *t) { (void)s; (void)d; (void)n; (void)a; *t = 0U; return -1; }
int kl_socket_poll(struct kl_socket_wait *w, size_t n, int t, size_t *r) { (void)w; (void)n; (void)t; *r = 0U; return -1; }
int kl_socket_waker_open(struct kl_socket_waker **w) { *w = NULL; return 0; }
void kl_socket_waker_close(struct kl_socket_waker *w) { (void)w; }
void kl_socket_waker_ring(struct kl_socket_waker *w) { (void)w; }
int netdisp_generate_keypair(uint8_t s[NETDISP_KEY_LEN], uint8_t p[NETDISP_KEY_LEN], uint8_t n[NETDISP_NONCE_LEN]) { (void)s; (void)p; (void)n; return 0; }
void netdisp_fingerprint_hex(const uint8_t p[NETDISP_KEY_LEN], const uint8_t n[NETDISP_NONCE_LEN], char o[10]) { (void)p; (void)n; o[0] = '\0'; }
void netdisp_sanitize_name(const char *i, char o[NETDISP_MAX_NAME_LEN + 1U], uint8_t *n) { (void)i; o[0] = '\0'; *n = 0U; }
int netdisp_adv_encode(const struct netdisp_adv *a, uint8_t *o, size_t c, size_t *n) { (void)a; (void)o; (void)c; *n = 0U; return -1; }
int netdisp_offer_decrypt(const uint8_t *r, size_t n, const uint8_t i[NETDISP_DEVICE_ID_LEN], const uint8_t s[NETDISP_KEY_LEN], const uint8_t p[NETDISP_KEY_LEN], const uint8_t o[NETDISP_NONCE_LEN], struct netdisp_offer_plain *out) { (void)r; (void)n; (void)i; (void)s; (void)p; (void)o; (void)out; return -1; }
void OPENSSL_cleanse(void *p, size_t n) { memset(p, 0, n); }
