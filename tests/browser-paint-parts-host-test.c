/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the parts of a page painted again alone (libbrowser): a
 * step of a page's script changes only what is painted of a few boxes, and
 * the scene of the page's list takes the turns of the boxes around them
 * painted again (paint.region.count) instead of the page being painted
 * whole, in a page with boxes that blend, with backgrounds cut to text, with
 * text larger than the rasterizer draws, and with positioned boxes that are
 * no stacking contexts.  Other pages are made of random boxes, to compare
 * only.  The program runs with BROWSER_LAYOUT_CACHE=off (every step is laid
 * out and painted whole; the pictures are written), without it (the pictures
 * are compared, pixel by pixel) and with it set to verify (each scene is
 * compared with the page painted whole; the script looks for differences).
 *
 *   browser-paint-parts-host-test BUILD_DIR off|on|verify [SEEDS [FIRST]]
 *
 * Run from the repository's root by tests/browser-paint-parts-host-test.sh,
 * which builds libbrowser first.  Prints one line per failed check and a
 * summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIDTH		600U
#define HEIGHT		400U
#define ROWS		400
#define LIMIT_MS	20000.0
#define PIXELS		(WIDTH * HEIGHT)
#define STEPS		10U
#define SEEDS		12

/* A page: its name, its style and boxes, what a step changes of the boxes of class c (step is the step's number), and whether that is painted again alone. */
struct page_case {
	const char *name;
	const char *markup;
	const char *change;
	int remade;
};

static const struct page_case cases[] = {
	{ "blend", "<div style='position:absolute;left:40px;top:10px;width:200px;height:60px;background:#fc8;mix-blend-mode:multiply'>over</div>"
	    "<div class=c style='position:absolute;left:20px;top:40px;width:200px;height:60px;z-index:-1;background:#8cf'>under</div>",
	    "e.style.backgroundColor='hsl('+step*30+',80%,60%)'", 1 },
	{ "blends", "<div class=c style='position:absolute;left:20px;top:20px;width:200px;height:90px;isolation:isolate;background:#8cf'>"
	    "<b style='display:block;position:relative;mix-blend-mode:difference;background:#f84'>in</b></div>",
	    "e.style.backgroundColor='hsl('+step*30+',80%,60%)'", 1 },
	{ "cut", "<div style='position:relative;z-index:0'><span class=c style='background:linear-gradient(90deg,red,blue,green) 0 0/300px 100%;"
	    "background-clip:text;color:transparent'>a shining line of text</span></div>",
	    "e.style.backgroundPosition=step*17+'px 0'", 1 },
	{ "cutout", "<div style='position:relative;z-index:0;background:linear-gradient(90deg,red,blue,green);background-clip:text;color:transparent'>"
	    "text <div class=c style='position:relative;z-index:0;border-bottom:3px solid'>text inside a context</div></div>",
	    "e.style.borderColor='hsl('+step*30+',80%,40%)'", 1 },
	{ "large", "<div style='position:absolute;left:-300px;top:0;font-size:1200px;line-height:400px;height:200px;overflow:hidden;color:#eee'>g</div>"
	    "<div class=c style='position:absolute;left:20px;top:20px;z-index:1'>small text</div>",
	    "e.style.color='hsl('+step*30+',80%,40%)'", 1 },
	{ "placed", "<div style='position:relative'><p class=c>a line of a block that is positioned</p><p style='position:relative'>another</p></div>",
	    "e.style.color='hsl('+step*30+',80%,40%)'", 1 },
	{ "scattered", "<div style='position:relative'><p class=c>a line</p><p style='position:relative;z-index:3'>over</p></div>"
	    "<p style='position:relative'>between the two in the order</p>",
	    "e.style.color='hsl('+step*30+',80%,40%)'", 0 }
};

static unsigned checks;
static unsigned failures;
/* How many parts the pages of random boxes painted alone. */
static long long random_parts;

static void
check(int condition, const char *page, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s: %s\n", page, what);
	}
}

static double
now_ms(void)
{
	struct timespec time;

	(void)clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

static void
frame_wake(void *context)
{
	(void)context;
}

/* A counter of the process's, 0 when it is not told. */
static long long
stat_of(struct browser_view *view, const char *name)
{
	struct browser_stats stats;
	unsigned index;
	int error;

	memset(&stats, 0, sizeof(stats));
	stats.version = BROWSER_STATS_VERSION;
	error = browser_view_stats(view, &stats);
	if (error != 0)
		return 0;
	for (index = 0; index < stats.count; index++) {
		if (strcmp(stats.items[index].name, name) == 0)
			return (long long)stats.items[index].value;
	}
	return 0;
}

/* Runs the view, drawing it and telling of each present, until its page is shown, its scroll is run and its thread commits no more frames; reports whether it came to that. */
static int
settle(struct browser_view *view, uint32_t *picture)
{
	long long before;
	long long after;
	double end;

	end = now_ms() + LIMIT_MS;
	while (now_ms() < end) {
		before = stat_of(view, "commit.count");
		(void)browser_view_render_pixels(view, picture, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
		browser_view_presented(view, 0U);
		usleep(100000);
		browser_view_process(view);
		after = stat_of(view, "commit.count");
		if (before == after && browser_view_url(view) != NULL && !browser_view_scroll_pending(view))
			return 1;
	}
	return 0;
}

/* Writes a page: its boxes and rows of text, and a script whose steps, one to each scroll, change what is painted of boxes. */
static int
write_page(const char *path, const struct page_case *page)
{
	FILE *file;
	int index;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:14px sans-serif}p{margin:2px}"
	    "#h{height:300px}</style><div id=h>%s</div>", page->markup);
	for (index = 0; index < ROWS; index++)
		fprintf(file, "<div>row %d <b>of text</b></div>", index);
	fprintf(file, "<script>var step=0;addEventListener('scroll',function(){step++;"
	    "document.querySelectorAll('.c').forEach(function(e){%s})})</script>", page->change);
	return fclose(file);
}

/* Writes a page of random boxes: the script makes them of the seed, and each step changes what is painted of one or two. */
static int
write_random(const char *path, int seed)
{
	FILE *file;
	int index;

	file = fopen(path, "w");
	if (file == NULL)
		return -1;
	fprintf(file, "<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:14px sans-serif}"
	    "#h{height:330px;overflow:hidden}#h div,#h span{padding:1px}</style><div id=h></div>");
	for (index = 0; index < ROWS; index++)
		fprintf(file, "<div>row %d <b>of text</b></div>", index);
	fprintf(file, "<script>var s=%d;", seed * 7919 + 1);
	fprintf(file, "%s",
	    "function r(n){s=(s*48271)%2147483647;return s%n}"
	    "function pick(a){return a[r(a.length)]}"
	    "function hue(){return 'hsl('+r(360)+','+(40+r(60))+'%,'+(30+r(50))+'%)'}"
	    "var all=[document.getElementById('h')];"
	    "for(var i=0;i<110;i++){"
	    "var up=all[all.length-1-r(Math.min(all.length,14))],inline=r(4)==0||up.tagName=='SPAN';"
	    "var e=document.createElement(inline?'span':'div'),t=e.style;"
	    "if(r(3)==0)t.position=pick(['relative','relative','absolute','sticky']);"
	    "if(t.position=='absolute'){t.left=r(300)+'px';t.top=r(40)+'px'}"
	    "if(r(6)==0)t.zIndex=pick(['-1','0','1','2']);"
	    "if(r(14)==0)t.mixBlendMode=pick(['multiply','screen','difference']);"
	    "if(r(16)==0)t.isolation='isolate';"
	    "if(r(12)==0)t.opacity='0.'+(3+r(6));"
	    "if(r(18)==0)t.transform=pick(['translate(3px,2px)','rotate(4deg)','scale(1.1)']);"
	    "if(r(20)==0)t.filter=pick(['blur(1px)','brightness(0.7)']);"
	    "if(r(9)==0)t.overflow='hidden';"
	    "if(r(12)==0&&!inline)t.cssFloat=pick(['left','right']);"
	    "if(r(25)==0){t.textOverflow='ellipsis';t.overflow='hidden';t.whiteSpace='nowrap';t.width='60px'}"
	    "if(r(3)==0)t.backgroundColor=hue();"
	    "if(r(6)==0){t.background='linear-gradient(90deg,'+hue()+','+hue()+') 0 0/'+(40+r(200))+'px 100%';"
	    "if(r(2)){t.backgroundClip='text';t.color='transparent'}}"
	    "if(r(6)==0)t.border='1px solid '+hue();"
	    "if(r(3)==0)t.color=hue();"
	    "e.append('box '+i+' ');up.append(e);all.push(e)}"
	    "addEventListener('scroll',function(){"
	    "for(var n=1+r(2);n>0;n--){var t=all[1+r(all.length-1)].style;"
	    "switch(r(7)){"
	    "case 0:t.color=hue();break;case 1:t.backgroundColor=hue();break;"
	    "case 2:t.backgroundPosition=r(90)+'px 0';break;case 3:t.borderColor=hue();break;"
	    "case 4:t.boxShadow='0 0 '+r(5)+'px '+hue();break;case 5:t.outline='1px solid '+hue();break;"
	    "case 6:t.borderRadius=r(9)+'px';break}}})"
	    "</script>");
	return fclose(file);
}

/* Draws the view; the run that paints every step whole writes the picture, the others compare theirs with it. */
static void
picture_of(struct browser_view *view, const char *directory, const char *page, unsigned step, int whole, uint32_t *picture, uint32_t *expected)
{
	char path[1100];
	char text[256];
	FILE *file;
	unsigned differ;
	unsigned index;
	size_t items;
	int error;

	error = browser_view_render_pixels(view, picture, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
	snprintf(text, sizeof(text), "step %u: the frame is drawn", step);
	check(error == 0, page, text);
	snprintf(path, sizeof(path), "%s/%s-%u.raw", directory, page, step);
	file = fopen(path, whole ? "w" : "r");
	items = 0;
	if (file != NULL) {
		if (whole)
			items = fwrite(picture, sizeof(uint32_t), PIXELS, file);
		else
			items = fread(expected, sizeof(uint32_t), PIXELS, file);
		(void)fclose(file);
	}
	snprintf(text, sizeof(text), "step %u: the picture painted whole is kept", step);
	check(items == PIXELS, page, text);
	if (whole)
		return;
	differ = 0;
	for (index = 0; index < PIXELS; index++) {
		if (picture[index] != expected[index])
			differ++;
	}
	snprintf(text, sizeof(text), "step %u: the same picture as painted whole (%u pixels differ)", step, differ);
	check(differ == 0, page, text);
}

/* Loads a page in a new view and runs its steps; remade tells whether their changes are painted alone (-1: not told). */
static void
test_case(const struct browser_fonts *fonts, const char *directory, const char *page, int painted, const char *mode, uint32_t *picture, uint32_t *expected)
{
	struct browser_view_options options;
	struct browser_view *view;
	char path[1100];
	char text[256];
	long long remade;
	unsigned step;
	int error;
	int held;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_OWN;
	options.frame_wake = frame_wake;
	error = browser_view_create(&options, &view);
	check(error == 0, page, "the view is made");
	if (error != 0)
		return;
	snprintf(path, sizeof(path), "%s/%s.html", directory, page);
	error = browser_view_load(view, path);
	check(error == 0, page, "the view loads");
	held = settle(view, picture);
	check(held, page, "the page is shown");

	/* The steps, each run by a scroll. */
	remade = stat_of(view, "paint.region.count");
	for (step = 0; step < STEPS; step++) {
		(void)browser_view_scroll_to(view, 0.0, 1.0 + (double)(step * 5U % 7U));
		held = settle(view, picture);
		snprintf(text, sizeof(text), "step %u: the scroll is run", step);
		check(held, page, text);
		picture_of(view, directory, page, step, strcmp(mode, "off") == 0, picture, expected);
	}

	/* The scene made again at each step (the list may still be the page's at the first), or never. */
	remade = stat_of(view, "paint.region.count") - remade;
	if (strcmp(mode, "on") == 0 && painted >= 0) {
		snprintf(text, sizeof(text), "the change is%s painted alone (paint.region.count %lld)", painted ? "" : " not", remade);
		check(painted ? remade >= (long long)STEPS - 1 : remade == 0, page, text);
	}
	if (painted < 0)
		random_parts += remade;
	browser_view_destroy(view);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char path[1100];
	uint32_t *picture;
	uint32_t *expected;
	char name[32];
	unsigned index;
	int seeds;
	int first;
	int seed;
	int error;

	if (argc < 3) {
		fprintf(stderr, "usage: browser-paint-parts-host-test BUILD_DIR off|on|verify [SEEDS [FIRST]]\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	picture = calloc(PIXELS, sizeof(uint32_t));
	expected = calloc(PIXELS, sizeof(uint32_t));
	if (picture == NULL || expected == NULL) {
		printf("FAIL: no memory for the pictures\n");
		return 2;
	}

	/* Each page, written and run. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		snprintf(path, sizeof(path), "%s/%s.html", argv[1], cases[index].name);
		error = write_page(path, &cases[index]);
		if (error != 0) {
			printf("FAIL: the page %s was not written\n", cases[index].name);
			return 2;
		}
		test_case(&fonts, argv[1], cases[index].name, cases[index].remade, argv[2], picture, expected);
	}

	/* The pages of random boxes. */
	seeds = SEEDS;
	first = 1;
	if (argc > 3)
		seeds = atoi(argv[3]);
	if (argc > 4)
		first = atoi(argv[4]);
	for (seed = first; seed < first + seeds; seed++) {
		snprintf(name, sizeof(name), "random%d", seed);
		snprintf(path, sizeof(path), "%s/%s.html", argv[1], name);
		error = write_random(path, seed);
		if (error != 0) {
			printf("FAIL: the page %s was not written\n", name);
			return 2;
		}
		test_case(&fonts, argv[1], name, -1, argv[2], picture, expected);
	}
	free(picture);
	free(expected);
	if (strcmp(argv[2], "on") == 0 && seeds > 0)
		check(random_parts > 0, "random", "no part is painted alone");

	printf("browser-paint-parts-host-test (%s): %u checks, %u failed (%lld parts of random pages)\n", argv[2], checks, failures, random_parts);
	if (failures != 0)
		return 1;
	return 0;
}
