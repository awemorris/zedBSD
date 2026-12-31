/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the storage keys of IndexedDB (page/indexed-key.c): the
 * fixed samples, the sites of URLs, and the key of each window of real pages
 * with frames of their own origin, of a subdomain, of another port, of another
 * site, of one site with another between, sandboxed, of data: URLs, under an
 * IP address, and in and under a local file.
 *
 * The pages are opened twice.  In a view of the caller's thread every frame is
 * of one agent, and the test walks the page's windows itself.  In a view of
 * its own threads the frames of another origin have agents of their own: each
 * document starts a worker, and the key is taken on the window's thread from
 * the wrapped page_window_ancestor_origins the view calls then.  Each key is
 * also asked with the way up cut, which must fail.  A frame of this agent is
 * asked again with its top-level window's origin made opaque for the moment (no
 * page can put a web frame under a document of an opaque origin yet).  Every
 * key that may be written is put to the form check of the store on disk.
 *
 *   browser-indexed-origin-host-test SAMPLES FILETOP PORT OTHERPORT
 *
 * Run from the repository's root by tests/browser-indexed-origin-host-test.sh,
 * which serves the pages.  The names ending in ".test" are the loopback's
 * (the wrapped getaddrinfo).  Prints one line per failed check and PASS.
 */

#include "base/base.h"
#include "bind/internal.h"
#include "dom/dom.h"
#include "net/net.h"
#include "page/page.h"
#include "storage/indexed-site.h"
#include "storage/queue.h"
#include "vm/vm.h"
#include "tests/browser-storage-crash.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>

#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The size the view is drawn at, and how long the documents of a page may take, in seconds. */
#define VIEW_WIDTH	400
#define VIEW_HEIGHT	300
#define WAIT_SECONDS	60

/* The most documents looked at, and pages held, at once. */
#define LOOKS		32U
#define PAGES		128U

/* Counts a failed check and says where it was. */
#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			failures++; \
			printf("FAIL: line %d: %s\n", __LINE__, #condition); \
			fflush(stdout); \
		} \
	} while (0)

/*
 * What one document's window answered: the name its URL carries, the key or
 * the error, whether the key is for memory alone, what it answered with the
 * way up cut, and (a frame of this agent only) under a top of an opaque origin.
 */
struct look {
	char who[32];
	char key[256];
	int memory;
	int error;
	int cut_error;
	size_t cut_length;
	char opaque_key[256];
	int opaque_memory;
	int opaque_error;
};

/* The documents looked at, in the order first seen, under look_lock. */
static struct look looks[LOOKS];
static size_t look_count;
static pthread_mutex_t look_lock = PTHREAD_MUTEX_INITIALIZER;

/* The pages there are (page_create and page_destroy wrapped), under look_lock. */
static struct page *pages[PAGES];
static size_t page_count;

/* Whether the worker's call takes the keys (a view of its own threads). */
static int hooked;

/* The failed checks, and the pixels the view is drawn into. */
static int failures;
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];

/* The two ports the pages are served on. */
static const char *port;
static const char *other_port;

int __real_page_window_ancestor_origins(struct page *page, struct bind_window *window, struct wb_buffer *out);
int __wrap_page_window_ancestor_origins(struct page *page, struct bind_window *window, struct wb_buffer *out);
int __real_page_create(struct page **page, void *stack_base);
int __wrap_page_create(struct page **page, void *stack_base);
void __real_page_destroy(struct page *page);
void __wrap_page_destroy(struct page *page);
int __real_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **list);
int __wrap_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **list);

static void check_samples(const char *path, struct wb_idb_store *store);
static void check_sites(struct wb_idb_store *store);
static void check_form(struct wb_idb_store *store, const char *key, int accepted);
static void check_pages(const char *filetop, int own_threads, struct wb_idb_store *store, void *stack_base);
static void check_look(const char *who, const char *key, int memory, int error, struct wb_idb_store *store);
static void check_memory_key(const char *got, const char *prefix);
static void check_opaque_top(const char *who, const char *origin, char *key, size_t size);
static void load_until(struct browser_view *view, const char *url, const char *const *whos, size_t count);
static void look_at_pages(void);
static void look_window(struct page *page, struct bind_window *window);
static int look_name(struct page *page, struct bind_window *window, char *who, size_t size);
static struct look *look_find(const char *who);
static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);

int
main(
	int argc,
	char **argv)
{
	struct wb_crash_store *disk;
	struct wb_storage_queue *queue;
	struct wb_idb_store *store;
	enum wb_idb_result opened;
	void *stack_base;
	int error;

	/* Each line is out as it is written, so that a run that stops is read. */
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* The engine's threads, and the arguments. */
	stack_base = PORTABLE_FRAME_ADDRESS();
	if (argc != 5)
		return 2;
	port = argv[3];
	other_port = argv[4];
	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 2;

	/* A store on a disk of the test's own, whose form check the keys are put to. */
	error = wb_crash_store_create(&disk);
	if (error != 0)
		return 2;
	error = wb_storage_queue_open(wb_crash_store_calls(), disk, &queue);
	if (error != 0)
		return 2;
	opened = wb_idb_store_open(queue, NULL, &store);
	if (opened != WB_IDB_OK)
		return 2;

	/* The samples, the sites, and the windows of pages in both kinds of view. */
	check_samples(argv[1], store);
	check_sites(store);
	check_pages(argv[2], 0, store, stack_base);
	check_pages(argv[2], 1, store, stack_base);

	/* Lets the store go. */
	wb_idb_store_close(store);
	wb_storage_queue_close(queue);
	wb_crash_store_destroy(disk);

	/* Reports a failure. */
	if (failures != 0)
		return 1;

	/* Succeeded: every check held. */
	printf("PASS\n");
	return 0;
}

/* Takes the key of the window a worker is started for, then answers as the engine does. */
int
__wrap_page_window_ancestor_origins(
	struct page *page,
	struct bind_window *window,
	struct wb_buffer *out)
{
	int error;

	/* Only where the frames are on threads of their own. */
	if (hooked)
		look_window(page, window);
	error = __real_page_window_ancestor_origins(page, window, out);
	return error;
}

/* Notes each page made. */
int
__wrap_page_create(
	struct page **page,
	void *stack_base)
{
	int error;

	/* The page, then its place in the list. */
	error = __real_page_create(page, stack_base);
	if (error != 0)
		return error;
	pthread_mutex_lock(&look_lock);
	if (page_count < PAGES)
		pages[page_count++] = *page;
	pthread_mutex_unlock(&look_lock);

	/* Succeeded: the page is listed. */
	return 0;
}

/* Forgets a page that goes. */
void
__wrap_page_destroy(
	struct page *page)
{
	size_t index;

	/* Takes it off the list. */
	pthread_mutex_lock(&look_lock);
	for (index = 0; index < page_count; index++) {
		if (pages[index] == page) {
			pages[index] = pages[--page_count];
			break;
		}
	}
	pthread_mutex_unlock(&look_lock);
	__real_page_destroy(page);
}

/* Gives the loopback for every name ending in ".test". */
int
__wrap_getaddrinfo(
	const char *node,
	const char *service,
	const struct addrinfo *hints,
	struct addrinfo **list)
{
	size_t length;
	int other;
	int status;

	/* The test's own names are this machine's. */
	length = node != NULL ? strlen(node) : 0;
	other = 1;
	if (length > 5U)
		other = strcmp(node + length - 5U, ".test");
	if (other == 0)
		node = "127.0.0.1";
	status = __real_getaddrinfo(node, service, hints, list);
	return status;
}

/* Checks the fixed samples: each line's origin and top site give its key, byte for byte. */
static void
check_samples(
	const char *path,
	struct wb_idb_store *store)
{
	struct wb_buffer key;
	FILE *file;
	char line[512];
	char name[64];
	char origin[128];
	char top[128];
	char expected[256];
	const char *top_site;
	char *read;
	int fields;
	int same;
	int error;
	int lines;

	file = fopen(path, "r");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	wb_buffer_init(&key);
	lines = 0;

	/* Each sample in turn. */
	for (;;) {
		read = fgets(line, sizeof(line), file);
		if (read == NULL)
			break;
		if (line[0] == '#' || line[0] == '\n')
			continue;
		fields = sscanf(line, "%63s %127s %127s %255s", name, origin, top, expected);
		CHECK(fields == 4);
		if (fields != 4)
			break;
		top_site = top;
		same = strcmp(top, "-");
		if (same == 0)
			top_site = NULL;
		error = page_indexed_key_text(origin, top_site, &key);
		CHECK(error == 0);
		same = strcmp(wb_buffer_string(&key), expected);
		CHECK(same == 0);
		check_form(store, wb_buffer_string(&key), 1);
		lines++;
	}
	CHECK(lines == 5);

	wb_buffer_release(&key);
	fclose(file);
}

/*
 * Checks the sites of URLs, that net_site_same finds two URLs of one site just
 * when their sites' texts are one, and the origins the keys begin with.
 */
static void
check_sites(
	struct wb_idb_store *store)
{
	static const struct {
		const char *url;
		const char *site;	/* NULL: of no site (ENOENT) */
		const char *origin;	/* NULL: not looked at */
	} cases[] = {
		{ "http://a.example:8080/x", "http://a.example", "http://a.example:8080" },
		{ "http://a.example:81/", "http://a.example", "http://a.example:81" },
		{ "https://docs.a.example:8443/", "https://a.example", "https://docs.a.example:8443" },
		{ "https://b.example/", "https://b.example", "https://b.example" },
		{ "ws://chat.a.example/", "http://a.example", NULL },
		{ "wss://a.example:444/", "https://a.example", NULL },
		{ "HTTPS://WWW.A.EXAMPLE:443/", "https://a.example", "https://www.a.example" },
		{ "http://127.0.0.1:81/", "http://127.0.0.1", "http://127.0.0.1:81" },
		{ "http://192.0.2.1/", "http://192.0.2.1", "http://192.0.2.1" },
		{ "http://[::1]:8000/", "http://[::1]", "http://[::1]:8000" },
		{ "https://a.co.uk/", "https://a.co.uk", "https://a.co.uk" },
		{ "https://x.y.a.co.uk/", "https://a.co.uk", "https://x.y.a.co.uk" },
		{ "https://b.co.uk/", "https://b.co.uk", NULL },
		{ "https://co.uk/", "https://co.uk", "https://co.uk" },
		{ "https://github.io/", "https://github.io", "https://github.io" },
		{ "https://x.y.github.io/", "https://y.github.io", "https://x.y.github.io" },
		{ "https://z.github.io/", "https://z.github.io", NULL },
		{ "https://www.\xe6\x97\xa5\xe6\x9c\xac.jp/", "https://xn--wgv71a.jp", "https://www.xn--wgv71a.jp" },
		{ "file:///tmp/a.html", NULL, NULL },
		{ "data:text/plain,x", NULL, NULL },
	};
	struct net_url urls[sizeof(cases) / sizeof(cases[0])];
	struct wb_buffer sites[sizeof(cases) / sizeof(cases[0])];
	struct bind_origin origin;
	struct wb_buffer key;
	size_t count;
	size_t index;
	size_t other;
	int error;
	int same;
	int texts;

	count = sizeof(cases) / sizeof(cases[0]);
	wb_buffer_init(&key);

	/* Each URL's site and origin. */
	for (index = 0; index < count; index++) {
		wb_buffer_init(&sites[index]);
		memset(&urls[index], 0, sizeof(urls[index]));
		error = net_url_parse(cases[index].url, strlen(cases[index].url), NULL, &urls[index]);
		CHECK(error == 0);
		error = net_site_text(&urls[index], &sites[index]);
		if (cases[index].site == NULL) {
			CHECK(error == ENOENT);
			CHECK(sites[index].length == 0);
			continue;
		}
		CHECK(error == 0);
		same = strcmp(wb_buffer_string(&sites[index]), cases[index].site);
		if (same != 0)
			printf("site of %s: %s\n", cases[index].url, wb_buffer_string(&sites[index]));
		CHECK(same == 0);
		if (cases[index].origin == NULL)
			continue;

		/* The origin, alone and under another site, has the form of the disk. */
		error = bind_origin_of_url(&urls[index], &origin);
		CHECK(error == 0);
		same = strcmp(origin.text, cases[index].origin);
		if (same != 0)
			printf("origin of %s: %s\n", cases[index].url, origin.text);
		CHECK(same == 0);
		error = page_indexed_key_text(origin.text, NULL, &key);
		CHECK(error == 0);
		check_form(store, wb_buffer_string(&key), 1);
		error = page_indexed_key_text(origin.text, wb_buffer_string(&sites[index]), &key);
		CHECK(error == 0);
		check_form(store, wb_buffer_string(&key), 1);
	}

	/* The comparison of two sites is the comparison of their texts. */
	for (index = 0; index < count; index++) {
		for (other = 0; other < count; other++) {
			if (cases[index].site == NULL || cases[other].site == NULL)
				continue;
			same = net_site_same(cases[index].url, &urls[other]);
			texts = strcmp(wb_buffer_string(&sites[index]), wb_buffer_string(&sites[other]));
			if (same != (texts == 0))
				printf("same site of %s and %s: %d\n", cases[index].url, cases[other].url, same);
			CHECK(same == (texts == 0));
		}
	}

	/* A key of a top without a site is not of a form the disk takes. */
	check_form(store, "http://a.test^view:7", 0);

	for (index = 0; index < count; index++) {
		net_url_release(&urls[index]);
		wb_buffer_release(&sites[index]);
	}
	wb_buffer_release(&key);
}

/* Puts a key to the form check of the store on disk. */
static void
check_form(
	struct wb_idb_store *store,
	const char *key,
	int accepted)
{
	struct wb_idb_site *site;
	enum wb_idb_result result;

	result = wb_idb_site_open(store, (const unsigned char *)key, strlen(key), &site);
	if ((result == WB_IDB_OK) != accepted)
		printf("form of %s: %d\n", key, (int)result);
	CHECK((result == WB_IDB_OK) == accepted);
}

/* Opens the pages in a view and checks the key of each window. */
static void
check_pages(
	const char *filetop,
	int own_threads,
	struct wb_idb_store *store,
	void *stack_base)
{
	static const char *const top_whos[] = { "top", "same", "sub", "port", "other", "mid", "through", "sandbox", "data" };
	static const char *const ip_whos[] = { "iptop", "underip" };
	static const char *const data_whos[] = { "datatop" };
	static const char *const file_whos[] = { "filetop", "filechild", "underfile", "sameunderfile", "otherunderfile" };
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct browser_view *view;
	char url[1024];
	char one[256];
	char two[256];
	char first[256];
	char second[256];
	const char *kind;
	int same;
	int error;

	/* A view, of the caller's thread or of its own. */
	kind = own_threads ? "own threads" : "caller's thread";
	printf("== %s\n", kind);
	memset(&callbacks, 0, sizeof(callbacks));
	memset(&options, 0, sizeof(options));
	memset(&fonts, 0, sizeof(fonts));
	callbacks.console = console_cb;
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = own_threads ? BROWSER_THREADING_OWN : BROWSER_THREADING_CALLER;
	look_count = 0;
	hooked = own_threads;
	error = browser_view_create(&options, &view);
	CHECK(error == 0);
	if (error != 0)
		return;

	/* The page with every kind of frame. */
	snprintf(url, sizeof(url), "http://a.test:%s/top?who=top", port);
	load_until(view, url, top_whos, sizeof(top_whos) / sizeof(top_whos[0]));
	snprintf(one, sizeof(one), "http://a.test:%s", port);
	check_look("top", one, 0, 0, store);
	check_look("same", one, 0, 0, store);
	snprintf(one, sizeof(one), "http://sub.a.test:%s", port);
	check_look("sub", one, 0, 0, store);
	snprintf(one, sizeof(one), "http://a.test:%s", other_port);
	check_look("port", one, 0, 0, store);
	snprintf(one, sizeof(one), "http://b.test:%s^http://a.test", port);
	check_look("other", one, 0, 0, store);
	check_look("mid", one, 0, 0, store);
	snprintf(one, sizeof(one), "http://a.test:%s^http://a.test", port);
	check_look("through", one, 0, 0, store);
	check_look("sandbox", "", 0, EACCES, store);
	check_look("data", "", 0, EACCES, store);

	/* A frame of this agent under a top of an opaque origin has a key for memory alone, with a number of its page. */
	snprintf(one, sizeof(one), "http://a.test:%s", port);
	check_opaque_top("same", one, first, sizeof(first));
	if (!own_threads) {
		snprintf(two, sizeof(two), "http://b.test:%s", port);
		check_opaque_top("other", two, second, sizeof(second));
		check_opaque_top("through", one, second, sizeof(second));
	}

	/* The number is never met again: the same page once more has another. */
	look_count = 0;
	load_until(view, url, top_whos, sizeof(top_whos) / sizeof(top_whos[0]));
	check_opaque_top("same", one, second, sizeof(second));
	same = strcmp(first, second);
	CHECK(same != 0);

	/* A top-level page of an IP address. */
	look_count = 0;
	snprintf(url, sizeof(url), "http://127.0.0.1:%s/ip?who=iptop", port);
	load_until(view, url, ip_whos, 2U);
	snprintf(one, sizeof(one), "http://127.0.0.1:%s", port);
	check_look("iptop", one, 0, 0, store);
	snprintf(two, sizeof(two), "http://a.test:%s^http://127.0.0.1", port);
	check_look("underip", two, 0, 0, store);

	/* A top-level data: page keeps nothing. */
	look_count = 0;
	snprintf(url, sizeof(url), "data:text/html,%%3C!--who=datatop--%%3E%%3Cscript%%3Etry%%7Bnew%%20Worker('data:text/javascript,')%%7Dcatch(e)%%7B%%7D%%3C/script%%3E");
	load_until(view, url, data_whos, 1U);
	check_look("datatop", "", 0, EACCES, store);

	/*
	 * A local file, with a local file and a web page in frames, and web frames inside the web one.  Those are of agents
	 * of their own in a view of its own threads, told of the local file only as "null": their keys are for memory alone.
	 */
	look_count = 0;
	load_until(view, filetop, file_whos, 5U);
	check_look("filetop", "file://", 0, 0, store);
	check_look("filechild", "file://", 0, 0, store);
	snprintf(one, sizeof(one), "http://a.test:%s^file://", port);
	check_look("underfile", one, 0, 0, store);
	if (own_threads) {
		snprintf(one, sizeof(one), "http://a.test:%s^view:", other_port);
		check_look("sameunderfile", one, 1, 0, store);
		snprintf(one, sizeof(one), "http://b.test:%s^view:", port);
		check_look("otherunderfile", one, 1, 0, store);
	} else {
		snprintf(one, sizeof(one), "http://a.test:%s^file://", other_port);
		check_look("sameunderfile", one, 0, 0, store);
		snprintf(one, sizeof(one), "http://b.test:%s^file://", port);
		check_look("otherunderfile", one, 0, 0, store);
	}

	hooked = 0;
	browser_view_destroy(view);
}

/*
 * Checks what a document answered: the key (for one for memory alone, what it
 * begins with, digits following), and that it fails with the way up cut.
 */
static void
check_look(
	const char *who,
	const char *key,
	int memory,
	int error,
	struct wb_idb_store *store)
{
	struct look *look;
	int same;

	look = look_find(who);
	if (look == NULL) {
		printf("FAIL: no window of %s\n", who);
		failures++;
		return;
	}
	if (memory) {
		check_memory_key(look->key, key);
		same = 0;
	} else {
		same = strcmp(look->key, key);
	}
	if (same != 0 || look->memory != memory || look->error != error)
		printf("FAIL: %s: key \"%s\" memory %d error %d, not \"%s\" %d %d\n", who, look->key, look->memory, look->error, key, memory, error);
	CHECK(same == 0);
	CHECK(look->memory == memory);
	CHECK(look->error == error);

	/* With the way up cut there is no key; an opaque origin is refused before the way is walked. */
	if (error == EACCES) {
		CHECK(look->cut_error == EACCES);
	} else {
		if (look->cut_error != ENOENT)
			printf("FAIL: %s cut: error %d\n", who, look->cut_error);
		CHECK(look->cut_error == ENOENT);
	}
	CHECK(look->cut_length == 0);

	/* A key that may be written has the form the disk takes; one for memory does not. */
	if (look->error == 0)
		check_form(store, look->key, !look->memory);
}

/* Checks a key for memory alone: what it begins with, and only digits after. */
static void
check_memory_key(
	const char *got,
	const char *prefix)
{
	size_t length;
	size_t digits;
	int same;

	length = strlen(prefix);
	same = strncmp(got, prefix, length);
	digits = 0;
	if (same == 0)
		digits = strspn(got + length, "0123456789");
	if (digits == 0 || got[length + digits] != '\0') {
		printf("FAIL: key \"%s\" is not %s and a number\n", got, prefix);
		failures++;
	}
}

/*
 * Checks what a frame of this agent answered with its top-level window's origin
 * made opaque, and keeps that key.
 */
static void
check_opaque_top(
	const char *who,
	const char *origin,
	char *key,
	size_t size)
{
	struct look *look;
	char prefix[256];

	key[0] = '\0';
	look = look_find(who);
	CHECK(look != NULL);
	if (look == NULL)
		return;
	CHECK(look->opaque_error == 0);
	CHECK(look->opaque_memory == 1);
	snprintf(prefix, sizeof(prefix), "%s^view:", origin);
	check_memory_key(look->opaque_key, prefix);
	snprintf(key, size, "%s", look->opaque_key);
}

/* Loads a URL (NULL: none) and draws the view until a window of each name has answered. */
static void
load_until(
	struct browser_view *view,
	const char *url,
	const char *const *whos,
	size_t count)
{
	struct look *look;
	time_t end;
	time_t now;
	size_t index;
	size_t found;
	int settle;
	int error;

	if (url != NULL)
		(void)browser_view_load(view, url);
	now = time(NULL);
	end = now + WAIT_SECONDS;
	settle = 0;

	/* Round after round; a few more once every name is there, so that late documents are in. */
	while (now <= end && settle < 40) {
		browser_view_process(view);
		error = browser_view_render_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, (size_t)VIEW_WIDTH * sizeof(uint32_t));
		if (error == 0)
			browser_view_presented(view, 0U);
		usleep(5000);
		if (!hooked)
			look_at_pages();
		found = 0;
		for (index = 0; index < count; index++) {
			look = look_find(whos[index]);
			if (look != NULL)
				found++;
		}
		if (found == count)
			settle++;
		now = time(NULL);
	}
	fflush(stdout);
}

/* Looks at every window of every page (all on this thread). */
static void
look_at_pages(void)
{
	struct bind_window *window;
	size_t index;

	/* Each page's own window, then its frames'. */
	for (index = 0; index < page_count; index++) {
		if (pages[index]->window == NULL)
			continue;
		look_window(pages[index], pages[index]->window);
		for (window = pages[index]->windows; window != NULL; window = window->list_next)
			look_window(pages[index], window);
	}
}

/* Takes what a window answers, as it is and with the way up cut. */
static void
look_window(
	struct page *page,
	struct bind_window *window)
{
	struct bind_window *root;
	struct wb_buffer key;
	struct wb_buffer cut;
	struct wb_buffer under;
	struct bind_origin kept;
	struct bind_origin alone;
	struct look made;
	struct look *found;
	size_t length;
	int detached;
	int memory;
	int named;
	int other;

	/* Only a live document whose URL carries a name. */
	if (window->detached || window->document == NULL)
		return;
	memset(&made, 0, sizeof(made));
	named = look_name(page, window, made.who, sizeof(made.who));
	if (!named)
		return;

	wb_buffer_init(&key);
	wb_buffer_init(&cut);
	wb_buffer_init(&under);
	made.error = page_window_indexed_key(page, window, &key, &made.memory);
	snprintf(made.key, sizeof(made.key), "%s", wb_buffer_string(&key));

	/* The way up cut: the frame's top-level window taken out, or what a frame of another agent was told forgotten. */
	root = window;
	while (root->frame != NULL && root->frame->node.document->view != NULL)
		root = root->frame->node.document->view;
	if (root->remote_framed) {
		length = page->embedder_origins.length;
		page->embedder_origins.length = 0;
		made.cut_error = page_window_indexed_key(page, window, &cut, &memory);
		page->embedder_origins.length = length;
	} else {
		detached = root->detached;
		root->detached = 1;
		made.cut_error = page_window_indexed_key(page, window, &cut, &memory);
		root->detached = detached;
	}
	made.cut_length = cut.length;

	/* A frame of this agent once more, its top-level window's origin made opaque for the moment. */
	if (!root->remote_framed && root != window) {
		kept = *bind_window_origin(root);
		bind_origin_opaque(&alone);
		bind_window_set_origin(root, &alone);
		made.opaque_error = page_window_indexed_key(page, window, &under, &made.opaque_memory);
		bind_window_set_origin(root, &kept);
		snprintf(made.opaque_key, sizeof(made.opaque_key), "%s", wb_buffer_string(&under));
	}
	wb_buffer_release(&under);
	wb_buffer_release(&key);
	wb_buffer_release(&cut);

	/* Keeps the last answer of the name. */
	pthread_mutex_lock(&look_lock);
	found = NULL;
	for (length = 0; length < look_count; length++) {
		other = strcmp(looks[length].who, made.who);
		if (other == 0)
			found = &looks[length];
	}
	if (found == NULL && look_count < LOOKS)
		found = &looks[look_count++];
	if (found != NULL)
		*found = made;
	pthread_mutex_unlock(&look_lock);
}

/* Reads the name after "who=" in the URL of a window's document (the page's own: the page's location); 0 when there is none. */
static int
look_name(
	struct page *page,
	struct bind_window *window,
	char *who,
	size_t size)
{
	struct wb_buffer url;
	const char *start;
	size_t length;
	int error;

	wb_buffer_init(&url);
	error = 0;
	if (window == page->window && page->base != NULL)
		error = wb_buffer_append_string(&url, page->base);
	else if (window->document->resource_url != NULL)
		error = vm_string_to_utf8(window->document->resource_url, &url);
	start = NULL;
	if (error == 0)
		start = strstr(wb_buffer_string(&url), "who=");
	length = 0;
	if (start != NULL) {
		start += 4;
		length = strspn(start, "abcdefghijklmnopqrstuvwxyz0123456789");
	}
	if (length != 0 && length < size) {
		memcpy(who, start, length);
		who[length] = '\0';
	} else {
		length = 0;
	}
	wb_buffer_release(&url);
	return length != 0;
}

/* The answer of a name, or NULL. */
static struct look *
look_find(
	const char *who)
{
	struct look *found;
	size_t index;
	int other;

	found = NULL;
	pthread_mutex_lock(&look_lock);
	for (index = 0; index < look_count; index++) {
		other = strcmp(looks[index].who, who);
		if (other == 0)
			found = &looks[index];
	}
	pthread_mutex_unlock(&look_lock);
	return found;
}

/* Prints what the documents write to their console. */
static void
console_cb(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)source;
	(void)level;

	printf("console: %.*s\n", (int)length, text);
}
