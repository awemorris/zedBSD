/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The presses on the desktop's icons: what a click, a double click, a touch
 * pad's tap and drag (a click, then a press held at the same place), a
 * finger's taps and a held press do.  The desktop is laid out as main.c
 * does and given the events main.c gives; opening an item and the
 * compositor's drag are watched instead of carried out.  The other
 * stand-ins for the compositor and the settings are those of
 * files-async-host-test.c, built into this program without its main.
 *
 *   test FONT WORKDIR
 */

#include "files.h"
#include "touch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The desktop's size. */
#define TEST_WIDTH	1280
#define TEST_HEIGHT	766

/* The items made: files and then one folder. */
#define TEST_FILES	3
#define TEST_ITEMS	4

/* How long a button is down in a quick click, and up between two, in milliseconds. */
#define TEST_DOWN_MS	40U
#define TEST_UP_MS	120U

void __wrap_fm_open_entry(struct fm_app *app, int index, int opener);
int __wrap_fm_apps_spawn(char *const *arguments);

static void check(const char *name, int condition);
static void start(void);
static void button(int pressed, int dx, int dy, uint32_t modifiers);
static void button_at(int pressed, int x, int y, uint32_t modifiers);
static void motion(int dx, int dy);
static void click(uint32_t modifiers);
static void drag_done(void);
static void finger(unsigned type, int dx, int dy);
static void finger_events(void);
static void check_mouse(void);
static void check_tap_drag(void);
static void check_selection(void);
static void check_empty(void);
static void check_touch(void);

static struct fm_app test_app;
static struct fm_touch test_touch;
static unsigned test_checks;
static unsigned test_failures;

/* The time the events are given at, in milliseconds. */
static uint64_t test_now = 1000000U;

/* The item pressed, and the middle of its cell. */
static int test_item;
static int test_x;
static int test_y;

/* The items opened since start, and the last one. */
static unsigned test_opened;
static char test_opened_name[FM_NAME_MAX + 1];

/*
 * Gives the desktop each way of pressing an item.
 */
int
main(
	int argc,
	char **argv)
{
	static struct kl_text text;
	struct kl_canvas canvas;
	struct fm_tab *tab;
	char folder[FM_PATH_MAX];
	char path[FM_PATH_MAX];
	uint32_t *pixels;
	FILE *file;
	int index;
	int error;

	/* A desktop of three files and a folder, and settings of its own. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s font workdir\n", argv[0]);
		return 2;
	}
	(void)setenv("HOME", argv[2], 1);
	(void)unsetenv("XDG_CONFIG_HOME");
	(void)unsetenv("XDG_DATA_HOME");
	(void)snprintf(folder, sizeof(folder), "%s/Desktop", argv[2]);
	(void)mkdir(folder, 0755);
	for (index = 0; index < TEST_FILES; index++) {
		(void)snprintf(path, sizeof(path), "%s/Desktop/note-%d.txt", argv[2], index);
		file = fopen(path, "w");
		if (file == NULL)
			return 2;
		fclose(file);
	}
	(void)snprintf(path, sizeof(path), "%s/Desktop/folder", argv[2]);
	(void)mkdir(path, 0755);

	/* The desktop, its items read. */
	error = kl_text_open(&text, argv[1], NULL);
	if (error != 0)
		return 2;
	fm_palette_set();
	error = fm_app_init(&test_app, &text, folder);
	if (error != 0)
		return 2;
	test_app.desktop = 1;
	tab = fm_ui_tab(&test_app);
	for (index = 0; index < 500; index++) {
		if (tab->reading == NULL && tab->listing.count == TEST_ITEMS)
			break;
		test_now += 10U;
		fm_ui_tick(&test_app, test_now);
		usleep(10000);
	}

	/* Its first frame, which lays them out. */
	pixels = calloc((size_t)TEST_WIDTH * TEST_HEIGHT, sizeof(*pixels));
	if (pixels == NULL)
		return 2;
	error = kl_canvas_init(&canvas, pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return 2;
	fm_desktop_draw(&test_app, &canvas);
	check("the items are laid out", test_app.desk.place_count == TEST_ITEMS);
	error = fm_touch_open(&test_touch);
	if (error != 0 || test_app.desk.place_count != TEST_ITEMS)
		return 2;

	/* Each way, on a file and on the folder. */
	for (test_item = 0; test_item < TEST_ITEMS; test_item++) {
		if (test_item == 1 || test_item == 2)
			continue;
		fprintf(stderr, "item %s\n", tab->listing.entries[test_item].name);
		check_mouse();
		check_tap_drag();
		check_touch();
	}

	/* Several items, and the empty ground. */
	test_item = 1;
	check_selection();
	check_empty();

	/* All is released. */
	fm_touch_close(&test_touch);
	fm_desktop_release(&test_app.desk);
	fm_app_release(&test_app);
	kl_canvas_release(&canvas);
	free(pixels);
	kl_text_close(&text);

	/* The result. */
	if (test_failures != 0U) {
		printf("files-desktop-press: FAIL (%u)\n", test_failures);
		return 1;
	}
	printf("files-desktop-press: PASS (%u checks)\n", test_checks);
	return 0;
}

/* Watches a file's opening. */
void
__wrap_fm_open_entry(
	struct fm_app *app,
	int index,
	int opener)
{
	struct fm_tab *tab;

	(void)opener;

	/* One more opened, and its name. */
	tab = fm_ui_tab(app);
	test_opened++;
	(void)snprintf(test_opened_name, sizeof(test_opened_name), "%s", tab->listing.entries[index].name);
}

/* Watches the Files window a folder opens in. */
int
__wrap_fm_apps_spawn(
	char *const *arguments)
{
	const char *name;

	/* One more opened, and the folder's name. */
	test_opened++;
	name = strrchr(arguments[1], '/');
	(void)snprintf(test_opened_name, sizeof(test_opened_name), "%s", name + 1);
	return 0;
}

/* Counts one check and tells a failed one. */
static void
check(
	const char *name,
	int condition)
{
	test_checks++;
	if (condition)
		return;
	test_failures++;
	printf("FAIL %s\n", name);
}

/* Starts a case: nothing selected or opened, long after the last click, the item's cell worked out. */
static void
start(void)
{
	struct kl_rect cell;

	/* The case before is long over. */
	test_now += 5000U;
	test_opened = 0U;
	test_opened_name[0] = '\0';
	test_app.request = FM_REQUEST_NONE;
	fm_select_none(fm_ui_tab(&test_app));

	/* The middle of the item's cell. */
	(void)fm_desktop_cell_rect(test_app.desk.places[test_item].column, test_app.desk.places[test_item].row, TEST_WIDTH, TEST_HEIGHT, &cell);
	test_x = cell.x + cell.width / 2;
	test_y = cell.y + cell.height / 2;
}

/* Presses or releases the left button at a distance from the item's middle. */
static void
button(
	int pressed,
	int dx,
	int dy,
	uint32_t modifiers)
{
	button_at(pressed, test_x + dx, test_y + dy, modifiers);
}

/* Presses or releases the left button at a place. */
static void
button_at(
	int pressed,
	int x,
	int y,
	uint32_t modifiers)
{
	struct fm_event event;

	/* The event, as the window gives it. */
	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_BUTTON;
	event.button = FM_BUTTON_LEFT;
	event.pressed = pressed;
	event.x = x;
	event.y = y;
	event.modifiers = modifiers;
	event.time = test_now;
	fm_desktop_event(&test_app, &event);
}

/* Moves the pointer to a distance from the item's middle. */
static void
motion(
	int dx,
	int dy)
{
	struct fm_event event;

	/* The event, as the window gives it. */
	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_MOTION;
	event.x = test_x + dx;
	event.y = test_y + dy;
	event.time = test_now;
	fm_desktop_event(&test_app, &event);
}

/* Clicks the item, and waits as long as between two quick clicks. */
static void
click(
	uint32_t modifiers)
{
	button(1, 0, 0, modifiers);
	test_now += TEST_DOWN_MS;
	button(0, 0, 0, modifiers);
	test_now += TEST_UP_MS;
}

/* Ends the desktop's drag, as the compositor does. */
static void
drag_done(void)
{
	struct fm_event event;

	/* The drag's end, dropped somewhere. */
	test_now += 200U;
	memset(&event, 0, sizeof(event));
	event.type = FM_EVENT_DRAG_DONE;
	event.pressed = 1;
	event.time = test_now;
	fm_desktop_event(&test_app, &event);
	test_app.request = FM_REQUEST_NONE;
}

/* The mouse: a click, a double click, a slow pair, a second press held long or hardly moved, and a third. */
static void
check_mouse(void)
{
	struct fm_tab *tab;
	const char *name;
	uint64_t total;

	/* One click selects and opens nothing. */
	tab = fm_ui_tab(&test_app);
	name = tab->listing.entries[test_item].name;
	start();
	click(0U);
	check("a click opens nothing", test_opened == 0U);
	check("a click selects the item", fm_select_count(tab, &total) == 1U && tab->listing.entries[test_item].selected);

	/* The second press alone opens nothing; its release opens the item once. */
	button(1, 0, 0, 0U);
	check("the second press alone opens nothing", test_opened == 0U);
	test_now += TEST_DOWN_MS;
	button(0, 0, 0, 0U);
	check("the second release opens the item", test_opened == 1U && strcmp(test_opened_name, name) == 0);
	check("a double click drags nothing", test_app.request != FM_REQUEST_DRAG_OUT);
	check("a double click leaves no press held", !test_app.desk.pressing && !test_app.desk.press_open);

	/* A third quick click is a first one again. */
	test_now += TEST_UP_MS;
	click(0U);
	check("a third click opens nothing more", test_opened == 1U);

	/* Two clicks far apart in time. */
	start();
	click(0U);
	test_now += 1000U;
	click(0U);
	check("two slow clicks open nothing", test_opened == 0U);

	/* The second press held for long without moving. */
	start();
	click(0U);
	button(1, 0, 0, 0U);
	test_now += 3000U;
	button(0, 0, 0, 0U);
	check("a second press held long opens at its release", test_opened == 1U);

	/* The second press moved less than a drag, there and back. */
	start();
	click(0U);
	button(1, 0, 0, 0U);
	motion(3, 2);
	check("a little motion opens nothing yet", test_opened == 0U);
	check("a little motion drags nothing", test_app.request != FM_REQUEST_DRAG_OUT);
	button(0, 3, 2, 0U);
	check("a second click that moved a little opens", test_opened == 1U);
}

/* A touch pad's tap and drag: a click, then a press at the same place that moves. */
static void
check_tap_drag(void)
{
	struct fm_tab *tab;

	/* The tap, the press, and the finger's first millimetre. */
	tab = fm_ui_tab(&test_app);
	start();
	click(0U);
	button(1, 0, 0, 0U);
	motion(4, 0);
	motion(30, 12);
	check("a tap and drag opens nothing", test_opened == 0U);
	check("a tap and drag drags the item", test_app.request == FM_REQUEST_DRAG_OUT && test_app.desk.dragging);
	check("the dragged item is selected", tab->listing.entries[test_item].selected && test_app.drag_count == 1);

	/* A release that comes before the drag's end, and the end. */
	button(0, 30, 12, 0U);
	drag_done();
	check("the drag's end opens nothing", test_opened == 0U);

	/* A tap right after the drag is a first click. */
	click(0U);
	check("a tap after the drag opens nothing", test_opened == 0U);
	click(0U);
	check("two taps after the drag open", test_opened == 1U);

	/* The press of a first click that moves drags as before. */
	start();
	button(1, 0, 0, 0U);
	motion(30, 12);
	check("a press that moves drags", test_app.request == FM_REQUEST_DRAG_OUT);
	drag_done();
	check("and opens nothing", test_opened == 0U);
}

/* Several items selected: a held press drags them all, also as the second press after the click that added the last. */
static void
check_selection(void)
{
	struct fm_tab *tab;
	uint64_t total;

	/* All selected, then a press on one that moves. */
	tab = fm_ui_tab(&test_app);
	start();
	fm_select_all(tab);
	button(1, 0, 0, 0U);
	motion(30, 12);
	check("a drag takes all the selected items", test_app.request == FM_REQUEST_DRAG_OUT && test_app.drag_count == TEST_ITEMS);
	drag_done();

	/* A Ctrl click adds the item, and a press right after it drags them both. */
	start();
	fm_select_only(tab, 0);
	click(FM_MOD_CTRL);
	button(1, 0, 0, 0U);
	motion(30, 12);
	check("a drag right after a Ctrl click takes both", test_app.request == FM_REQUEST_DRAG_OUT && test_app.drag_count == 2);
	check("and opens nothing", test_opened == 0U);
	drag_done();

	/* A double click among the selected items opens its item alone. */
	start();
	fm_select_all(tab);
	click(0U);
	click(0U);
	check("a double click opens one of the selected items", test_opened == 1U && fm_select_count(tab, &total) == 1U);

	/* A Ctrl click then a double click's second press released in place opens that item alone. */
	start();
	fm_select_only(tab, 0);
	click(FM_MOD_CTRL);
	click(0U);
	check("a second press in place opens its item alone", test_opened == 1U && strcmp(test_opened_name, tab->listing.entries[test_item].name) == 0);
}

/* The empty ground: a double click opens nothing, and a click there is no half of an item's. */
static void
check_empty(void)
{
	struct fm_tab *tab;
	uint64_t total;
	int x;
	int y;

	/* Two quick clicks far from the items. */
	tab = fm_ui_tab(&test_app);
	start();
	x = 40;
	y = TEST_HEIGHT - 40;
	button_at(1, x, y, 0U);
	button_at(0, x, y, 0U);
	test_now += TEST_UP_MS;
	button_at(1, x, y, 0U);
	button_at(0, x, y, 0U);
	check("a double click on the empty ground opens nothing", test_opened == 0U && fm_select_count(tab, &total) == 0U);
	check("and leaves no band", !test_app.desk.band);

	/* An item's second press, then a press on the empty ground without its release seen. */
	start();
	click(0U);
	button(1, 0, 0, 0U);
	button_at(1, x, y, 0U);
	button_at(0, x, y, 0U);
	check("a press elsewhere ends the double click", test_opened == 0U);
	button_at(1, x, y, 0U);
	button_at(0, x, y, 0U);
	check("and later clicks there open nothing", test_opened == 0U && !test_app.desk.band);

	/* A click on an item, one on the empty ground, one on the item. */
	start();
	click(0U);
	button_at(1, x, y, 0U);
	button_at(0, x, y, 0U);
	click(0U);
	check("a click elsewhere between two opens nothing", test_opened == 0U);
}

/* A finger on the screen: one tap, two taps, and a long press that moves. */
static void
check_touch(void)
{
	/* One tap selects. */
	start();
	finger(FM_TOUCH_DOWN, 0, 0);
	test_now += TEST_DOWN_MS;
	finger(FM_TOUCH_UP, 0, 0);
	check("a finger's tap opens nothing", test_opened == 0U);
	check("a finger's tap selects", fm_ui_tab(&test_app)->listing.entries[test_item].selected);

	/* A second one opens. */
	test_now += TEST_UP_MS;
	finger(FM_TOUCH_DOWN, 1, 1);
	test_now += TEST_DOWN_MS;
	finger(FM_TOUCH_UP, 1, 1);
	check("a finger's two taps open once", test_opened == 1U);

	/* A long press that moves drags. */
	start();
	finger(FM_TOUCH_DOWN, 0, 0);
	test_now += 1000U;
	finger_events();
	finger(FM_TOUCH_MOTION, 40, 20);
	test_now += 16U;
	finger(FM_TOUCH_MOTION, 60, 30);
	check("a finger's long press and move drags", test_app.request == FM_REQUEST_DRAG_OUT);
	check("and opens nothing", test_opened == 0U);

	/* The compositor has the finger from here. */
	test_now += 16U;
	(void)fm_touch_tick(&test_touch, test_now * 1000U);
	finger(FM_TOUCH_CANCEL, 0, 0);
	drag_done();
}

/* Gives one finger's event at a distance from the item's middle, and the desktop the pointer events it made. */
static void
finger(
	unsigned type,
	int dx,
	int dy)
{
	struct fm_touch_event event;

	/* The event, as the window queues it. */
	memset(&event, 0, sizeof(event));
	event.type = type;
	event.x = (float)(test_x + dx);
	event.y = (float)(test_y + dy);
	event.time = (uint32_t)test_now;
	event.serial = 1U;
	event.area = FM_TOUCH_CONTENT;
	event.arrival = test_now * 1000U;
	fm_touch_event(&test_touch, &event);
	finger_events();
}

/* Hands the desktop the pointer events the fingers made, as main.c does. */
static void
finger_events(void)
{
	struct fm_touch_pointer made;
	struct fm_event event;
	int taken;

	/* Time moves on for the gestures, and each event goes to the desktop. */
	(void)fm_touch_tick(&test_touch, test_now * 1000U);
	for (;;) {
		taken = fm_touch_take_pointer(&test_touch, &made);
		if (!taken)
			break;
		memset(&event, 0, sizeof(event));
		event.type = FM_EVENT_MOTION;
		event.x = made.x;
		event.y = made.y;
		event.time = made.time;
		if (made.kind != FM_TOUCH_POINTER_MOTION) {
			event.type = FM_EVENT_BUTTON;
			event.button = FM_BUTTON_LEFT;
			if (made.button == FM_TOUCH_RIGHT)
				event.button = FM_BUTTON_RIGHT;
			event.pressed = made.kind == FM_TOUCH_POINTER_PRESS;
		}
		fm_desktop_event(&test_app, &event);
	}
}
