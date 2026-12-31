/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot menu's screens, rows, keys and countdown.
 *
 * A screen is a list of row codes, made when the screen or the narrowing text
 * changes; one row is worded only when it is asked for, so a list of a
 * thousand files costs no thousand rows.  Each screen is up to four functions
 * in a table: one that makes its codes, one that words a row, one that does
 * what Enter does on it and one that takes the keys of its own.  The screens
 * of the options, of typing them and of saving are in boot-menu-options.c,
 * those of a recovery and a failed start in boot-menu-recovery.c and the
 * command line in boot-menu-cli.c.
 */

#include "bootloader/common/boot-menu-internal.h"
#include "bootloader/common/boot-override.h"

/* The rows of the main screen. */
#define CODE_MAIN_START 1U
#define CODE_MAIN_CHOOSE 2U
#define CODE_MAIN_RECOVERY 3U
#define CODE_MAIN_CLI 4U
#define CODE_MAIN_FIRMWARE 5U
#define CODE_MAIN_RESTART 6U
#define CODE_MAIN_POWER_OFF 7U
#define CODE_MAIN_OTHER 8U

/* The rows of the screen that chooses what to start. */
#define CODE_CUSTOM_KERNEL 1U
#define CODE_CUSTOM_SYSTEM 2U
#define CODE_CUSTOM_DATA 3U
#define CODE_CUSTOM_OPTIONS 4U
#define CODE_CUSTOM_BEFORE 5U
#define CODE_CUSTOM_ONCE 6U
#define CODE_CUSTOM_SAVE 7U

/* A list's rows: an item by its place in the list, or a partition by its place in the machine's table. */
#define CODE_PARTITION 0x1000U

/* The codes from here on are rows that cannot be selected. */
#define CODE_UNSELECTABLE MENU_CODE_UNSELECTABLE
#define CODE_GAP 0x2000U
#define CODE_GROUP_PARTITION 0x2001U
#define CODE_GROUP_EFI 0x2002U
#define CODE_GROUP_INSTALLED 0x2003U
#define CODE_READING 0x2004U
#define CODE_NO_MATCH 0x2005U
#define CODE_NONE_FOUND 0x2006U
#define CODE_TRUNCATED 0x2007U
#define CODE_UNREAD 0x2008U
#define CODE_OTHERS_CUT 0x2009U

/* How many rows the page keys move by. */
#define PAGE_ROWS 10U

/* A list with more names than this can be narrowed. */
#define NARROW_ABOVE 6U

/* The quotation marks around a narrowing text. */
#define QUOTE_LEFT "\xe2\x80\x9c"
#define QUOTE_RIGHT "\xe2\x80\x9d"

/* The mismatch of an image and its kernel, and what saving may do. */
#define TEXT_MISMATCH "The kernel and the system image are not of the same version. The system may not start."
#define TEXT_SAVE "If the system does not come up with the new settings, the next start uses the old ones."

/*
 * What one screen is: its words, and the functions that make and act on its
 * rows.  key takes the keys of the screen's own first and returns 0 for the
 * others.
 */
struct menu_screen_entry {
	const char *title;
	const char *sub;
	void (*fill)(struct zbl_menu *menu);
	void (*row)(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
	enum zbl_menu_action (*enter)(struct zbl_menu *menu, unsigned code);
	int (*key)(struct zbl_menu *menu, const struct zbl_menu_key *key, enum zbl_menu_action *action);
};

static void main_fill(struct zbl_menu *menu);
static void main_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
static enum zbl_menu_action main_enter(struct zbl_menu *menu, unsigned code);
static void custom_fill(struct zbl_menu *menu);
static void custom_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
static enum zbl_menu_action custom_enter(struct zbl_menu *menu, unsigned code);
static void list_fill(struct zbl_menu *menu);
static void list_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
static enum zbl_menu_action list_enter(struct zbl_menu *menu, unsigned code);
static void other_fill(struct zbl_menu *menu);
static void other_row(const struct zbl_menu *menu, unsigned code, struct zbl_menu_row *row);
static enum zbl_menu_action other_enter(struct zbl_menu *menu, unsigned code);

/* The screens, by their number. */
static const struct menu_screen_entry screens[] = {
	{ "zedBSD", "Choose what to do. Nothing here changes the disk unless you save it.", main_fill, main_row, main_enter, NULL },
	{ "Choose what to start", "Start once keeps the saved settings as they are.", custom_fill, custom_row, custom_enter, NULL },
	{ "Kernel", "Newest first. Type part of a name to narrow the list.", list_fill, list_row, list_enter, NULL },
	{ "System", "An image is the whole system in one read-only file.", list_fill, list_row, list_enter, NULL },
	{ "Data", "Where an image keeps what you change.", list_fill, list_row, list_enter, NULL },
	{ "Options", "Added to the ones zedbsd.cfg always has.", menu_options_fill, menu_options_row, menu_options_enter, menu_options_key },
	{ "Type options", "One or more of name=value, with a blank between them.", menu_extra_fill, menu_extra_row, menu_extra_enter, menu_extra_key },
	{ "Save as the usual start?", "", menu_save_fill, menu_save_row, menu_save_enter, NULL },
	{ "Recovery", "Starts a system image from the EFI partition with a text console. The installed system is not used and stays as it is.",
	  menu_recovery_fill, menu_recovery_row, menu_recovery_enter, NULL },
	{ "zedBSD could not be started", "", menu_failed_fill, menu_failed_row, menu_failed_enter, menu_failed_key },
	{ "Command line", "Everything the menu does, typed.", NULL, NULL, NULL, menu_cli_key },
	{ "Start another system", "The machine restarts and starts the one you choose, this time only.", other_fill, other_row, other_enter, NULL },
};

/* The month names a date is written with. */
static const char *const month_names[12] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
};

static int screen_is_list(enum zbl_menu_screen screen);
static int screen_reads_disk(enum zbl_menu_screen screen);
static enum zbl_menu_action disk_ask(struct zbl_menu *menu);
static int list_takes(const struct zbl_menu *menu, const struct zbl_boot_item *item);
static unsigned list_total(const struct zbl_menu *menu);
static int list_narrows(const struct zbl_menu *menu);
static int current_row(const struct zbl_menu *menu, unsigned code);
static void select_current(struct zbl_menu *menu);
static int row_selectable(const struct zbl_menu *menu, size_t index);
static size_t row_next(const struct zbl_menu *menu, size_t from);
static size_t row_previous(const struct zbl_menu *menu, size_t from);
static int selection_move(struct zbl_menu *menu, enum zbl_menu_key_kind kind);
static enum zbl_menu_action key_act(struct zbl_menu *menu, const struct zbl_menu_key *key);
static enum zbl_menu_action filter_act(struct zbl_menu *menu, const struct zbl_menu_key *key);
static void note_build(struct zbl_menu *menu);
static void changes_word(const struct zbl_menu *menu, struct menu_text *text);
static void size_append(struct menu_text *text, uint64_t size);
static void date_append(const struct zbl_menu *menu, struct menu_text *text, int64_t modified);
static void two_digits(struct menu_text *text, unsigned number);
static void text_cut(struct menu_text *text);

/*
 * Starts the menu on its main screen over a machine, which must stay for as
 * long as the menu is used.
 */
void
zbl_menu_init(
	struct zbl_menu *menu,
	const struct zbl_menu_machine *machine)
{
	struct zbl_config_report report;
	unsigned char *bytes;
	size_t index;

	/* Clears the whole menu byte by byte; there is no memset in the loader. */
	bytes = (unsigned char *)menu;
	for (index = 0U; index < sizeof(*menu); index++)
		bytes[index] = 0U;

	/* Takes the machine and makes the first configuration. */
	menu->machine = machine;
	menu->screen = ZBL_MENU_MAIN;
	menu_config_init(menu);
	menu_cli_init(menu);

	/* An unchanged menu starts the settings of this start alone, or else the saved ones. */
	menu->started = machine->saved;
	menu->started_good = menu->saved_good;
	if (machine->started != NULL) {
		menu->started = machine->started;
		menu->started_good = zbl_config_check(machine->started->text, machine->started->size, ZBL_CONFIG_FOR_BOOT, machine->uuid, &menu->workspace, &report);
	}

	/* Counts down only toward settings that can be booted. */
	if (menu->started_good)
		menu->seconds = ZBL_MENU_SECONDS;

	/* Words the note the countdown shows. */
	note_build(menu);

	/* Shows the main screen on its first row. */
	menu_show(menu);
	menu_select_first(menu);
}

/*
 * Takes one key and reports what the loader does next.
 *
 * Any key, even one the menu does not use, ends the countdown for good and
 * takes a refusal off the screen.
 */
enum zbl_menu_action
zbl_menu_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key)
{
	enum zbl_menu_action action;
	int changed;

	/* No key is not a key. */
	if (menu == NULL || key == NULL || key->kind == ZBL_MENU_KEY_NONE)
		return ZBL_MENU_NONE;

	/* The countdown ends with the first key. */
	changed = 0;
	if (menu->seconds != 0U) {
		menu->seconds = 0U;
		note_build(menu);
		changed = 1;
	}

	/* So does the refusal shown. */
	if (menu->refused) {
		menu->refused = 0;
		changed = 1;
	}

	/* Does what the key asks; a screen that only lost a text is still drawn. */
	action = key_act(menu, key);
	if (action == ZBL_MENU_NONE && changed)
		return ZBL_MENU_DRAW;

	/* Reports the action. */
	return action;
}

/*
 * Counts one second of an untouched menu.
 *
 * At the end of the countdown the settings an unchanged menu starts are
 * booted.
 */
enum zbl_menu_action
zbl_menu_second(
	struct zbl_menu *menu)
{
	/* Nothing counts once a key was taken. */
	if (menu == NULL || menu->seconds == 0U)
		return ZBL_MENU_NONE;

	/* The last second boots the settings as they are. */
	menu->seconds--;
	note_build(menu);
	if (menu->seconds == 0U && menu->restarting)
		return ZBL_MENU_RESTART;
	if (menu->seconds == 0U) {
		menu->result = menu->started;
		return ZBL_MENU_BOOT;
	}

	/* The screen is drawn every ten seconds and in the last five. */
	if (menu->seconds % 10U == 0U || menu->seconds <= 5U)
		return ZBL_MENU_DRAW;

	/* Reports nothing to draw. */
	return ZBL_MENU_NONE;
}

/*
 * Starts a countdown that restarts the machine, which any key ends as it ends
 * the one of a new menu.
 */
void
zbl_menu_restart_count(
	struct zbl_menu *menu)
{
	/* Refuses a call without its menu. */
	if (menu == NULL)
		return;

	/* Counts from the whole time and says so. */
	menu->restarting = 1;
	menu->seconds = ZBL_MENU_SECONDS;
	note_build(menu);
}

/*
 * Opens the command line over the main screen, whatever screen is shown, so
 * that its Esc goes back to the main screen.  The choices and the countdown
 * stay as they are.  Reports ZBL_MENU_LIST the first time, when the disk was
 * not read yet.
 */
enum zbl_menu_action
zbl_menu_open_cli(
	struct zbl_menu *menu)
{
	enum zbl_menu_action action;

	/* Refuses a call without its menu. */
	if (menu == NULL)
		return ZBL_MENU_NONE;

	/* Without storage for the command line the shown screen stays. */
	if (menu->machine->ok == NULL)
		return ZBL_MENU_DRAW;

	/* The main screen with nothing behind it, which reads no disk. */
	(void)menu_start_over(menu, ZBL_MENU_MAIN);
	action = menu_go(menu, ZBL_MENU_CLI);

	/* Reports a disk to read, or a screen to draw. */
	return action;
}

/*
 * Takes the list the loader has read into the machine's list; complete is 0
 * when some files could not be read.
 */
void
zbl_menu_listed(
	struct zbl_menu *menu,
	int complete)
{
	int list;
	int selectable;

	/* Refuses a call without its menu. */
	if (menu == NULL)
		return;

	/* A data image to choose by default may now exist. */
	menu->listed = 1;
	menu->incomplete = !complete;
	menu_rebuild(menu);
	menu_show(menu);

	/* A list just read is placed on what is chosen. */
	list = screen_is_list(menu->screen);
	if (list) {
		select_current(menu);
		return;
	}

	/* Elsewhere a row that cannot be selected gives way to the first that can. */
	selectable = row_selectable(menu, menu->selected);
	if (!selectable)
		menu_select_first(menu);
}

/*
 * Shows why the loader did not do what was asked, until the next key.
 */
void
zbl_menu_refuse(
	struct zbl_menu *menu,
	const char *text)
{
	struct menu_text refusal;

	/* Refuses a call without its objects. */
	if (menu == NULL || text == NULL)
		return;

	/* On the command line the refusal is a part of the output. */
	if (menu->screen == ZBL_MENU_CLI && menu->machine->ok != NULL) {
		menu_cli_refused(menu, text);
		return;
	}

	/* Keeps a copy, cut to the room. */
	menu_text_start(&refusal, menu->refusal, sizeof(menu->refusal));
	menu_text(&refusal, text);
	menu->refused = 1;
}

/*
 * Describes the screen but its rows.
 */
void
zbl_menu_page(
	const struct zbl_menu *menu,
	struct zbl_menu_page *page)
{
	const char *notice;
	int list;

	/* Refuses a call without its objects. */
	if (menu == NULL || page == NULL)
		return;

	/* The texts every screen has. */
	page->title = screens[menu->screen].title;
	page->sub = menu->sub;
	page->note = menu->note;
	page->enter = "choose";
	page->space = "";
	page->rows = menu->shown_count;
	page->selected = menu->selected;
	page->narrows = 0;
	list = screen_is_list(menu->screen);
	if (list)
		page->narrows = list_narrows(menu);

	/* The keys that do more on the screens of the options. */
	if (menu->screen == ZBL_MENU_OPTIONS)
		page->space = "turn on or off";
	else if (menu->screen == ZBL_MENU_EXTRA)
		page->enter = "keep";
	else if (menu->screen == ZBL_MENU_CLI)
		page->enter = "run";

	/* The screens that change or save show the settings as a line; typing shows an example. */
	page->line = "";
	if (menu->screen == ZBL_MENU_CUSTOM || menu->screen == ZBL_MENU_OPTIONS || menu->screen == ZBL_MENU_SAVE)
		page->line = menu->line;
	else if (menu->screen == ZBL_MENU_EXTRA)
		page->line = "Example: xe.native=off display.mode=1920x1080";

	/* A refusal comes first on every screen, then the screen's own warning. */
	notice = menu->machine->notice;
	page->warning = "";
	if (menu->refused) {
		page->warning = menu->refusal;
	} else if (menu->screen == ZBL_MENU_CUSTOM) {
		if (menu->problem != MENU_PROBLEM_NONE)
			page->warning = menu->problem_text;
		else if (menu->mismatched)
			page->warning = TEXT_MISMATCH;
		else
			page->warning = menu->dropped;
	} else if (menu->screen == ZBL_MENU_SAVE) {
		page->warning = TEXT_SAVE;
		if (menu->dropped[0] != '\0')
			page->warning = menu->dropped;
	} else if (menu->screen == ZBL_MENU_MAIN && notice != NULL) {
		page->warning = notice;
	} else if (menu->screen == ZBL_MENU_SYSTEM && !menu->boot0_ok) {
		page->warning = MENU_TEXT_BOOT0_ELSEWHERE;
	} else if (menu->screen == ZBL_MENU_RECOVERY) {
		page->warning = menu_recovery_warning(menu);
	}
}

/*
 * Words one row of the screen; a row past the screen's end is an empty gap.
 */
void
zbl_menu_row(
	const struct zbl_menu *menu,
	size_t index,
	struct zbl_menu_row *row)
{
	/* Refuses a call without its objects. */
	if (menu == NULL || row == NULL)
		return;

	/* Starts with an empty row. */
	row->kind = ZBL_MENU_ROW_GAP;
	row->mark = ZBL_MENU_MARK_NONE;
	row->off = 0;
	row->turns = 0;
	row->name[0] = '\0';
	row->detail[0] = '\0';

	/* Lets the screen word its own row. */
	if (index >= menu->shown_count || screens[menu->screen].row == NULL)
		return;

	/* Words it. */
	screens[menu->screen].row(menu, menu->shown[index], row);
}

/*
 * Gives the configuration of the last boot action, or NULL before one and
 * after the choices changed it.
 */
const struct zbl_config *
zbl_menu_result(
	const struct zbl_menu *menu)
{
	/* Refuses a call without its menu. */
	if (menu == NULL)
		return NULL;

	/* Reports the text kept for the loader. */
	return menu->result;
}

/*
 * Gives the other entry of the last action to start one, or NULL before one.
 */
const struct zbl_menu_other *
zbl_menu_other_chosen(
	const struct zbl_menu *menu)
{
	/* Refuses a call without its menu. */
	if (menu == NULL)
		return NULL;

	/* Reports the entry kept for the loader. */
	return menu->other;
}

/*
 * Leaves the shown screen for another one, remembering where it was.
 *
 * It reports ZBL_MENU_LIST the first time a screen that needs the disk is
 * opened before the disk was read.
 */
enum zbl_menu_action
menu_go(
	struct zbl_menu *menu,
	enum zbl_menu_screen screen)
{
	enum zbl_menu_action action;
	int list;

	/* A screen too deep is not opened. */
	if (menu->depth >= ZBL_MENU_STACK_MAX)
		return ZBL_MENU_NONE;

	/* Without storage for it the command line is not opened. */
	if (screen == ZBL_MENU_CLI && menu->machine->ok == NULL)
		return ZBL_MENU_DRAW;

	/* Remembers the screen left and its row. */
	menu->stack[menu->depth].screen = menu->screen;
	menu->stack[menu->depth].selected = menu->selected;
	menu->depth++;

	/* Shows the new screen with nothing narrowed. */
	menu->screen = screen;
	menu->filter_length = 0U;
	menu->filter[0] = '\0';

	/* Makes its rows. */
	menu_show(menu);

	/* A list starts on what is chosen, any other screen on its first row. */
	list = screen_is_list(screen);
	if (list)
		select_current(menu);
	else
		menu_select_first(menu);

	/* The disk is asked for once. */
	action = disk_ask(menu);

	/* Reports a disk to read, or a screen to draw. */
	return action;
}

/*
 * Shows a screen on its first row with nothing behind it.
 */
enum zbl_menu_action
menu_start_over(
	struct zbl_menu *menu,
	enum zbl_menu_screen screen)
{
	enum zbl_menu_action action;

	/* Forgets the screens left, and anything narrowed. */
	menu->depth = 0U;
	menu->screen = screen;
	menu->filter_length = 0U;
	menu->filter[0] = '\0';
	menu_show(menu);
	menu_select_first(menu);

	/* The disk is asked for once. */
	action = disk_ask(menu);

	/* Reports a disk to read, or a screen to draw. */
	return action;
}

/*
 * Goes back to the screen left, on the row it was left at.
 */
void
menu_back(
	struct zbl_menu *menu)
{
	int selectable;

	/* There is nothing behind the first screen. */
	if (menu->depth == 0U)
		return;

	/* Takes the screen left, with nothing narrowed. */
	menu->depth--;
	menu->screen = menu->stack[menu->depth].screen;
	menu->filter_length = 0U;
	menu->filter[0] = '\0';
	menu_show(menu);

	/* Its row is selected again when the screen still has it. */
	menu->selected = menu->stack[menu->depth].selected;
	selectable = row_selectable(menu, menu->selected);
	if (!selectable)
		menu_select_first(menu);
}

/*
 * Starts a text in a buffer.
 */
void
menu_text_start(
	struct menu_text *text,
	char *bytes,
	size_t capacity)
{
	/* The buffer holds an empty text. */
	text->bytes = bytes;
	text->capacity = capacity;
	text->length = 0U;
	text->cut = 0;
	if (capacity != 0U)
		bytes[0] = '\0';
}

/*
 * Appends a string to a text.
 */
void
menu_text(
	struct menu_text *text,
	const char *string)
{
	size_t length;

	/* Measures and appends it. */
	length = 0U;
	while (string[length] != '\0')
		length++;

	/* Appends what was measured. */
	menu_text_bytes(text, string, length);
}

/*
 * Appends bytes to a text; a text that does not fit ends in "..." and takes
 * nothing more.
 */
void
menu_text_bytes(
	struct menu_text *text,
	const char *bytes,
	size_t length)
{
	size_t index;

	/* Appends byte by byte, keeping the text terminated. */
	for (index = 0U; index < length; index++) {
		if (text->cut)
			return;

		/* A byte past the room ends the text. */
		if (text->length + 1U >= text->capacity) {
			text_cut(text);
			return;
		}

		/* Puts the byte and keeps the end marked. */
		text->bytes[text->length] = bytes[index];
		text->length++;
		text->bytes[text->length] = '\0';
	}
}

/*
 * Appends a number in decimal to a text.
 */
void
menu_number(
	struct menu_text *text,
	uint64_t number)
{
	char digits[20];
	size_t at;

	/* Writes the digits from the last one back. */
	at = sizeof(digits);
	do {
		at--;
		digits[at] = (char)('0' + (number % 10U));
		number /= 10U;
	} while (number != 0U);

	/* Appends the digits written. */
	menu_text_bytes(text, digits + at, sizeof(digits) - at);
}

/*
 * Makes the codes of the shown screen's rows and the line under its title.
 */
void
menu_show(
	struct zbl_menu *menu)
{
	struct menu_text sub;
	int list;

	/* Words the line under the title; a narrowed list says by what. */
	menu_text_start(&sub, menu->sub, sizeof(menu->sub));
	list = screen_is_list(menu->screen);
	if (list && menu->filter_length != 0U) {
		menu_text(&sub, "Names with " QUOTE_LEFT);
		menu_text(&sub, menu->filter);
		menu_text(&sub, QUOTE_RIGHT);
	} else if (menu->screen == ZBL_MENU_SAVE) {
		menu_save_sub(menu, &sub);
	} else if (menu->screen == ZBL_MENU_FAILED) {
		menu_text(&sub, menu->failure);
	} else {
		menu_text(&sub, screens[menu->screen].sub);
	}

	/* Makes the rows the screen has. */
	menu->shown_count = 0U;
	if (screens[menu->screen].fill != NULL)
		screens[menu->screen].fill(menu);
}

/*
 * Adds one row code, as far as the table has room.
 */
void
menu_show_add(
	struct zbl_menu *menu,
	unsigned code)
{
	/* The table holds every item, partition and line a screen can have. */
	if (menu->shown_count >= ZBL_MENU_SHOWN_MAX)
		return;

	/* Keeps the code. */
	menu->shown[menu->shown_count] = (uint16_t)code;
	menu->shown_count++;
}

/*
 * Selects the first row that can be, or none.
 */
void
menu_select_first(
	struct zbl_menu *menu)
{
	int selectable;

	/* Starts at the first row and moves on past what cannot be selected. */
	menu->selected = 0U;
	selectable = row_selectable(menu, 0U);
	if (!selectable)
		menu->selected = row_next(menu, 0U);
}

/*
 * Sets a row's name.
 */
void
menu_row_name(
	struct zbl_menu_row *row,
	const char *name)
{
	struct menu_text text;

	/* Copies the text, cut to the room. */
	menu_text_start(&text, row->name, sizeof(row->name));
	menu_text(&text, name);
}

/*
 * Sets a row's right text.
 */
void
menu_row_detail(
	struct zbl_menu_row *row,
	const char *detail)
{
	struct menu_text text;

	/* Copies the text, cut to the room. */
	menu_text_start(&text, row->detail, sizeof(row->detail));
	menu_text(&text, detail);
}

/*
 * Writes a partition's name; with more than one partition it carries the number.
 */
void
menu_partition_name(
	const struct zbl_menu *menu,
	unsigned partition,
	struct menu_text *text)
{
	/* One partition needs no number. */
	menu_text(text, "zedBSD partition");
	if (menu->machine->partition_count < 2U)
		return;

	/* Adds the number. */
	menu_text(text, " ");
	menu_number(text, menu->machine->partitions[partition].number);
}

/*
 * Writes a file's date as the lists show it: with the time this year, with the
 * year otherwise.
 */
void
menu_date(
	const struct zbl_menu *menu,
	struct menu_text *text,
	int64_t modified)
{
	/* The same form as the items of the lists. */
	date_append(menu, text, modified);
}

/*
 * Writes what is shown at the right of an item.
 */
void
menu_item_detail(
	const struct zbl_menu *menu,
	const struct zbl_boot_item *item,
	struct menu_text *text)
{
	struct menu_kernel saved;
	const char *version;
	size_t version_length;
	int in_use;
	int before;

	/* An image says what it keeps and how large it is. */
	if (item->kind == ZBL_BOOT_ITEM_SYSTEM) {
		menu_text(text, "read-only image, ");
		size_append(text, item->size);
		return;
	}

	/* A data image says what it keeps. */
	if (item->kind == ZBL_BOOT_ITEM_DATA) {
		menu_text(text, "keeps changes, ");
		size_append(text, item->size);
		return;
	}

	/* The kernel the saved settings boot. */
	in_use = 0;
	if (menu->saved_good) {
		menu_kernel_of(menu, menu->machine->saved, &saved);
		in_use = menu_kernel_is(&saved, item);
	}

	/* Says it is in use, with its date. */
	if (in_use) {
		menu_text(text, "in use, ");
		date_append(menu, text, item->modified);
		return;
	}

	/* The one a partition keeps from before. */
	before = 0;
	if (item->place != ZBL_BOOT_PLACE_FAT)
		before = menu_name_is("vmunix.old", 10U, item->name);

	/* Says it is the one before. */
	if (before) {
		menu_text(text, "the one before, ");
		date_append(menu, text, item->modified);
		return;
	}

	/* A versioned kernel of the boot volume is told by its version. */
	version = NULL;
	version_length = 0U;
	if (item->place == ZBL_BOOT_PLACE_FAT)
		version_length = zbl_boot_name_version(item->name, &version);

	/* Says the version. */
	if (version_length != 0U) {
		menu_text(text, "version ");
		menu_text_bytes(text, version, version_length);
		return;
	}

	/* Any other file says its date. */
	date_append(menu, text, item->modified);
}

/* Reports whether a screen lists things from the disk. */
static int
screen_is_list(
	enum zbl_menu_screen screen)
{
	/* The three lists. */
	switch (screen) {
	case ZBL_MENU_KERNEL:
	case ZBL_MENU_SYSTEM:
	case ZBL_MENU_DATA:
		return 1;
	default:
		break;
	}

	/* Reports any other screen. */
	return 0;
}

/* Reports whether a screen needs the list of the disk. */
static int
screen_reads_disk(
	enum zbl_menu_screen screen)
{
	int list;

	/* The three lists. */
	list = screen_is_list(screen);
	if (list)
		return 1;

	/* The recovery, the failed screen and the command line. */
	switch (screen) {
	case ZBL_MENU_RECOVERY:
	case ZBL_MENU_FAILED:
	case ZBL_MENU_CLI:
		return 1;
	default:
		break;
	}

	/* Reports any other screen. */
	return 0;
}

/* Asks for the list the first time the shown screen needs it. */
static enum zbl_menu_action
disk_ask(
	struct zbl_menu *menu)
{
	int reads;

	/* A disk read or asked for already is not asked again. */
	reads = screen_reads_disk(menu->screen);
	if (reads && !menu->listed && !menu->list_asked) {
		menu->list_asked = 1;
		return ZBL_MENU_LIST;
	}

	/* Reports a screen to draw. */
	return ZBL_MENU_DRAW;
}

/* Makes the rows of the main screen. */
static void
main_fill(
	struct zbl_menu *menu)
{
	/* The four ways on, then the ways out. */
	menu_show_add(menu, CODE_MAIN_START);
	menu_show_add(menu, CODE_MAIN_CHOOSE);
	menu_show_add(menu, CODE_MAIN_RECOVERY);
	menu_show_add(menu, CODE_MAIN_CLI);
	menu_show_add(menu, CODE_GAP);

	/* The other systems of the firmware, when it has any. */
	if (menu->machine->other_count != 0U)
		menu_show_add(menu, CODE_MAIN_OTHER);
	menu_show_add(menu, CODE_MAIN_FIRMWARE);
	menu_show_add(menu, CODE_MAIN_RESTART);
	menu_show_add(menu, CODE_MAIN_POWER_OFF);
}

/* Words a row of the main screen. */
static void
main_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	/* The gap has nothing to word. */
	if (code == CODE_GAP)
		return;

	/* Every other row can be taken. */
	row->kind = ZBL_MENU_ROW_ITEM;

	/* Words each row by what it does. */
	switch (code) {
	case CODE_MAIN_START:
		menu_row_name(row, "Start zedBSD");
		menu_row_detail(row, menu->machine->disk);
		row->off = !menu->started_good;
		break;
	case CODE_MAIN_CHOOSE:
		menu_row_name(row, "Choose what to start");
		menu_row_detail(row, "kernel, system, options");
		break;
	case CODE_MAIN_RECOVERY:
		menu_row_name(row, "Recovery");
		menu_row_detail(row, "repair without the installed system");
		break;
	case CODE_MAIN_CLI:
		menu_row_name(row, "Command line");
		break;
	case CODE_MAIN_OTHER:
		menu_row_name(row, "Start another system");
		menu_row_detail(row, "restarts the machine");
		break;
	case CODE_MAIN_FIRMWARE:
		menu_row_name(row, "Firmware settings");
		row->off = !menu->machine->may_open_firmware;
		break;
	case CODE_MAIN_RESTART:
		menu_row_name(row, "Restart");
		break;
	default:
		menu_row_name(row, "Turn off");
		break;
	}
}

/* Does what Enter does on a row of the main screen. */
static enum zbl_menu_action
main_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	enum zbl_menu_action action;

	/* Each row goes on or asks the loader to act. */
	switch (code) {
	case CODE_MAIN_START:
		menu->result = menu->started;
		action = ZBL_MENU_BOOT;
		break;
	case CODE_MAIN_CHOOSE:
		action = menu_go(menu, ZBL_MENU_CUSTOM);
		break;
	case CODE_MAIN_RECOVERY:
		action = menu_go(menu, ZBL_MENU_RECOVERY);
		break;
	case CODE_MAIN_CLI:
		action = menu_go(menu, ZBL_MENU_CLI);
		break;
	case CODE_MAIN_OTHER:
		action = menu_go(menu, ZBL_MENU_OTHER);
		break;
	case CODE_MAIN_FIRMWARE:
		action = ZBL_MENU_FIRMWARE;
		break;
	case CODE_MAIN_RESTART:
		action = ZBL_MENU_RESTART;
		break;
	default:
		action = ZBL_MENU_POWER_OFF;
		break;
	}

	/* Reports the action. */
	return action;
}

/* Makes the rows of the other entries, and the line that says some were left out. */
static void
other_fill(
	struct zbl_menu *menu)
{
	unsigned count;
	unsigned index;

	/* One row for each entry, by its place in the machine's table. */
	count = menu->machine->other_count;
	if (count > ZBL_MENU_OTHER_MAX)
		count = ZBL_MENU_OTHER_MAX;
	for (index = 0U; index < count; index++)
		menu_show_add(menu, index);

	/* Says that there are more. */
	if (menu->machine->others_cut)
		menu_show_add(menu, CODE_OTHERS_CUT);
}

/* Words a row of the other entries. */
static void
other_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	const struct zbl_menu_other *other;
	struct menu_text name;

	/* The line after the entries cannot be taken. */
	if (code == CODE_OTHERS_CUT) {
		row->kind = ZBL_MENU_ROW_GROUP;
		menu_text_start(&name, row->name, sizeof(row->name));
		menu_text(&name, "Only the first ");
		menu_number(&name, ZBL_MENU_OTHER_MAX);
		menu_text(&name, " are shown.");
		return;
	}

	/* An entry has its name, and its kind when known. */
	other = &menu->machine->others[code];
	row->kind = ZBL_MENU_ROW_ITEM;
	menu_row_name(row, other->name);
	menu_row_detail(row, other->kind);
}

/* Asks the loader to start the entry chosen. */
static enum zbl_menu_action
other_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	/* Keeps the entry for the loader. */
	menu->other = &menu->machine->others[code];

	/* Reports the action. */
	return ZBL_MENU_START_OTHER;
}

/* Makes the rows of the screen that chooses what to start. */
static void
custom_fill(
	struct zbl_menu *menu)
{
	int offered;

	/* The things chosen. */
	menu_show_add(menu, CODE_CUSTOM_KERNEL);
	menu_show_add(menu, CODE_CUSTOM_SYSTEM);
	menu_show_add(menu, CODE_CUSTOM_DATA);
	menu_show_add(menu, CODE_CUSTOM_OPTIONS);

	/* The settings before, when they are worth it. */
	offered = menu_before_offered(menu);
	if (offered)
		menu_show_add(menu, CODE_CUSTOM_BEFORE);

	/* The two ways to start. */
	menu_show_add(menu, CODE_GAP);
	menu_show_add(menu, CODE_CUSTOM_ONCE);
	menu_show_add(menu, CODE_CUSTOM_SAVE);
}

/* Words a row of the screen that chooses what to start. */
static void
custom_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	struct menu_system system;
	struct menu_kernel kernel;
	struct menu_text detail;
	const char *data;
	size_t data_length;

	/* The gap has nothing to word. */
	if (code == CODE_GAP)
		return;

	/* Every other row can be taken. */
	row->kind = ZBL_MENU_ROW_ITEM;
	menu_text_start(&detail, row->detail, sizeof(row->detail));

	/* The system shown is the made one, or the chosen one while it cannot be written. */
	if (menu->edit_refused)
		menu_system_effective(menu, &system);
	else
		menu_system_of(menu, &menu->made, &system);

	/* Words each row. */
	switch (code) {
	case CODE_CUSTOM_KERNEL:
		menu_row_name(row, "Kernel");
		menu_kernel_shown(menu, &kernel);
		menu_text_bytes(&detail, kernel.name, kernel.length);
		break;
	case CODE_CUSTOM_SYSTEM:
		menu_row_name(row, "System");
		if (system.kind == ZBL_MENU_SYSTEM_PARTITION)
			menu_partition_name(menu, system.partition, &detail);
		else
			menu_text_bytes(&detail, system.name, system.length);

		break;
	case CODE_CUSTOM_DATA:
		menu_row_name(row, "Data");
		row->off = system.kind != ZBL_MENU_SYSTEM_IMAGE;
		if (system.kind == ZBL_MENU_SYSTEM_IMAGE) {
			if (menu->edit_refused)
				data_length = menu_data_effective(menu, &data);
			else
				data_length = menu_data_of(&menu->made, &data);

			/* Shows the data image's name. */
			menu_text_bytes(&detail, data, data_length);
		} else if (system.kind != ZBL_MENU_SYSTEM_NONE) {
			menu_text(&detail, "in the partition");
		}

		break;
	case CODE_CUSTOM_OPTIONS:
		menu_row_name(row, "Options");
		changes_word(menu, &detail);
		break;
	case CODE_CUSTOM_BEFORE:
		menu_row_name(row, "Start with the settings before");
		menu_text(&detail, "zedbsd.bak");
		break;
	case CODE_CUSTOM_ONCE:
		menu_row_name(row, "Start once");
		row->off = menu->problem != MENU_PROBLEM_NONE && menu->problem != MENU_PROBLEM_NOT_SAVABLE;
		break;
	default:
		menu_row_name(row, "Save and start");
		menu_text(&detail, "becomes the usual start");
		row->off = menu->problem != MENU_PROBLEM_NONE || !menu->machine->may_save;
		break;
	}
}

/* Does what Enter does on a row of the screen that chooses. */
static enum zbl_menu_action
custom_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	enum zbl_menu_action action;

	/* Each row opens a screen, takes the settings before or starts. */
	switch (code) {
	case CODE_CUSTOM_KERNEL:
		action = menu_go(menu, ZBL_MENU_KERNEL);
		break;
	case CODE_CUSTOM_SYSTEM:
		action = menu_go(menu, ZBL_MENU_SYSTEM);
		break;
	case CODE_CUSTOM_DATA:
		action = menu_go(menu, ZBL_MENU_DATA);
		break;
	case CODE_CUSTOM_OPTIONS:
		action = menu_go(menu, ZBL_MENU_OPTIONS);
		break;
	case CODE_CUSTOM_BEFORE:
		menu_base_set(menu, menu->machine->before);
		menu_show(menu);
		menu_select_first(menu);
		action = ZBL_MENU_DRAW;
		break;
	case CODE_CUSTOM_ONCE:
		menu->result = &menu->made;
		action = ZBL_MENU_BOOT;
		break;
	default:
		action = menu_go(menu, ZBL_MENU_SAVE);
		break;
	}

	/* Reports the action. */
	return action;
}

/* Reports whether an item of the disk's list belongs on the shown list. */
static int
list_takes(
	const struct zbl_menu *menu,
	const struct zbl_boot_item *item)
{
	struct menu_system system;
	uint16_t number;

	/* The system and data lists show the boot volume's images. */
	if (menu->screen == ZBL_MENU_SYSTEM) {
		if (item->kind != ZBL_BOOT_ITEM_SYSTEM || item->place != ZBL_BOOT_PLACE_FAT)
			return 0;

		/* Takes an image. */
		return 1;
	}

	/* The data list shows the data images. */
	if (menu->screen == ZBL_MENU_DATA) {
		if (item->kind != ZBL_BOOT_ITEM_DATA || item->place != ZBL_BOOT_PLACE_FAT)
			return 0;

		/* Takes a data image. */
		return 1;
	}

	/* The kernel list shows the boot volume's kernels, */
	if (item->kind != ZBL_BOOT_ITEM_KERNEL)
		return 0;

	/* All of them on the boot volume belong. */
	if (item->place == ZBL_BOOT_PLACE_FAT)
		return 1;

	/* and those of the partition chosen as the system. */
	menu_system_effective(menu, &system);
	if (system.kind != ZBL_MENU_SYSTEM_PARTITION)
		return 0;

	/* The item must be on that partition. */
	number = menu->machine->partitions[system.partition].number;
	if (item->place != number)
		return 0;

	/* Reports a kernel of the current partition. */
	return 1;
}

/* Counts the names the shown list has before it is narrowed. */
static unsigned
list_total(
	const struct zbl_menu *menu)
{
	const struct zbl_boot_list *list;
	uint32_t index;
	unsigned total;
	int taken;

	/* The system list has a row for each partition. */
	total = 0U;
	if (menu->screen == ZBL_MENU_SYSTEM) {
		total = menu->machine->partition_count;
		if (total > ZBL_MENU_PARTITION_MAX)
			total = ZBL_MENU_PARTITION_MAX;
	}

	/* Adds the items of the disk's list. */
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		taken = list_takes(menu, &list->items[list->order[index]]);
		if (taken)
			total++;
	}

	/* Reports the count. */
	return total;
}

/* Reports whether the shown list can be narrowed. */
static int
list_narrows(
	const struct zbl_menu *menu)
{
	unsigned total;

	/* A list not read yet has no names. */
	if (!menu->listed)
		return 0;

	/* Counts the names. */
	total = list_total(menu);

	/* Reports a list long enough to narrow. */
	return total > NARROW_ABOVE;
}

/* Makes the rows of a list: partitions, then items under their places, then what was left out. */
static void
list_fill(
	struct zbl_menu *menu)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	char name[ZBL_MENU_ROW_NAME_SIZE];
	struct menu_text text;
	uint32_t index;
	unsigned partition;
	unsigned count;
	unsigned total;
	uint16_t place;
	int matches;
	int taken;
	int grouped;
	int listed_any;

	/* Before the disk is read there is one line. */
	if (!menu->listed) {
		menu_show_add(menu, CODE_READING);
		return;
	}

	/* Remembers whether anything is listed. */
	listed_any = 0;

	/* The systems on partitions come first. */
	if (menu->screen == ZBL_MENU_SYSTEM) {
		count = menu->machine->partition_count;
		if (count > ZBL_MENU_PARTITION_MAX)
			count = ZBL_MENU_PARTITION_MAX;

		/* Lists each partition the narrowing keeps, under one group line. */
		grouped = 0;
		for (partition = 0U; partition < count; partition++) {
			menu_text_start(&text, name, sizeof(name));
			menu_partition_name(menu, partition, &text);
			matches = zbl_boot_name_matches(name, menu->filter);
			if (!matches)
				continue;

			/* The group line comes before the first. */
			if (!grouped)
				menu_show_add(menu, CODE_GROUP_INSTALLED);

			/* Lists the partition. */
			grouped = 1;
			menu_show_add(menu, CODE_PARTITION + partition);
			listed_any = 1;
		}
	}

	/* The items of the disk, with a group line where their place changes. */
	list = menu->machine->list;
	place = 0U;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		taken = list_takes(menu, item);
		if (!taken)
			continue;

		/* Narrowed names are left out. */
		matches = zbl_boot_name_matches(item->name, menu->filter);
		if (!matches)
			continue;

		/* A new place starts a new group. */
		if (item->place != place) {
			place = item->place;
			if (place == ZBL_BOOT_PLACE_FAT)
				menu_show_add(menu, CODE_GROUP_EFI);
			else
				menu_show_add(menu, CODE_GROUP_PARTITION);
		}

		/* Lists the item. */
		menu_show_add(menu, list->order[index]);
		listed_any = 1;
	}

	/* Nothing listed says why. */
	if (!listed_any) {
		total = list_total(menu);
		if (total == 0U)
			menu_show_add(menu, CODE_NONE_FOUND);
		else
			menu_show_add(menu, CODE_NO_MATCH);
	}

	/* What the disk's list had to leave out. */
	if (list->truncated)
		menu_show_add(menu, CODE_TRUNCATED);

	/* Says that files could not be read. */
	if (menu->incomplete)
		menu_show_add(menu, CODE_UNREAD);
}

/* Words a row of a list. */
static void
list_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	const struct zbl_boot_item *item;
	struct menu_system system;
	struct menu_text name;
	struct menu_text detail;
	unsigned partition;
	int current;

	/* Starts the row's two texts. */
	menu_text_start(&name, row->name, sizeof(row->name));
	menu_text_start(&detail, row->detail, sizeof(row->detail));

	/* A line that cannot be selected is a group or a message. */
	if (code >= CODE_UNSELECTABLE) {
		row->kind = ZBL_MENU_ROW_GROUP;
		switch (code) {
		case CODE_GROUP_PARTITION:
			menu_text(&name, menu->machine->disk);
			menu_text(&name, ", ");
			menu_system_effective(menu, &system);
			menu_partition_name(menu, system.partition, &name);
			break;
		case CODE_GROUP_EFI:
			menu_text(&name, menu->machine->disk);
			menu_text(&name, ", EFI partition");
			break;
		case CODE_GROUP_INSTALLED:
			menu_text(&name, "Installed");
			break;
		case CODE_READING:
			menu_text(&name, "Reading the disk.");
			break;
		case CODE_NO_MATCH:
			menu_text(&name, "No name has " QUOTE_LEFT);
			menu_text(&name, menu->filter);
			menu_text(&name, QUOTE_RIGHT ".");
			break;
		case CODE_NONE_FOUND:
			if (menu->screen == ZBL_MENU_KERNEL)
				menu_text(&name, "No kernel was found.");
			else if (menu->screen == ZBL_MENU_SYSTEM)
				menu_text(&name, "No system was found.");
			else
				menu_text(&name, "No data image was found.");

			break;
		case CODE_TRUNCATED:
			menu_text(&name, "Only the newest ");
			menu_number(&name, ZBL_BOOT_LIST_MAX);
			menu_text(&name, " are shown.");
			break;
		default:
			menu_text(&name, "Some files could not be read.");
			break;
		}

		return;
	}

	/* A partition or an item carries a mark of the one chosen. */
	row->kind = ZBL_MENU_ROW_ITEM;
	current = current_row(menu, code);
	row->mark = ZBL_MENU_MARK_RADIO_OFF;
	if (current)
		row->mark = ZBL_MENU_MARK_RADIO_ON;

	/* A partition says where it is and how large. */
	if (code >= CODE_PARTITION) {
		partition = code - CODE_PARTITION;
		menu_partition_name(menu, partition, &name);
		menu_text(&detail, menu->machine->disk);
		menu_text(&detail, ", ");
		size_append(&detail, menu->machine->partitions[partition].size);
		return;
	}

	/* An item says what it is; images cannot be taken where boot0= points elsewhere. */
	item = &menu->machine->list->items[code];
	menu_text(&name, item->name);
	menu_item_detail(menu, item, &detail);
	if (menu->screen == ZBL_MENU_SYSTEM && !menu->boot0_ok)
		row->off = 1;
}

/* Takes the row chosen on a list and goes back. */
static enum zbl_menu_action
list_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	const struct zbl_boot_item *item;

	/* Takes a partition, or an item by the screen it is on. */
	if (code >= CODE_PARTITION) {
		menu_choose_system_partition(menu, code - CODE_PARTITION);
	} else {
		item = &menu->machine->list->items[code];
		if (menu->screen == ZBL_MENU_KERNEL)
			menu_choose_kernel(menu, item);
		else if (menu->screen == ZBL_MENU_SYSTEM)
			menu_choose_system_image(menu, item->name);
		else
			menu_choose_data(menu, item);
	}

	/* Returns to the screen that opened the list. */
	menu_back(menu);

	/* Reports the screen behind to draw. */
	return ZBL_MENU_DRAW;
}

/* Reports whether a row of a list is the one chosen now. */
static int
current_row(
	const struct zbl_menu *menu,
	unsigned code)
{
	const struct zbl_boot_item *item;
	struct menu_system system;
	struct menu_kernel kernel;
	const char *data;
	size_t length;
	int same;

	/* A line that cannot be selected is never the chosen one. */
	if (code >= CODE_UNSELECTABLE)
		return 0;

	/* A partition is the chosen system. */
	menu_system_effective(menu, &system);
	if (code >= CODE_PARTITION) {
		if (system.kind != ZBL_MENU_SYSTEM_PARTITION || system.partition != code - CODE_PARTITION)
			return 0;

		/* Reports the chosen partition. */
		return 1;
	}

	/* An item is the chosen kernel, image or data image. */
	item = &menu->machine->list->items[code];
	if (menu->screen == ZBL_MENU_KERNEL) {
		menu_kernel_shown(menu, &kernel);
		same = menu_kernel_is(&kernel, item);
		return same;
	}

	/* On the system list, the chosen image. */
	if (menu->screen == ZBL_MENU_SYSTEM) {
		if (system.kind != ZBL_MENU_SYSTEM_IMAGE)
			return 0;

		/* Compares its name. */
		same = menu_name_is(system.name, system.length, item->name);
		return same;
	}

	/* On the data list, the data image. */
	length = menu_data_effective(menu, &data);
	if (length == 0U)
		return 0;

	/* Compares its name. */
	same = menu_name_is(data, length, item->name);

	/* Reports whether it is the data image. */
	return same;
}

/* Selects the chosen row of a list, or the first when the chosen one is not on it. */
static void
select_current(
	struct zbl_menu *menu)
{
	size_t index;
	int current;

	/* Looks for the chosen row. */
	for (index = 0U; index < menu->shown_count; index++) {
		current = current_row(menu, menu->shown[index]);
		if (current) {
			menu->selected = index;
			return;
		}
	}

	/* Nothing chosen is listed. */
	menu_select_first(menu);
}

/* Reports whether a row can be selected. */
static int
row_selectable(
	const struct zbl_menu *menu,
	size_t index)
{
	/* A row past the screen's end is none. */
	if (index >= menu->shown_count)
		return 0;

	/* Groups, gaps and messages are passed over. */
	if (menu->shown[index] >= CODE_UNSELECTABLE)
		return 0;

	/* Reports a row of a thing to take. */
	return 1;
}

/* Finds the next row that can be selected, or shown_count when there is none. */
static size_t
row_next(
	const struct zbl_menu *menu,
	size_t from)
{
	size_t index;
	int selectable;

	/* Looks at each row after the one given. */
	for (index = from + 1U; index < menu->shown_count; index++) {
		selectable = row_selectable(menu, index);
		if (selectable)
			return index;
	}

	/* Reports none. */
	return menu->shown_count;
}

/* Finds the previous row that can be selected, or shown_count when there is none. */
static size_t
row_previous(
	const struct zbl_menu *menu,
	size_t from)
{
	size_t index;
	int selectable;

	/* Looks at each row before the one given. */
	for (index = from; index > 0U; index--) {
		selectable = row_selectable(menu, index - 1U);
		if (selectable)
			return index - 1U;
	}

	/* Reports none. */
	return menu->shown_count;
}

/* Moves the selection as a key asks; reports whether it moved. */
static int
selection_move(
	struct zbl_menu *menu,
	enum zbl_menu_key_kind kind)
{
	size_t before;
	size_t target;
	size_t step;
	unsigned count;
	int selectable;

	/* A screen with no row to take does not move. */
	before = menu->selected;
	selectable = row_selectable(menu, before);
	if (!selectable)
		return 0;

	/* Each key finds its own row. */
	target = before;
	switch (kind) {
	case ZBL_MENU_KEY_UP:
		target = row_previous(menu, before);
		if (target == menu->shown_count)
			target = row_previous(menu, menu->shown_count);

		break;
	case ZBL_MENU_KEY_DOWN:
		target = row_next(menu, before);
		if (target == menu->shown_count) {
			menu_select_first(menu);
			target = menu->selected;
		}

		break;
	case ZBL_MENU_KEY_HOME:
		menu_select_first(menu);
		target = menu->selected;
		break;
	case ZBL_MENU_KEY_END:
		target = row_previous(menu, menu->shown_count);
		break;
	default:
		/* A page is ten rows, stopping at the end. */
		for (count = 0U; count < PAGE_ROWS; count++) {
			if (kind == ZBL_MENU_KEY_PAGE_UP)
				step = row_previous(menu, target);
			else
				step = row_next(menu, target);

			/* Stops where there is no further row. */
			if (step == menu->shown_count)
				break;

			/* Takes the row. */
			target = step;
		}

		break;
	}

	/* Takes the row found. */
	menu->selected = target;

	/* Reports a new selection. */
	return target != before;
}

/* Does what one key asks on the shown screen. */
static enum zbl_menu_action
key_act(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key)
{
	struct zbl_menu_row row;
	enum zbl_menu_action action;
	int moved;
	int used;

	/* A screen takes the keys of its own first. */
	if (screens[menu->screen].key != NULL) {
		used = screens[menu->screen].key(menu, key, &action);
		if (used)
			return action;
	}

	/* Each kind of key has one meaning. */
	switch (key->kind) {
	case ZBL_MENU_KEY_UP:
	case ZBL_MENU_KEY_DOWN:
	case ZBL_MENU_KEY_HOME:
	case ZBL_MENU_KEY_END:
	case ZBL_MENU_KEY_PAGE_UP:
	case ZBL_MENU_KEY_PAGE_DOWN:
		moved = selection_move(menu, key->kind);
		if (moved)
			return ZBL_MENU_DRAW;

		break;
	case ZBL_MENU_KEY_ENTER:
		if (menu->selected >= menu->shown_count || screens[menu->screen].enter == NULL)
			break;

		/* A row that is off does nothing. */
		zbl_menu_row(menu, menu->selected, &row);
		if (row.off)
			break;

		/* Acts on the row. */
		action = screens[menu->screen].enter(menu, menu->shown[menu->selected]);
		return action;
	case ZBL_MENU_KEY_ESCAPE:
	case ZBL_MENU_KEY_BACKSPACE:
	case ZBL_MENU_KEY_CHARACTER:
		action = filter_act(menu, key);
		return action;
	default:
		break;
	}

	/* Reports a key with nothing to do. */
	return ZBL_MENU_NONE;
}

/* Handles the keys that narrow a list, and Escape, which also goes back. */
static enum zbl_menu_action
filter_act(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key)
{
	int list;
	int narrows;

	/* Only lists narrow. */
	list = screen_is_list(menu->screen);

	/* Escape clears the narrowing first, then goes back, then leaves. */
	if (key->kind == ZBL_MENU_KEY_ESCAPE) {
		if (!list || menu->filter_length == 0U) {
			if (menu->depth == 0U)
				return ZBL_MENU_LEAVE;

			/* Goes back a screen. */
			menu_back(menu);
			return ZBL_MENU_DRAW;
		}

		/* Clears the narrowing. */
		menu->filter_length = 0U;
	} else if (key->kind == ZBL_MENU_KEY_BACKSPACE) {
		/* Takes back the last letter. */
		if (!list || menu->filter_length == 0U)
			return ZBL_MENU_NONE;

		/* Drops the letter. */
		menu->filter_length--;
	} else {
		/* A letter with Ctrl or Alt is not text; only a long list takes letters. */
		if ((key->modifiers & (ZBL_BOOT_OVERRIDE_KMSG | ZBL_BOOT_OVERRIDE_ALT)) != 0U)
			return ZBL_MENU_NONE;

		/* Only printable ASCII is taken. */
		if (key->character < ' ' || key->character > '~')
			return ZBL_MENU_NONE;

		/* Only a long list narrows. */
		narrows = 0;
		if (list)
			narrows = list_narrows(menu);

		/* A short list, or a full text, takes no letter. */
		if (!narrows || menu->filter_length >= ZBL_MENU_FILTER_MAX)
			return ZBL_MENU_NONE;

		/* Appends the letter. */
		menu->filter[menu->filter_length] = key->character;
		menu->filter_length++;
	}

	/* Shows the narrowed list from its first row. */
	menu->filter[menu->filter_length] = '\0';
	menu_show(menu);
	menu_select_first(menu);

	/* Reports a list to draw. */
	return ZBL_MENU_DRAW;
}

/* Words the countdown's note; nothing once it has ended. */
static void
note_build(
	struct zbl_menu *menu)
{
	struct menu_text note;

	/* No note without a countdown. */
	menu_text_start(&note, menu->note, sizeof(menu->note));
	if (menu->seconds == 0U)
		return;

	/* Says when the settings start, or the machine does. */
	if (menu->restarting)
		menu_text(&note, "This was a one-time start. The machine restarts with the usual settings in ");
	else
		menu_text(&note, "zedBSD starts in ");
	menu_number(&note, menu->seconds);
	if (menu->seconds == 1U)
		menu_text(&note, " second");
	else
		menu_text(&note, " seconds");

	/* Says how to stop it. */
	menu_text(&note, " unless a key is pressed.");
}

/* Writes how many lines were added and taken away by hand. */
static void
changes_word(
	const struct zbl_menu *menu,
	struct menu_text *text)
{
	const char *token;
	size_t length;
	unsigned record;
	unsigned added;
	unsigned taken;
	int taken_away;
	int more;

	/* Counts the records of each kind. */
	added = 0U;
	taken = 0U;
	for (record = 0U;; record++) {
		more = menu_edit_at(menu, record, &token, &length, &taken_away);
		if (!more)
			break;

		/* A name taken out, or a line set. */
		if (taken_away)
			taken++;
		else
			added++;
	}

	/* Nothing changed says so. */
	if (added == 0U && taken == 0U) {
		menu_text(text, "none added");
		return;
	}

	/* The lines added. */
	if (added != 0U) {
		menu_number(text, added);
		menu_text(text, " added");
	}

	/* Then those taken away. */
	if (taken != 0U) {
		if (added != 0U)
			menu_text(text, ", ");

		/* Says how many. */
		menu_number(text, taken);
		menu_text(text, " taken away");
	}
}

/* Writes a size in GB, MB or KB of 1,024, rounded and never 0. */
static void
size_append(
	struct menu_text *text,
	uint64_t size)
{
	const char *unit_name;
	uint64_t unit;
	uint64_t rounded;

	/* Picks the largest unit the size reaches. */
	unit = UINT64_C(1) << 10;
	unit_name = " KB";
	if (size >= (UINT64_C(1) << 20)) {
		unit = UINT64_C(1) << 20;
		unit_name = " MB";
	}

	/* Gigabytes from 1,024 MB. */
	if (size >= (UINT64_C(1) << 30)) {
		unit = UINT64_C(1) << 30;
		unit_name = " GB";
	}

	/* Rounds half up without overflowing. */
	rounded = size / unit;
	if (size % unit >= unit / 2U)
		rounded++;

	/* Nothing is shown as 0. */
	if (rounded == 0U)
		rounded = 1U;

	/* Writes the number and its unit. */
	menu_number(text, rounded);
	menu_text(text, unit_name);
}

/* Writes a file's date: with the time this year, with the year otherwise. */
static void
date_append(
	const struct zbl_menu *menu,
	struct menu_text *text,
	int64_t modified)
{
	unsigned year;
	unsigned month;
	unsigned day;
	unsigned hour;
	unsigned minute;

	/* The loader knows UTC only. */
	zbl_boot_calendar(modified, &year, &month, &day, &hour, &minute);
	menu_text(text, month_names[month - 1U]);
	menu_text(text, " ");
	menu_number(text, day);
	menu_text(text, " ");

	/* A date of another year, or an unknown year, says the year. */
	if (year != menu->machine->year) {
		menu_number(text, year);
		return;
	}

	/* A date of this year says the time. */
	two_digits(text, hour);
	menu_text(text, ":");
	two_digits(text, minute);
}

/* Writes a number below 100 with two digits. */
static void
two_digits(
	struct menu_text *text,
	unsigned number)
{
	/* A single digit takes a leading zero. */
	if (number < 10U)
		menu_text(text, "0");

	/* Writes the number. */
	menu_number(text, number);
}

/* Ends a text that did not fit in "...", on a character's boundary. */
static void
text_cut(
	struct menu_text *text)
{
	size_t at;

	/* Takes no more. */
	text->cut = 1;
	if (text->capacity < 4U)
		return;

	/* Backs off to the start of a UTF-8 character. */
	at = text->capacity - 4U;
	while (at > 0U && ((unsigned char)text->bytes[at] & 0xc0U) == 0x80U)
		at--;

	/* Writes the mark of the cut. */
	text->bytes[at] = '.';
	text->bytes[at + 1U] = '.';
	text->bytes[at + 2U] = '.';
	text->bytes[at + 3U] = '\0';
	text->length = at + 3U;
}
