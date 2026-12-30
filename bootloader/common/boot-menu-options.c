/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot menu's screens of the options, of typing them and of saving.
 *
 * The options are the built-in rows of the kernel's table of boot
 * parameters and the menu.option= lines of the configuration; one built-in
 * row turns through the classes of the kernel log.  A row is worded from the
 * table or the base each time, so none keeps a copy of its text.  Ticking a
 * row and typing lines both record changes by hand (boot-menu-edits.c).
 */

#include "bootloader/common/boot-menu-internal.h"
#include "bootloader/common/boot-override.h"

/* The names of the kernel's boot parameters, by their number. */
enum menu_parameter {
#define KERN_BOOT_PARAMETER(key, name) MENU_PARAMETER_##key,
#include "kern/boot-parameters.def"
	MENU_PARAMETER_COUNT
};

/* Whether a row of the table is always offered, or only when zedbsd.cfg names it. */
enum menu_option_kind {
	MENU_OPTION_BUILTIN = 0,
	MENU_OPTION_NAMED
};

/* One row of the table of options; an empty value is chosen from the classes of the log. */
struct menu_option_row {
	enum menu_parameter name;
	const char *value;
	enum menu_option_kind kind;
	const char *text;
};

/* A name the turning row may take, and whether the menu offers it. */
struct menu_class {
	const char *name;
	int offered;
};

/*
 * One option of the screen: its "name=value" (not terminated), the words of
 * its row or NULL when it has none but its own line, and whether it turns.
 */
struct menu_option {
	const char *token;
	size_t length;
	size_t name_length;
	const char *text;
	int turns;
};

/* The names of the parameters, as the command line writes them. */
static const char *const parameter_names[MENU_PARAMETER_COUNT] = {
#define KERN_BOOT_PARAMETER(key, name) name,
#include "kern/boot-parameters.def"
};

/* The options the menu knows. */
static const struct menu_option_row option_rows[] = {
#define KERN_BOOT_OPTION(key, value, kind, text) { MENU_PARAMETER_##key, value, MENU_OPTION_##kind, text },
#include "kern/boot-parameters.def"
};

/* What the turning row goes through, first none and then the classes and their groups. */
static const struct menu_class classes[] = {
	{ "none", 1 },
#define KERN_LOG_CLASS_ROW(key, name, menu) { name, menu },
#include "kern/klog-classes.def"
#define KERN_LOG_CLASS_GROUP(name, bits, menu) { name, menu },
#include "kern/klog-classes.def"
};

/* The rows of the options screen: the typing row, a row of the table and a line of zedbsd.cfg. */
#define CODE_OPTION_TYPE 1U
#define CODE_OPTION_TABLE 0x100U
#define CODE_OPTION_FILE 0x200U

/* The group lines of the options screen. */
#define CODE_GROUP_BUILTIN (MENU_CODE_UNSELECTABLE + 0x100U)
#define CODE_GROUP_FILE (MENU_CODE_UNSELECTABLE + 0x101U)
#define CODE_GROUP_OTHER (MENU_CODE_UNSELECTABLE + 0x102U)

/* The rows of the typing and saving screens. */
#define CODE_TYPED 1U
#define CODE_SAVE 1U
#define CODE_CANCEL 2U

/* How many menu.option= lines are offered at most. */
#define FILE_OPTIONS_MAX 64U

/* The room of a row of the table written as "name=value", and of a line. */
#define TOKEN_SIZE (ZBL_KERN_CONFIG_LINE_MAX + 1U)

/* The number of rows of the table and of names to turn through. */
#define OPTION_ROWS (sizeof(option_rows) / sizeof(option_rows[0]))
#define CLASS_COUNT (sizeof(classes) / sizeof(classes[0]))

static int option_read(const struct zbl_menu *menu, unsigned code, char *room, struct menu_option *option);
static int table_option(unsigned row, char *room, struct menu_option *option);
static int file_option(const struct zbl_menu *menu, unsigned index, struct menu_option *option);
static int file_offered(const struct zbl_menu *menu, unsigned index);
static const char *named_text(const char *token, size_t length);
static int option_on(const struct zbl_menu *menu, const struct menu_option *option);
static void option_toggle(struct zbl_menu *menu, const struct menu_option *option);
static int class_position(const struct zbl_menu *menu);
static void class_turn(struct zbl_menu *menu, int step);
static int option_shown(const struct zbl_menu *menu, const char *token, size_t length);
static void typed_load(struct zbl_menu *menu);
static void typed_forget(struct zbl_menu *menu);
static enum zbl_menu_action typed_keep(struct zbl_menu *menu);
static void change_made(struct zbl_menu *menu);
static int same_bytes(const char *first, size_t first_length, const char *second, size_t second_length);
static size_t string_length(const char *string);

/*
 * Makes the rows of the options screen.
 */
void
menu_options_fill(
	struct zbl_menu *menu)
{
	unsigned row;
	unsigned index;
	int offered;
	int grouped;

	/* The built-in rows come first, in the table's order. */
	menu_show_add(menu, CODE_GROUP_BUILTIN);
	for (row = 0U; row < OPTION_ROWS; row++) {
		if (option_rows[row].kind == MENU_OPTION_BUILTIN)
			menu_show_add(menu, CODE_OPTION_TABLE + row);
	}

	/* Then the lines of zedbsd.cfg that offer something new, under their own line. */
	grouped = 0;
	for (index = 0U; index < FILE_OPTIONS_MAX; index++) {
		offered = file_offered(menu, index);
		if (!offered)
			continue;

		/* The group line comes before the first. */
		if (!grouped)
			menu_show_add(menu, CODE_GROUP_FILE);

		/* Lists the line. */
		grouped = 1;
		menu_show_add(menu, CODE_OPTION_FILE + index);
	}

	/* The row that types comes last. */
	menu_show_add(menu, CODE_GROUP_OTHER);
	menu_show_add(menu, CODE_OPTION_TYPE);
}

/*
 * Words a row of the options screen.
 */
void
menu_options_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	char room[TOKEN_SIZE];
	struct menu_option option;
	struct menu_text detail;
	struct menu_text name;
	const char *token;
	const char *value;
	size_t length;
	size_t at;
	unsigned record;
	int taken_away;
	int shown;
	int found;
	int more;
	int on;

	/* Starts the row's two texts. */
	menu_text_start(&name, row->name, sizeof(row->name));
	menu_text_start(&detail, row->detail, sizeof(row->detail));

	/* A group line has its words only. */
	if (code >= MENU_CODE_UNSELECTABLE) {
		row->kind = ZBL_MENU_ROW_GROUP;
		if (code == CODE_GROUP_BUILTIN)
			menu_text(&name, "Built in");
		else if (code == CODE_GROUP_FILE)
			menu_text(&name, "From zedbsd.cfg");
		else
			menu_text(&name, "Other");

		return;
	}

	/* The typing row shows what was typed, or how to type it. */
	row->kind = ZBL_MENU_ROW_ITEM;
	if (code == CODE_OPTION_TYPE) {
		menu_text(&name, "Type options");
		at = 0U;
		for (record = 0U;; record++) {
			more = menu_edit_at(menu, record, &token, &length, &taken_away);
			if (!more)
				break;

			/* A line of a row above is shown there. */
			shown = 1;
			if (!taken_away)
				shown = option_shown(menu, token, length);

			/* Only the lines that are on no row are listed. */
			if (shown)
				continue;

			/* A blank parts two lines. */
			if (at != 0U)
				menu_text(&detail, " ");

			/* Writes the line. */
			menu_text_bytes(&detail, token, length);
			at++;
		}

		/* Nothing typed shows the form. */
		if (at == 0U)
			menu_text(&detail, "name=value name=value");

		return;
	}

	/* An option of the table or of zedbsd.cfg. */
	found = option_read(menu, code, room, &option);
	if (!found)
		return;

	/* The turning row shows its class and is ticked when it has one. */
	if (option.turns) {
		row->turns = 1;
		menu_text(&name, option.text);
		menu_text_bytes(&detail, option.token, option.name_length + 1U);
		length = menu_edit_value(menu, option.token, option.name_length, &value);
		if (length == 0U)
			menu_text(&detail, "none");
		else
			menu_text_bytes(&detail, value, length);

		/* Ticked unless it is none. */
		on = class_position(menu);
		row->mark = ZBL_MENU_MARK_CHECK_OFF;
		if (on != 0)
			row->mark = ZBL_MENU_MARK_CHECK_ON;

		return;
	}

	/* A row with words shows its line at the right; any other row is its line. */
	if (option.text != NULL) {
		menu_text(&name, option.text);
		menu_text_bytes(&detail, option.token, option.length);
	} else {
		menu_text_bytes(&name, option.token, option.length);
	}

	/* Ticked when the name has the value now. */
	on = option_on(menu, &option);
	row->mark = ZBL_MENU_MARK_CHECK_OFF;
	if (on)
		row->mark = ZBL_MENU_MARK_CHECK_ON;
}

/*
 * Does what Enter does on a row of the options screen: types, turns or ticks.
 */
enum zbl_menu_action
menu_options_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	char room[TOKEN_SIZE];
	struct menu_option option;
	enum zbl_menu_action action;
	int found;

	/* The typing row opens its screen on what was typed before. */
	if (code == CODE_OPTION_TYPE) {
		typed_load(menu);
		action = menu_go(menu, ZBL_MENU_EXTRA);
		return action;
	}

	/* Reads the option of the row. */
	found = option_read(menu, code, room, &option);
	if (!found)
		return ZBL_MENU_NONE;

	/* The turning row turns as the right key does; the others are ticked. */
	if (option.turns)
		class_turn(menu, 1);
	else
		option_toggle(menu, &option);

	/* Makes the configuration and the rows again. */
	change_made(menu);

	/* Reports the screen to draw. */
	return ZBL_MENU_DRAW;
}

/*
 * Takes the keys the options screen has of its own: the arrows on the turning
 * row and Space.  Returns 0 for a key it does not use.
 */
int
menu_options_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key,
	enum zbl_menu_action *action)
{
	char room[TOKEN_SIZE];
	struct menu_option option;
	unsigned code;
	int found;
	int step;

	/* A screen without a selected row has no key of its own. */
	if (menu->selected >= menu->shown_count)
		return 0;

	/* Space does what Enter does; with Ctrl or Alt it does nothing. */
	code = menu->shown[menu->selected];
	if (key->kind == ZBL_MENU_KEY_CHARACTER && key->character == ' ') {
		*action = ZBL_MENU_NONE;
		if ((key->modifiers & (ZBL_BOOT_OVERRIDE_KMSG | ZBL_BOOT_OVERRIDE_ALT)) == 0U)
			*action = menu_options_enter(menu, code);

		return 1;
	}

	/* Only the arrows are left, and they turn only the turning row. */
	if (key->kind != ZBL_MENU_KEY_LEFT && key->kind != ZBL_MENU_KEY_RIGHT)
		return 0;

	/* The typing row does not turn. */
	if (code == CODE_OPTION_TYPE)
		return 0;

	/* Reads the option of the row. */
	found = option_read(menu, code, room, &option);
	if (!found || !option.turns)
		return 0;

	/* Turns it and makes the configuration again. */
	step = 1;
	if (key->kind == ZBL_MENU_KEY_LEFT)
		step = -1;

	/* Turns and shows the new class. */
	class_turn(menu, step);
	change_made(menu);
	*action = ZBL_MENU_DRAW;

	/* Reports the key used. */
	return 1;
}

/*
 * Makes the one row of the typing screen.
 */
void
menu_extra_fill(
	struct zbl_menu *menu)
{
	/* The line being typed. */
	menu_show_add(menu, CODE_TYPED);
}

/*
 * Words the typed row; a line too long for it shows its end, where the typing is.
 */
void
menu_extra_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	struct menu_text name;
	size_t from;

	/* The screen has only the typed row. */
	(void)code;
	row->kind = ZBL_MENU_ROW_TYPED;
	menu_text_start(&name, row->name, sizeof(row->name));

	/* A long line is shown from where its end fits after "...". */
	from = 0U;
	if (menu->typed_length >= sizeof(row->name)) {
		menu_text(&name, "...");
		from = menu->typed_length - (sizeof(row->name) - 4U);
	}

	/* Writes what is shown of it. */
	menu_text_bytes(&name, menu->typed + from, menu->typed_length - from);
}

/*
 * Does what Enter does on the typed row: keeps the lines typed.
 */
enum zbl_menu_action
menu_extra_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	enum zbl_menu_action action;

	/* The screen has only the typed row. */
	(void)code;
	action = typed_keep(menu);

	/* Reports the action. */
	return action;
}

/*
 * Takes the letters and Backspace of the typing screen.  Returns 0 for any
 * other key.
 */
int
menu_extra_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key,
	enum zbl_menu_action *action)
{
	/* Backspace takes back the last character. */
	*action = ZBL_MENU_NONE;
	if (key->kind == ZBL_MENU_KEY_BACKSPACE) {
		if (menu->typed_length != 0U) {
			menu->typed_length--;
			menu->typed[menu->typed_length] = '\0';
			*action = ZBL_MENU_DRAW;
		}

		return 1;
	}

	/* Any other key but a character is the menu's. */
	if (key->kind != ZBL_MENU_KEY_CHARACTER)
		return 0;

	/* A letter with Ctrl or Alt is not text. */
	if ((key->modifiers & (ZBL_BOOT_OVERRIDE_KMSG | ZBL_BOOT_OVERRIDE_ALT)) != 0U)
		return 1;

	/* Only printable ASCII is typed, and only as far as the room. */
	if (key->character < ' ' || key->character > '~' || menu->typed_length >= ZBL_MENU_TYPED_MAX)
		return 1;

	/* Appends the character. */
	menu->typed[menu->typed_length] = key->character;
	menu->typed_length++;
	menu->typed[menu->typed_length] = '\0';
	*action = ZBL_MENU_DRAW;

	/* Reports the key used. */
	return 1;
}

/*
 * Makes the two rows of the saving screen.
 */
void
menu_save_fill(
	struct zbl_menu *menu)
{
	/* Save, or go back. */
	menu_show_add(menu, CODE_SAVE);
	menu_show_add(menu, CODE_CANCEL);
}

/*
 * Words a row of the saving screen.
 */
void
menu_save_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	/* Both rows can be selected. */
	row->kind = ZBL_MENU_ROW_ITEM;
	if (code == CODE_CANCEL) {
		menu_row_name(row, "Cancel");
		return;
	}

	/* Saving is off while something stops it or the machine cannot save. */
	menu_row_name(row, "Save and start");
	row->off = menu->problem != MENU_PROBLEM_NONE || !menu->machine->may_save;
}

/*
 * Does what Enter does on the saving screen: asks the loader to save and
 * boot, or goes back.
 */
enum zbl_menu_action
menu_save_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	/* Cancel returns to the screen that opened this one. */
	if (code == CODE_CANCEL) {
		menu_back(menu);
		return ZBL_MENU_DRAW;
	}

	/* The screen stays, so that the loader can say why it did not save. */
	menu->result = &menu->made;

	/* Reports the save asked for. */
	return ZBL_MENU_SAVE_AND_BOOT;
}

/*
 * Writes the saving screen's line under its title, by what zedbsd.cfg is.
 */
void
menu_save_sub(
	const struct zbl_menu *menu,
	struct menu_text *sub)
{
	/* A usable file is kept as the backup and an unusable one under another name; one that cannot be read is not copied. */
	menu_text(sub, "Written to zedbsd.cfg on the EFI partition.");
	if (menu->machine->usual == ZBL_BOOT_FILE_GOOD)
		menu_text(sub, " The file there now is kept as zedbsd.bak.");
	else if (menu->machine->usual == ZBL_BOOT_FILE_REJECTED)
		menu_text(sub, " The file there now cannot be used and is kept as zedbsd.bad.");
	else if (menu->machine->usual == ZBL_BOOT_FILE_UNREADABLE)
		menu_text(sub, " The file there now cannot be read.");
}

/*
 * Reads the option a row of the options screen stands for; room holds the line
 * of a row of the table.  Returns 0 for a row that is none.
 */
static int
option_read(
	const struct zbl_menu *menu,
	unsigned code,
	char *room,
	struct menu_option *option)
{
	int found;

	/* A line of zedbsd.cfg, or a row of the table. */
	if (code >= CODE_OPTION_FILE)
		found = file_option(menu, code - CODE_OPTION_FILE, option);
	else
		found = table_option(code - CODE_OPTION_TABLE, room, option);

	/* Reports whether there is an option. */
	return found;
}

/* Reads a row of the table, writing its "name=value" into room. */
static int
table_option(
	unsigned row,
	char *room,
	struct menu_option *option)
{
	struct menu_text token;

	/* A row past the table's end is none. */
	if (row >= OPTION_ROWS)
		return 0;

	/* Writes the name, '=' and the value. */
	menu_text_start(&token, room, TOKEN_SIZE);
	menu_text(&token, parameter_names[option_rows[row].name]);
	option->name_length = token.length;
	menu_text(&token, "=");
	menu_text(&token, option_rows[row].value);

	/* A row without a value turns through the classes. */
	option->token = room;
	option->length = token.length;
	option->text = option_rows[row].text;
	option->turns = option_rows[row].value[0] == '\0';

	/* Succeeded: the row is read. */
	return 1;
}

/*
 * Reads the index-th menu.option= line of the base; returns 0 when there is
 * none or it is not a name=value.
 */
static int
file_option(
	const struct zbl_menu *menu,
	unsigned index,
	struct menu_option *option)
{
	const char *value;
	size_t length;
	size_t equal;

	/* Reads the line's value, which is the option. */
	length = zbl_config_get(&menu->base, "menu.option", index, &value);
	if (length == 0U)
		return 0;

	/* It must be a name, '=' and a value. */
	equal = 0U;
	while (equal < length && value[equal] != '=')
		equal++;

	/* Another form is not an option. */
	if (equal == 0U || equal == length || equal + 1U == length)
		return 0;

	/* A row of the table may word the same line. */
	option->token = value;
	option->length = length;
	option->name_length = equal;
	option->text = named_text(value, length);
	option->turns = 0;

	/* Succeeded: the line is read. */
	return 1;
}

/*
 * Reports whether the index-th menu.option= line is shown: a name=value that
 * no built-in row and no earlier line offers.
 */
static int
file_offered(
	const struct zbl_menu *menu,
	unsigned index)
{
	char room[TOKEN_SIZE];
	struct menu_option option;
	struct menu_option other;
	unsigned row;
	unsigned earlier;
	int found;
	int same;

	/* Only a name=value is offered. */
	found = file_option(menu, index, &option);
	if (!found)
		return 0;

	/* A built-in row offers it already. */
	for (row = 0U; row < OPTION_ROWS; row++) {
		if (option_rows[row].kind != MENU_OPTION_BUILTIN)
			continue;

		/* Compares the whole line. */
		(void)table_option(row, room, &other);
		same = same_bytes(other.token, other.length, option.token, option.length);
		if (same)
			return 0;
	}

	/* So does an earlier line. */
	for (earlier = 0U; earlier < index; earlier++) {
		found = file_option(menu, earlier, &other);
		if (!found)
			continue;

		/* Compares the whole line. */
		same = same_bytes(other.token, other.length, option.token, option.length);
		if (same)
			return 0;
	}

	/* Reports a line to show. */
	return 1;
}

/* Gives the words of the row offered only by name that has the line, or NULL. */
static const char *
named_text(
	const char *token,
	size_t length)
{
	char room[TOKEN_SIZE];
	struct menu_option option;
	unsigned row;
	int same;

	/* Looks among the rows offered only when zedbsd.cfg names them. */
	for (row = 0U; row < OPTION_ROWS; row++) {
		if (option_rows[row].kind != MENU_OPTION_NAMED)
			continue;

		/* Compares the whole line. */
		(void)table_option(row, room, &option);
		same = same_bytes(option.token, option.length, token, length);
		if (same)
			return option_rows[row].text;
	}

	/* No row words it. */
	return NULL;
}

/* Reports whether an option's name has its value now. */
static int
option_on(
	const struct zbl_menu *menu,
	const struct menu_option *option)
{
	const char *value;
	const char *wanted;
	size_t length;
	size_t wanted_length;
	int same;

	/* The value follows the '='. */
	wanted = option->token + option->name_length + 1U;
	wanted_length = option->length - option->name_length - 1U;

	/* Compares it with the current one. */
	length = menu_edit_value(menu, option->token, option->name_length, &value);
	if (length == 0U)
		return 0;

	/* Byte for byte. */
	same = same_bytes(value, length, wanted, wanted_length);

	/* Reports whether it is on. */
	return same;
}

/*
 * Ticks an option off or on.  Off takes the line out when the base has the
 * option's own value, and otherwise goes back to the base's.
 */
static void
option_toggle(
	struct zbl_menu *menu,
	const struct menu_option *option)
{
	char name[TOKEN_SIZE];
	const char *value;
	size_t length;
	size_t index;
	int on;
	int same;

	/* An option that is off is written. */
	on = option_on(menu, option);
	if (!on) {
		(void)menu_edit_set(menu, option->token, option->length);
		return;
	}

	/* A name longer than a line was never written; it has no record. */
	if (option->name_length >= sizeof(name))
		return;

	/* Takes a terminated copy of the name. */
	for (index = 0U; index < option->name_length; index++)
		name[index] = option->token[index];

	/* Ends it. */
	name[option->name_length] = '\0';

	/* Compares the base's own value with the option's. */
	same = 0;
	length = zbl_config_get(&menu->base, name, 0U, &value);
	if (length != 0U)
		same = same_bytes(value, length, option->token + option->name_length + 1U, option->length - option->name_length - 1U);

	/* Taking the line out turns it off; otherwise the base's value does. */
	if (same)
		(void)menu_edit_unset(menu, option->token, option->name_length);
	else
		menu_edit_forget(menu, name);
}

/*
 * Gives the place of the current class among the names the row turns through:
 * 0 for none, or -1 for a value that is none of them.
 */
static int
class_position(
	const struct zbl_menu *menu)
{
	static const char name[] = "kmsg.debug";
	const char *value;
	size_t length;
	size_t size;
	unsigned place;
	int same;

	/* Without a line there is no class. */
	length = menu_edit_value(menu, name, sizeof(name) - 1U, &value);
	if (length == 0U)
		return 0;

	/* Looks for the value among the names offered. */
	for (place = 0U; place < CLASS_COUNT; place++) {
		if (!classes[place].offered)
			continue;

		/* Compares the whole name. */
		size = string_length(classes[place].name);
		same = same_bytes(classes[place].name, size, value, length);
		if (same)
			return (int)place;
	}

	/* Another value. */
	return -1;
}

/*
 * Turns the class one step, going to none from a value of its own to the
 * right and to the last name to the left.
 */
static void
class_turn(
	struct zbl_menu *menu,
	int step)
{
	static const char name[] = "kmsg.debug";
	char token[ZBL_MENU_TEXT_SIZE];
	struct menu_text text;
	int place;
	int next;

	/* Finds where it goes: from another value to an end, else one step round. */
	place = class_position(menu);
	next = place;
	if (place < 0) {
		next = 0;
		if (step < 0)
			next = (int)CLASS_COUNT - 1;
	} else {
		next = (place + (int)CLASS_COUNT + step) % (int)CLASS_COUNT;
	}

	/* Passes over the names that are not offered. */
	while (!classes[next].offered)
		next = (next + (int)CLASS_COUNT + step) % (int)CLASS_COUNT;

	/* None takes the line out. */
	if (next == 0) {
		(void)menu_edit_unset(menu, name, sizeof(name) - 1U);
		return;
	}

	/* Writes the class. */
	menu_text_start(&text, token, sizeof(token));
	menu_text(&text, name);
	menu_text(&text, "=");
	menu_text(&text, classes[next].name);
	(void)menu_edit_set(menu, token, text.length);
}

/* Reports whether a line set by hand is on a row above the typing row. */
static int
option_shown(
	const struct zbl_menu *menu,
	const char *token,
	size_t length)
{
	static const char class_name[] = "kmsg.debug=";
	char room[TOKEN_SIZE];
	struct menu_option option;
	size_t size;
	unsigned row;
	unsigned place;
	unsigned index;
	int found;
	int same;

	/* A built-in row with a value of its own. */
	for (row = 0U; row < OPTION_ROWS; row++) {
		if (option_rows[row].kind != MENU_OPTION_BUILTIN || option_rows[row].value[0] == '\0')
			continue;

		/* Compares the whole line. */
		(void)table_option(row, room, &option);
		same = same_bytes(option.token, option.length, token, length);
		if (same)
			return 1;
	}

	/* The turning row, for the classes it turns through. */
	size = sizeof(class_name) - 1U;
	if (length > size) {
		same = same_bytes(class_name, size, token, size);
		if (same) {
			for (place = 1U; place < CLASS_COUNT; place++) {
				if (!classes[place].offered)
					continue;

				/* Compares the value. */
				same = same_bytes(classes[place].name, string_length(classes[place].name), token + size, length - size);
				if (same)
					return 1;
			}
		}
	}

	/* A line of zedbsd.cfg that has a row. */
	for (index = 0U; index < FILE_OPTIONS_MAX; index++) {
		found = file_option(menu, index, &option);
		if (!found)
			continue;

		/* Compares the whole line. */
		same = same_bytes(option.token, option.length, token, length);
		if (same)
			return 1;
	}

	/* On no row. */
	return 0;
}

/* Puts the lines set by hand that are on no row into the typed line, a blank between them. */
static void
typed_load(
	struct zbl_menu *menu)
{
	const char *token;
	size_t length;
	size_t at;
	size_t index;
	unsigned record;
	int taken_away;
	int shown;
	int more;

	/* Starts with nothing typed. */
	at = 0U;
	for (record = 0U;; record++) {
		more = menu_edit_at(menu, record, &token, &length, &taken_away);
		if (!more)
			break;

		/* A name taken out, and a line with a row, are not typed. */
		if (taken_away)
			continue;

		/* Looks for the line's row. */
		shown = option_shown(menu, token, length);
		if (shown)
			continue;

		/* The line is left out rather than cut when it does not fit. */
		if (at + length + 1U > ZBL_MENU_TYPED_MAX)
			continue;

		/* A blank parts two lines. */
		if (at != 0U) {
			menu->typed[at] = ' ';
			at++;
		}

		/* Copies the line. */
		for (index = 0U; index < length; index++)
			menu->typed[at + index] = token[index];

		/* Goes past it. */
		at += length;
	}

	/* Ends the text. */
	menu->typed[at] = '\0';
	menu->typed_length = at;
}

/* Forgets the records of the lines that are on no row. */
static void
typed_forget(
	struct zbl_menu *menu)
{
	char name[TOKEN_SIZE];
	const char *token;
	size_t length;
	size_t at;
	unsigned record;
	int taken_away;
	int shown;
	int more;

	/* Walks the records; a removed one leaves the next at the same place. */
	record = 0U;
	for (;;) {
		more = menu_edit_at(menu, record, &token, &length, &taken_away);
		if (!more)
			break;

		/* A name taken out, and a line with a row, stay. */
		shown = 1;
		if (!taken_away)
			shown = option_shown(menu, token, length);

		/* Goes on past it. */
		if (shown) {
			record++;
			continue;
		}

		/* Takes a terminated copy of the name. */
		for (at = 0U; at < length && token[at] != '='; at++)
			name[at] = token[at];

		/* Ends it and forgets the record. */
		name[at] = '\0';
		menu_edit_forget(menu, name);
	}
}

/*
 * Keeps the typed line: its parts replace the lines typed before.  Any part
 * refused leaves everything as it was and the screen shown with the reason.
 */
static enum zbl_menu_action
typed_keep(
	struct zbl_menu *menu)
{
	char before[ZBL_MENU_EDITS_SIZE];
	size_t before_length;
	size_t at;
	size_t end;
	size_t index;
	int set;

	/* Keeps the records, to put them back on a refusal. */
	before_length = menu->edits_length;
	for (index = 0U; index < before_length; index++)
		before[index] = menu->edits[index];

	/* The lines typed before give way. */
	typed_forget(menu);

	/* Records each part, the blanks between them parting them. */
	at = 0U;
	while (at < menu->typed_length) {
		if (menu->typed[at] == ' ') {
			at++;
			continue;
		}

		/* Finds the part's end. */
		end = at;
		while (end < menu->typed_length && menu->typed[end] != ' ')
			end++;

		/* A refused part puts everything back; the screen says why. */
		set = menu_edit_set(menu, menu->typed + at, end - at);
		if (!set) {
			for (index = 0U; index < before_length; index++)
				menu->edits[index] = before[index];

			/* And their length. */
			menu->edits_length = before_length;
			return ZBL_MENU_DRAW;
		}

		/* Goes on to the next part. */
		at = end;
	}

	/* Makes the configuration and returns to the options. */
	menu_rebuild(menu);
	menu_back(menu);

	/* Reports the options to draw. */
	return ZBL_MENU_DRAW;
}

/* Makes the configuration and the shown rows again after a change by hand. */
static void
change_made(
	struct zbl_menu *menu)
{
	/* The rows keep their places, so the selection stays. */
	menu_rebuild(menu);
	menu_show(menu);
}

/* Reports whether two runs of bytes are the same. */
static int
same_bytes(
	const char *first,
	size_t first_length,
	const char *second,
	size_t second_length)
{
	size_t index;

	/* Runs of different lengths differ. */
	if (first_length != second_length)
		return 0;

	/* Compares every byte. */
	for (index = 0U; index < first_length; index++) {
		if (first[index] != second[index])
			return 0;
	}

	/* Reports the same bytes. */
	return 1;
}

/* Measures a string. */
static size_t
string_length(
	const char *string)
{
	size_t length;

	/* Counts the bytes before the NUL. */
	length = 0U;
	while (string[length] != '\0')
		length++;

	/* Reports the length. */
	return length;
}
