/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot menu's command line.
 *
 * It does by typed commands what the screens do, through the same choices and
 * the same lines changed by hand, so both make the same configuration.  The
 * output is kept in the menu as lines ending in a new line, each wrapped when
 * it was written, and the oldest are dropped when the room is full.  The rows
 * of the screen are those lines and then the line being typed, which is the
 * only one selected.
 */

#include "bootloader/common/boot-menu-internal.h"
#include "bootloader/common/boot-override.h"

/* The row of the typed line, and the codes of the output's lines from the first. */
#define CODE_CLI_TYPED 1U
#define CODE_CLI_LINE (MENU_CODE_UNSELECTABLE + 0x200U)

/* The width of a line of the output, the most bytes a row holds and the most lines kept. */
#define LINE_WIDTH 70U
#define LINE_BYTES (ZBL_MENU_ROW_NAME_SIZE - 1U)
/* The most characters of the typed line that are shown. */
#define TYPED_WIDTH LINE_BYTES
#define LINES_MAX 1000U

/* The column ls writes the right text in, and the most names it writes. */
#define NAME_COLUMN 24U
#define LS_MAX 40U

/* The mark before the typed line. */
#define PROMPT "> "

/* The first line of the output. */
#define TEXT_GREETING "zedBSD boot loader. Type help for the commands."

/* What the commands answer. */
#define TEXT_NO_NAME "(no name)"
#define TEXT_NOT_FOUND "not found: "
#define TEXT_SET_USAGE "usage: set NAME=VALUE"
#define TEXT_UNSET_USAGE "usage: unset NAME"
#define TEXT_IN_PARTITION "Data is in the partition."
#define TEXT_CHOSEN "The settings before are chosen."
#define TEXT_NO_OTHER "There are no other settings."
#define TEXT_NO_SAVE "Nothing can be saved here."
#define TEXT_NO_COMMAND ": no such command. Type help."

/* The commands, in the order of their names below; CLI_COMMAND_NONE is no command. */
enum cli_command {
	CLI_COMMAND_HELP = 0,
	CLI_COMMAND_SHOW,
	CLI_COMMAND_LS,
	CLI_COMMAND_KERNEL,
	CLI_COMMAND_SYSTEM,
	CLI_COMMAND_DATA,
	CLI_COMMAND_SET,
	CLI_COMMAND_UNSET,
	CLI_COMMAND_BEFORE,
	CLI_COMMAND_BOOT,
	CLI_COMMAND_SAVE,
	CLI_COMMAND_MENU,
	CLI_COMMAND_NONE
};

/* The names of the commands, by their number. */
static const char *const command_names[CLI_COMMAND_NONE] = {
	"help", "show", "ls", "kernel", "system", "data", "set", "unset", "before", "boot", "save", "menu",
};

/* The help, a line for each command. */
static const char *const help_lines[] = {
	"show            what would be started",
	"ls [PART]       kernels and images",
	"kernel NAME     choose the kernel",
	"system NAME     choose the system image, or partition [N]",
	"data NAME       choose the data image",
	"set NAME=VALUE  add an option",
	"unset NAME      take an option away",
	"before          take the settings before",
	"boot            start once",
	"save            save as the usual start",
	"menu            back to the menu",
};

static enum zbl_menu_action command_run(struct zbl_menu *menu);
static enum cli_command command_find(const char *name);
static enum zbl_menu_action command_do(struct zbl_menu *menu, const char *name, char *value);
static void help_write(struct zbl_menu *menu);
static void show_write(struct zbl_menu *menu);
static void ls_write(struct zbl_menu *menu, const char *part);
static unsigned ls_group(struct zbl_menu *menu, enum zbl_boot_item_kind kind, uint16_t place, const char *part, unsigned total);
static void kernel_command(struct zbl_menu *menu, const char *value);
static void system_command(struct zbl_menu *menu, const char *value);
static void system_partition(struct zbl_menu *menu, const char *value, const char *number);
static void data_command(struct zbl_menu *menu, const char *value);
static void set_command(struct zbl_menu *menu, const char *value);
static void unset_command(struct zbl_menu *menu, const char *value);
static void before_command(struct zbl_menu *menu);
static enum zbl_menu_action boot_command(struct zbl_menu *menu);
static enum zbl_menu_action save_command(struct zbl_menu *menu);
static const struct zbl_boot_item *item_find(const struct zbl_menu *menu, enum zbl_boot_item_kind kind, uint16_t place, const char *name);
static void answer_write(struct zbl_menu *menu, const char *head, const char *name);
static void not_found_write(struct zbl_menu *menu, const char *name);
static void problem_write(struct zbl_menu *menu);
static void refusal_write(struct zbl_menu *menu);
static void log_text(struct zbl_menu *menu, const char *string);
static void log_bytes(struct zbl_menu *menu, const char *bytes, size_t length);
static void log_add(struct zbl_menu *menu, const char *bytes, size_t length);
static unsigned log_count(const struct zbl_menu *menu);
static void log_drop_first(struct zbl_menu *menu);
static size_t string_length(const char *string);
static int word_is(const char *word, const char *name);
static int starts_with(const char *string, const char *prefix);

/*
 * Starts the output with its first line.
 */
void
menu_cli_init(
	struct zbl_menu *menu)
{
	log_text(menu, TEXT_GREETING);
}

/*
 * Makes the rows of the command line: the output's lines and the typed one.
 */
void
menu_cli_fill(
	struct zbl_menu *menu)
{
	unsigned lines;
	unsigned line;

	/* A row for each line of the output, in order. */
	lines = log_count(menu);
	for (line = 0U; line < lines; line++)
		menu_show_add(menu, CODE_CLI_LINE + line);

	/* Then the line being typed. */
	menu_show_add(menu, CODE_CLI_TYPED);
}

/*
 * Words a row of the command line; a typed line too long for the row shows its
 * end.
 */
void
menu_cli_row(
	const struct zbl_menu *menu,
	unsigned code,
	struct zbl_menu_row *row)
{
	struct menu_text name;
	size_t prompt;
	size_t from;
	size_t end;
	unsigned line;

	/* Words the typed line after its mark. */
	menu_text_start(&name, row->name, sizeof(row->name));
	if (code == CODE_CLI_TYPED) {
		row->kind = ZBL_MENU_ROW_TYPED;
		prompt = string_length(PROMPT);
		from = 0U;

		/* A line that does not fit loses its start to "...". */
		if (prompt + menu->typed_length > TYPED_WIDTH) {
			menu_text(&name, "...");
			from = menu->typed_length - (TYPED_WIDTH - 3U);
		} else {
			menu_text(&name, PROMPT);
		}

		/* Writes what is shown of it. */
		menu_text_bytes(&name, menu->typed + from, menu->typed_length - from);
		return;
	}

	/* A line of output is found by counting the ends before it. */
	row->kind = ZBL_MENU_ROW_TEXT;
	from = 0U;
	for (line = 0U; line < code - CODE_CLI_LINE; line++) {
		while (from < menu->log_length && menu->log[from] != '\n')
			from++;

		/* Passes the end. */
		if (from < menu->log_length)
			from++;
	}

	/* Copies the line without its end. */
	end = from;
	while (end < menu->log_length && menu->log[end] != '\n')
		end++;

	/* Writes it. */
	menu_text_bytes(&name, menu->log + from, end - from);
}

/*
 * Runs the typed line.
 */
enum zbl_menu_action
menu_cli_enter(
	struct zbl_menu *menu,
	unsigned code)
{
	enum zbl_menu_action action;

	/* Only the typed row can be selected. */
	(void)code;
	action = command_run(menu);

	/* Reports the action. */
	return action;
}

/*
 * Takes the letters, Backspace and Escape of the command line.  Returns 0 for
 * any other key.
 */
int
menu_cli_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key,
	enum zbl_menu_action *action)
{
	/* Escape drops the typed line and goes back. */
	*action = ZBL_MENU_NONE;
	if (key->kind == ZBL_MENU_KEY_ESCAPE) {
		menu->typed_length = 0U;
		menu->typed[0] = '\0';
		menu_back(menu);
		*action = ZBL_MENU_DRAW;
		return 1;
	}

	/* Backspace takes back the last character. */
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

/* Echoes the typed line, splits it into a command and its value and does it. */
static enum zbl_menu_action
command_run(
	struct zbl_menu *menu)
{
	char line[ZBL_MENU_TYPED_MAX + 1U];
	char echo[sizeof(PROMPT) + ZBL_MENU_TYPED_MAX];
	struct menu_text text;
	enum zbl_menu_action action;
	char *name;
	char *value;
	size_t length;
	size_t at;
	size_t index;

	/* An empty line does nothing. */
	length = menu->typed_length;
	if (length == 0U)
		return ZBL_MENU_NONE;

	/* Takes the typed line and empties it. */
	for (index = 0U; index < length; index++)
		line[index] = menu->typed[index];
	line[length] = '\0';
	menu->typed_length = 0U;
	menu->typed[0] = '\0';

	/* Passes the blanks before the command. */
	at = 0U;
	while (line[at] == ' ')
		at++;

	/* A line of blanks is no command. */
	if (line[at] == '\0')
		return ZBL_MENU_DRAW;

	/* Echoes what was typed. */
	menu_text_start(&text, echo, sizeof(echo));
	menu_text(&text, PROMPT);
	menu_text(&text, line);
	log_text(menu, echo);

	/* Finds where the command's name ends. */
	name = line + at;
	while (line[at] != ' ' && line[at] != '\0')
		at++;

	/* Ends the name there. */
	if (line[at] != '\0') {
		line[at] = '\0';
		at++;
	}

	/* The value is the rest, without the blanks around it. */
	while (line[at] == ' ')
		at++;
	value = line + at;
	while (length > at && line[length - 1U] == ' ') {
		line[length - 1U] = '\0';
		length--;
	}

	/* Does it. */
	action = command_do(menu, name, value);

	/* The command line, if still shown, has new rows. */
	if (menu->screen == ZBL_MENU_CLI) {
		menu_show(menu);
		menu_select_first(menu);
	}

	/* Reports the action. */
	return action;
}

/* Gives the command of a name, or CLI_COMMAND_NONE. */
static enum cli_command
command_find(
	const char *name)
{
	unsigned command;
	int same;

	/* Looks the name up, the case mattering. */
	for (command = 0U; command < CLI_COMMAND_NONE; command++) {
		same = word_is(name, command_names[command]);
		if (same)
			return (enum cli_command)command;
	}

	/* No command has the name. */
	return CLI_COMMAND_NONE;
}

/* Does one command; value is writable, its blanks may be turned into ends. */
static enum zbl_menu_action
command_do(
	struct zbl_menu *menu,
	const char *name,
	char *value)
{
	enum zbl_menu_action action;
	enum cli_command command;
	char unknown[ZBL_MENU_TYPED_MAX + sizeof(TEXT_NO_COMMAND)];
	struct menu_text text;

	/* Each command by its name; all but a few only write. */
	action = ZBL_MENU_DRAW;
	command = command_find(name);
	switch (command) {
	case CLI_COMMAND_HELP:
		help_write(menu);
		break;
	case CLI_COMMAND_SHOW:
		show_write(menu);
		break;
	case CLI_COMMAND_LS:
		ls_write(menu, value);
		break;
	case CLI_COMMAND_KERNEL:
		kernel_command(menu, value);
		break;
	case CLI_COMMAND_SYSTEM:
		system_command(menu, value);
		break;
	case CLI_COMMAND_DATA:
		data_command(menu, value);
		break;
	case CLI_COMMAND_SET:
		set_command(menu, value);
		break;
	case CLI_COMMAND_UNSET:
		unset_command(menu, value);
		break;
	case CLI_COMMAND_BEFORE:
		before_command(menu);
		break;
	case CLI_COMMAND_BOOT:
		action = boot_command(menu);
		break;
	case CLI_COMMAND_SAVE:
		action = save_command(menu);
		break;
	case CLI_COMMAND_MENU:
		menu_back(menu);
		break;
	default:
		menu_text_start(&text, unknown, sizeof(unknown));
		menu_text(&text, name);
		menu_text(&text, TEXT_NO_COMMAND);
		log_text(menu, unknown);
		break;
	}

	/* Reports what the loader does next. */
	return action;
}

/* Writes the commands. */
static void
help_write(
	struct zbl_menu *menu)
{
	unsigned index;

	/* One line for each. */
	for (index = 0U; index < sizeof(help_lines) / sizeof(help_lines[0]); index++)
		log_text(menu, help_lines[index]);
}

/* Writes the made configuration, a setting to a line, and what stops it. */
static void
show_write(
	struct zbl_menu *menu)
{
	const char *text;
	size_t size;
	size_t start;
	size_t end;
	size_t length;

	/* Takes the lines the loader alone reads out. */
	size = zbl_config_strip_menu(menu->made.text, menu->made.size, menu->scratch.text);
	text = (const char *)menu->scratch.text;

	/* Writes each line that is not empty, without its ending. */
	start = 0U;
	while (start < size) {
		/* Finds the line's end. */
		end = start;
		while (end < size && text[end] != '\n')
			end++;

		/* A CR before the LF is part of the ending. */
		length = end - start;
		if (length != 0U && text[start + length - 1U] == '\r')
			length--;

		/* Writes the line. */
		if (length != 0U)
			log_bytes(menu, text + start, length);

		/* Goes on past the ending. */
		start = end + 1U;
	}

	/* Says what stops it. */
	problem_write(menu);
}

/* Writes the kernels, then the system images, then the data images, forty at most. */
static void
ls_write(
	struct zbl_menu *menu,
	const char *part)
{
	struct menu_system system;
	struct menu_text text;
	char more[ZBL_MENU_TEXT_SIZE];
	uint16_t number;
	unsigned total;

	/* The kernels of the partition chosen as the system come first. */
	total = 0U;
	menu_system_effective(menu, &system);
	if (system.kind == ZBL_MENU_SYSTEM_PARTITION) {
		number = menu->machine->partitions[system.partition].number;
		total = ls_group(menu, ZBL_BOOT_ITEM_KERNEL, number, part, total);
	}

	/* Then the boot volume's kernels, system images and data images. */
	total = ls_group(menu, ZBL_BOOT_ITEM_KERNEL, ZBL_BOOT_PLACE_FAT, part, total);
	total = ls_group(menu, ZBL_BOOT_ITEM_SYSTEM, ZBL_BOOT_PLACE_FAT, part, total);
	total = ls_group(menu, ZBL_BOOT_ITEM_DATA, ZBL_BOOT_PLACE_FAT, part, total);

	/* Forty names or fewer have nothing left to say. */
	if (total <= LS_MAX)
		return;

	/* The names past the forty are only counted. */
	menu_text_start(&text, more, sizeof(more));
	menu_number(&text, total - LS_MAX);
	menu_text(&text, " more. Type ls PART to narrow them.");
	log_text(menu, more);
}

/* Writes the matching items of one kind and place; returns the number found so far. */
static unsigned
ls_group(
	struct zbl_menu *menu,
	enum zbl_boot_item_kind kind,
	uint16_t place,
	const char *part,
	unsigned total)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	char line[ZBL_MENU_ROW_NAME_SIZE + ZBL_MENU_ROW_DETAIL_SIZE];
	struct menu_text text;
	uint32_t index;
	size_t column;
	int matches;

	/* Looks at the list in its order. */
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if ((enum zbl_boot_item_kind)item->kind != kind || item->place != place)
			continue;

		/* A part given narrows the names. */
		matches = zbl_boot_name_matches(item->name, part);
		if (!matches)
			continue;

		/* Past the forty only the count goes on. */
		total++;
		if (total > LS_MAX)
			continue;

		/* The name, then the right text at its column or after a blank. */
		menu_text_start(&text, line, sizeof(line));
		menu_text(&text, item->name);
		column = text.length;
		do {
			menu_text(&text, " ");
			column++;
		} while (column < NAME_COLUMN);
		menu_item_detail(menu, item, &text);
		log_text(menu, line);
	}

	/* Reports the number so far. */
	return total;
}

/* Chooses a kernel by name, or writes kernel= for a value with a path. */
static void
kernel_command(
	struct zbl_menu *menu,
	const char *value)
{
	const struct zbl_boot_item *item;
	struct menu_system system;
	char token[sizeof("kernel=") + ZBL_MENU_TYPED_MAX];
	struct menu_text text;
	uint16_t number;
	size_t index;
	int path;
	int set;
	int boot0;

	/* Without a name there is nothing to choose. */
	if (value[0] == '\0') {
		not_found_write(menu, value);
		problem_write(menu);
		return;
	}

	/* A name with boot0: is one of the boot volume's; any other path is written as it is. */
	boot0 = starts_with(value, "boot0:");
	path = 0;
	for (index = 0U; value[index] != '\0'; index++) {
		if (value[index] == '/')
			path = 1;
	}

	/* Writes a path as the kernel= line. */
	if (!boot0 && path) {
		menu_text_start(&text, token, sizeof(token));
		menu_text(&text, "kernel=");
		menu_text(&text, value);
		set = menu_edit_set(menu, token, text.length);
		if (set) {
			menu_rebuild(menu);
			answer_write(menu, "kernel: ", value);
		} else {
			refusal_write(menu);
		}

		problem_write(menu);
		return;
	}

	/* Looks for the file: the chosen partition's first, then the boot volume's. */
	item = NULL;
	if (boot0) {
		item = item_find(menu, ZBL_BOOT_ITEM_KERNEL, ZBL_BOOT_PLACE_FAT, value + 6);
	} else {
		menu_system_effective(menu, &system);
		if (system.kind == ZBL_MENU_SYSTEM_PARTITION) {
			number = menu->machine->partitions[system.partition].number;
			item = item_find(menu, ZBL_BOOT_ITEM_KERNEL, number, value);
		}

		/* The boot volume's when the partition has none. */
		if (item == NULL)
			item = item_find(menu, ZBL_BOOT_ITEM_KERNEL, ZBL_BOOT_PLACE_FAT, value);
	}

	/* Takes it as the list would. */
	if (item == NULL) {
		not_found_write(menu, value);
	} else {
		menu_choose_kernel(menu, item);
		answer_write(menu, "kernel: ", item->name);
	}

	/* Says what stops the result. */
	problem_write(menu);
}

/* Chooses a system image by name, or a partition by the word partition and its number. */
static void
system_command(
	struct zbl_menu *menu,
	const char *value)
{
	const struct zbl_boot_item *item;
	const char *number;
	int partition;

	/* The word partition chooses a partition. */
	partition = starts_with(value, "partition ");
	if (!partition)
		partition = word_is(value, "partition");
	if (partition) {
		number = value + string_length("partition");
		while (number[0] == ' ')
			number++;
		system_partition(menu, value, number);
		problem_write(menu);
		return;
	}

	/* Anything else names an image of the boot volume. */
	item = NULL;
	if (value[0] != '\0')
		item = item_find(menu, ZBL_BOOT_ITEM_SYSTEM, ZBL_BOOT_PLACE_FAT, value);

	/* Takes it as the list would, where boot0= allows. */
	if (item == NULL) {
		not_found_write(menu, value);
	} else if (!menu->boot0_ok) {
		log_text(menu, MENU_TEXT_BOOT0_ELSEWHERE);
	} else {
		menu_choose_system_image(menu, item->name);
		answer_write(menu, "system: ", item->name);
	}

	/* Says what stops the result. */
	problem_write(menu);
}

/* Chooses a partition by its number, which may be left out when there is one partition. */
static void
system_partition(
	struct zbl_menu *menu,
	const char *value,
	const char *number)
{
	char name[ZBL_MENU_ROW_NAME_SIZE];
	struct menu_text text;
	unsigned count;
	unsigned index;
	unsigned wanted;
	unsigned partition;
	size_t at;
	int found;

	/* The partitions the menu offers. */
	count = menu->machine->partition_count;
	if (count > ZBL_MENU_PARTITION_MAX)
		count = ZBL_MENU_PARTITION_MAX;

	/* Without a number only one partition can be meant. */
	found = 0;
	partition = 0U;
	if (number[0] == '\0') {
		if (count != 1U) {
			not_found_write(menu, "");
			return;
		}

		found = 1;
	}

	/* Reads the number; a value past a partition number's range is no partition's. */
	wanted = 0U;
	for (at = 0U; number[at] != '\0'; at++) {
		if (number[at] < '0' || number[at] > '9' || wanted > 0xffffU) {
			not_found_write(menu, value);
			return;
		}

		wanted = wanted * 10U + (unsigned)(number[at] - '0');
	}

	/* Looks the number up. */
	if (!found) {
		for (index = 0U; index < count; index++) {
			if (menu->machine->partitions[index].number == wanted) {
				partition = index;
				found = 1;
				break;
			}
		}
	}

	/* No partition has it. */
	if (!found) {
		not_found_write(menu, value);
		return;
	}

	/* Takes it as the list would. */
	menu_choose_system_partition(menu, partition);
	menu_text_start(&text, name, sizeof(name));
	menu_partition_name(menu, partition, &text);
	answer_write(menu, "system: ", name);
}

/* Chooses the data image of an image system. */
static void
data_command(
	struct zbl_menu *menu,
	const char *value)
{
	const struct zbl_boot_item *item;
	struct menu_system system;

	/* A partition keeps its data in itself. */
	menu_system_effective(menu, &system);
	if (system.kind != ZBL_MENU_SYSTEM_IMAGE) {
		log_text(menu, TEXT_IN_PARTITION);
		problem_write(menu);
		return;
	}

	/* Looks for the data image and takes it as the list would. */
	item = NULL;
	if (value[0] != '\0')
		item = item_find(menu, ZBL_BOOT_ITEM_DATA, ZBL_BOOT_PLACE_FAT, value);
	if (item == NULL) {
		not_found_write(menu, value);
	} else {
		menu_choose_data(menu, item);
		answer_write(menu, "data: ", item->name);
	}

	/* Says what stops the result. */
	problem_write(menu);
}

/* Records each name=value of the value; a refused one leaves all as they were. */
static void
set_command(
	struct zbl_menu *menu,
	const char *value)
{
	char before[ZBL_MENU_EDITS_SIZE];
	size_t before_length;
	size_t at;
	size_t end;
	size_t index;
	int set;

	/* Nothing to set tells the form. */
	if (value[0] == '\0') {
		log_text(menu, TEXT_SET_USAGE);
		return;
	}

	/* Keeps the records, to put them back on a refusal. */
	before_length = menu->edits_length;
	for (index = 0U; index < before_length; index++)
		before[index] = menu->edits[index];

	/* Records each part, the blanks between them parting them. */
	at = 0U;
	while (value[at] != '\0') {
		if (value[at] == ' ') {
			at++;
			continue;
		}

		/* Finds the part's end. */
		end = at;
		while (value[end] != ' ' && value[end] != '\0')
			end++;

		/* A refused part puts everything back and says why. */
		set = menu_edit_set(menu, value + at, end - at);
		if (!set) {
			for (index = 0U; index < before_length; index++)
				menu->edits[index] = before[index];
			menu->edits_length = before_length;
			refusal_write(menu);
			return;
		}

		/* Goes on to the next part. */
		at = end;
	}

	/* Makes the configuration again. */
	menu_rebuild(menu);
}

/* Records that the lines of one name are taken out. */
static void
unset_command(
	struct zbl_menu *menu,
	const char *value)
{
	size_t length;
	size_t index;
	int form;
	int taken;

	/* One name, without a blank or '=': a record of it could not be told from a line. */
	form = value[0] != '\0';
	for (index = 0U; value[index] != '\0'; index++) {
		if (value[index] == ' ' || value[index] == '=')
			form = 0;
	}

	/* Another form tells the form. */
	if (!form) {
		log_text(menu, TEXT_UNSET_USAGE);
		return;
	}

	/* Records the name. */
	length = string_length(value);
	taken = menu_edit_unset(menu, value, length);
	if (!taken) {
		refusal_write(menu);
		return;
	}

	/* Makes the configuration again. */
	menu_rebuild(menu);
}

/* Takes the settings before, by the rule of the screen the command line was opened from. */
static void
before_command(
	struct zbl_menu *menu)
{
	int offered;

	/* After a failed start they differ from what was tried; otherwise from the saved ones. */
	if (menu->depth != 0U && menu->stack[0].screen == ZBL_MENU_FAILED)
		offered = menu_failed_before_offered(menu);
	else
		offered = menu_before_offered(menu);

	/* Without a row there is nothing to take. */
	if (!offered) {
		log_text(menu, TEXT_NO_OTHER);
		return;
	}

	/* Takes them. */
	menu_base_set(menu, menu->machine->before);
	log_text(menu, TEXT_CHOSEN);
}

/* Starts once, as the row of the same name does. */
static enum zbl_menu_action
boot_command(
	struct zbl_menu *menu)
{
	/* What stops a start says why. */
	if (menu->problem != MENU_PROBLEM_NONE && menu->problem != MENU_PROBLEM_NOT_SAVABLE) {
		problem_write(menu);
		return ZBL_MENU_DRAW;
	}

	/* Gives the made text to the loader. */
	menu->result = &menu->made;

	/* Reports the boot. */
	return ZBL_MENU_BOOT;
}

/* Goes to the screen that saves, when saving can be done. */
static enum zbl_menu_action
save_command(
	struct zbl_menu *menu)
{
	enum zbl_menu_action action;

	/* What stops a save says why. */
	if (menu->problem != MENU_PROBLEM_NONE) {
		problem_write(menu);
		return ZBL_MENU_DRAW;
	}

	/* So does a machine that cannot save. */
	if (!menu->machine->may_save) {
		log_text(menu, TEXT_NO_SAVE);
		return ZBL_MENU_DRAW;
	}

	/* Asks on the screen that saves. */
	action = menu_go(menu, ZBL_MENU_SAVE);

	/* Reports the screen to draw. */
	return action;
}

/*
 * Gives the list's first item of a kind and place with a name, or NULL.  The
 * boot volume's names match in any case; a partition's, on UFS, must match.
 */
static const struct zbl_boot_item *
item_find(
	const struct zbl_menu *menu,
	enum zbl_boot_item_kind kind,
	uint16_t place,
	const char *name)
{
	const struct zbl_boot_list *list;
	const struct zbl_boot_item *item;
	struct menu_kernel wanted;
	uint32_t index;
	int same;

	/* Takes the name as a kernel of that place, which carries the rule of its volume. */
	wanted.place = place;
	wanted.name = name;
	wanted.length = string_length(name);

	/* Looks at the list in its order. */
	list = menu->machine->list;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[list->order[index]];
		if ((enum zbl_boot_item_kind)item->kind != kind)
			continue;

		/* Compares the name by the volume's rule. */
		same = menu_kernel_is(&wanted, item);
		if (same)
			return item;
	}

	/* No item has it. */
	return NULL;
}

/* Writes an answer's head and the name it is about. */
static void
answer_write(
	struct zbl_menu *menu,
	const char *head,
	const char *name)
{
	char answer[ZBL_MENU_TYPED_MAX + ZBL_MENU_ROW_NAME_SIZE];
	struct menu_text text;

	/* Puts them on one line. */
	menu_text_start(&text, answer, sizeof(answer));
	menu_text(&text, head);
	menu_text(&text, name);
	log_text(menu, answer);
}

/* Writes that a name was not found. */
static void
not_found_write(
	struct zbl_menu *menu,
	const char *name)
{
	/* No name at all is said so. */
	if (name[0] == '\0')
		answer_write(menu, TEXT_NOT_FOUND, TEXT_NO_NAME);
	else
		answer_write(menu, TEXT_NOT_FOUND, name);
}

/* Writes what stops the made configuration, if anything does. */
static void
problem_write(
	struct zbl_menu *menu)
{
	/* The screen that chooses shows the same words. */
	if (menu->problem != MENU_PROBLEM_NONE)
		log_text(menu, menu->problem_text);
}

/* Moves a refusal of the lines changed by hand from the warning to the output. */
static void
refusal_write(
	struct zbl_menu *menu)
{
	/* Without a refusal nothing moves. */
	if (!menu->refused)
		return;

	/* Takes it off the warning and writes it. */
	menu->refused = 0;
	log_text(menu, menu->refusal);
}

/* Writes a string as lines of the output. */
static void
log_text(
	struct zbl_menu *menu,
	const char *string)
{
	size_t length;

	/* Measures and writes it. */
	length = string_length(string);
	log_bytes(menu, string, length);
}

/* Writes bytes as lines of the output, splitting past seventy characters. */
static void
log_bytes(
	struct zbl_menu *menu,
	const char *bytes,
	size_t length)
{
	size_t at;
	size_t take;
	size_t step;
	unsigned characters;

	/* Takes one line at a time, each at least once. */
	at = 0U;
	do {
		/* Takes whole UTF-8 characters while the width and the row's room allow. */
		take = 0U;
		characters = 0U;
		while (at + take < length && characters < LINE_WIDTH) {
			step = 1U;
			while (at + take + step < length && ((unsigned char)bytes[at + take + step] & 0xc0U) == 0x80U)
				step++;

			/* Stops where the row has no room for the character. */
			if (take + step > LINE_BYTES)
				break;

			/* Takes it. */
			take += step;
			characters++;
		}

		/* A character wider than the room, of stray bytes, is cut. */
		if (take == 0U && at < length)
			take = 1U;

		/* Writes the line. */
		log_add(menu, bytes + at, take);
		at += take;
	} while (at < length);
}

/* Appends one line of at most a row's bytes, dropping the oldest lines to make room. */
static void
log_add(
	struct zbl_menu *menu,
	const char *bytes,
	size_t length)
{
	size_t index;
	unsigned lines;

	/* Drops lines until the new one fits and the count stays within its bound. */
	lines = log_count(menu);
	while (menu->log_length + length + 1U > ZBL_MENU_LOG_SIZE || lines >= LINES_MAX) {
		log_drop_first(menu);
		lines--;
	}

	/* Copies the line and ends it. */
	for (index = 0U; index < length; index++)
		menu->log[menu->log_length + index] = bytes[index];
	menu->log[menu->log_length + length] = '\n';
	menu->log_length += length + 1U;
}

/* Counts the lines of the output. */
static unsigned
log_count(
	const struct zbl_menu *menu)
{
	size_t index;
	unsigned lines;

	/* Every line ends in a new line. */
	lines = 0U;
	for (index = 0U; index < menu->log_length; index++) {
		if (menu->log[index] == '\n')
			lines++;
	}

	/* Reports the count. */
	return lines;
}

/* Takes the first line of the output away. */
static void
log_drop_first(
	struct zbl_menu *menu)
{
	size_t end;
	size_t index;

	/* Finds where the first line ends, its new line with it. */
	end = 0U;
	while (end < menu->log_length && menu->log[end] != '\n')
		end++;
	if (end < menu->log_length)
		end++;

	/* Moves the rest down over it. */
	for (index = end; index < menu->log_length; index++)
		menu->log[index - end] = menu->log[index];
	menu->log_length -= end;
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

/* Reports whether a word is a name, the case mattering. */
static int
word_is(
	const char *word,
	const char *name)
{
	size_t index;

	/* Compares until the word ends. */
	for (index = 0U; word[index] != '\0'; index++) {
		if (word[index] != name[index])
			return 0;
	}

	/* The name must end there too. */
	if (name[index] != '\0')
		return 0;

	/* Reports the same word. */
	return 1;
}

/* Reports whether a string starts with a prefix. */
static int
starts_with(
	const char *string,
	const char *prefix)
{
	size_t index;

	/* Compares each byte of the prefix. */
	for (index = 0U; prefix[index] != '\0'; index++) {
		if (string[index] != prefix[index])
			return 0;
	}

	/* Reports that it starts so. */
	return 1;
}
