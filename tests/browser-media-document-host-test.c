/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the document libbrowser makes around a picture, a sound
 * or a video opened by itself: the bytes of the response stand for one fetch,
 * only for the page's own document at its own location; the page's policies
 * judge every other one.  A sound or a video plays from those bytes, takes a
 * click on its controls and says so when it cannot be played.  The view keeps
 * such a page for Back.
 *
 *   browser-media-document-host-test PORT DIRECTORY
 *
 * Run by tests/browser-media-document-host-test.sh, which serves the pictures
 * on 127.0.0.1:PORT, builds the engine and links this program with its
 * objects, and checks in the server's log that nothing refused was asked for.
 * DIRECTORY holds the bytes served (red.png, tone.wav, clip.mp4).  Prints one
 * line per failed check and a summary.
 */

#include "page/page.h"
#include "bind/bind.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* How many times a page is given the chance to do its pending work. */
#define SETTLE_ROUNDS	50

/* How many rounds of 10 milliseconds a media is given to open, and a view to draw it. */
#define MEDIA_ROUNDS	500
#define VIEW_ROUNDS	300

/* What went wrong so far, and of how many checks. */
static unsigned checks;
static unsigned failures;

/* The top of the stack the pages' scripts may use (main's frame), the port the server listens on, and the picture's bytes. */
static const void *stack_top;
static const char *port;
static unsigned char picture[4096];
static size_t picture_length;
static const char *directory_path;
static unsigned char media_bytes[262144];

static void check(int condition, const char *what, const char *detail);
static void read_picture(const char *directory);
static struct page *open_page(const char *location, const char *policy);
static const char *run(struct page *page, const char *script);
static void expect(struct page *page, const char *script, const char *want, const char *what);
static void test_policies(void);
static void test_locations(void);
static struct browser_view *open_view(void);
static void check_red(struct browser_view *view, const char *what);
static void test_back(void);
static void test_post(void);
static size_t read_media(const char *name);
static struct page *open_media(const char *location, const char *type, const void *bytes, size_t length, const char *policy);
static const char *pump_until_known(struct page *page);
static struct dom_element *first_video(struct dom_node *node);
static void test_sound(const char *policy);
static void test_video(void);
static void test_unplayable(void);
static void test_local_sound(void);
static void test_media_view(const char *name, int red);

int
main(
	int argc,
	char **argv)
{
	int error;

	/* The server's port and the directory of the bytes. */
	stack_top = PORTABLE_FRAME_ADDRESS();
	if (argc < 3) {
		fprintf(stderr, "usage: browser-media-document-host-test PORT DIRECTORY\n");
		return 2;
	}
	port = argv[1];
	directory_path = argv[2];
	read_picture(argv[2]);
	setenv("XDG_DATA_HOME", argv[2], 1);
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}

	/* The page's policies, the forms its location may take, and Back. */
	test_policies();
	test_locations();
	test_back();
	test_post();

	/* A sound and a video, under no policy and under one that forbids every fetch. */
	test_sound(NULL);
	test_sound("sandbox allow-scripts; default-src 'none'");
	test_sound("media-src 'none'");
	test_video();
	test_unplayable();
	test_local_sound();
	test_media_view("view.wav", 0);
	test_media_view("view.mp4", 1);

	/* The summary. */
	printf("%u checks, %u failures\n", checks, failures);
	if (failures != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts a check and reports it when it fails. */
static void
check(
	int condition,
	const char *what,
	const char *detail)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: %s: %s\n", what, detail);
}

/* Reads red.png from the directory. */
static void
read_picture(
	const char *directory)
{
	char path[1024];
	FILE *file;

	snprintf(path, sizeof(path), "%s/red.png", directory);
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("FAIL: no %s\n", path);
		exit(2);
	}
	picture_length = fread(picture, 1, sizeof(picture), file);
	fclose(file);
}

/* Makes a page that shows the picture's bytes as the response of a location, under a policy of its headers (NULL: none). */
static struct page *
open_page(
	const char *location,
	const char *policy)
{
	struct page *page;
	char headers[256];
	int error;

	error = page_create(&page, stack_top);
	if (error != 0) {
		printf("FAIL: no page (%d)\n", error);
		exit(2);
	}
	if (policy != NULL) {
		snprintf(headers, sizeof(headers), "Content-Security-Policy: %s\r\n", policy);
		error = page_policy_install(page->window, 200, headers, strlen(headers), location);
		check(error == 0, "the policy installs", policy);
	}
	error = page_load_bytes(page, picture, picture_length, location, "image/png", 9);
	check(error == 0, "the picture's document loads", location);
	return page;
}

/* Runs a script that writes its answer to document.title, and reports the title. */
static const char *
run(
	struct page *page,
	const char *script)
{
	static struct wb_buffer title;
	static uint16_t units[4096];
	size_t length;
	size_t index;
	int round;
	int error;

	length = strlen(script);
	for (index = 0; index < length && index < 4096; index++)
		units[index] = (unsigned char)script[index];
	error = bind_run_script(page->window, units, index, "test");
	check(error == 0, "a script runs", script);
	for (round = 0; round < SETTLE_ROUNDS; round++)
		(void)page_checkpoint(page);
	wb_buffer_release(&title);
	(void)page_title(page, &title);
	return wb_buffer_string(&title);
}

/* Runs a script and compares what it answered. */
static void
expect(
	struct page *page,
	const char *script,
	const char *want,
	const char *what)
{
	const char *got;

	got = run(page, script);
	check(strcmp(got, want) == 0, what, got);
}

/* The page's policies judge every picture but the one the document was made around. */
static void
test_policies(void)
{
	static const char *const policies[] = { "default-src 'none'", "img-src 'none'", "sandbox allow-scripts; default-src 'none'", NULL };
	struct page *page;
	char location[256];
	char script[1024];
	size_t index;

	/* Under each policy the document's own picture is drawn, and no byte of it is left kept. */
	for (index = 0; index < sizeof(policies) / sizeof(policies[0]); index++) {
		snprintf(location, sizeof(location), "http://127.0.0.1:%s/kept.png", port);
		page = open_page(location, policies[index]);
		check(page->given.length == 0 && page->given_location == NULL, "no bytes are left after the load", location);
		expect(page,
		    "var i = document.images; document.title = [i.length, i[0].complete, i[0].naturalWidth, i[0].naturalHeight, document.contentType, document.compatMode].join(' ');",
		    "1 true 40 20 image/png CSS1Compat", "the picture is drawn, with its type");

		/* The same location again is the same entry; another one is asked of the policy. */
		snprintf(script, sizeof(script),
		    "var a = document.createElement('img'); a.src = '%s'; document.body.appendChild(a);"
		    "var b = document.createElement('img'); b.src = '%s?other-%zu'; document.body.appendChild(b);"
		    "document.title = [a.naturalWidth, b.naturalWidth].join(' ');",
		    location, location, index);
		if (policies[index] != NULL)
			expect(page, script, "40 0", "a second element shows the same picture, another location does not");

		/* A CORS mode asks anew, and no byte of the response stands for it. */
		snprintf(script, sizeof(script),
		    "var c = document.createElement('img'); c.crossOrigin = 'anonymous'; c.src = '%s'; document.body.appendChild(c);"
		    "document.title = String(c.naturalWidth);",
		    location);
		if (policies[index] != NULL)
			expect(page, script, "0", "a request of another mode is judged");

		/* A frame's document is judged by its own policy. */
		snprintf(script, sizeof(script),
		    "var f = document.createElement('iframe'); document.body.appendChild(f); var d = f.contentDocument;"
		    "var e = d.createElement('img'); e.src = '%s?frame-%zu'; d.body.appendChild(e);"
		    "document.title = String(e.naturalWidth);",
		    location, index);
		if (policies[index] != NULL)
			expect(page, script, "0", "a frame's picture is judged");

		/* What document.open writes is judged too. */
		snprintf(script, sizeof(script),
		    "document.open(); document.write('<img src=\"%s?opened-%zu\">'); document.close();"
		    "document.title = String(document.images[0].naturalWidth);",
		    location, index);
		if (policies[index] != NULL)
			expect(page, script, "0", "a picture written after document.open is judged");
		page_destroy(page);
	}
}

/* The location with a fragment, a query or credentials is the one the element asks for, so nothing is fetched. */
static void
test_locations(void)
{
	static const char *const forms[] = {
		"http://127.0.0.1:%s/plain.png#part",
		"http://127.0.0.1:%s/query.png?a=1&b=%%22<c>#d",
		"http://someone:secret@127.0.0.1:%s/who.png",
		"http://127.0.0.1:%s/%%22%%3E%%3Cimg%%20x.png",
		"http://127.0.0.1:%s/dir/",
		"http://127.0.0.1:%s/quote\"<b>.png?q=\"<b>\"&amp;",
	};
	struct page *page;
	struct wb_buffer dump;
	char location[256];
	size_t index;
	const char *got;

	for (index = 0; index < sizeof(forms) / sizeof(forms[0]); index++) {
		snprintf(location, sizeof(location), forms[index], port);
		page = open_page(location, "default-src 'none'");
		got = run(page,
		    "var i = document.images; document.title = [i.length, i[0].naturalWidth, document.querySelectorAll('script').length, document.body.childNodes.length].join(' ');");
		check(strcmp(got, "1 40 0 1") == 0, "the picture is drawn at this form of location", location);
		wb_buffer_init(&dump);
		(void)page_dump_dom(page, &dump);
		check(strstr(wb_buffer_string(&dump), "secret") == NULL || strstr(wb_buffer_string(&dump), "<title>\n|       \"secret") == NULL, "no credential in the title", location);
		wb_buffer_release(&dump);
		page_destroy(page);
	}
}

/* Makes a view of 200 by 100 pixels that reads its pages at once. */
static struct browser_view *
open_view(void)
{
	static struct browser_view_options options;
	static struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.stack_base = stack_top;
	options.width = 200;
	options.height = 100;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		exit(2);
	}
	return view;
}

/* Draws a view and checks that the middle of it is the picture's red. */
static void
check_red(
	struct browser_view *view,
	const char *what)
{
	uint32_t *pixels;
	int error;

	pixels = calloc(200 * 100, sizeof(uint32_t));
	if (pixels == NULL)
		exit(2);
	(void)browser_view_settle(view, 5000.0, BROWSER_SETTLE_LAYOUT);
	error = browser_view_draw_pixels(view, pixels, 200, 100, 200 * sizeof(uint32_t));
	check(error == 0, "the view draws", what);
	check((pixels[50 * 200 + 100] & 0xffffffU) == 0xff0000U, "the picture is drawn", what);
	free(pixels);
}

/* A page of a picture stays for Back, drawn again without a request. */
static void
test_back(void)
{
	struct browser_view *view;
	char location[256];
	char other[256];
	int error;

	view = open_view();
	snprintf(location, sizeof(location), "http://127.0.0.1:%s/back.png", port);
	snprintf(other, sizeof(other), "http://127.0.0.1:%s/other.html", port);
	error = browser_view_load(view, location);
	check(error == 0, "the picture opens in a view", location);
	check_red(view, "the picture in a view");
	error = browser_view_follow(view, other);
	check(error == 0, "another page opens", other);
	(void)browser_view_settle(view, 5000.0, BROWSER_SETTLE_LAYOUT);
	error = browser_view_go(view, -1);
	check(error == 0, "Back to the picture", location);
	check_red(view, "Back to the picture");
	browser_view_destroy(view);
}

/* The response of a form's POST is shown from its bytes. */
static void
test_post(void)
{
	struct browser_view *view;
	char location[256];
	int error;

	view = open_view();
	snprintf(location, sizeof(location), "http://127.0.0.1:%s/post.html", port);
	error = browser_view_load(view, location);
	check(error == 0, "the form's page opens", location);
	(void)browser_view_settle(view, 5000.0, BROWSER_SETTLE_LAYOUT);
	/* The program's round carries out where the form goes. */
	browser_view_process(view);
	check_red(view, "a POST's picture");
	browser_view_destroy(view);
}

/* Reads a media file of the directory into media_bytes and reports its length. */
static size_t
read_media(
	const char *name)
{
	char path[1024];
	size_t length;
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s", directory_path, name);
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("FAIL: no %s\n", path);
		exit(2);
	}
	length = fread(media_bytes, 1, sizeof(media_bytes), file);
	fclose(file);
	return length;
}

/* Makes a page that shows bytes as the response of a location with a type, under a policy of its headers (NULL: none). */
static struct page *
open_media(
	const char *location,
	const char *type,
	const void *bytes,
	size_t length,
	const char *policy)
{
	struct page *page;
	char headers[256];
	int error;

	error = page_create(&page, stack_top);
	if (error != 0) {
		printf("FAIL: no page (%d)\n", error);
		exit(2);
	}
	if (policy != NULL) {
		snprintf(headers, sizeof(headers), "Content-Security-Policy: %s\r\n", policy);
		error = page_policy_install(page->window, 200, headers, strlen(headers), location);
		check(error == 0, "the policy installs", policy);
	}
	error = page_load_bytes(page, bytes, length, location, type, strlen(type));
	check(error == 0, "the media's document loads", location);
	return page;
}

/*
 * Draws a page's list (which finds its media) and gives them rounds until the
 * metadata came or the media failed, and reports what the video element says: its readyState, its error's code and
 * whether the message stays hidden.
 */
static const char *
pump_until_known(
	struct page *page)
{
	static const char script[] = "var v = document.querySelector('video'), p = document.querySelector('p');"
	    " document.title = v.readyState + ' ' + (v.error ? v.error.code : 0) + ' ' + (p.hidden ? 'hidden' : 'shown')";
	const char *answer;
	int round;

	answer = "";
	for (round = 0; round < MEDIA_ROUNDS; round++) {
		if (page_layout(page, 400, 300) != 0 || page_paint(page) != 0)
			break;
		(void)page_checkpoint(page);
		page_media_process(page);
		answer = run(page, script);
		if (strcmp(answer, "0 0 hidden") != 0)
			break;
		usleep(10000);
	}
	return answer;
}

/* Finds the first video element under a node. */
static struct dom_element *
first_video(
	struct dom_node *node)
{
	struct dom_node *child;
	struct dom_element *found;

	if (node->type == DOM_ELEMENT && dom_attribute_ascii((struct dom_element *)node, "controls") != NULL)
		return (struct dom_element *)node;
	for (child = node->first_child; child != NULL; child = child->next) {
		found = first_video(child);
		if (found != NULL)
			return found;
	}
	return NULL;
}

/* A sound plays from the response's bytes, draws its controls and takes a click, whatever the page's policy. */
static void
test_sound(
	const char *policy)
{
	const struct img_bitmap *bitmap;
	struct dom_element *video;
	struct page *page;
	char location[256];
	char paused[8];
	const char *answer;
	size_t length;
	int took;

	/* The page of the sound, opened from bytes of an address the server must never be asked for. */
	length = read_media("tone.wav");
	snprintf(location, sizeof(location), "http://127.0.0.1:%s/kept.wav", port);
	page = open_media(location, "audio/wav", media_bytes, length, policy);
	answer = pump_until_known(page);
	check(answer[0] >= '1' && strstr(answer, " 0 hidden") != NULL, "a sound plays from the response", answer);
	check(page->given.length == 0, "the bytes are given up", location);
	expect(page, "document.title = document.querySelector('video').duration > 0.5 ? 'long' : 'short'", "long", "the sound has its length");

	/* The controls, drawn without a picture, take a click. */
	(void)page_layout(page, 400, 300);
	video = first_video(&page->document->node);
	check(video != NULL, "the page has a video element", location);
	bitmap = page_media_bitmap(page, video);
	check(bitmap != NULL && bitmap->width == 300 && bitmap->height == 150, "a sound has a box for its controls", location);
	answer = run(page, "document.title = String(document.querySelector('video').paused)");
	snprintf(paused, sizeof(paused), "%s", answer);
	took = page_media_click(page, video, 200, 150);
	check(took == 1, "the click is taken", location);
	answer = run(page, "document.title = String(document.querySelector('video').paused)");
	check(strcmp(answer, paused) != 0, "the click plays or pauses", answer);
	page_destroy(page);
}

/* A video plays from the response's bytes. */
static void
test_video(void)
{
	struct page *page;
	char location[256];
	const char *answer;
	size_t length;

	length = read_media("clip.mp4");
	snprintf(location, sizeof(location), "http://127.0.0.1:%s/kept.mp4", port);
	page = open_media(location, "video/mp4", media_bytes, length, "default-src 'none'");
	answer = pump_until_known(page);
	check(answer[0] >= '1' && strstr(answer, " 0 hidden") != NULL, "a video plays from the response", answer);
	expect(page, "var v = document.querySelector('video'); document.title = v.videoWidth + 'x' + v.videoHeight", "160x120",
	    "the video has its size");
	page_destroy(page);
}

/* What cannot be played says so. */
static void
test_unplayable(void)
{
	static const char words[] = "plain words that are no video";
	struct page *page;
	char location[256];
	const char *answer;

	snprintf(location, sizeof(location), "http://127.0.0.1:%s/kept-words.mp4", port);
	page = open_media(location, "video/mp4", words, strlen(words), NULL);
	answer = pump_until_known(page);
	check(strcmp(answer, "0 4 shown") == 0, "a text that says it is a video says it cannot be played", answer);
	expect(page, "document.title = document.querySelector('p').textContent", "This file cannot be played: kept-words.mp4 (video/mp4)",
	    "the message names the file");
	page_destroy(page);
}

/* A local sound is read by the element itself, not into the page. */
static void
test_local_sound(void)
{
	struct page *page;
	char path[1024];
	const char *answer;
	int error;

	error = page_create(&page, stack_top);
	if (error != 0) {
		printf("FAIL: no page (%d)\n", error);
		exit(2);
	}
	snprintf(path, sizeof(path), "%s/tone.wav", directory_path);
	error = page_load_file(page, path);
	check(error == 0, "the local sound's document loads", path);
	check(page->given.length == 0, "a local sound is not read into the page", path);
	answer = pump_until_known(page);
	check(answer[0] >= '1' && strstr(answer, " 0 hidden") != NULL, "a local sound plays", answer);
	page_destroy(page);
}

/* A view asks for a media once; a red video is drawn from it. */
static void
test_media_view(
	const char *name,
	int red)
{
	struct browser_view *view;
	uint32_t *pixels;
	uint32_t middle;
	char location[256];
	int drawn;
	int round;
	int error;

	view = open_view();
	snprintf(location, sizeof(location), "http://127.0.0.1:%s/%s", port, name);
	error = browser_view_load(view, location);
	check(error == 0, "the media opens in a view", location);
	pixels = calloc(200 * 100, sizeof(uint32_t));
	if (pixels == NULL)
		exit(2);

	/* The view does its work until the video is drawn, or for a second for a sound. */
	drawn = 0;
	for (round = 0; round < VIEW_ROUNDS && !drawn; round++) {
		browser_view_process(view);
		error = browser_view_draw_pixels(view, pixels, 200, 100, 200 * sizeof(uint32_t));
		middle = pixels[50 * 200 + 100];
		drawn = red && (middle >> 16 & 0xffU) > 200U && (middle >> 8 & 0xffU) < 60U && (middle & 0xffU) < 60U;
		if (!red && round == 100)
			break;
		usleep(10000);
	}
	check(error == 0, "the view draws the media", location);
	if (red)
		check(drawn, "the video is drawn", location);
	free(pixels);
	browser_view_destroy(view);
}
