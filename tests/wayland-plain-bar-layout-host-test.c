/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the plain look's system bar rules
 * (userland/desktop/wayland/plain-bar-layout.c).
 *
 * The expected values are worked out by hand from the rules written in
 * plain-bar-layout.h (every case below shows its arithmetic), not taken from
 * what the code prints.  The random cases check the invariants of a layout
 * (the parts do not overlap and stay on the output) under the sanitizers.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -fsanitize=address,undefined \
 *    tests/wayland-plain-bar-layout-host-test.c -o <out> && <out>
 */

#include "userland/desktop/wayland/plain-bar-layout.c"

#include <stdio.h>
#include <string.h>

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The state of the random generator the random cases use. */
static uint64_t random_state = 88172645463325252ULL;

static void check(int condition, const char *name);
static void check_int(long long got, long long want, const char *name);
static void make_inputs(struct kwl_plain_bar_inputs *in, int32_t width, int32_t text, unsigned ime, unsigned media, unsigned bluetooth, unsigned network, unsigned volume, unsigned battery, unsigned plugged, unsigned apps);
static void case_layout_full(void);
static void case_layout_network_volume(void);
static void case_layout_no_clock_text(void);
static void case_layout_apps_overflow(void);
static void case_layout_narrow(void);
static void case_layout_ime_battery(void);
static void case_layout_no_status(void);
static void case_layout_bridge(void);
static void case_layout_online(void);
static void case_layout_recording(void);
static void case_layout_record(void);
static void case_hit(void);
static void case_route(void);
static void case_pick(void);
static void case_place(void);
static void case_random(void);
static uint64_t next_random(void);

int
main(void)
{
	case_layout_full();
	case_layout_network_volume();
	case_layout_no_clock_text();
	case_layout_apps_overflow();
	case_layout_narrow();
	case_layout_ime_battery();
	case_layout_no_status();
	case_layout_bridge();
	case_layout_online();
	case_layout_recording();
	case_layout_record();
	case_hit();
	case_route();
	case_pick();
	case_place();
	case_random();

	printf("plain-bar-layout host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/*
 * Records one check.
 */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (condition)
		return;

	failures++;
	printf("FAIL: %s\n", name);
}

/*
 * Records the check that a number is the wanted one.
 */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL: %s: got %lld, want %lld\n", name, got, want);
}

/*
 * Fills the inputs of a layout.
 */
static void
make_inputs(
	struct kwl_plain_bar_inputs *in,
	int32_t width,
	int32_t text,
	unsigned ime,
	unsigned media,
	unsigned bluetooth,
	unsigned network,
	unsigned volume,
	unsigned battery,
	unsigned plugged,
	unsigned apps)
{
	memset(in, 0, sizeof(*in));
	in->width = width;
	in->clock_text_width = text;
	in->ime = ime;
	in->media = media;
	in->bluetooth = bluetooth;
	in->network = network;
	in->volume = volume;
	in->battery = battery;
	in->plugged = plugged;
	in->apps = apps;
}

/*
 * L1: width 1280, a 100 wide clock text, every status icon, plugged in, 3
 * applications.
 *
 * Clock: pill width 100 + 32 = 132, pill x 1280 - 8 - 132 = 1140, text x
 * 1140 + 16 = 1156.  Status: slots 34 * 5 + (34 + 10) = 214, width 214 + 16 =
 * 230, x 1140 - 10 - 230 = 900.  Icons: place 900 + 8 = 908; ime 912, place
 * 942; media 949, place 976; bluetooth 983, place 1010; signal 1017, place
 * 1044; volume 1051, place 1078; battery 1082.  Applications: left 58, right
 * 900 - 16 = 884, room (884 - 58) / 34 = 24 (826 / 34 is 24.3), 3 fit.  The
 * launcher is shown (1280 is at least 46).
 */
static void
case_layout_full(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	make_inputs(&in, 1280, 100, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 3U);
	kwl_plain_bar_layout(&in, &layout);

	check_int(layout.width, 1280, "L1 width");
	check_int(layout.launcher_shown, 1, "L1 launcher shown");
	check_int(layout.clock_shown, 1, "L1 clock shown");
	check_int(layout.clock_pill_width, 132, "L1 clock pill width");
	check_int(layout.clock_pill_x, 1140, "L1 clock pill x");
	check_int(layout.clock_x, 1156, "L1 clock x");
	check_int(layout.status_shown, 1, "L1 status shown");
	check_int(layout.status_width, 230, "L1 status width");
	check_int(layout.status_x, 900, "L1 status x");
	check_int(layout.ime_x, 912, "L1 ime x");
	check_int(layout.media_x, 949, "L1 media x");
	check_int(layout.bluetooth_x, 983, "L1 bluetooth x");
	check_int(layout.signal_x, 1017, "L1 signal x");
	check_int(layout.volume_x, 1051, "L1 volume x");
	check_int(layout.battery_x, 1082, "L1 battery x");
	check_int(layout.apps_left, 58, "L1 apps left");
	check_int(layout.apps_right, 884, "L1 apps right");
	check_int(layout.apps_shown, 3, "L1 apps shown");
	check_int(layout.apps_hidden, 0, "L1 apps hidden");
}

/*
 * L2: only network and volume, otherwise L1.
 *
 * Slots 34 * 2 = 68, width 68 + 16 = 84, x 1140 - 10 - 84 = 1046.  place
 * 1054; ime (not shown, no room) 1058, media 1054 + 7 = 1061, bluetooth 1061,
 * signal 1061, network advances to 1088, volume 1088 + 7 = 1095, volume
 * advances to 1122, battery 1126.  Applications' room ends 1046 - 16 = 1030.
 */
static void
case_layout_network_volume(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	make_inputs(&in, 1280, 100, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 3U);
	kwl_plain_bar_layout(&in, &layout);

	check_int(layout.status_width, 84, "L2 status width");
	check_int(layout.status_x, 1046, "L2 status x");
	check_int(layout.ime_x, 1058, "L2 ime x");
	check_int(layout.media_x, 1061, "L2 media x");
	check_int(layout.bluetooth_x, 1061, "L2 bluetooth x");
	check_int(layout.signal_x, 1061, "L2 signal x");
	check_int(layout.volume_x, 1095, "L2 volume x");
	check_int(layout.battery_x, 1126, "L2 battery x");
	check_int(layout.apps_right, 1030, "L2 apps right");
}

/*
 * L3: L2 with no clock text.
 *
 * There is no clock pill; the end at the right is 1280 - 8 + 10 = 1282, so
 * the status pill is at 1282 - 10 - 84 = 1188 and ends at 1272 (8 from the
 * edge).  The applications' room ends at 1188 - 16 = 1172.
 */
static void
case_layout_no_clock_text(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	make_inputs(&in, 1280, 0, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 3U);
	kwl_plain_bar_layout(&in, &layout);

	check_int(layout.clock_shown, 0, "L3 clock hidden");
	check_int(layout.clock_pill_x, 0, "L3 clock pill x");
	check_int(layout.clock_pill_width, 0, "L3 clock pill width");
	check_int(layout.clock_x, 0, "L3 clock x");
	check_int(layout.status_shown, 1, "L3 status shown");
	check_int(layout.status_x, 1188, "L3 status x");
	check_int(layout.status_x + layout.status_width, 1272, "L3 status end");
	check_int(layout.apps_right, 1172, "L3 apps right");

	/* A negative text width is no text. */
	make_inputs(&in, 1280, -5, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 3U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.clock_shown, 0, "L3 negative text hides the clock");
	check_int(layout.status_x, 1188, "L3 negative text status x");
}

/*
 * L4: applications that do not all fit.
 *
 * Width 400, clock text 100: pill x 400 - 8 - 132 = 260, status (network and
 * volume) x 260 - 10 - 84 = 166, apps right 166 - 16 = 150, room (150 - 58) /
 * 34 = 2 (92 / 34 is 2.7).  5 applications: 2 - 1 = 1 icon and the "+N"
 * slot for 5 - 1 = 4.
 */
static void
case_layout_apps_overflow(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	make_inputs(&in, 400, 100, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 5U);
	kwl_plain_bar_layout(&in, &layout);

	check_int(layout.clock_pill_x, 260, "L4 clock pill x");
	check_int(layout.status_x, 166, "L4 status x");
	check_int(layout.apps_right, 150, "L4 apps right");
	check_int(layout.apps_shown, 1, "L4 apps shown");
	check_int(layout.apps_hidden, 4, "L4 apps hidden");

	/* Exactly as many applications as the room holds: all shown. */
	make_inputs(&in, 400, 100, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 2U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.apps_shown, 2, "L4 full room shown");
	check_int(layout.apps_hidden, 0, "L4 full room hidden");

	/* One more than the room holds: one icon and "+2". */
	make_inputs(&in, 400, 100, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 3U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.apps_shown, 1, "L4 one over shown");
	check_int(layout.apps_hidden, 2, "L4 one over hidden");
}

/*
 * L5: narrow outputs, network and volume only, 5 applications.
 *
 * Width 200: clock pill x 200 - 8 - 132 = 60 (at least 58: shown), status x 60
 * - 10 - 84 = -34 (below 58: not shown), apps right 60 - 16 = 44, room 0 (44
 * is not above 58): no icon and no "+N".
 *
 * Width 100: clock pill x 100 - 8 - 132 = -40 (below 58: not shown), the end
 * at the right 100 - 8 + 10 = 102, status x 102 - 10 - 84 = 8 (below 58: not
 * shown), apps right 100 - 8 = 92, room (92 - 58) / 34 = 1: 5 applications
 * do not fit in 1 slot, so no icon and "+5" in slot 0.
 *
 * Width 0 and below: nothing is shown and nothing breaks.
 */
static void
case_layout_narrow(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	make_inputs(&in, 200, 100, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 5U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.clock_shown, 1, "L5 w200 clock shown");
	check_int(layout.clock_pill_x, 60, "L5 w200 clock pill x");
	check_int(layout.status_shown, 0, "L5 w200 status hidden");
	check_int(layout.status_x, 0, "L5 w200 status x");
	check_int(layout.status_width, 0, "L5 w200 status width");
	check_int(layout.ime_x, 0, "L5 w200 ime x");
	check_int(layout.battery_x, 0, "L5 w200 battery x");
	check_int(layout.apps_right, 44, "L5 w200 apps right");
	check_int(layout.apps_shown, 0, "L5 w200 apps shown");
	check_int(layout.apps_hidden, 0, "L5 w200 apps hidden");

	make_inputs(&in, 100, 100, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 5U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.clock_shown, 0, "L5 w100 clock hidden");
	check_int(layout.clock_pill_x, 0, "L5 w100 clock pill x");
	check_int(layout.status_shown, 0, "L5 w100 status hidden");
	check_int(layout.apps_right, 92, "L5 w100 apps right");
	check_int(layout.apps_shown, 0, "L5 w100 apps shown");
	check_int(layout.apps_hidden, 5, "L5 w100 apps hidden");
	check_int(layout.launcher_shown, 1, "L5 w100 launcher shown");

	/*
	 * The edges of "fits".  The clock's pill is shown from x 58: width 198 gives
	 * 198 - 8 - 132 = 58, width 197 gives 57.  The status pill (84 wide, no
	 * clock text, so x is width + 2 - 10 - 84 = width - 92) is shown from x 58:
	 * width 150 gives 58, width 149 gives 57.
	 */
	make_inputs(&in, 198, 100, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.clock_shown, 1, "L5 clock at x 58 shown");
	check_int(layout.clock_pill_x, 58, "L5 clock at x 58");
	make_inputs(&in, 197, 100, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.clock_shown, 0, "L5 clock at x 57 hidden");
	make_inputs(&in, 150, 0, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_shown, 1, "L5 status at x 58 shown");
	check_int(layout.status_x, 58, "L5 status at x 58");
	make_inputs(&in, 149, 0, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_shown, 0, "L5 status at x 57 hidden");

	/* The room's edges: apps right 58 + 34 = 92 holds one icon, 91 none. */
	make_inputs(&in, 100, 0, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.apps_right, 92, "L5 room edge apps right");
	check_int(layout.apps_shown, 1, "L5 room edge one icon");
	make_inputs(&in, 99, 0, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.apps_shown, 0, "L5 room edge below one icon");
	make_inputs(&in, 24, 0, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.apps_right, 16, "L5 room zero apps right");
	check_int(layout.apps_shown, 0, "L5 room zero no icon");

	/* The launcher's edge: shown from width 46. */
	make_inputs(&in, 46, 0, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.launcher_shown, 1, "L5 launcher at width 46");
	make_inputs(&in, 45, 0, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.launcher_shown, 0, "L5 no launcher at width 45");

	make_inputs(&in, 0, 100, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 5U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.width, 0, "L5 w0 width");
	check_int(layout.launcher_shown, 0, "L5 w0 launcher hidden");
	check_int(layout.clock_shown, 0, "L5 w0 clock hidden");
	check_int(layout.status_shown, 0, "L5 w0 status hidden");
	check_int(layout.apps_shown, 0, "L5 w0 apps shown");
	check_int(layout.apps_hidden, 0, "L5 w0 apps hidden");

	make_inputs(&in, -50, 100, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 5U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.width, 0, "L5 negative width");
	check_int(layout.launcher_shown, 0, "L5 negative launcher hidden");
	check_int(layout.clock_shown, 0, "L5 negative clock hidden");
	check_int(layout.status_shown, 0, "L5 negative status hidden");
	check_int(layout.apps_shown, 0, "L5 negative apps shown");
	check_int(layout.apps_hidden, 0, "L5 negative apps hidden");
}

/*
 * L6: the pB3 shape, only the input method and the battery (not plugged),
 * width 1280, clock text 100, no applications.
 *
 * Slots 34 + 34 = 68, width 84, x 1140 - 10 - 84 = 1046.  place 1046 + 8 =
 * 1054; ime 1058, place 1088; media, bluetooth, signal and volume 1088 + 7 =
 * 1095 (no room taken); battery 1088 + 4 = 1092.
 */
static void
case_layout_ime_battery(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	make_inputs(&in, 1280, 100, 1U, 0U, 0U, 0U, 0U, 1U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);

	check_int(layout.status_width, 84, "L6 status width");
	check_int(layout.status_x, 1046, "L6 status x");
	check_int(layout.ime_x, 1058, "L6 ime x");
	check_int(layout.media_x, 1095, "L6 media x");
	check_int(layout.bluetooth_x, 1095, "L6 bluetooth x");
	check_int(layout.signal_x, 1095, "L6 signal x");
	check_int(layout.volume_x, 1095, "L6 volume x");
	check_int(layout.battery_x, 1092, "L6 battery x");
	check_int(layout.apps_shown, 0, "L6 apps shown");
	check_int(layout.apps_hidden, 0, "L6 apps hidden");

	/* Plugged in without a battery changes nothing. */
	make_inputs(&in, 1280, 100, 1U, 0U, 0U, 0U, 0U, 0U, 1U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 50, "L6 plugged without battery: status width");
}

/*
 * L7: no status at all: no pill, and the applications' room ends 16 before
 * the clock's pill (1140 - 16 = 1124).
 */
static void
case_layout_no_status(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	make_inputs(&in, 1280, 100, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 3U);
	kwl_plain_bar_layout(&in, &layout);

	check_int(layout.status_shown, 0, "L7 status hidden");
	check_int(layout.status_x, 0, "L7 status x");
	check_int(layout.status_width, 0, "L7 status width");
	check_int(layout.apps_right, 1124, "L7 apps right");
	check_int(layout.apps_shown, 3, "L7 apps shown");

	/* No clock either: the room ends 8 from the edge. */
	make_inputs(&in, 1280, 0, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 3U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.apps_right, 1272, "L7 no clock apps right");
}

/*
 * L8: the bridge's 640 wide output, a clock text 114 wide (the clock's pill
 * is at 486, as the log of a real run says), no applications.
 *
 * Clock: pill width 114 + 32 = 146, x 640 - 8 - 146 = 486, text x 486 + 16 =
 * 502.  Input method, network and volume: slots 34 * 3 = 102, width 118, x
 * 486 - 10 - 118 = 358.  place 358 + 8 = 366; ime 366 + 4 = 370, place 400;
 * media and bluetooth 400 + 7 = 407 (neither advances); signal 407, place
 * 434; volume 434 + 7 = 441, place 468; battery 468 + 4 = 472.  The room for
 * the applications ends 358 - 16 = 342, so (342 - 58) / 34 = 8 slots (284 /
 * 34 is 8.4).
 *
 * With Bluetooth too: slots 34 * 4 = 136, width 152, x 486 - 10 - 152 = 324.
 * place 332; ime 336, place 366; media 366 + 7 = 373 (does not advance);
 * bluetooth 373, place 400; signal 407, place 434; volume 441, place 468;
 * battery 472.  The room ends 324 - 16 = 308, (308 - 58) / 34 = 7 slots (250
 * / 34 is 7.4).
 */
static void
case_layout_bridge(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	make_inputs(&in, 640, 114, 1U, 0U, 0U, 1U, 1U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.launcher_shown, 1, "L8 launcher shown");
	check_int(layout.clock_pill_width, 146, "L8 clock pill width");
	check_int(layout.clock_pill_x, 486, "L8 clock pill x");
	check_int(layout.clock_x, 502, "L8 clock x");
	check_int(layout.status_width, 118, "L8 status width");
	check_int(layout.status_x, 358, "L8 status x");
	check_int(layout.ime_x, 370, "L8 ime x");
	check_int(layout.media_x, 407, "L8 media x");
	check_int(layout.bluetooth_x, 407, "L8 bluetooth x");
	check_int(layout.signal_x, 407, "L8 signal x");
	check_int(layout.volume_x, 441, "L8 volume x");
	check_int(layout.battery_x, 472, "L8 battery x");
	check_int(layout.apps_right, 342, "L8 apps right");
	check_int((layout.apps_right - layout.apps_left) / KWL_PLAIN_ICON, 8, "L8 room");

	make_inputs(&in, 640, 114, 1U, 0U, 1U, 1U, 1U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 152, "L8 bluetooth status width");
	check_int(layout.status_x, 324, "L8 bluetooth status x");
	check_int(layout.ime_x, 336, "L8 bluetooth ime x");
	check_int(layout.media_x, 373, "L8 bluetooth media x");
	check_int(layout.bluetooth_x, 373, "L8 bluetooth bluetooth x");
	check_int(layout.signal_x, 407, "L8 bluetooth signal x");
	check_int(layout.volume_x, 441, "L8 bluetooth volume x");
	check_int(layout.battery_x, 472, "L8 bluetooth battery x");
	check_int(layout.apps_right, 308, "L8 bluetooth apps right");
	check_int((layout.apps_right - layout.apps_left) / KWL_PLAIN_ICON, 7, "L8 bluetooth room");
}

/*
 * L9: adding the Cloud Storage slot widens the status pill by one slot and
 * places online_x just before bluetooth_x while keeping every slot after it
 * aligned identically to the right edge.
 */
static void
case_layout_online(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout without_online;
	struct kwl_plain_bar_layout with_online;

	make_inputs(&in, 1280, 100, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 3U);
	kwl_plain_bar_layout(&in, &without_online);
	in.online = 1U;
	kwl_plain_bar_layout(&in, &with_online);

	check_int(with_online.status_width, without_online.status_width + KWL_PLAIN_SLOT, "L9 online adds one slot");
	check_int(with_online.status_x, without_online.status_x - KWL_PLAIN_SLOT, "L9 status_x shifts left by one slot");
	check_int(with_online.ime_x, without_online.ime_x - KWL_PLAIN_SLOT, "L9 ime_x shifts left by one slot");
	check_int(with_online.media_x, without_online.media_x - KWL_PLAIN_SLOT, "L9 media_x shifts left by one slot");
	check_int(with_online.online_x, without_online.media_x, "L9 online_x sits before bluetooth_x");
	check_int(with_online.bluetooth_x, without_online.bluetooth_x, "L9 bluetooth_x unchanged");
	check_int(with_online.signal_x, without_online.signal_x, "L9 signal_x unchanged");
	check_int(with_online.volume_x, without_online.volume_x, "L9 volume_x unchanged");
	check_int(with_online.battery_x, without_online.battery_x, "L9 battery_x unchanged");
}

/*
 * L10: the recording mark takes one or two slots at the left of the status
 * pill, and nothing moves without it.
 *
 * The L1 inputs.  Without it (L1): status width 230, x 900, ime 912, media
 * 949, bluetooth 983, signal 1017, volume 1051, battery 1082, applications'
 * right 884; recording_x is where it would be, 908 + 7 = 915.  One slot:
 * slots 214 + 34 = 248, width 264, x 1140 - 10 - 264 = 866, place 874,
 * recording_x 881, then place 908: the other icons stay where they were; the
 * applications' right 866 - 16 = 850.  Two slots: slots 282, width 298, x
 * 832, place 840, recording_x 847, then place 908; right 816.  A count above
 * 2 is 2.
 */
static void
case_layout_recording(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	/* None: every place is L1's. */
	make_inputs(&in, 1280, 100, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 3U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 230, "L10 none status width");
	check_int(layout.status_x, 900, "L10 none status x");
	check_int(layout.recording_x, 915, "L10 none recording x");
	check_int(layout.ime_x, 912, "L10 none ime x");
	check_int(layout.battery_x, 1082, "L10 none battery x");
	check_int(layout.apps_right, 884, "L10 none apps right");

	/* One slot. */
	in.recording = 1U;
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 264, "L10 one status width");
	check_int(layout.status_x, 866, "L10 one status x");
	check_int(layout.recording_x, 881, "L10 one recording x");
	check_int(layout.ime_x, 912, "L10 one ime x");
	check_int(layout.media_x, 949, "L10 one media x");
	check_int(layout.bluetooth_x, 983, "L10 one bluetooth x");
	check_int(layout.signal_x, 1017, "L10 one signal x");
	check_int(layout.volume_x, 1051, "L10 one volume x");
	check_int(layout.battery_x, 1082, "L10 one battery x");
	check_int(layout.apps_right, 850, "L10 one apps right");

	/* Two slots. */
	in.recording = 2U;
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 298, "L10 two status width");
	check_int(layout.status_x, 832, "L10 two status x");
	check_int(layout.recording_x, 847, "L10 two recording x");
	check_int(layout.ime_x, 912, "L10 two ime x");
	check_int(layout.volume_x, 1051, "L10 two volume x");
	check_int(layout.apps_right, 816, "L10 two apps right");

	/* More than two is two. */
	in.recording = 7U;
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 298, "L10 many status width");
	check_int(layout.recording_x, 847, "L10 many recording x");
}

/*
 * L11: the screen recording's mark takes its own width at the left of the
 * status pill; 0 (or less) leaves every place of L10's as it was.
 */
static void
case_layout_record(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;

	/* None: the places of L1's, the mark's where the first icon's slot starts. */
	make_inputs(&in, 1280, 100, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 3U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 230, "L11 none status width");
	check_int(layout.status_x, 900, "L11 none status x");
	check_int(layout.record_x, 908, "L11 none record x");
	check_int(layout.recording_x, 915, "L11 none recording x");
	check_int(layout.apps_right, 884, "L11 none apps right");

	/* 70 wide: the pill 70 wider, the icons after it where they were. */
	in.record = 70;
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 300, "L11 record status width");
	check_int(layout.status_x, 830, "L11 record status x");
	check_int(layout.record_x, 838, "L11 record x");
	check_int(layout.recording_x, 915, "L11 record recording x");
	check_int(layout.ime_x, 912, "L11 record ime x");
	check_int(layout.battery_x, 1082, "L11 record battery x");
	check_int(layout.apps_right, 814, "L11 record apps right");

	/* With a sound mark too: the mark, then the sound's slot. */
	in.recording = 1U;
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_x, 796, "L11 both status x");
	check_int(layout.record_x, 804, "L11 both record x");
	check_int(layout.recording_x, 881, "L11 both recording x");

	/* A negative width is none. */
	in.recording = 0U;
	in.record = -5;
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.status_width, 230, "L11 negative status width");
	check_int(layout.status_x, 900, "L11 negative status x");
}

/*
 * H1: hits.  Each point is checked against the layouts worked out above.
 *
 * L1: the launcher is [0, 46), the clock's pill [1140, 1272), the status
 * pill [900, 1130), and the three icons' slots [58, 92), [92, 126), [126,
 * 160).
 */
static void
case_hit(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;
	int slot;

	make_inputs(&in, 1280, 100, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 3U);
	kwl_plain_bar_layout(&in, &layout);

	slot = -1;
	check_int(kwl_plain_bar_hit(&layout, 0, 0, &slot), KWL_PLAIN_HIT_LAUNCHER, "H1 launcher left top");
	check_int(kwl_plain_bar_hit(&layout, 45, 43, &slot), KWL_PLAIN_HIT_LAUNCHER, "H1 launcher right bottom");
	check_int(slot, -1, "H1 slot untouched on the launcher");
	check_int(kwl_plain_bar_hit(&layout, 46, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 after the launcher");
	check_int(kwl_plain_bar_hit(&layout, 57, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 before the first app");
	check_int(kwl_plain_bar_hit(&layout, 160, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 after the last app");
	check_int(kwl_plain_bar_hit(&layout, 1272, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 right of the clock");
	check_int(kwl_plain_bar_hit(&layout, 1139, 10, &slot), KWL_PLAIN_HIT_STATUS, "H1 left of the clock");
	check_int(kwl_plain_bar_hit(&layout, 1130, 10, &slot), KWL_PLAIN_HIT_STATUS, "H1 between the status and the clock");
	check_int(kwl_plain_bar_hit(&layout, 899, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 left of the status");
	check_int(kwl_plain_bar_hit(&layout, 1140, 0, &slot), KWL_PLAIN_HIT_CLOCK, "H1 clock left top");
	check_int(kwl_plain_bar_hit(&layout, 1271, 43, &slot), KWL_PLAIN_HIT_CLOCK, "H1 clock right bottom");
	check_int(kwl_plain_bar_hit(&layout, 900, 10, &slot), KWL_PLAIN_HIT_STATUS, "H1 status left");
	check_int(kwl_plain_bar_hit(&layout, 1129, 10, &slot), KWL_PLAIN_HIT_STATUS, "H1 status right");
	check_int(slot, -1, "H1 slot untouched off an application");

	check_int(kwl_plain_bar_hit(&layout, 58, 10, &slot), KWL_PLAIN_HIT_APP, "H1 app 0 left");
	check_int(slot, 0, "H1 app 0 slot");
	check_int(kwl_plain_bar_hit(&layout, 91, 10, &slot), KWL_PLAIN_HIT_APP, "H1 app 0 right");
	check_int(slot, 0, "H1 app 0 right slot");
	check_int(kwl_plain_bar_hit(&layout, 92, 10, &slot), KWL_PLAIN_HIT_APP, "H1 app 1 left");
	check_int(slot, 1, "H1 app 1 slot");
	check_int(kwl_plain_bar_hit(&layout, 159, 10, &slot), KWL_PLAIN_HIT_APP, "H1 app 2 right");
	check_int(slot, 2, "H1 app 2 slot");

	check_int(kwl_plain_bar_hit(&layout, 1150, 44, &slot), KWL_PLAIN_HIT_NONE, "H1 y 44");
	check_int(kwl_plain_bar_hit(&layout, 1150, -1, &slot), KWL_PLAIN_HIT_NONE, "H1 y -1");
	check_int(kwl_plain_bar_hit(&layout, 20, 100, NULL), KWL_PLAIN_HIT_NONE, "H1 far below");
	check_int(kwl_plain_bar_hit(&layout, 20, 44, NULL), KWL_PLAIN_HIT_NONE, "H1 launcher below the bar");
	check_int(kwl_plain_bar_hit(&layout, 60, 10, NULL), KWL_PLAIN_HIT_APP, "H1 NULL slot");
	check_int(kwl_plain_bar_hit(&layout, -5, 10, NULL), KWL_PLAIN_HIT_STRIP, "H1 negative x");
	check_int(kwl_plain_bar_hit(&layout, INT32_MAX, 10, NULL), KWL_PLAIN_HIT_STRIP, "H1 huge x");

	/* L4: 1 icon [58, 92) then the "+N" slot [92, 126). */
	make_inputs(&in, 400, 100, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 5U);
	kwl_plain_bar_layout(&in, &layout);
	slot = -1;
	check_int(kwl_plain_bar_hit(&layout, 60, 10, &slot), KWL_PLAIN_HIT_APP, "H1 L4 the icon");
	check_int(slot, 0, "H1 L4 the icon slot");
	slot = -1;
	check_int(kwl_plain_bar_hit(&layout, 100, 10, &slot), KWL_PLAIN_HIT_MORE, "H1 L4 more");
	check_int(slot, -1, "H1 L4 more leaves the slot");
	check_int(kwl_plain_bar_hit(&layout, 125, 10, &slot), KWL_PLAIN_HIT_MORE, "H1 L4 more right");
	check_int(kwl_plain_bar_hit(&layout, 126, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 L4 after more");

	/* L5, width 100: the launcher, and "+5" alone in slot 0 [58, 92). */
	make_inputs(&in, 100, 100, 0U, 0U, 0U, 1U, 1U, 0U, 0U, 5U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(kwl_plain_bar_hit(&layout, 20, 10, &slot), KWL_PLAIN_HIT_LAUNCHER, "H1 L5 launcher");
	check_int(kwl_plain_bar_hit(&layout, 58, 10, &slot), KWL_PLAIN_HIT_MORE, "H1 L5 more left");
	check_int(kwl_plain_bar_hit(&layout, 91, 10, &slot), KWL_PLAIN_HIT_MORE, "H1 L5 more right");
	check_int(kwl_plain_bar_hit(&layout, 92, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 L5 after more");

	/* Nothing shown: only the strip (or nothing, off the bar), and no launcher. */
	make_inputs(&in, 0, 0, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(kwl_plain_bar_hit(&layout, 20, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 empty layout");

	/* A width of 45 has no launcher, so the same point is the strip. */
	make_inputs(&in, 45, 0, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(kwl_plain_bar_hit(&layout, 20, 10, &slot), KWL_PLAIN_HIT_STRIP, "H1 no launcher at width 45");
}

/*
 * R1: the route, every case the rule distinguishes (popup_open, home_shown,
 * home_held, hit; press 1 or 0), read from the rule's order: a popup first,
 * then a held press, then a press on the bar, then App Home, else the
 * client.
 */
static void
case_route(void)
{
	/* A popup is open: a press on a bar part closes it and acts. */
	check_int(kwl_plain_route(1U, 1U, 0U, 0U, KWL_PLAIN_HIT_APP), KWL_PLAIN_ROUTE_DISMISS_BAR, "R1 popup, app");
	check_int(kwl_plain_route(1U, 1U, 1U, 1U, KWL_PLAIN_HIT_APP), KWL_PLAIN_ROUTE_DISMISS_BAR, "R1 popup, home held, app");
	check_int(kwl_plain_route(1U, 1U, 0U, 0U, KWL_PLAIN_HIT_MORE), KWL_PLAIN_ROUTE_DISMISS_BAR, "R1 popup, more");
	check_int(kwl_plain_route(1U, 1U, 0U, 0U, KWL_PLAIN_HIT_CLOCK), KWL_PLAIN_ROUTE_POPUPS, "R1 popup, clock");
	check_int(kwl_plain_route(1U, 1U, 0U, 0U, KWL_PLAIN_HIT_LAUNCHER), KWL_PLAIN_ROUTE_DISMISS_BAR, "R1 popup, launcher");

	/* A popup is open: the status, the strip, off the bar and every release are the popups'. */
	check_int(kwl_plain_route(1U, 1U, 0U, 0U, KWL_PLAIN_HIT_STATUS), KWL_PLAIN_ROUTE_POPUPS, "R1 popup, status");
	check_int(kwl_plain_route(1U, 1U, 0U, 0U, KWL_PLAIN_HIT_STRIP), KWL_PLAIN_ROUTE_POPUPS, "R1 popup, strip");
	check_int(kwl_plain_route(1U, 1U, 1U, 0U, KWL_PLAIN_HIT_NONE), KWL_PLAIN_ROUTE_POPUPS, "R1 popup, off the bar");
	check_int(kwl_plain_route(0U, 1U, 0U, 0U, KWL_PLAIN_HIT_NONE), KWL_PLAIN_ROUTE_POPUPS, "R1 popup, release");
	check_int(kwl_plain_route(0U, 1U, 1U, 1U, KWL_PLAIN_HIT_APP), KWL_PLAIN_ROUTE_POPUPS, "R1 popup, release over an app");

	/* No popup: a held press is released to App Home, whatever is under it. */
	check_int(kwl_plain_route(0U, 0U, 1U, 1U, KWL_PLAIN_HIT_NONE), KWL_PLAIN_ROUTE_HOME, "R1 held release");
	check_int(kwl_plain_route(1U, 0U, 1U, 1U, KWL_PLAIN_HIT_CLOCK), KWL_PLAIN_ROUTE_HOME, "R1 held, press on the clock");
	check_int(kwl_plain_route(0U, 0U, 0U, 1U, KWL_PLAIN_HIT_NONE), KWL_PLAIN_ROUTE_HOME, "R1 held while home not shown");

	/* No popup, nothing held: a press on the bar is the bar's, Home shown or not. */
	check_int(kwl_plain_route(1U, 0U, 1U, 0U, KWL_PLAIN_HIT_LAUNCHER), KWL_PLAIN_ROUTE_BAR, "R1 launcher, home shown");
	check_int(kwl_plain_route(1U, 0U, 0U, 0U, KWL_PLAIN_HIT_STRIP), KWL_PLAIN_ROUTE_BAR, "R1 strip");
	check_int(kwl_plain_route(1U, 0U, 0U, 0U, KWL_PLAIN_HIT_STATUS), KWL_PLAIN_ROUTE_BAR, "R1 status");
	check_int(kwl_plain_route(1U, 0U, 0U, 0U, KWL_PLAIN_HIT_APP), KWL_PLAIN_ROUTE_BAR, "R1 app");

	/* Below the bar: Home's while shown, else the client's. */
	check_int(kwl_plain_route(1U, 0U, 1U, 0U, KWL_PLAIN_HIT_NONE), KWL_PLAIN_ROUTE_HOME, "R1 press below the bar, home shown");
	check_int(kwl_plain_route(0U, 0U, 1U, 0U, KWL_PLAIN_HIT_NONE), KWL_PLAIN_ROUTE_HOME, "R1 release, home shown");
	check_int(kwl_plain_route(1U, 0U, 0U, 0U, KWL_PLAIN_HIT_NONE), KWL_PLAIN_ROUTE_CLIENT, "R1 press below the bar, home not shown");
	check_int(kwl_plain_route(0U, 0U, 0U, 0U, KWL_PLAIN_HIT_NONE), KWL_PLAIN_ROUTE_CLIENT, "R1 release, home not shown");

	/* Any flag other than 0 counts as 1. */
	check_int(kwl_plain_route(7U, 5U, 0U, 0U, KWL_PLAIN_HIT_APP), KWL_PLAIN_ROUTE_DISMISS_BAR, "R1 flags count as 1");
}

/*
 * P1: which window and which application a click brings forward.
 */
static void
case_pick(void)
{
	uint64_t one[1];
	uint64_t three[3];
	uint64_t wide[3];
	uint64_t equal[3];
	uint64_t more[3];

	/* One window: that window, whatever is on top. */
	one[0] = 5U;
	check_int(kwl_plain_pick_window(one, 1U, -1), 0, "P1 one window, no top");
	check_int(kwl_plain_pick_window(one, 1U, 0), 0, "P1 one window on top");

	/* Orders 3, 9, 7: the latest is index 1, the earliest index 0. */
	three[0] = 3U;
	three[1] = 9U;
	three[2] = 7U;
	check_int(kwl_plain_pick_window(three, 3U, -1), 1, "P1 none on top: the latest");
	check_int(kwl_plain_pick_window(three, 3U, 1), 0, "P1 on top: the earliest");
	check_int(kwl_plain_pick_window(three, 3U, 0), 0, "P1 first on top: the earliest");
	check_int(kwl_plain_pick_window(three, 3U, 2), 0, "P1 last on top: the earliest");
	check_int(kwl_plain_pick_window(three, 3U, 5), 1, "P1 top out of range: the latest");
	check_int(kwl_plain_pick_window(three, 3U, -7), 1, "P1 top below -1: the latest");
	check_int(kwl_plain_pick_window(three, 3U, 3), 1, "P1 top at count: the latest");

	/* No window. */
	check_int(kwl_plain_pick_window(NULL, 0U, -1), -1, "P1 no window");
	check_int(kwl_plain_pick_window(NULL, 0U, 0), -1, "P1 no window, top 0");

	/* Orders that need more than 32 bits compare right. */
	wide[0] = (1ULL << 40) + 1ULL;
	wide[1] = 1ULL << 40;
	wide[2] = (1ULL << 33) | 7ULL;
	check_int(kwl_plain_pick_window(wide, 3U, -1), 0, "P1 wide: the latest");
	check_int(kwl_plain_pick_window(wide, 3U, 0), 2, "P1 wide: the earliest");

	/* Equal orders pick the smaller index. */
	equal[0] = 4U;
	equal[1] = 4U;
	equal[2] = 4U;
	check_int(kwl_plain_pick_window(equal, 3U, -1), 0, "P1 equal: latest");
	check_int(kwl_plain_pick_window(equal, 3U, 1), 0, "P1 equal: earliest");

	/* The "+N" slot: orders 8, 2, 5 -> index 1. */
	more[0] = 8U;
	more[1] = 2U;
	more[2] = 5U;
	check_int(kwl_plain_pick_more(more, 3U), 1, "P1 more: the smallest");
	check_int(kwl_plain_pick_more(more, 1U), 0, "P1 more: one");
	check_int(kwl_plain_pick_more(NULL, 0U), -1, "P1 more: none");
	more[0] = 2U;
	check_int(kwl_plain_pick_more(more, 3U), 0, "P1 more: equal picks the smaller index");
	more[0] = 1ULL << 40;
	more[1] = 1ULL << 41;
	more[2] = (1ULL << 40) - 1ULL;
	check_int(kwl_plain_pick_more(more, 3U), 2, "P1 more: wide");
}

/*
 * P2: where a window is placed.
 *
 * With top 0 this is the plain look's own centring: W = 1280, H = 720, w =
 * 640, h = 480: x (1280 - 640) / 2 = 320, y (720 - 480) / 2 = 120; step 24
 * moves both to 344 and 144; w = 2000 gives (1280 - 2000) / 2 = -360, so 0.
 * With top 44: y 44 + (720 - 44 - 480) / 2 = 44 + 98 = 142; h = 700: y 44 +
 * (720 - 44 - 700) / 2 = 44 + (-24 / 2) = 32, below 44, so 44.
 */
static void
case_place(void)
{
	int32_t x;
	int32_t y;

	kwl_plain_place(1280, 720, 0, 640, 480, 0, &x, &y);
	check_int(x, 320, "P2 top 0 x");
	check_int(y, 120, "P2 top 0 y");

	kwl_plain_place(1280, 720, 0, 640, 480, 24, &x, &y);
	check_int(x, 344, "P2 top 0 step x");
	check_int(y, 144, "P2 top 0 step y");

	kwl_plain_place(1280, 720, 0, 2000, 480, 0, &x, &y);
	check_int(x, 0, "P2 wide window x");
	check_int(y, 120, "P2 wide window y");

	kwl_plain_place(1280, 720, 44, 640, 480, 0, &x, &y);
	check_int(x, 320, "P2 top 44 x");
	check_int(y, 142, "P2 top 44 y");

	kwl_plain_place(1280, 720, 44, 640, 700, 0, &x, &y);
	check_int(x, 320, "P2 tall window x");
	check_int(y, 44, "P2 tall window y");

	/* Truncation towards 0: an odd difference, (1281 - 640) / 2 = 320 and (721 - 480) / 2 = 120. */
	kwl_plain_place(1281, 721, 0, 640, 480, 0, &x, &y);
	check_int(x, 320, "P2 odd x");
	check_int(y, 120, "P2 odd y");

	/* A window as large as the output with the bar: it starts at the bar's edge. */
	kwl_plain_place(1280, 720, 44, 1280, 720, 0, &x, &y);
	check_int(x, 0, "P2 full window x");
	check_int(y, 44, "P2 full window y");

	/* Extreme sizes end in range. */
	kwl_plain_place(INT32_MAX, INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN, INT32_MAX, &x, &y);
	check_int(x, INT32_MAX, "P2 extreme x clamps");
	check_int(y, INT32_MAX, "P2 extreme y clamps");

	/* With top 0 it is the old centring (half the difference, plus the step, not below 0) for every size. */
	{
		int32_t out_w;
		int32_t out_h;
		int32_t win_w;
		int32_t win_h;
		int32_t step;
		int32_t want_x;
		int32_t want_y;
		unsigned mismatches;

		mismatches = 0U;
		for (out_w = 1; out_w <= 2001; out_w += 250) {
			for (out_h = 1; out_h <= 1501; out_h += 250) {
				for (win_w = 1; win_w <= 2400; win_w += 211) {
					for (win_h = 1; win_h <= 1800; win_h += 173) {
						for (step = 0; step <= 168; step += 24) {
							want_x = (out_w - win_w) / 2 + step;
							want_y = (out_h - win_h) / 2 + step;
							if (want_x < 0)
								want_x = 0;
							if (want_y < 0)
								want_y = 0;
							kwl_plain_place(out_w, out_h, 0, win_w, win_h, step, &x, &y);
							if (x != want_x || y != want_y)
								mismatches++;
						}
					}
				}
			}
		}
		check_int(mismatches, 0, "P2 top 0 matches the old centring");
	}

	check_int(kwl_plain_clamp_top(44, 10), 44, "P2 clamp above");
	check_int(kwl_plain_clamp_top(44, 50), 50, "P2 clamp below");
	check_int(kwl_plain_clamp_top(44, 44), 44, "P2 clamp at");
	check_int(kwl_plain_clamp_top(0, -3), 0, "P2 clamp top 0");
}

/*
 * Steps the random generator (xorshift64).
 */
static uint64_t
next_random(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return random_state;
}

/*
 * R1: random inputs.  Under the sanitizers nothing may trap, and every layout
 * keeps its parts on the output, apart from each other, and in the room.
 */
static void
case_random(void)
{
	struct kwl_plain_bar_inputs in;
	struct kwl_plain_bar_layout layout;
	unsigned round;
	unsigned bad;
	unsigned slots;
	int slot;
	int32_t x;
	enum kwl_plain_hit hit;

	bad = 0U;
	for (round = 0U; round < 10000U; round++) {
		make_inputs(&in,
		    (int32_t)(next_random() % 16385U),
		    (int32_t)(next_random() % 2001U),
		    (unsigned)(next_random() & 1U),
		    (unsigned)(next_random() & 1U),
		    (unsigned)(next_random() & 1U),
		    (unsigned)(next_random() & 1U),
		    (unsigned)(next_random() & 1U),
		    (unsigned)(next_random() & 1U),
		    (unsigned)(next_random() & 1U),
		    (unsigned)(next_random() % 65U));
		in.online = (unsigned)((next_random() >> 10) & 1U);
		in.recording = (unsigned)((next_random() >> 20) & 3U);
		in.record = (int32_t)((next_random() >> 30) % 121U);
		kwl_plain_bar_layout(&in, &layout);

		/* A part shown stays on the output. */
		if (layout.launcher_shown != 0U && KWL_PLAIN_LAUNCHER_END > layout.apps_left)
			bad++;
		if (layout.launcher_shown != (layout.width >= KWL_PLAIN_LAUNCHER_END ? 1U : 0U))
			bad++;
		if (layout.clock_shown != 0U) {
			if (layout.clock_pill_x < layout.apps_left)
				bad++;
			if (layout.clock_pill_x + layout.clock_pill_width > layout.width - KWL_PLAIN_EDGE)
				bad++;
			if (layout.clock_x < layout.clock_pill_x || layout.clock_x > layout.clock_pill_x + layout.clock_pill_width)
				bad++;
		}
		if (layout.status_shown != 0U) {
			if (layout.status_x < layout.apps_left)
				bad++;
			if (layout.status_x + layout.status_width > layout.width)
				bad++;
		}

		/* The pills do not overlap: a gap between them. */
		if (layout.clock_shown != 0U && layout.status_shown != 0U) {
			if (layout.status_x + layout.status_width + KWL_PLAIN_PILL_GAP > layout.clock_pill_x)
				bad++;
		}

		/* The applications fit in their room, and none of them or the "+N" slot is lost. */
		slots = layout.apps_shown;
		if (layout.apps_hidden != 0U)
			slots++;
		if (slots != 0U) {
			if (layout.apps_left + (int32_t)(KWL_PLAIN_ICON * slots) > layout.apps_right)
				bad++;
		}
		if (layout.apps_hidden == 0U && layout.apps_shown != in.apps && layout.apps_shown != 0U)
			bad++;
		if (layout.apps_hidden != 0U && layout.apps_shown + layout.apps_hidden != in.apps)
			bad++;

		/* The applications and the pills do not overlap. */
		if (slots != 0U && layout.status_shown != 0U) {
			if (layout.apps_right > layout.status_x)
				bad++;
		}
		if (slots != 0U && layout.status_shown == 0U && layout.clock_shown != 0U) {
			if (layout.apps_right > layout.clock_pill_x)
				bad++;
		}

		/* A hit at a random point is one of the parts, and a slot is in range. */
		x = (int32_t)(next_random() % 16400U) - 8;
		slot = -1;
		hit = kwl_plain_bar_hit(&layout, x, (int32_t)(next_random() % 44U), &slot);
		if (hit == KWL_PLAIN_HIT_NONE)
			bad++;
		if (hit == KWL_PLAIN_HIT_APP && (slot < 0 || (unsigned)slot >= layout.apps_shown))
			bad++;
		if (hit != KWL_PLAIN_HIT_APP && slot != -1)
			bad++;
		if (hit == KWL_PLAIN_HIT_CLOCK && layout.clock_shown == 0U)
			bad++;
		if (hit == KWL_PLAIN_HIT_STATUS && layout.status_shown == 0U)
			bad++;
		if (hit == KWL_PLAIN_HIT_MORE && layout.apps_hidden == 0U)
			bad++;
		if (hit == KWL_PLAIN_HIT_LAUNCHER && (layout.launcher_shown == 0U || x < 0 || x >= KWL_PLAIN_LAUNCHER_END))
			bad++;
	}
	check_int(bad, 0, "R1 random layouts keep their invariants");

	/* One input near the limits of 32 bits must not trap. */
	make_inputs(&in, INT32_MAX, INT32_MAX, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 0xFFFFFFFFU);
	kwl_plain_bar_layout(&in, &layout);
	check(layout.width == INT32_MAX, "R1 large width kept");
	check(layout.clock_shown == 0U, "R1 clock text as wide as the output is not shown");

	make_inputs(&in, INT32_MAX, 100, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 0xFFFFFFFFU);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.clock_pill_x, (long long)INT32_MAX - 8 - 132, "R1 large width clock pill x");
	check(layout.apps_shown + layout.apps_hidden == 0xFFFFFFFFU, "R1 every application is counted");

	make_inputs(&in, INT32_MIN, INT32_MIN, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 7U);
	kwl_plain_bar_layout(&in, &layout);
	check_int(layout.width, 0, "R1 smallest width is 0");
	check_int(layout.clock_shown, 0, "R1 smallest width: no clock");
}
